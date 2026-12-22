// Masks on the real GPU (hidden window) and in exported files: every frame of the interval is covered.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <thread>

#include "app/log.h"
#include "app/util.h"
#include "check.h"
#include "editor/video_decoder.h"
#include "export/exporter.h"
#include "render/export_renderer.h"

using namespace ps;
namespace fs = std::filesystem;

static std::string dir, out_dir;

static Av<AVFrame> make_frame(int w, int h) {
    Av<AVFrame> f(av_frame_alloc());
    f->format = AV_PIX_FMT_NV12;
    f->width = w;
    f->height = h;
    CHECK(av_frame_get_buffer(f.get(), 0) >= 0);
    return f;
}
static uint8_t& luma(AVFrame& f, int x, int y) { return f.data[0][y * f.linesize[0] + x]; }
static uint8_t& chroma(AVFrame& f, int x, int y, int c) { return f.data[1][y / 2 * f.linesize[1] + x / 2 * 2 + c]; }
static void fill(AVFrame& f, const PixelRect& r, int y0, int u, int v) {
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) {
            luma(f, x, y) = uint8_t(y0);
            chroma(f, x, y, 0) = uint8_t(u);
            chroma(f, x, y, 1) = uint8_t(v);
        }
}
static bool inside(const PixelRect& r, int x, int y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }
static Av<AVFrame> masked(FrameEffects& fx, const AVFrame& f, const std::vector<MaskShape>& m, int rotation = 0) {
    Av<AVFrame> out(av_frame_clone(&f));
    CHECK(av_frame_make_writable(out.get()) >= 0 && out->data[0] != f.data[0]);
    CHECK(fx.submit(0, f, m, rotation) && fx.finish(0, *out));
    return out;
}
static int changed_outside(AVFrame& a, AVFrame& b, const std::vector<PixelRect>& r) {
    int n = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x) {
            if (std::any_of(r.begin(), r.end(), [&](const PixelRect& q) { return inside(q, x, y); })) continue;
            n += luma(a, x, y) != luma(b, x, y) || chroma(a, x, y, 0) != chroma(b, x, y, 0) || chroma(a, x, y, 1) != chroma(b, x, y, 1);
        }
    return n;
}

