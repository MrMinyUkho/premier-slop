// Time mapping, cutting, undo, mixing, limiter. Pure logic: no files, no window, no sound card.
#include <algorithm>
#include <cmath>
#include <functional>
#include <random>

#include "check.h"
#include "editor/mixer.h"
#include "editor/project.h"

using namespace ps;

static Project make(int64_t duration = 10'000'000) {
    Project p;
    p.duration = duration;
    p.segments = {{0, duration}};
    p.tracks = {{1}, {2}};
    return p;
}

static void test_mapping() {
    const Segments s = {{1000, 2000}, {5000, 5500}, {5500, 7000}};
    CHECK(timeline_length(s) == 3000);
    CHECK(timeline_to_source(s, 0) == 1000 && timeline_to_source(s, 999) == 1999);
    CHECK(timeline_to_source(s, 1000) == 5000 && timeline_to_source(s, 1500) == 5500);
    CHECK(timeline_to_source(s, 3000) == 7000 && timeline_to_source(s, 99999) == 7000 && timeline_to_source(s, -5) == 1000);
    CHECK(!source_to_timeline(s, 0) && !source_to_timeline(s, 2000) && !source_to_timeline(s, 7001));
    CHECK(source_to_timeline(s, 5000) == 1000 && source_to_timeline(s, 7000) == 3000);
    CHECK(source_to_timeline_nearest(s, 0) == 0 && source_to_timeline_nearest(s, 3000) == 1000);
    CHECK(source_to_timeline_nearest(s, 99999) == 3000);
    for (int64_t t = 0; t < 3000; ++t) CHECK(source_to_timeline(s, timeline_to_source(s, t)) == t);
    CHECK(timeline_length({}) == 0 && timeline_to_source({}, 5) == 0 && !source_to_timeline({}, 0));
}

