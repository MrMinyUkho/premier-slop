// Real exports, checked against the source frame by frame and sample by sample.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

#include "app/log.h"
#include "app/util.h"
#include "check.h"
#include "editor/audio_store.h"
#include "editor/video_decoder.h"
#include "export/exporter.h"

using namespace ps;

static void read_plain(const AudioReader& r, int track, int64_t pos, int n, float* out) {
    const std::vector<float> gain(size_t(n), 1.f);
    r.read_add(track, pos, n, gain.data(), out);
}
namespace fs = std::filesystem;

static std::string dir, out_dir;

static Project open_project(const std::string& path) {
    Project p;
    VideoDecoder d;
    std::string e;
    CHECK(d.open(path, false, e));
    p.source_path = path;
    p.duration = d.info().duration;
    p.segments = {{0, p.duration}};
    for (int s : d.info().audio_streams) p.tracks.push_back({s});
    return p;
}

// A quarter-size luma picture is enough to tell neighbouring frames apart.
struct Small { int64_t pts; std::vector<uint8_t> px; };
static std::vector<Small> read_video(const std::string& path) {
    std::vector<Small> out;
    VideoDecoder d;
    std::string e;
    CHECK(d.open(path, false, e));
    Av<SwsContext> sws;
    int64_t pts;
    while (d.decode(pts) == VideoDecoder::Status::Frame) {
        auto f = d.take();
        sws.reset(sws_getCachedContext(sws.release(), f->width, f->height, AVPixelFormat(f->format), 480, 270,
                                       AV_PIX_FMT_GRAY8, SWS_AREA, nullptr, nullptr, nullptr));
        Small s{pts, std::vector<uint8_t>(480 * 270)};
        uint8_t* dst[] = {s.px.data()};
        const int stride[] = {480};
        sws_scale(sws.get(), f->data, f->linesize, 0, f->height, dst, stride);
        out.push_back(std::move(s));
    }
    return out;
}
static double psnr(const Small& a, const Small& b) {
    double sum = 0;
    for (size_t i = 0; i < a.px.size(); ++i) { const double d = double(a.px[i]) - b.px[i]; sum += d * d; }
    return sum == 0 ? 99 : 10 * std::log10(255.0 * 255.0 * double(a.px.size()) / sum);
}

static Exporter::State run(Exporter& x) {
    while (x.state() == Exporter::State::Running) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return x.state();
}

static void check_video(const Project& p, const std::vector<Small>& src, const std::string& file, bool cfr) {
    const auto got = read_video(file);
    size_t n = 0;
    int bad_time = 0, bad_picture = 0;
    double worst = 99, late = 0;
    int64_t start = 0;
    for (const Segment& s : p.segments) {
        for (size_t i = 0; i < src.size(); ++i) {
            const int64_t end = i + 1 < src.size() ? src[i + 1].pts : INT64_MAX;
            if (end <= s.src_in + 1000 || src[i].pts >= s.src_out - 1000) continue;
            if (n >= got.size()) { ++n; continue; }
            const int64_t want = start + std::max(src[i].pts, s.src_in) - s.src_in;
            const double err = std::abs(double(got[n].pts - want)) / 1000;
            late = std::max(late, err);
            bad_time += err > 4.5;
            const double q = psnr(got[n], src[i]);
            worst = std::min(worst, q);
            const double other = std::max(i ? psnr(got[n], src[i - 1]) : 0, i + 1 < src.size() ? psnr(got[n], src[i + 1]) : 0);
            if (q < 30 || q < other) ++bad_picture;
            if (cfr && n) bad_time += std::abs(got[n].pts - got[n - 1].pts - 16667) > 2;
            ++n;
        }
        start += s.length();
    }
    std::printf("    %zu frames (expected %zu), worst PSNR %.1f dB, time error up to %.2f ms\n", got.size(), n, worst, late);
    CHECK(got.size() == n && bad_time == 0 && bad_picture == 0);
}

