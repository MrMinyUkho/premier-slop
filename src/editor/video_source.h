#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "editor/project.h"
#include "editor/video_decoder.h"

namespace ps {

// Decodes on its own thread and keeps frames around the cursor in memory.
// The thread always works for the latest cursor position; older requests are forgotten.
class VideoSource {
public:
    VideoSource(std::string path, size_t cache_bytes, bool hardware, std::function<void()> wake);
    ~VideoSource();

    // Where the cursor is (source time) and what will be played after it.
    void set_target(const Segments& segments, int64_t source_t, bool playing);
    // The frame shown at `t`, if it is in memory.
    std::optional<VideoFrame> exact(int64_t t);
    // The closest frame in memory: shown while the exact one is being decoded.
    std::optional<VideoFrame> nearest(int64_t t);

    bool opened() const { return opened_.load(); }
    const MediaInfo& info() const { return info_; }  // valid after opened()
    std::string error();                             // not empty if the file cannot be decoded
    size_t cached_bytes();

private:
    struct Range { int64_t from, to; };
    void run();
    std::optional<int64_t> first_missing();          // needs m_
    std::vector<Range> wanted_ranges() const;        // needs m_
    const VideoFrame* find(int64_t t) const;         // needs m_
    void store(int64_t pts, std::shared_ptr<AVFrame> f);
    void evict();                                    // needs m_

    const std::string path_;
    const size_t budget_;
    const bool hardware_;
    std::function<void()> wake_;
    std::atomic<bool> opened_{false}, stop_{false};
    MediaInfo info_;

    std::mutex m_;
    std::condition_variable cv_;
    std::map<int64_t, VideoFrame> cache_;            // by pts
    size_t bytes_ = 0;
    Segments segments_;
    int64_t cursor_ = 0;
    bool playing_ = false, has_target_ = false;
    // First and last frame of the whole file, once known. They also cover the time outside of them.
    int64_t first_pts_ = INT64_MIN, final_pts_ = INT64_MAX;
    std::string error_;
    std::thread thread_;
};

}  // namespace ps
