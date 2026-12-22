#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

#include "editor/mixer.h"

struct ma_device;

namespace ps {

// Plays the mix and provides the master clock. The device is opened, started and stopped on a
// helper thread, because each of these calls can take a tenth of a second.
class AudioOutput {
public:
    explicit AudioOutput(const AudioReader& reader);  // must outlive this object
    ~AudioOutput();

    void set_plan(MixPlan plan);
    void play(int64_t timeline_sample);
    void pause();
    void set_volume(float percent);                   // of the preview only
    // The sample that is being heard now. False until the device has really started.
    bool clock(double& sample) const;
    bool failed() const { return failed_.load(); }    // no sound device: use the system clock

private:
    static void callback(ma_device* d, void* out, const void* in, unsigned n);
    void render(float* out, int n);
    void run();
    void collect();                                   // frees plans the callback no longer uses

    const AudioReader& reader_;
    MixStream stream_;                                // callback only
    uint64_t seen_command_ = 0;                       // callback only
    float last_[2] = {}, tail_[2] = {};               // callback only: fades out what a seek interrupts
    int tail_left_ = 0;
    float level_ = 0;                                 // callback only: ramp for pause and play

    std::atomic<const MixPlan*> plan_{nullptr};
    std::atomic<uint64_t> plan_uses_{0};              // odd while the callback is inside
    std::atomic<const MixPlan*> held_{nullptr};       // the mixer blends from this plan to the next one
    std::unique_ptr<const MixPlan> current_;
    std::vector<std::pair<std::unique_ptr<const MixPlan>, uint64_t>> retired_;

    std::atomic<float> volume_{1.f};
    std::atomic<bool> playing_{false};
    std::atomic<int64_t> start_at_{0};
    std::atomic<uint64_t> command_{0};

    // Published by the callback under a sequence counter.
    std::atomic<uint32_t> clock_seq_{0};
    std::atomic<int64_t> clock_sample_{0}, clock_time_{0};
    std::atomic<uint64_t> clock_command_{0};
    std::atomic<int> latency_{0};

    std::atomic<bool> failed_{false};
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::unique_ptr<ma_device> device_;
    std::thread thread_;
};

}  // namespace ps