static void check_audio(const Project& p, const std::string& file) {
    const std::atomic<bool> never{false};
    AudioStore src(p.source_path, 1u << 30), res(file, 1u << 30);
    CHECK(src.wait_opened() && res.wait_opened() && res.streams().size() == 1);
    const MixPlan plan = build_mix_plan(p, src.streams());
    CHECK(src.wait_loaded(0, us_to_samples(p.duration), never) && res.wait_loaded(0, plan.length, never));
    const int n = int(plan.length);
    std::vector<float> want(size_t(n) * 2), got(size_t(n) * 2);
    MixStream m;
    m.render(plan, src, want.data(), n);
    read_plain(res, 0, 0, int(n), got.data());
    // The best shift must be zero for the start and for the end: no offset and no drift.
    auto best_shift = [&](int from) {
        double best = -1e30;
        int at = 0;
        for (int d = -1500; d <= 1500; ++d) {
            double c = 0, energy = 1e-9;  // normalized: the volume may change inside the window
            for (int i = 0; i < 24000; i += 3) {
                const float g = got[size_t(std::clamp(from + i + d, 0, n - 1)) * 2];
                c += want[size_t(from + i) * 2] * g;
                energy += g * g;
            }
            c /= std::sqrt(energy);
            if (c > best) { best = c; at = d; }
        }
        double zero = 0, energy = 1e-9;  // a pure tone fits many shifts equally well
        for (int i = 0; i < 24000; i += 3) {
            zero += want[size_t(from + i) * 2] * got[size_t(from + i) * 2];
            energy += got[size_t(from + i) * 2] * got[size_t(from + i) * 2];
        }
        zero /= std::sqrt(energy);
        return zero > best * 0.9995 ? 0 : at;
    };
    const int a = best_shift(2000), b = best_shift(n - 27000);
    // A click is a jump that the tones themselves cannot make.
    float jump = 0, natural = 0, diff = 0;
    int diff_at = 0;
    for (int i = 1; i < n; ++i) {
        jump = std::max(jump, std::abs(got[size_t(i) * 2] - got[size_t(i - 1) * 2]));
        natural = std::max(natural, std::abs(want[size_t(i) * 2] - want[size_t(i - 1) * 2]));
        if (const float d = std::abs(got[size_t(i) * 2] - want[size_t(i) * 2]); d > diff) { diff = d; diff_at = i; }
    }
    std::printf("    audio: shift %d and %d samples, largest step %.4f (mix %.4f), largest difference %.4f at %d of %d\n", a, b, jump, natural, diff, diff_at, n);
    CHECK(std::abs(a) <= 1 && std::abs(b) <= 1 && jump < natural * 1.3f && diff < 0.05f);
}

