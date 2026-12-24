#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "editor/ffmpeg.h"

namespace ps {

struct MediaInfo {
    int width = 0, height = 0;
    int64_t duration = 0;               // microseconds
    AVRational frame_rate{0, 1};        // 0 if unknown
    bool has_video = false;
    int rotation = 0;                   // degrees clockwise: 0, 90, 180, 270
    std::vector<int> audio_streams;
    std::vector<std::string> audio_names;  // labels for the user, in the same order
    int mix_track = -1;                    // place of the ready sum of the other tracks, if there is one
};

// A frame in ordinary memory (NV12, P010 or planar YUV), shown during [pts, end).
struct VideoFrame {
    std::shared_ptr<AVFrame> data;
    int64_t pts = 0, end = 0;           // source time, microseconds
    size_t bytes = 0;
};

// Demuxer plus decoder. Not thread safe: every user (preview, export) has its own.
class VideoDecoder {
public:
    enum class Status { Frame, End, Error };

    bool open(const std::string& path, bool hardware, std::string& error);
    const MediaInfo& info() const { return info_; }
    bool hardware() const { return hw_device_ != nullptr; }
    const AVStream* stream() const { return video_; }

    // Positions on the key frame at or before `t`. The next decode() continues from there.
    bool seek(int64_t t);
    // Next frame in display order. It may live in GPU memory: pass it to to_memory() if it is needed.
    Status decode(int64_t& pts);
    std::shared_ptr<AVFrame> to_memory() { return to_memory(frame_.get()); }
    static std::shared_ptr<AVFrame> to_memory(const AVFrame* frame);
    Av<AVFrame> take();                 // the last decoded frame, still in GPU memory
    const std::string& error() const { return error_; }

private:
    bool open_codec(bool hardware, std::string& error);

    Av<AVFormatContext> format_;
    Av<AVCodecContext> codec_;
    Av<AVBufferRef> hw_device_;
    Av<AVPacket> packet_{av_packet_alloc()};
    Av<AVFrame> frame_{av_frame_alloc()};
    AVStream* video_ = nullptr;
    MediaInfo info_;
    int64_t last_pts_ = 0;
    int64_t position_ = 0;              // last requested seek, for the switch to software decoding
    int errors_ = 0;
    bool draining_ = false;
    std::string error_;
};

}  // namespace ps
