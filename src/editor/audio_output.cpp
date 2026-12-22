#include "editor/audio_output.h"

#include <miniaudio.h>

#include <algorithm>
#include <chrono>

#include "app/log.h"
#include "app/util.h"

namespace ps {
namespace {
int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
}

AudioOutput::AudioOutput(const AudioReader& reader)
    : reader_(reader), device_(std::make_unique<ma_device>()), thread_([this] { run(); }) {}

AudioOutput::~AudioOutput() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();  // stops the device: the callback is not running after this
}

void AudioOutput::set_plan(MixPlan plan) {
    auto next = std::make_unique<const MixPlan>(std::move(plan));
    plan_.store(next.get());
    if (current_) retired_.emplace_back(std::move(current_), plan_uses_.load());
    current_ = std::move(next);
    collect();
}
void AudioOutput::collect() {
    const uint64_t now = plan_uses_.load();
    const MixPlan* held = held_.load();
    std::erase_if(retired_, [&](const auto& r) { return r.first.get() != held && (r.second % 2 == 0 || now != r.second); });
}

void AudioOutput::play(int64_t at) {
    start_at_ = at;
    playing_ = true;
    ++command_;
    std::lock_guard lock(m_);
    cv_.notify_all();
}
void AudioOutput::pause() {
    playing_ = false;
    ++command_;
    std::lock_guard lock(m_);
    cv_.notify_all();
}

void AudioOutput::set_volume(float percent) {
    const float v = percent / 100.f;
    volume_ = v * v * v;  // the same curve as in mpv
}

bool AudioOutput::clock(double& sample) const {
    for (;;) {
        const uint32_t a = clock_seq_.load();
        if (a % 2) continue;
        const int64_t s = clock_sample_.load(), t = clock_time_.load();
        const uint64_t c = clock_command_.load();
        if (clock_seq_.load() != a) continue;
        if (c != command_.load() || !playing_) return false;
        const double played = double(now_ns() - t) * 1e-9 * kAudioRate - latency_.load();
        sample = std::max(double(start_at_.load()), double(s) + played);
        return true;
    }
}

void AudioOutput::callback(ma_device* d, void* out, const void*, unsigned n) {
    static_cast<AudioOutput*>(d->pUserData)->render(static_cast<float*>(out), int(n));
}

// Audio thread: no locks, no allocations, no logging.
void AudioOutput::render(float* out, int n) {
    ++plan_uses_;
    const MixPlan* plan = plan_.load();
    const uint64_t command = command_.load();
    const bool playing = playing_.load();
    if (command != seen_command_) {
        if (playing) {
            if (level_ > 0) {
                std::copy(last_, last_ + 2, tail_);
                tail_left_ = kSeamFade;
            }
            stream_.seek(start_at_.load());
            level_ = 0;
        }
        seen_command_ = command;
    }
    const int64_t at = stream_.position();
    if (plan && (playing || level_ > 0)) {
        stream_.render(*plan, reader_, out, n);
        held_ = plan;
        const float volume = volume_.load();
        for (int i = 0; i < n; ++i) {  // 5 ms ramp, so play and pause do not click
            level_ = std::clamp(level_ + (playing ? 1.f : -1.f) / kSeamFade, 0.f, 1.f);
            out[i * 2] *= level_ * volume;
            out[i * 2 + 1] *= level_ * volume;
        }
    } else {
        std::fill(out, out + size_t(n) * 2, 0.f);
    }
    for (int i = 0; i < n && tail_left_ > 0; ++i, --tail_left_)
        for (int c = 0; c < 2; ++c) out[i * 2 + c] += tail_[c] * float(tail_left_) / kSeamFade;
    std::copy(out + (n - 1) * 2, out + n * 2, last_);
    ++plan_uses_;

    ++clock_seq_;
    clock_sample_ = at;
    clock_time_ = now_ns();
    clock_command_ = command;
    ++clock_seq_;
}

void AudioOutput::run() {
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = kAudioRate;
    cfg.dataCallback = [](ma_device* d, void* out, const void* in, ma_uint32 n) { callback(d, out, in, n); };
    cfg.pUserData = this;
    cfg.noPreSilencedOutputBuffer = MA_TRUE;
    const auto t0 = Clock::now();
    if (const ma_result r = ma_device_init(nullptr, &cfg, device_.get()); r != MA_SUCCESS) {
        log::warn("editor: no sound device: {}", ma_result_description(r));
        failed_ = true;
        return;
    }
    // What is written now is heard after the buffer has been played.
    latency_ = int(uint64_t(device_->playback.internalPeriodSizeInFrames) * device_->playback.internalPeriods *
                   kAudioRate / std::max<ma_uint32>(1, device_->playback.internalSampleRate));
    log::perf("editor: sound device '{}' opened in {:.0f} ms, buffer {} frames", device_->playback.name, ms_since(t0),
              latency_.load());

    bool running = false;
    std::unique_lock lock(m_);
    while (!stop_) {
        if (playing_ && !running) {
            lock.unlock();
            if (const ma_result r = ma_device_start(device_.get()); r != MA_SUCCESS) {
                log::error("editor: sound start: {}", ma_result_description(r));
                failed_ = true;
            }
            running = !failed_;
            lock.lock();
            if (failed_) break;
        } else if (!playing_ && running) {
            // Kept running for a while: resuming is instant. Then an idle editor costs nothing.
            if (cv_.wait_for(lock, std::chrono::seconds(3), [this] { return stop_ || playing_; })) continue;
            lock.unlock();
            ma_device_stop(device_.get());
            running = false;
            lock.lock();
        } else {
            cv_.wait(lock, [&] { return stop_ || playing_ != running; });
        }
    }
    lock.unlock();
    ma_device_uninit(device_.get());
}

}  // namespace ps