static Project three_cuts(const std::string& file) {
    Project p = open_project(dir + file);
    const int64_t f = 1'000'000;
    CHECK(cut_range(p, 0, f + 16'667));
    CHECK(cut_range(p, 3 * f + 516'667, 4 * f + 250'000));
    CHECK(cut_range(p, 5 * f + 33'333, 5 * f + 533'333));
    CHECK(cut_range(p, 7 * f + 16'667, p.duration));
    CHECK(split_at(p, 2 * f));
    CHECK(p.segments.size() == 4);
    return p;
}

static void test_encoders(const std::vector<std::string>& encoders) {
    const Project p = three_cuts("clip1_multitrack.mp4");
    const auto src = read_video(p.source_path);
    for (const auto& e : encoders) {
        const auto t0 = Clock::now();
        Exporter x({p, out_dir + e + ".mp4", Quality::High, {e}}, [] {});
        const auto state = run(x);
        CHECK(state == Exporter::State::Done && x.progress() == 1 && x.encoder() == e);
        std::printf("  %s: %.0f ms %s\n", e.c_str(), ms_since(t0), x.error().c_str());
        if (state != Exporter::State::Done) continue;
        check_video(p, src, x.output(), true);
        check_audio(p, x.output());
    }
}

static void test_sources(const std::string& encoder) {
    for (const char* file : {"clip3_vfr.mp4", "clip6_hevc_21x9.mkv", "clip7_av1.mkv", "clip4_shifted_audio.mkv"}) {
        const Project p = three_cuts(file);
        Exporter x({p, out_dir + "src_" + file + ".mp4", Quality::High, {encoder}}, [] {});
        std::printf("  %s\n", file);
        CHECK(run(x) == Exporter::State::Done);
        if (!x.error().empty()) std::printf("    %s\n", x.error().c_str());
        check_video(p, read_video(p.source_path), x.output(), false);
        if (!p.tracks.empty()) check_audio(p, x.output());
    }
}

// Only the volume is changed: the video must stay bit for bit the same, the sound must follow the envelope.
static std::vector<std::pair<int64_t, std::string>> packets(const std::string& path) {
    std::vector<std::pair<int64_t, std::string>> out;
    std::string e;
    auto f = open_input(path, e);
    CHECK(f != nullptr);
    if (!f) return out;
    const int v = av_find_best_stream(f.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    Av<AVPacket> p(av_packet_alloc());
    while (av_read_frame(f.get(), p.get()) >= 0) {
        if (p->stream_index == v)
            out.emplace_back(av_rescale_q(p->pts, f->streams[v]->time_base, kMicro) - start_offset(f.get()),
                             std::string(reinterpret_cast<char*>(p->data), size_t(p->size)));
        av_packet_unref(p.get());
    }
    return out;
}
static Project loud_and_quiet(const std::string& path) {
    Project p = open_project(path);
    split_at(p, 3'000'000);  // a split alone does not change the picture
    if (!p.tracks.empty()) {
        p.tracks[0].gain_db = 8;
        p.tracks[0].keys = {{1'000'000, 0, Interp::Linear}, {2'000'000, -30, Interp::Linear}, {4'000'000, 3, Interp::Hold}, {6'000'000, -60, Interp::Hold}};
    }
    if (p.tracks.size() > 1) p.tracks[1].mute = true;
    if (p.tracks.size() > 2) p.tracks[2].keys = {{5'000'000, -60, Interp::Hold}, {5'500'000, 18, Interp::Linear}, {8'000'000, -10, Interp::Linear}};
    return p;
}
static void test_copy(const std::string& encoder) {
    for (const char* file : {"clip1_multitrack.mp4", "clip2_no_audio.mp4", "clip3_vfr.mp4", "clip4_shifted_audio.mkv", "clip6_hevc_21x9.mkv", "clip7_av1.mkv"}) {
        const Project p = loud_and_quiet(dir + file);
        const auto t0 = Clock::now();
        Exporter x({p, out_dir + "copy_" + file + ".mp4", Quality::High, {encoder}}, [] {});
        CHECK(run(x) == Exporter::State::Done && x.encoder() == kCopyVideo);
        const auto a = packets(p.source_path), b = packets(x.output());
        int wrong = 0;
        double late = 0;
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
            wrong += a[i].second != b[i].second;
            late = std::max(late, std::abs(double(a[i].first - b[i].first)) / 1000);
        }
        std::printf("  %s: %.0f ms, %zu of %zu packets, time error up to %.2f ms\n", file, ms_since(t0), b.size(), a.size(), late);
        CHECK(a.size() == b.size() && wrong == 0 && late < 0.1);
        if (!p.tracks.empty()) check_audio(p, x.output());
    }
    // The same edits with a cut: encoded video, the same sound chain.
    Project p = loud_and_quiet(dir + "clip1_multitrack.mp4");
    CHECK(cut_range(p, 8'000'000, p.duration) && cut_range(p, 1'500'000, 2'500'000));
    Exporter x({p, out_dir + "cut.mp4", Quality::Medium, {encoder}}, [] {});
    CHECK(run(x) == Exporter::State::Done && x.encoder() == encoder);
    check_audio(p, x.output());
}

// Only the sound: the same mix with cuts and volumes, no video in the file.
static void test_audio_only() {
    for (const char* format : {"m4a", "mp3"})
        for (const char* file : {"clip1_multitrack.mp4", "clip4_shifted_audio.mkv"}) {
            Project p = three_cuts(file);
            p.tracks[0].gain_db = -6;
            p.tracks.back().mute = p.tracks.size() > 2;
            ExportJob job{p, out_dir + "sound_" + file + "." + format};
            job.audio_only = format;
            const auto t0 = Clock::now();
            Exporter x(std::move(job), [] {});
            CHECK(run(x) == Exporter::State::Done && x.encoder() == kAudioOnly);
            std::printf("  %s %s: %.0f ms %s\n", format, file, ms_since(t0), x.error().c_str());
            if (x.state() != Exporter::State::Done) continue;
            VideoDecoder d;
            std::string e;
            CHECK(d.open(x.output(), false, e) && d.info().width == 0 && d.info().audio_streams.size() == 1);
            check_audio(p, x.output());
        }
    ExportJob silent{open_project(dir + "clip2_no_audio.mp4"), out_dir + "silent.mp3"};
    silent.audio_only = "mp3";
    Exporter x(std::move(silent), [] {});
    CHECK(run(x) == Exporter::State::Failed && !x.error().empty() && !fs::exists(to_path(out_dir + "silent.mp3")));
    CHECK(default_export_path("a/clip.mkv", "mp3") == "a/clip.mp3" || default_export_path("a/clip.mkv", "mp3") == "a\\clip.mp3");
    CHECK(encoder_order({"libx264", "hevc_nvenc", "h264_nvenc", "libx265"}, "hevc", "cpu") == std::vector<std::string>({"libx265", "hevc_nvenc"}));
    CHECK(encoder_order({"libx264", "h264_nvenc"}, "h264", "auto") == std::vector<std::string>({"h264_nvenc", "libx264"}));
    CHECK(encoder_order({"libx264"}, "av1", "auto").empty());
}

static void test_behaviour(const std::string& encoder) {
    // Work on a copy, to be sure that the source is never touched.
    const std::string source = out_dir + "источник 🎬.mp4";
    fs::copy_file(to_path(dir + "clip2_no_audio.mp4"), to_path(source), fs::copy_options::overwrite_existing);
    auto bytes = [&](const std::string& f) {
        std::ifstream in(to_path(f), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string before = bytes(source);
    Project p = open_project(source);
    CHECK(cut_range(p, 1'000'000, p.duration));
    const std::string target = default_export_path(source);
    CHECK(target == out_dir + "источник 🎬_cut.mp4");
    std::ofstream(to_path(target)) << "taken";

    // The first name in the list cannot work: the export must go on with the next one.
    std::string missing = "h264_nvenc";
    Exporter x({p, target, Quality::Small, {"no_such", missing, encoder}}, [] {});
    CHECK(run(x) == Exporter::State::Done);
    CHECK(x.output() == out_dir + "источник 🎬_cut 2.mp4" && bytes(target) == "taken");
    if (x.encoder() == encoder && encoder != missing) CHECK(!x.note().empty());
    std::printf("  fallback: %s; %s\n", x.encoder().c_str(), x.note().c_str());

    {
        Project whole = open_project(dir + "clip1_multitrack.mp4");
        CHECK(cut_range(whole, 0, 100'000));  // otherwise the video would just be copied
        Exporter c({whole, out_dir + "cancel.mp4", Quality::High, {encoder}}, [] {});
        while (c.progress() < 0.05 && c.state() == Exporter::State::Running) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const auto t0 = Clock::now();
        c.cancel();
        CHECK(run(c) == Exporter::State::Cancelled);
        std::printf("  cancel took %.0f ms\n", ms_since(t0));
        CHECK(!fs::exists(to_path(out_dir + "cancel.mp4")) && !fs::exists(to_path(out_dir + "cancel.mp4.part")));
    }
    Exporter bad({p, out_dir + "no/such/folder/a.mp4", Quality::High, {encoder}}, [] {});
    CHECK(run(bad) == Exporter::State::Failed && !bad.error().empty());
    Exporter none({p, out_dir + "none.mp4", Quality::High, {}}, [] {});
    CHECK(run(none) == Exporter::State::Failed);
    CHECK(bytes(source) == before);
    for (const auto& f : fs::directory_iterator(to_path(out_dir))) CHECK(f.path().extension() != ".part");
}

int main(int argc, char** argv) {
    dir = std::string(argc > 1 ? argv[1] : "testdata") + "/";
    const std::string what = argc > 2 ? argv[2] : "all";
    const fs::path root = fs::temp_directory_path() / ("premier-slop-export-" + what);
    fs::remove_all(root);
    fs::create_directories(root);
    out_dir = to_utf8(root) + "/";

    log::init(out_dir + "log.txt");  // kept if something fails
    const auto list = working_encoders(out_dir + "encoders.txt");
    CHECK(!list.empty() && list == working_encoders(out_dir + "encoders.txt"));
    if (list.empty()) return finish("export_tests");
    if (what == "all" || what == "encoders") test_encoders(list);
    if (what == "all" || what == "sources") test_sources(list.front());
    if (what == "all" || what == "copy") test_copy(list.front());
    if (what == "all" || what == "audio") test_audio_only();
    if (what == "all" || what == "behaviour") test_behaviour(list.front());
    const int rc = finish(("export_tests " + what).c_str());
    log::shutdown();
    std::error_code ec;
    if (rc == 0) fs::remove_all(root, ec);
    return rc;
}