static void test_gpu(FrameEffects& fx) {
    std::string e;
    CHECK(fx.begin(e));

    // There and back again: a flat colour does not change under pixels and blur, whatever its colour space is.
    struct { AVColorSpace m; AVColorPrimaries p; AVColorRange r; } spaces[] = {
        {AVCOL_SPC_BT709, AVCOL_PRI_BT709, AVCOL_RANGE_MPEG}, {AVCOL_SPC_BT709, AVCOL_PRI_BT709, AVCOL_RANGE_JPEG},
        {AVCOL_SPC_SMPTE170M, AVCOL_PRI_SMPTE170M, AVCOL_RANGE_MPEG}, {AVCOL_SPC_BT470BG, AVCOL_PRI_BT470BG, AVCOL_RANGE_MPEG},
        {AVCOL_SPC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED}};
    int worst = 0;
    for (const auto& s : spaces)
        for (const auto& c : {std::array{60, 120, 140}, std::array{130, 128, 128}, std::array{180, 110, 135}, std::array{90, 140, 118}})
            for (const MaskType t : {MaskType::Blur, MaskType::Pixelate}) {
                auto f = make_frame(320, 240);
                f->colorspace = s.m;
                f->color_primaries = s.p;
                f->color_range = s.r;
                fill(*f, {0, 0, 320, 240}, c[0], c[1], c[2]);
                auto o = masked(fx, *f, {{t, 0.5f, 0.2f, 0.2f, 0.5f, 0.5f}});
                for (int y = 0; y < 240; y += 3)
                    for (int x = 0; x < 320; x += 3)
                        worst = std::max({worst, std::abs(luma(*o, x, y) - c[0]), std::abs(chroma(*o, x, y, 0) - c[1]), std::abs(chroma(*o, x, y, 1) - c[2])});
            }
    std::printf("  flat colours change by up to %d of 255\n", worst);
    CHECK(worst <= 1);

    // Noise: solid areas are solid up to the last pixel, nothing else is touched.
    auto f = make_frame(1920, 1080);
    uint32_t seed = 1;
    for (int y = 0; y < 1080; ++y)
        for (int x = 0; x < 1920; ++x) {
            seed = seed * 1664525 + 1013904223;
            luma(*f, x, y) = uint8_t(16 + (seed >> 24) * 219 / 255);
            if (!(x & 1) && !(y & 1)) { chroma(*f, x, y, 0) = uint8_t(64 + (seed >> 17) % 128); chroma(*f, x, y, 1) = uint8_t(64 + (seed >> 9) % 128); }
        }
    for (const int rotation : {0, 90, 180, 270}) {
        const std::vector<MaskShape> m{{MaskType::Fill, 0, 0.1013f, 0.2f, 0.123f, 0.077f}, {MaskType::Fill, 0, 0.9f, 0.95f, 0.1f, 0.05f}};
        const std::vector<PixelRect> r{mask_pixels(m[0], 1920, 1080, rotation), mask_pixels(m[1], 1920, 1080, rotation)};
        auto o = masked(fx, *f, m, rotation);
        int open = 0;
        for (const PixelRect& q : r)
            for (int y = q.y0; y < q.y1; ++y)
                for (int x = q.x0; x < q.x1; ++x)
                    open += luma(*o, x, y) != 16 || chroma(*o, x, y, 0) != 128 || chroma(*o, x, y, 1) != 128;
        CHECK(open == 0 && changed_outside(*f, *o, r) == 0);
    }
    auto contrast = [](AVFrame& g, const PixelRect& r) {
        double sum = 0, sq = 0;
        const double n = double(r.x1 - r.x0) * (r.y1 - r.y0);
        for (int y = r.y0; y < r.y1; ++y) for (int x = r.x0; x < r.x1; ++x) { const double v = luma(g, x, y); sum += v; sq += v * v; }
        return std::sqrt(sq / n - sum / n * (sum / n));
    };
    for (const MaskType t : {MaskType::Blur, MaskType::Pixelate}) {
        const MaskShape m{t, 0.5f, 0.3f, 0.3f, 0.2f, 0.2f};
        const PixelRect r = mask_pixels(m, 1920, 1080, 0);
        auto o = masked(fx, *f, {m});
        std::printf("  %s: contrast %.1f -> %.1f\n", t == MaskType::Blur ? "blur" : "pixels", contrast(*f, r), contrast(*o, r));
        CHECK(contrast(*o, r) < contrast(*f, r) * 0.1 && changed_outside(*f, *o, {r}) == 0);
    }

    // A white secret on black under a solid mask: blur and pixels over and next to it know nothing about it.
    auto s = make_frame(640, 480);
    fill(*s, {0, 0, 640, 480}, 16, 128, 128);
    fill(*s, {200, 200, 300, 300}, 235, 128, 128);
    const MaskShape solid{MaskType::Fill, 0, 200 / 640.f, 200 / 480.f, 100 / 640.f, 100 / 480.f};
    for (const MaskType t : {MaskType::Blur, MaskType::Pixelate}) {
        const MaskShape soft{t, 1, 0.1f, 0.1f, 0.8f, 0.8f};
        for (const auto& m : {std::vector{solid, soft}, std::vector{soft, solid}}) {
            auto o = masked(fx, *s, m);
            int top = 0;
            for (int y = 0; y < 480; ++y) for (int x = 0; x < 640; ++x) top = std::max<int>(top, luma(*o, x, y));
            CHECK(top == 16);
        }
    }

    // Speed: the export feeds frames through several slots.
    for (const auto& m : {MaskShape{MaskType::Fill, 0, 0.1f, 0.1f, 0.2f, 0.1f}, MaskShape{MaskType::Blur, 0.5f, 0.1f, 0.1f, 0.3f, 0.3f},
                          MaskShape{MaskType::Pixelate, 0.5f, 0, 0, 1, 1}}) {
        const auto t0 = Clock::now();
        constexpr int kFrames = 120;
        for (int i = 0; i < kFrames + 2; ++i) {
            if (i >= 2) CHECK(fx.finish(size_t(i - 2) % 3, *f));
            if (i < kFrames) CHECK(fx.submit(size_t(i) % 3, *f, {m}, 0));
        }
        std::printf("  type %d: %.2f ms per 1080p frame\n", int(m.type), ms_since(t0) / kFrames);
    }
    fx.end();
}

