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
    AudioStore(std::string path, size_t limit_bytes, bool sequential = false);
    ~AudioStore() override;

    // Blocks until the file is opened. False if it has no usable audio.
    bool wait_opened();
    bool opened() const { return opened_.load(std::memory_order_acquire); }
    const std::vector<int>& streams() const { return streams_; }  // valid after opened()

    void set_cursor(int64_t frame);
    void read_add(int track, int64_t pos, int n, float gain, float* out) const override;
    // Waits until [from, to) is in memory. False if `cancel` became true or loading failed.
    bool wait_loaded(int64_t from, int64_t to, const std::atomic<bool>& cancel);
    bool loaded(int64_t from, int64_t to) const;
    bool complete() const { return complete_.load(); }            // the whole file is in memory

private:
    struct Loader;
    void run();
    int64_t next_slice() const;                                   // needs m_, -1 if nothing to do
    void window(int64_t& first, int64_t& last) const;             // needs m_
    void publish(int64_t k, std::unique_ptr<float[]> data);
    void drop_outside_window();

    const std::string path_;
    const size_t limit_;
    const bool sequential_;
    std::vector<int> streams_;
    int64_t slices_count_ = 0;
    std::unique_ptr<std::atomic<float*>[]> slices_;
    mutable std::atomic<int> readers_{0};
    std::atomic<bool> opened_{false}, failed_{false}, stop_{false}, complete_{false};

    std::mutex m_;
    std::condition_variable cv_;
    int64_t cursor_ = 0;                                          // slice index
    std::thread thread_;
};

}  // namespace ps
