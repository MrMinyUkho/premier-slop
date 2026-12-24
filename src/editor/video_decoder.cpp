#include "editor/video_decoder.h"

#include <algorithm>
#include <cmath>
#include <mutex>

#include "app/log.h"
#include "viewer/audio_graph.h"

namespace ps {

bool& quiet_av_log() {
    thread_local bool quiet = false;
    return quiet;
}

void route_av_log() {
    static std::once_flag once;
    std::call_once(once, [] {
        av_log_set_callback([](void* ctx, int level, const char* fmt, va_list args) {
            if (level > AV_LOG_WARNING || quiet_av_log()) return;
            char line[1024];
            int prefix = 1;
            av_log_format_line2(ctx, level, fmt, args, line, sizeof line, &prefix);
            std::string s = line;
            while (!s.empty() && s.back() == '\n') s.pop_back();
            log::write(level <= AV_LOG_ERROR ? "error" : "warn", "ffmpeg: " + s);
        });
    });
}

Av<AVFormatContext> open_input(const std::string& path, std::string& error) {
    route_av_log();
    AVFormatContext* f = nullptr;
    // "file:" keeps names such as "a:b" from being taken for a protocol.
    if (const int rc = avformat_open_input(&f, ("file:" + path).c_str(), nullptr, nullptr); rc < 0) {
        error = av_error(rc);
        return {};
    }
    Av<AVFormatContext> r(f);
    if (const int rc = avformat_find_stream_info(f, nullptr); rc < 0) {
        error = av_error(rc);
        return {};
    }
    return r;
}

namespace {
constexpr AVHWDeviceType kHwType = AV_HWDEVICE_TYPE_D3D11VA;
constexpr AVPixelFormat kHwFormat = AV_PIX_FMT_D3D11;

// The default decoder is not always the one with hardware support (AV1: libdav1d and av1).
const AVCodec* find_hw_decoder(AVCodecID id) {
    void* it = nullptr;
    while (const AVCodec* c = av_codec_iterate(&it)) {
        if (c->id != id || !av_codec_is_decoder(c)) continue;
        for (int i = 0; const AVCodecHWConfig* h = avcodec_get_hw_config(c, i); ++i)
            if (h->device_type == kHwType && (h->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) return c;
    }
    return nullptr;
}
AVPixelFormat pick_format(AVCodecContext* c, const AVPixelFormat* list) {
    if (c->hw_device_ctx)
        for (const AVPixelFormat* p = list; *p != AV_PIX_FMT_NONE; ++p)
            if (*p == kHwFormat) return *p;
    return avcodec_default_get_format(c, list);
}
}  // namespace

bool VideoDecoder::open(const std::string& path, bool hardware, std::string& error) {
    format_ = open_input(path, error);
    if (!format_) return false;
    AVFormatContext* f = format_.get();
    info_ = {};
    info_.duration = f->duration == AV_NOPTS_VALUE ? 0 : f->duration;
    for (unsigned i = 0; i < f->nb_streams; ++i)
        if (f->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            const AVDictionary* m = f->streams[i]->metadata;
            const auto tag = [&](const char* key) {
                const AVDictionaryEntry* e = av_dict_get(m, key, nullptr, 0);
                return std::string(e ? e->value : "");
            };
            std::string title = tag("title");
            if (title.empty()) title = tag("name");  // the title of an MP4 track
            const TrackName n = describe_track(info_.audio_streams.size(), tag("handler_name"), title);
            if (n.mix && info_.mix_track < 0) info_.mix_track = int(info_.audio_streams.size());
            info_.audio_names.push_back(n.label);
            info_.audio_streams.push_back(int(i));
        }
    const int v = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (v < 0) return true;  // sound only
    video_ = f->streams[v];
    for (unsigned i = 0; i < f->nb_streams; ++i)
        if (int(i) != v) f->streams[i]->discard = AVDISCARD_ALL;
    info_.has_video = true;
    info_.width = video_->codecpar->width;
    info_.height = video_->codecpar->height;
    if (const AVPacketSideData* m = av_packet_side_data_get(video_->codecpar->coded_side_data,
            video_->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX)) {
        const double turn = -av_display_rotation_get(reinterpret_cast<const int32_t*>(m->data));
        if (std::isfinite(turn)) info_.rotation = ((int(std::lround(turn / 90)) % 4 + 4) % 4) * 90;
    }
    info_.frame_rate = av_guess_frame_rate(f, video_, nullptr);
    if (hardware && open_codec(true, error)) return true;
    return open_codec(false, error);
}

bool VideoDecoder::open_codec(bool hardware, std::string& error) {
    codec_.reset();
    hw_device_.reset();
    const AVCodec* c = hardware ? find_hw_decoder(video_->codecpar->codec_id)
                                : avcodec_find_decoder(video_->codecpar->codec_id);
    if (!c) {
        error = "no decoder for this format";
        return false;
    }
    if (hardware) {
        AVBufferRef* d = nullptr;
        if (const int rc = av_hwdevice_ctx_create(&d, kHwType, nullptr, nullptr, 0); rc < 0) {
            error = av_error(rc);
            log::warn("editor: no hardware decoding: {}", error);
            return false;
        }
        hw_device_.reset(d);
    }
    codec_.reset(avcodec_alloc_context3(c));
    int rc = avcodec_parameters_to_context(codec_.get(), video_->codecpar);
    if (rc >= 0) {
        codec_->pkt_timebase = video_->time_base;
        codec_->get_format = pick_format;
        if (hw_device_) codec_->hw_device_ctx = av_buffer_ref(hw_device_.get());
        else codec_->thread_count = 0;
        codec_->extra_hw_frames = 3;  // take() lets the exporter hold a few
        rc = avcodec_open2(codec_.get(), c, nullptr);
    }
    if (rc < 0) {
        error = av_error(rc);
        codec_.reset();
        hw_device_.reset();
        return false;
    }
    log::info("editor: decoder {} ({})", c->name, hardware ? "d3d11va" : "cpu");
    errors_ = 0;
    return true;
}

bool VideoDecoder::seek(int64_t t) {
    if (!video_) return false;
    position_ = t;
    draining_ = false;
    const int64_t ts = av_rescale_q(std::max<int64_t>(t, 0) + start_offset(format_.get()), kMicro, video_->time_base);
    int rc = av_seek_frame(format_.get(), video_->index, ts, AVSEEK_FLAG_BACKWARD);
    if (rc < 0) rc = avformat_seek_file(format_.get(), -1, INT64_MIN, start_offset(format_.get()), INT64_MAX, 0);
    if (rc < 0) {
        error_ = av_error(rc);
        return false;
    }
    avcodec_flush_buffers(codec_.get());
    last_pts_ = t;
    return true;
}

VideoDecoder::Status VideoDecoder::decode(int64_t& pts) {
    if (!codec_) return Status::Error;
    for (;;) {
        int rc = avcodec_receive_frame(codec_.get(), frame_.get());
        if (rc == 0) {
            const int64_t ts = frame_->best_effort_timestamp;
            pts = ts == AV_NOPTS_VALUE ? last_pts_ + 1
                                       : av_rescale_q(ts, video_->time_base, kMicro) - start_offset(format_.get());
            last_pts_ = pts;
            errors_ = 0;
            return Status::Frame;
        }
        if (rc == AVERROR_EOF) return Status::End;
        if (rc == AVERROR(EAGAIN)) {
            rc = av_read_frame(format_.get(), packet_.get());
            if (rc < 0) {  // the end or a damaged tail: show what has been decoded
                if (draining_) return Status::End;
                if (rc != AVERROR_EOF) log::warn("editor: read: {}", av_error(rc));
                draining_ = true;
                avcodec_send_packet(codec_.get(), nullptr);
                continue;
            }
            rc = packet_->stream_index == video_->index ? avcodec_send_packet(codec_.get(), packet_.get()) : 0;
            av_packet_unref(packet_.get());
            if (rc >= 0) continue;
        }
        error_ = av_error(rc);
        if (hw_device_ && errors_ >= 2) {
            log::warn("editor: hardware decoding failed ({}), switching to CPU", error_);
            std::string e;
            if (!open_codec(false, e) || !seek(position_)) return Status::Error;
            continue;
        }
        if (++errors_ > 100) return Status::Error;  // single broken packets are skipped
    }
}

Av<AVFrame> VideoDecoder::take() {
    Av<AVFrame> f(av_frame_alloc());
    av_frame_move_ref(f.get(), frame_.get());
    return f;
}

std::shared_ptr<AVFrame> VideoDecoder::to_memory(const AVFrame* frame) {
    std::shared_ptr<AVFrame> out(av_frame_alloc(), AvDeleter{});
    if (frame->format != kHwFormat) {
        av_frame_ref(out.get(), frame);
        return out;
    }
    if (const int rc = av_hwframe_transfer_data(out.get(), frame, 0); rc < 0) {
        log::error("editor: copy from GPU: {}", av_error(rc));
        return {};
    }
    av_frame_copy_props(out.get(), frame);
    out->width = frame->width;   // the surface is larger than the picture
    out->height = frame->height;
    return out;
}

}  // namespace ps