struct Shown { int64_t pts; std::shared_ptr<AVFrame> luma; };  // GRAY8, full size
static std::vector<Shown> read_luma(const std::string& path, int64_t until, const PixelRect& area) {
    std::vector<Shown> out;
    VideoDecoder d;
    std::string e;
    CHECK(d.open(path, false, e));
    Av<SwsContext> sws;
    int64_t pts;
    while (d.decode(pts) == VideoDecoder::Status::Frame && pts < until) {
        auto f = d.take();
        std::shared_ptr<AVFrame> g(av_frame_alloc(), AvDeleter{});
        g->format = AV_PIX_FMT_GRAY8;
        g->width = area.x1 - area.x0;
        g->height = area.y1 - area.y0;
        av_frame_get_buffer(g.get(), 0);
        const int bytes = av_pix_fmt_desc_get(AVPixelFormat(f->format))->comp[0].depth > 8 ? 2 : 1;
        for (int y = 0; y < g->height; ++y)
            if (bytes == 1) std::memcpy(g->data[0] + y * g->linesize[0], f->data[0] + (y + area.y0) * f->linesize[0] + area.x0, size_t(g->width));
            else for (int x = 0; x < g->width; ++x) {
                const uint8_t* p = f->data[0] + (y + area.y0) * f->linesize[0] + (x + area.x0) * bytes;
                g->data[0][y * g->linesize[0] + x] = uint8_t((p[0] | p[1] << 8) >> 2);
            }
        out.push_back({pts, std::move(g)});
    }
    return out;
}

static Exporter::State run(Exporter& x) {
    while (x.state() == Exporter::State::Running) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return x.state();
}