static void test_edits() {
    Project p = make();
    CHECK(!is_edited(p));
    CHECK(split_at(p, 4'000'000) && p.segments.size() == 2);
    CHECK(!split_at(p, 4'000'000) && !split_at(p, 4'000'500) && !split_at(p, 0) && !split_at(p, 10'000'000));
    CHECK(split_at(p, 6'000'000));
    CHECK(timeline_length(p.segments) == 10'000'000);
    CHECK(remove_segment(p, 1));
    CHECK((p.segments == Segments{{0, 4'000'000}, {6'000'000, 10'000'000}}));
    CHECK(!split_at(p, 5'000'000));  // a removed place

    CHECK(move_edge(p, 0, Edge::Out, 5'000'000) && p.segments[0].src_out == 5'000'000);
    CHECK(move_edge(p, 0, Edge::Out, 9'000'000) && p.segments[0].src_out == 6'000'000);  // stops at the neighbour
    CHECK(move_edge(p, 1, Edge::In, 9'999'999'999) && p.segments[1].src_in == 10'000'000 - kMinSegment);
    CHECK(move_edge(p, 1, Edge::In, 0) && p.segments[1].src_in == 6'000'000);
    CHECK(!move_edge(p, 1, Edge::Out, 20'000'000));  // already at the end of the file
    CHECK(!move_edge(p, 0, Edge::In, -5) && !move_edge(p, 7, Edge::In, 0));

    CHECK(cut_range(p, 5'500'000, 6'500'000));
    CHECK((p.segments == Segments{{0, 5'500'000}, {6'500'000, 10'000'000}}));
    CHECK(!cut_range(p, 5'600'000, 6'000'000) && !cut_range(p, 5, 5) && !cut_range(p, 0, 10'000'000));
    CHECK(remove_segment(p, 0) && !remove_segment(p, 0));
}

static void test_random_edits() {
    std::mt19937 rng(1);
    Project p = make();
    History h;
    h.reset(p);
    std::vector<Project> log = {p};
    for (int i = 0; i < 900; ++i) {
        const int64_t a = rng() % 10'000'001, b = rng() % 10'000'001;
        const size_t k = rng() % p.segments.size();
        bool changed = false;
        switch (rng() % 5) {
            case 0: case 1: changed = split_at(p, a); break;
            case 2: changed = p.segments.size() > 5 && remove_segment(p, k); break;
            case 3: changed = move_edge(p, k, rng() % 2 ? Edge::In : Edge::Out, a); break;
            case 4: changed = cut_range(p, a, a + b % 100'000); break;
        }
        CHECK(changed == !(p == log.back()));
        if (changed) { h.push(p); log.push_back(p); }
        int64_t last = 0;
        for (const Segment& s : p.segments) {
            CHECK(s.src_in >= last && s.src_out > s.src_in && s.src_out <= p.duration);
            last = s.src_out;
        }
        CHECK(!p.segments.empty());
    }
    for (size_t i = log.size() - 1; i-- > 0;) CHECK(h.undo(p) && p == log[i]);
    CHECK(!h.undo(p) && h.can_redo());
    for (size_t i = 1; i < log.size(); ++i) CHECK(h.redo(p) && p == log[i]);
    CHECK(!h.redo(p));
    h.undo(p);
    split_at(p, p.segments.back().src_out - 50'000);
    h.push(p);
    CHECK(!h.can_redo());
}

struct FakeReader : AudioReader {
    std::function<float(int, int64_t)> f;
    void read_add(int track, int64_t pos, int n, const float* gain, float* out) const override {
        for (int i = 0; i < n; ++i) { const float v = f(track, pos + i) * gain[i]; out[i * 2] += v; out[i * 2 + 1] += v; }
    }
};
static std::vector<float> render(const MixPlan& plan, const AudioReader& r, int64_t from, int n, int block) {
    MixStream s;
    s.seek(from);
    std::vector<float> out(size_t(n) * 2);
    for (int i = 0; i < n; i += block) s.render(plan, r, out.data() + i * 2, std::min(block, n - i));
    return out;
}
static float sine(double hz, int64_t pos) { return float(std::sin(2 * 3.14159265358979 * hz * double(pos) / kAudioRate)); }

static void test_mixer() {
    CHECK(us_to_samples(1'000'000) == 48000 && samples_to_us(48000) == 1'000'000 && us_to_samples(16667) == 800);
    for (int64_t n = 0; n < 100000; n += 7) CHECK(us_to_samples(samples_to_us(n)) == n);

    FakeReader r;
    r.f = [](int track, int64_t pos) { return track == 0 ? float(pos) * 1e-7f : 0.25f; };
    Project p = make();
    p.segments = {{0, 1'000'000}, {1'000'000, 2'000'000}, {5'000'000, 6'000'000}};
    MixPlan plan = build_mix_plan(p, {1, 2});
    CHECK(plan.length == 3 * 48000 && plan.tracks.size() == 2);
    CHECK(!plan.segments[0].fade_in && !plan.segments[0].fade_out && !plan.segments[1].fade_in);
    CHECK(plan.segments[1].fade_out && plan.segments[2].fade_in && plan.segments[2].fade_out);

    std::vector<float> a(size_t(plan.length) * 2), b(2);
    mix_raw(plan, r, 0, int(plan.length), a.data());
    CHECK(std::abs(a[2 * 48000] - (0.0048f + 0.25f)) < 1e-6f);  // a plain split does not touch the sound
    CHECK(std::abs(a[2 * (96000 + 24000)] - (264000 * 1e-7f + 0.25f)) < 1e-6f);
    CHECK(std::abs(a[2 * 95999]) < 0.001f && std::abs(a[2 * 96000]) < 0.001f);  // silent at the seam
    for (int64_t pos : {0, 47999, 95900, 96001, 143999}) {  // any block size gives the same samples
        mix_raw(plan, r, pos, 1, b.data());
        CHECK(b[0] == a[size_t(pos) * 2]);
    }
    mix_raw(plan, r, plan.length + 10, 1, b.data());
    CHECK(b[0] == 0.f);

    p.tracks[0].mute = true;
    p.tracks[1].gain_db = -6.0206f;
    plan = build_mix_plan(p, {1, 2});
    CHECK(plan.tracks.size() == 1 && plan.tracks[0].index == 1 && std::abs(plan.tracks[0].gain_db + 6.0206f) < 1e-4f);
    p.tracks[0] = {1, false, true, 0.f};
    CHECK(build_mix_plan(p, {1, 2}).tracks.size() == 1 && build_mix_plan(p, {1, 2}).tracks[0].index == 0);
    CHECK(build_mix_plan(p, {7}).tracks.empty());
}

static void test_no_clicks() {
    FakeReader r;
    r.f = [](int, int64_t pos) { return 0.4f * sine(220, pos); };
    Project p = make();
    p.tracks = {{1}};
    p.segments = {{0, 1'234'567}, {2'345'678, 3'456'789}, {7'000'001, 7'020'000}, {8'111'111, 9'000'000}};
    const MixPlan plan = build_mix_plan(p, {1});
    const auto out = render(plan, r, 0, int(plan.length), 480);
    float step = 0;
    for (size_t i = 2; i < out.size(); ++i) step = std::max(step, std::abs(out[i] - out[i - 2]));
    CHECK(step < 0.4f * 2 * 3.1416f * 220 / kAudioRate * 1.6f);  // no jump beyond what the tone itself does
}

static void test_limiter() {
    FakeReader r;
    Project p = make();
    p.tracks = {{1}};
    const MixPlan plan = build_mix_plan(p, {1});
    r.f = [](int, int64_t pos) { return 0.8f * sine(440, pos); };  // below the ceiling: bit exact
    auto out = render(plan, r, 0, 48000, 480);
    for (int i = 0; i < 48000; ++i) if (out[size_t(i) * 2] != r.f(0, i)) { CHECK(!"limiter changed quiet audio"); break; }

    r.f = [](int, int64_t pos) { return (pos % 30000 > 15000 ? 2.5f : 0.3f) * sine(440, pos); };
    out = render(plan, r, 0, 96000, 480);
    float peak = 0, jump = 0;
    for (size_t i = 2; i < out.size(); ++i) { peak = std::max(peak, std::abs(out[i])); jump = std::max(jump, std::abs(out[i] - out[i - 2])); }
    CHECK(peak <= MixStream::kCeiling && peak > 0.85f && jump < 0.12f);
    CHECK(std::abs(out[2 * 14000] - 0.3f * sine(440, 14000)) < 1e-5f);
    const auto other = render(plan, r, 0, 96000, 4096);  // preview and export use different block sizes
    CHECK(out == other);
    r.f = [](int, int64_t pos) { return pos == 5000 ? 8.f : 0.f; };  // a single huge sample
    out = render(plan, r, 0, 9600, 100);
    CHECK(std::abs(out[10000] - MixStream::kCeiling) < 0.01f);
    out = render(plan, r, 4990, 100, 100);  // seek right in front of a peak
    CHECK(out[20] <= MixStream::kCeiling && out[20] > 0.8f);
}

static void test_envelope() {
    GainKeys k;
    CHECK(envelope_db(k, 5) == 0.f);
    CHECK(set_key(k, {2'000'000, -20.f, Interp::Linear}) == 0);
    CHECK(envelope_db(k, 0) == -20.f && envelope_db(k, 9'000'000) == -20.f);
    CHECK(set_key(k, {1'000'000, 0.f, Interp::Linear}) == 0 && set_key(k, {3'000'000, 6.f, Interp::Hold}) == 2);
    CHECK(set_key(k, {4'000'000, -60.f, Interp::Hold}) == 3 && k.size() == 4);
    CHECK(envelope_db(k, 1'000'000) == 0.f && std::abs(envelope_db(k, 1'500'000) + 10.f) < 1e-4f);
    CHECK(std::abs(envelope_db(k, 2'500'000) + 7.f) < 1e-4f);
    CHECK(envelope_db(k, 3'999'999) == 6.f && envelope_db(k, 4'000'000) == -60.f && envelope_db(k, 0) == 0.f);
    CHECK(set_key(k, {2'000'300, 99.f, Interp::Hold}) == 1 && k.size() == 4 && k[1].db == kMaxDb && k[1].t == 2'000'000);
    move_key(k, 1, 0, -99.f, 10'000'000);
    CHECK(k[1].t == 1'001'000 && k[1].db == kMinDb);
    move_key(k, 1, 9'000'000, 1.f, 10'000'000);
    CHECK(k[1].t == 2'999'000);
    move_key(k, 3, 99'000'000, 1.f, 10'000'000);
    move_key(k, 0, -5, 1.f, 10'000'000);
    CHECK(k[3].t == 10'000'000 && k[0].t == 0);
}

static void test_gain_in_mix() {
    FakeReader r;
    r.f = [](int, int64_t) { return 0.01f; };
    Project p = make();
    p.tracks = {{1}};
    p.tracks[0].gain_db = 6.f;
    p.tracks[0].keys = {{1'000'000, 0.f, Interp::Linear}, {2'000'000, -40.f, Interp::Linear}, {3'000'000, -10.f, Interp::Hold},
                        {4'000'000, -66.f, Interp::Hold}, {5'000'000, 20.f, Interp::Hold}};
    const MixPlan plan = build_mix_plan(p, {1});
    std::vector<float> a(size_t(plan.length) * 2);
    mix_raw(plan, r, 0, int(plan.length), a.data());
    auto db = [&](double sec) { return 20 * std::log10(a[size_t(sec * 48000) * 2] / 0.01); };
    CHECK(std::abs(db(0.5) - 6) < 0.01 && std::abs(db(1.25) + 4) < 0.01 && std::abs(db(1.5) + 14) < 0.01);
    CHECK(std::abs(db(2.5) + 19) < 0.01 && std::abs(db(3.5) + 4) < 0.01);
    CHECK(a[size_t(4.5 * 48000) * 2] == 0.f);            // -60 dB is silence
    CHECK(std::abs(db(6) - 20) < 0.01);                  // the sum of both gains is limited to +20 dB
    // Every sample follows the pure function; steps are smoothed within 5 ms.
    float jump = 0;
    int wrong = 0;
    for (int64_t i = 1; i < plan.length; ++i) {
        const float d = envelope_db(p.tracks[0].keys, samples_to_us(i)) + 6.f;
        const float want = d <= -60.f ? 0.f : 0.01f * std::pow(10.f, std::min(d, 20.f) / 20.f);
        const bool after_step = (i >= 192000 && i < 192240) || (i >= 240000 && i < 240240);
        wrong += !after_step && std::abs(a[size_t(i) * 2] - want) > want * 0.002f + 1e-7f;
        jump = std::max(jump, std::abs(a[size_t(i) * 2] - a[size_t(i - 1) * 2]));
    }
    CHECK(wrong == 0 && jump < 0.1f / 240 * 1.6f);
    // Preview and export ask for different block sizes.
    r.f = [](int, int64_t pos) { return 0.7f * sine(330, pos); };
    CHECK(render(plan, r, 0, int(plan.length), 480) == render(plan, r, 0, int(plan.length), 1024));
    // Envelopes belong to the source: a cut does not move them.
    r.f = [](int, int64_t) { return 0.01f; };
    cut_range(p, 0, 1'500'000);
    std::vector<float> b(2);
    mix_raw(build_mix_plan(p, {1}), r, 48000, 1, b.data());
    CHECK(b[0] == a[size_t(2.5 * 48000) * 2]);
}

static void test_live_volume_change() {
    // Moving a slider during playback replaces the plan between two blocks.
    FakeReader r;
    r.f = [](int, int64_t pos) { return 0.3f * sine(220, pos); };
    Project p = make();
    p.tracks = {{1}};
    const MixPlan loud = build_mix_plan(p, {1});
    p.tracks[0].mute = true;
    const MixPlan quiet = build_mix_plan(p, {1});
    MixStream s;
    std::vector<float> out(48000 * 2);
    for (int i = 0; i < 48000; i += 480) s.render(i / 4800 % 2 ? quiet : loud, r, out.data() + i * 2, 480);
    float jump = 0, top = 0;
    for (size_t i = 2; i < out.size(); ++i) { jump = std::max(jump, std::abs(out[i] - out[i - 2])); top = std::max(top, out[i]); }
    CHECK(jump < 0.3f * 2 * 3.1416f * 220 / kAudioRate * 1.5f && top > 0.29f);
    CHECK(out[2 * 7000] == 0.f);
}

static void test_keeps_video() {
    Project p = make();
    CHECK(keeps_whole_video(p));
    split_at(p, 3'000'000);
    p.tracks[0].gain_db = 3;
    CHECK(keeps_whole_video(p) && is_edited(p));
    Project q = p;
    move_edge(q, 0, Edge::Out, 2'000'000);
    CHECK(!keeps_whole_video(q));
    remove_segment(p, 1);
    CHECK(!keeps_whole_video(p));
}

static void test_masks() {
    Mask m{2'000'000, 5'000'000, MaskType::Fill, 0.5f, {{1'000'000, 0.1f, 0.1f, 0.2f, 0.2f, Interp::Linear}}};
    // One key: the place is the same at any time, a change moves it everywhere.
    CHECK(mask_rect(m, 0).x == 0.1f && mask_rect(m, 9'000'000).x == 0.1f);
    place_mask(m, {4'000'000, 0.3f, 0.1f, 0.2f, 0.2f});
    CHECK(m.keys.size() == 1 && m.keys[0].t == 1'000'000 && mask_rect(m, 0).x == 0.3f);
    // Two and more: it moves.
    CHECK(set_rect_key(m, {3'000'000, 0.5f, 0.3f, 0.4f, 0.2f}) == 1);
    RectKey r = mask_rect(m, 2'000'000);
    CHECK(std::abs(r.x - 0.4f) < 1e-6f && std::abs(r.y - 0.2f) < 1e-6f && std::abs(r.w - 0.3f) < 1e-6f && r.h == 0.2f);
    CHECK(mask_rect(m, 0).x == 0.3f && mask_rect(m, 8'000'000).x == 0.5f);
    m.keys[0].interp = Interp::Hold;
    CHECK(mask_rect(m, 2'999'999).x == 0.3f && mask_rect(m, 3'000'000).x == 0.5f);
    place_mask(m, {2'000'000, 0.0f, 0.f, 0.1f, 0.1f});
    CHECK(m.keys.size() == 3 && m.keys[1].interp == Interp::Hold && m.keys[1].t == 2'000'000);
    CHECK(set_rect_key(m, {2'000'400, 0.05f, 0.f, 0.1f, 0.1f}) == 1 && m.keys.size() == 3 && m.keys[1].t == 2'000'000 && m.keys[1].x == 0.05f);
    move_rect_key(m, 1, 0, 9'000'000);
    CHECK(m.keys[1].t == 1'001'000);
    move_rect_key(m, 2, 99'000'000, 9'000'000);
    CHECK(m.keys[2].t == 9'000'000);

    // Every frame that is on screen for a part of the interval is covered, the others are not.
    const std::vector<Mask> all{m};
    CHECK(active_masks(all, 1'983'333, 2'000'000).empty() && active_masks(all, 1'990'000, 2'006'667).size() == 1);
    CHECK(active_masks(all, 2'000'000, 2'016'667).size() == 1 && active_masks(all, 4'999'999, 5'016'667).size() == 1);
    CHECK(active_masks(all, 5'000'000, 5'016'667).empty());

    // Pixels: never less than asked for, on even borders.
    const MaskShape s{MaskType::Fill, 0, 0.1003f, 0.2f, 0.3f, 0.0995f};
    CHECK((mask_pixels(s, 1920, 1080, 0) == PixelRect{192, 216, 770, 324}));
    CHECK((mask_pixels({MaskType::Fill, 0, -1, -1, 5, 5}, 1920, 1080, 0) == PixelRect{0, 0, 1920, 1080}));
    CHECK(mask_pixels({MaskType::Fill, 0, 1, 0, 0, 1}, 1920, 1080, 0).empty());
    // The top left corner of what the viewer sees, for a picture turned clockwise.
    const MaskShape c{MaskType::Fill, 0, 0, 0, 0.25f, 0.5f};
    CHECK((mask_pixels(c, 1920, 1080, 90) == PixelRect{0, 810, 960, 1080}));
    CHECK((mask_pixels(c, 1920, 1080, 180) == PixelRect{1440, 540, 1920, 1080}));
    CHECK((mask_pixels(c, 1920, 1080, 270) == PixelRect{960, 0, 1920, 270}));

    // A cut does not move masks, and undo knows about them.
    Project p = make();
    History h;
    h.reset(p);
    p.masks = all;
    h.push(p);
    CHECK(!keeps_whole_video(p) && is_edited(p));
    cut_range(p, 0, 3'000'000);
    CHECK(p.masks == all && h.undo(p) && p.masks.empty());
}

static void test_pacing() {
    // Playback with a jittering clock: every frame once, or in the regular pattern of the two rates.
    std::mt19937 rng(3);
    for (const double screen : {59.0, 60.0, 144.0}) for (const double video : {30.0, 60.0}) for (int phase = 0; phase < 10; ++phase) {
        auto pts = [&](int64_t k) { return int64_t(std::llround(double(k) * 1e6 / video)); };
        int64_t shown = 0;
        int skipped = 0, bad = 0;
        for (int i = 1; i < 2000; ++i) {
            const double exact = i * 1e6 / screen + phase * 1e5 / video;
            int64_t t = int64_t(exact) + int64_t(rng() % 4001) - 2000;
            t = steady_time(t, pts(shown), pts(shown + 1), pts(shown + 2));
            int64_t k = shown;
            while (pts(k + 1) <= t) ++k;
            while (k > 0 && pts(k) > t) --k;
            skipped += k > shown + 1;
            bad += k < shown || std::abs(exact - double(pts(k))) > 1e6 / video + 8000;
            shown = k;
        }
        // 59 Hz cannot show 60 frames: one a second has to go, and no more.
        const int allowed = screen < video ? 36 : 0;
        CHECK(skipped <= allowed && bad == 0);
    }
}

int main() {
    test_mapping();
    test_edits();
    test_random_edits();
    test_mixer();
    test_no_clicks();
    test_limiter();
    test_pacing();
    test_envelope();
    test_gain_in_mix();
    test_live_volume_change();
    test_keeps_video();
    test_masks();
    return finish("project_tests");
}
