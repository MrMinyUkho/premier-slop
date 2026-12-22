#include "app/bench.h"

#include <algorithm>
#include <format>
#include <fstream>

#include "app/log.h"
#include "platform/platform.h"
#include "viewer/viewer.h"

namespace ps {
namespace {
enum Phase { FirstFrame, Pause, TrackSwitch, Keyframes, Exact, NextFile, Done };
constexpr const char* kNames[] = {"cold_start_first_frame", "pause_toggle", "track_switch", "seek_keyframes", "seek_exact", "next_file"};
constexpr int kIterations[] = {1, 10, 4, 20, 20, 3};
}  // namespace

Bench::Bench(Viewer& v, std::function<bool(int)> open_neighbour)
    : viewer_(v), open_neighbour_(std::move(open_neighbour)) {
    begin(FirstFrame);
    waiting_ = true;
    deadline_ = Clock::now() + std::chrono::seconds(10);
}

void Bench::begin(int phase) {
    phase_ = phase;
    iteration_ = 0;
    if (phase < Done) results_.push_back({kNames[phase], {}});
}

void Bench::act() {
    // Positions jump around the file so that every seek really needs decoding.
    const double pos = duration_ * (0.05 + 0.9 * ((iteration_ * 37 + 11) % 100) / 100.0);
    frame_seen_ = false;
    started_ = Clock::now();
    deadline_ = started_ + std::chrono::seconds(5);
    waiting_ = true;
    if (phase_ == Pause) {
        viewer_.set_paused(want_paused_);
    } else if (phase_ == TrackSwitch) {
        viewer_.set_audio(iteration_ % 2 ? 0 : 1 + iteration_ / 2);  // 1, mix, 2, mix
        time_before_ = viewer_.state().time;
    } else if (phase_ == Keyframes || phase_ == Exact) {
        viewer_.seek_to(pos, phase_ == Exact);
    } else if (phase_ == NextFile && !open_neighbour_(1)) {
        waiting_ = false;
        begin(Done);
    }
}

bool Bench::step(const ViewerState& s, bool presented) {
    if (phase_ == Done) {
        finish();
        return false;
    }
    if (!waiting_) {
        if (Clock::now() >= next_at_) act();
        return true;
    }
    if (presented && s.loaded) frame_seen_ = true;
    bool ready = false;
    switch (phase_) {
        case FirstFrame: ready = frame_seen_; break;
        case Pause: ready = s.paused == want_paused_; break;
        // Playback has to go on: position moves by more than the already decoded frames.
        case TrackSwitch: ready = s.time > time_before_ + 0.3; break;
        // Playback is paused here, so the only new frame is the one at the target position.
        case Keyframes:
        case Exact: ready = frame_seen_; break;
        case NextFile: ready = s.loaded && (viewer_.first_frame_shown() || !s.has_video); break;
        default: break;
    }
    if (phase_ == NextFile && !s.error.empty()) {  // a broken file is not a measurement
        begin(Done);
        return true;
    }
    if (!ready) {
        if (Clock::now() < deadline_) return true;
        log::error("bench: {} timed out", kNames[phase_]);
    }
    const double ms = phase_ == FirstFrame ? platform::process_age_ms() : ms_since(started_);
    results_.back().ms.push_back(ready ? ms : -1.0);
    waiting_ = false;
    duration_ = s.duration;
    next_at_ = Clock::now() + std::chrono::milliseconds(120);
    if (phase_ == Pause) want_paused_ = !want_paused_;
    if (++iteration_ >= kIterations[phase_]) {
        begin(phase_ + 1);
        if (phase_ == TrackSwitch && s.audio.size() < 2) { results_.pop_back(); begin(Keyframes); }
        if (phase_ == Keyframes) viewer_.set_paused(true);
    }
    return true;
}

void Bench::finish() {
    std::string json = "{\n";
    for (size_t i = 0; i < results_.size(); ++i) {
        auto v = results_[i].ms;
        if (v.empty()) continue;
        std::sort(v.begin(), v.end());
        const double failed = double(std::count(v.begin(), v.end(), -1.0));
        const std::string line = std::format("\"{}\": {{\"n\": {}, \"timeouts\": {}, \"median\": {:.1f}, \"max\": {:.1f}}}",
                                             results_[i].name, v.size(), failed, v[v.size() / 2], v.back());
        log::perf("bench {}", line);
        json += std::format("  {}{}\n", line, i + 1 < results_.size() && !results_[i + 1].ms.empty() ? "," : "");
    }
    std::ofstream(to_path(platform::data_dir()) / "bench.json") << json << "}\n";
}
}  // namespace ps
