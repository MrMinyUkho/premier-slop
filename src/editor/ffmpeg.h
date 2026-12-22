#pragma once
// Thin RAII layer over FFmpeg, shared by the editor and the exporter.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <memory>
#include <string>

namespace ps {

struct AvDeleter {
    void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(AVPacket* p) const { av_packet_free(&p); }
    void operator()(SwrContext* p) const { swr_free(&p); }
    void operator()(SwsContext* p) const { sws_freeContext(p); }
    void operator()(AVBufferRef* p) const { av_buffer_unref(&p); }
};
template <class T>
using Av = std::unique_ptr<T, AvDeleter>;

inline std::string av_error(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

constexpr AVRational kMicro{1, 1'000'000};

// Opens a file read-only. `interrupt` (may be null) aborts blocking reads when it becomes true.
Av<AVFormatContext> open_input(const std::string& path, std::string& error);
// Offset between container timestamps and "source time", microseconds.
inline int64_t start_offset(const AVFormatContext* f) { return f->start_time == AV_NOPTS_VALUE ? 0 : f->start_time; }

bool& quiet_av_log();  // set to true to drop messages of the current thread
void route_av_log();  // FFmpeg messages go to the program log

}  // namespace ps
