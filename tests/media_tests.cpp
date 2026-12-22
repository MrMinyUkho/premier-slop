// Decoding, seeking and audio loading on the clips from testdata. No window, no sound card.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <random>
#include <thread>

#include "app/util.h"
#include "check.h"
#include "editor/audio_store.h"
#include "editor/video_source.h"

using namespace ps;

static void read_plain(const AudioReader& r, int track, int64_t pos, int n, float* out) {
    const std::vector<float> gain(size_t(n), 1.f);
    r.read_add(track, pos, n, gain.data(), out);
}

static std::string dir;

static std::vector<int64_t> all_pts(const std::string& file, bool hw) {
    VideoDecoder d;
    std::string e;
    CHECK(d.open(dir + file, hw, e));
    std::vector<int64_t> out;
    int64_t pts;
    while (d.decode(pts) == VideoDecoder::Status::Frame) out.push_back(pts);
    return out;
}
static std::optional<VideoFrame> wait_exact(VideoSource& v, const Segments& s, int64_t t, double* ms = nullptr) {
    const auto t0 = Clock::now();
    v.set_target(s, t, false);
    std::optional<VideoFrame> f;
    while (!(f = v.exact(t)) && ms_since(t0) < 8000 && v.error().empty()) std::this_thread::sleep_for(std::chrono::microseconds(200));
    if (ms) *ms = ms_since(t0);
    return f;
}