static void test_export(std::shared_ptr<FrameEffects> fx, const std::string& encoder) {
    for (const char* file : {"clip1_multitrack.mp4", "clip3_vfr.mp4", "clip4_shifted_audio.mkv", "clip6_hevc_21x9.mkv", "clip7_av1.mkv"}) {
        VideoDecoder d;
        std::string e;
        CHECK(d.open(dir + file, false, e));
        const int w = d.info().width, h = d.info().height;
        Project p;
        p.source_path = dir + file;
        p.duration = d.info().duration;
        p.segments = {{0, 5'000'000}};
        CHECK(cut_range(p, 1'000'000, 2'008'000));   // inside of a mask, not on a frame border
        // One stands still and starts in the middle of a frame, one moves, one is there from the start.
        p.masks.push_back({508'000, 2'512'345, MaskType::Fill, 0, {{0, 0.40f, 0.30f, 0.20f, 0.10f}}});
        p.masks.push_back({3'000'000, 4'000'000, MaskType::Fill, 0, {{3'000'000, 0.05f, 0.5f, 0.1f, 0.1f}, {4'000'000, 0.8f, 0.7f, 0.2f, 0.2f}}});
        p.masks.push_back({0, 5'000'000, MaskType::Fill, 0, {{0, 0.7f, 0.1f, 0.1f, 0.1f}}});

        const auto t0 = Clock::now();
        Exporter x({p, out_dir + file + ".mp4", Quality::High, {encoder}, true, fx}, [] {});
        CHECK(run(x) == Exporter::State::Done && x.encoder() == encoder);
        const double ms = ms_since(t0);

        std::vector<Shown> src;
        std::thread reader([&] { src = read_luma(p.source_path, 5'100'000, {0, 0, w, h}); });
        const auto got = read_luma(x.output(), INT64_MAX, {0, 0, w & ~1, h & ~1});
        reader.join();
        size_t covered = 0, expected = 0, open = 0, spoiled = 0;
        int brightest = 0;
        for (const Shown& g : got) {
            // Which source frame is this? The cut is in the middle of one, so the first frame of a piece may start earlier.
            const int64_t t = timeline_to_source(p.segments, g.pts + 1500);
            size_t i = 0;
            while (i + 1 < src.size() && src[i + 1].pts <= t) ++i;
            for (const Mask& m : p.masks) {
                const auto shape = active_masks({m}, src[i].pts, i + 1 < src.size() ? src[i + 1].pts : INT64_MAX);
                const bool should = !shape.empty();
                const RectKey k = mask_rect(m, src[i].pts);
                const PixelRect r = mask_pixels({m.type, 0, k.x, k.y, k.w, k.h}, w & ~1, h & ~1, 0);
                int top = 0;
                double diff = 0;
                for (int y = r.y0; y < r.y1; ++y)
                    for (int xx = r.x0; xx < r.x1; ++xx) {
                        const int v = g.luma->data[0][y * g.luma->linesize[0] + xx];
                        // Two pixels at the border get a little ringing from the encoder.
                        if (xx >= r.x0 + 2 && xx < r.x1 - 2 && y >= r.y0 + 2 && y < r.y1 - 2) top = std::max(top, v);
                        diff += std::abs(v - src[i].luma->data[0][y * src[i].luma->linesize[0] + xx]);
                    }
                diff /= double(r.x1 - r.x0) * (r.y1 - r.y0);
                expected += should;
                if (should) { covered += top <= 40; open += top > 40; brightest = std::max(brightest, top); }
                else if (diff > 8) ++spoiled;
            }
        }
        std::printf("  %s: %.0f ms, %zu frames, %zu of %zu masks closed, brightest pixel %d, %zu open, %zu spoiled\n", file, ms, got.size(),
                    covered, expected, brightest, open, spoiled);
        CHECK(expected > 300 && covered == expected && spoiled == 0);
    }

    // Without the renderer nothing is written: an open file would be worse than none.
    Project p;
    p.source_path = dir + "clip2_no_audio.mp4";
    p.duration = 10'000'000;
    p.segments = {{0, 10'000'000}};
    p.masks.push_back({0, 1'000'000, MaskType::Fill, 0, {{0, 0, 0, 1, 1}}});
    Exporter x({p, out_dir + "none.mp4", Quality::High, {encoder}}, [] {});
    CHECK(run(x) == Exporter::State::Failed && !x.error().empty());
    CHECK(!fs::exists(to_path(out_dir + "none.mp4")) && !fs::exists(to_path(out_dir + "none.mp4.part")));
}

int main(int argc, char** argv) {
    dir = std::string(argc > 1 ? argv[1] : "testdata") + "/";
    const std::string what = argc > 2 ? argv[2] : "all";
    const fs::path root = fs::temp_directory_path() / ("premier-slop-mask-" + what);
    fs::remove_all(root);
    fs::create_directories(root);
    out_dir = to_utf8(root) + "/";
    log::init(out_dir + "log.txt");
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO)) { std::printf("SDL: %s\n", SDL_GetError()); return 1; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    {
        std::string e;
        std::shared_ptr<FrameEffects> fx = make_export_renderer(e);
        if (!fx) { std::printf("no renderer: %s\n", e.c_str()); return 1; }
        if (what == "all" || what == "gpu") std::thread([&] { test_gpu(*fx); }).join();
        if (what == "all" || what == "export") test_export(fx, working_encoders(out_dir + "encoders.txt").front());
    }
    SDL_Quit();
    const int rc = finish(("mask_tests " + what).c_str());
    log::shutdown();
    std::error_code ec;
    if (rc == 0) fs::remove_all(root, ec);
    return rc;
}
