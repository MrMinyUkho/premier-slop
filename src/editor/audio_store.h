#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "editor/mixer.h"

namespace ps {

// All audio tracks of a file as 48 kHz stereo float, decoded on a background thread.
// Memory is organized in one-second slices. A slice is published once it is complete for every
// track, so the audio callback only follows pointers. Short files are loaded completely; for long
// ones only a window around the cursor is kept.
class AudioStore : public AudioReader {
public:
    // `sequential`: the cursor only moves forward (export), nothing is kept behind it.
    AudioStore(std::string path, size_t limit_bytes, bool sequential = false, std::function<void()> wake = {});
    ~AudioStore() override;

    // Blocks until the file is opened. False if it has no usable audio.
    bool wait_opened();
    bool opened() const { return opened_.load(std::memory_order_acquire); }
    const std::vector<int>& streams() const { return streams_; }  // valid after opened()

    void set_cursor(int64_t frame);
    void read_add(int track, int64_t pos, int n, const float* gain, float* out) const override;
    // Waits until [from, to) is in memory. False if `cancel` became true or loading failed.
    bool wait_loaded(int64_t from, int64_t to, const std::atomic<bool>& cancel);
    bool loaded(int64_t from, int64_t to) const;
    // Highest absolute sample of a track in [from, to), for the waveform. Parts that have not been
    // decoded yet count as silence. The whole file is measured even if it does not fit into memory.
    float peak(size_t track, int64_t from, int64_t to) const;
    int peaks_version() const { return peaks_version_.load(); }   // grows as the waveform gets longer
    bool peaks_complete() const { return peaks_version_ > 0 && peaks_version_ == slices_count_; }
    bool complete() const { return complete_.load(); }            // the whole file is in memory

private:
    struct Loader;
    void run();
    int64_t next_slice() const;                                   // needs m_, -1 if nothing to do
    void window(int64_t& first, int64_t& last) const;             // needs m_
    void publish(int64_t k, std::unique_ptr<float[]> data);
    void measure(int64_t k, const float* data);
    void drop_outside_window();

    const std::string path_;
    const size_t limit_;
    const bool sequential_;
    std::vector<int> streams_;
    int64_t slices_count_ = 0;
    std::unique_ptr<std::atomic<float*>[]> slices_;
    static constexpr int kFine = 120, kCoarse = 4800;             // samples per peak
    std::vector<std::vector<float>> fine_, coarse_;               // by track
    std::unique_ptr<std::atomic<bool>[]> measured_;               // by slice
    std::atomic<int> peaks_version_{0};
    bool only_measure_ = false;                                   // loader: the slice is outside the window
    std::function<void()> wake_;
    mutable std::atomic<int> readers_{0};
    std::atomic<bool> opened_{false}, failed_{false}, stop_{false}, complete_{false};

    std::mutex m_;
    std::condition_variable cv_;
    int64_t cursor_ = 0;                                          // slice index
    std::thread thread_;
};

}  // namespace ps