static void test_seeks(const std::string& file, bool hw, size_t cache_mb, int n) {
    const auto pts = all_pts(file, false);
    CHECK(pts.size() > 100 && std::is_sorted(pts.begin(), pts.end()));
    VideoSource v(dir + file, cache_mb << 20, hw, [] {});
    while (!v.opened() && v.error().empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const int64_t duration = v.info().duration;
    const Segments s = {{0, duration}};
    std::mt19937 rng(7);
    std::vector<double> times;
    int wrong = 0;
    for (int i = 0; i < n; ++i) {
        int64_t t = i == 0 ? 0 : i == 1 ? duration - 1 : i == 2 ? duration + 5'000'000 : int64_t(rng() % uint64_t(duration));
        double ms = 0;
        const auto f = wait_exact(v, s, t, &ms);
        times.push_back(ms);
        auto it = std::upper_bound(pts.begin(), pts.end(), t);
        const int64_t expected = it == pts.begin() ? pts.front() : *std::prev(it);
        if (!f || f->pts != expected) {
            if (++wrong < 4) std::printf("  %s t=%lld got %lld want %lld\n", file.c_str(), (long long)t, f ? (long long)f->pts : -1, (long long)expected);
        }
    }
    CHECK(wrong == 0);
    CHECK(v.cached_bytes() <= (cache_mb << 20) + (64u << 20));
    std::sort(times.begin(), times.end());
    std::printf("  %-26s hw=%d seek median %.0f ms, max %.0f ms\n", file.c_str(), hw, times[times.size() / 2], times.back());
}

static void test_cut_prefetch() {
    // Across a cut the next piece must be in memory before the cursor gets there.
    VideoSource v(dir + "clip1_multitrack.mp4", 600u << 20, true, [] {});
    const Segments s = {{0, 5'000'000}, {20'000'000, 25'000'000}};
    CHECK(wait_exact(v, s, 4'600'000).has_value());
    v.set_target(s, 4'600'000, true);
    const auto t0 = Clock::now();
    while (!v.exact(20'300'000) && ms_since(t0) < 3000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(v.exact(20'000'000) && v.exact(20'300'000) && v.exact(4'999'999));
}

static double tone(const AudioStore& a, int track, int64_t from, double hz) {
    std::vector<float> b(9600 * 2);
    read_plain(a, track, from, int(9600), b.data());
    double re = 0, im = 0;
    for (int i = 0; i < 9600; ++i) {
        const double w = 2 * 3.14159265358979 * hz * i / kAudioRate;
        re += b[size_t(i) * 2] * std::cos(w);
        im += b[size_t(i) * 2] * std::sin(w);
    }
    return 2 * std::hypot(re, im) / 9600;
}

static void test_audio() {
    const std::atomic<bool> never{false};
    {
        AudioStore a(dir + "clip1_multitrack.mp4", 1u << 30);
        CHECK(a.wait_opened() && a.streams().size() == 3);
        const auto t0 = Clock::now();
        CHECK(a.wait_loaded(0, 30 * kAudioRate, never));
        std::printf("  30 s x 3 tracks loaded in %.0f ms\n", ms_since(t0));
        const double hz[] = {220, 440, 880};
        for (int t = 0; t < 3; ++t)
            for (int k = 0; k < 3; ++k) CHECK((tone(a, t, 700000, hz[k]) > 0.05) == (t == k));

        // A small window gives exactly the same samples as the whole file.
        AudioStore w(dir + "clip1_multitrack.mp4", 6 * 3 * 48000 * 8);
        CHECK(w.wait_opened());
        for (int64_t pos : {0, 100, 900'000, 48'000 * 12 - 50, 300'000, 40, 1'400'000}) {
            w.set_cursor(pos);
            CHECK(w.wait_loaded(pos, pos + 4800, never));
            std::vector<float> x(9600), y(9600);
            read_plain(a, 1, pos, int(4800), x.data());
            read_plain(w, 1, pos, int(4800), y.data());
            double diff = 0;
            for (size_t i = 0; i < x.size(); ++i) diff = std::max(diff, double(std::abs(x[i] - y[i])));
            if (pos == 0) {  // the first sample of a 440 Hz sine starting at zero
                double worst = 0;
                for (int i = 0; i < 4800; ++i) worst = std::max(worst, std::abs(x[size_t(i) * 2] - 0.088 * std::sin(2 * 3.14159265358979 * 440 * i / kAudioRate)));
                std::printf("  start of the file differs from the tone by %.4f\n", worst);
            }
            if (diff > 1e-3) std::printf("  window at %lld differs by %g\n", (long long)pos, diff);
            CHECK(diff <= 1e-3);
        }
        CHECK(!w.loaded(0, 100) || !w.loaded(1'400'000, 1'400'100));  // old parts were freed

        // The waveform covers the whole file even if only a part of it is in memory.
        const auto t1 = Clock::now();
        while (!(a.peaks_complete() && w.peaks_complete()) && ms_since(t1) < 5000) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(a.peaks_complete() && w.peaks_complete() && !w.complete());
        for (size_t t = 0; t < 3; ++t)
            for (int64_t p : {0, 48'000 * 7, 48'000 * 21, 48'000 * 29}) {
                CHECK(std::abs(a.peak(t, p, p + 480) - 0.088f) < 0.02f && std::abs(a.peak(t, p, p + 96'000) - 0.088f) < 0.02f);
                CHECK(std::abs(a.peak(t, p, p + 480) - w.peak(t, p, p + 480)) < 0.004f);
            }
        CHECK(a.peak(0, 48'000 * 40, 48'000 * 41) == 0 && a.peak(9, 0, 100) == 0);
    }
    {
        AudioStore a(dir + "clip4_shifted_audio.mkv", 1u << 30);  // the second track starts at 2 s
        CHECK(a.wait_opened() && a.wait_loaded(0, 9 * kAudioRate, never));
        std::vector<float> b(3 * 48000 * 2);
        read_plain(a, 1, 0, int(3 * 48000), b.data());
        int first = 0;
        while (first < 3 * 48000 && std::abs(b[size_t(first) * 2]) < 0.01f) ++first;
        std::printf("  shifted track starts at %.4f s\n", first / 48000.0);
        CHECK(std::abs(first - 96000) < 480);
        CHECK(tone(a, 0, 48000, 220) > 0.05 && tone(a, 1, 200000, 880) > 0.05);
    }
    AudioStore none(dir + "clip2_no_audio.mp4", 1u << 30);
    CHECK(!none.wait_opened() && !none.wait_loaded(0, 100, never));
    AudioStore broken(dir + "clip11_broken.mp4", 1u << 30);
    CHECK(!broken.wait_opened());
}

static void test_broken() {
    VideoSource v(dir + "clip11_broken.mp4", 1 << 28, true, [] {});
    for (int i = 0; i < 1000 && v.error().empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(!v.error().empty() && !v.opened());
}

int main(int argc, char** argv) {
    dir = std::string(argc > 1 ? argv[1] : "testdata") + "/";
    const std::string what = argc > 2 ? argv[2] : "all";
    if (what == "all" || what == "audio") { test_audio(); test_broken(); test_cut_prefetch(); }
    if (what == "all" || what == "h264") {
        test_seeks("clip1_multitrack.mp4", true, 600, 40);
        test_seeks("clip3_vfr.mp4", false, 120, 60);
    }
    if (what == "all" || what == "other") {
        test_seeks("clip5_long_gop.mp4", true, 600, 10);
        test_seeks("clip6_hevc_21x9.mkv", true, 600, 25);
        test_seeks("clip7_av1.mkv", true, 600, 25);
        test_seeks("clip7_av1.mkv", false, 300, 15);
    }
    return finish(("media_tests " + what).c_str());
}
