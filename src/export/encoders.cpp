#include "export/encoders.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string_view>

#include "app/log.h"
#include "app/util.h"
#include "platform/platform.h"

namespace ps {

const std::vector<EncoderSpec>& encoder_table() {
    static const std::vector<EncoderSpec> table = {
        {"h264_nvenc", "h264", "nvenc", {20, 26, 33}, "preset=p5:rc=vbr"},
        {"h264_amf", "h264", "amf", {18, 23, 29}, "usage=transcoding:quality=quality:rc=cqp"},
        {"h264_qsv", "h264", "qsv", {20, 25, 31}, "preset=medium"},
        {"libx264", "h264", "cpu", {18, 23, 29}, "preset=fast"},
        {"hevc_nvenc", "hevc", "nvenc", {20, 26, 33}, "preset=p5:rc=vbr"},
        {"hevc_amf", "hevc", "amf", {20, 25, 31}, "usage=transcoding:quality=quality:rc=cqp"},
        {"hevc_qsv", "hevc", "qsv", {20, 25, 31}, "preset=medium"},
        {"libx265", "hevc", "cpu", {18, 22, 28}, "preset=fast:x265-params=log-level=error", AV_PIX_FMT_YUV420P},
        {"av1_nvenc", "av1", "nvenc", {25, 34, 45}, "preset=p5:rc=vbr"},
        {"av1_amf", "av1", "amf", {80, 105, 140}, "usage=transcoding:quality=quality:rc=cqp"},
        {"av1_qsv", "av1", "qsv", {20, 25, 31}, "preset=medium"},
        {"libsvtav1", "av1", "cpu", {25, 35, 48}, "preset=8", AV_PIX_FMT_YUV420P},
    };
    return table;
}
const EncoderSpec* find_encoder(const std::string& name) {
    for (const EncoderSpec& e : encoder_table()) if (name == e.name) return &e;
    return nullptr;
}

const char* renderer_label(const EncoderSpec& e) {
    for (const ExportName& r : kRenderers) if (!std::strcmp(r.id, e.renderer)) return r.label;
    return e.name;
}
const char* codec_label(const EncoderSpec& e) {
    for (const ExportName& c : kCodecs) if (!std::strcmp(c.id, e.codec)) return c.label;
    return e.codec;
}
std::vector<std::string> encoder_order(const std::vector<std::string>& working, const std::string& codec, const std::string& renderer) {
    std::vector<std::string> out;
    for (const EncoderSpec& e : encoder_table()) {
        if (codec != e.codec || std::find(working.begin(), working.end(), e.name) == working.end()) continue;
        out.insert(renderer == e.renderer ? out.begin() : out.end(), e.name);
    }
    return out;
}

Av<AVCodecContext> open_encoder(const EncoderSpec& spec, Quality q, int w, int h, AVRational time_base,
                                AVRational frame_rate, const AVFrame* like, bool global_header, std::string& error) {
    const AVCodec* codec = avcodec_find_encoder_by_name(spec.name);
    if (!codec) {
        error = "not in this FFmpeg build";
        return {};
    }
    Av<AVCodecContext> c(avcodec_alloc_context3(codec));
    c->width = w;
    c->height = h;
    c->pix_fmt = spec.format;
    c->time_base = time_base;
    c->framerate = frame_rate;
    c->gop_size = std::max(1, int(av_q2d(frame_rate) * 2 + 0.5));
    if (like) {
        c->color_range = like->color_range;
        c->color_primaries = like->color_primaries;
        c->color_trc = like->color_trc;
        c->colorspace = like->colorspace;
        c->chroma_sample_location = like->chroma_location;
        c->sample_aspect_ratio = like->sample_aspect_ratio;
    }
    if (global_header) c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    int rc = av_set_options_string(c->priv_data, spec.options, "=", ":");
    const int value = spec.quality[int(q)];
    if (rc >= 0) {
        const std::string_view renderer = spec.renderer;
        if (renderer == "nvenc") {
            c->bit_rate = 0;
            rc = av_opt_set_double(c->priv_data, "cq", value, 0);
        } else if (renderer == "amf") {
            rc = av_opt_set_int(c->priv_data, "qp_i", value, 0);
            if (rc >= 0) rc = av_opt_set_int(c->priv_data, "qp_p", value, 0);
            if (rc >= 0) av_opt_set_int(c->priv_data, "qp_b", value + 2, 0);  // only H.264 has it
        } else if (renderer == "qsv") {
            c->global_quality = value;
            c->max_b_frames = std::string_view(spec.codec) == "av1" ? 0 : 3;
        } else {
            rc = av_opt_set_double(c->priv_data, "crf", value, 0);
        }
    }
    if (rc >= 0) rc = avcodec_open2(c.get(), codec, nullptr);
    if (rc < 0) {
        error = av_error(rc);
        return {};
    }
    return c;
}

namespace {
bool try_encoder(const EncoderSpec& spec, std::string& error) {
    constexpr int kFrames = 8;
    auto c = open_encoder(spec, Quality::Medium, 1280, 720, {1, 60}, {60, 1}, nullptr, true, error);
    if (!c) return false;
    Av<AVPacket> pkt(av_packet_alloc());
    int packets = 0;
    for (int i = 0; i <= kFrames; ++i) {
        Av<AVFrame> f;
        if (i < kFrames) {
            f.reset(av_frame_alloc());
            f->format = spec.format;
            f->width = 1280;
            f->height = 720;
            f->pts = i;
            if (av_frame_get_buffer(f.get(), 0) < 0) return false;
            for (int y = 0; y < 720; ++y)
                for (int x = 0; x < f->linesize[0]; ++x) f->data[0][y * f->linesize[0] + x] = uint8_t(x + y + i * 4);
            for (int plane = 1; plane < 3 && f->data[plane]; ++plane) std::memset(f->data[plane], 128, size_t(f->linesize[plane]) * 360);
        }
        int rc = avcodec_send_frame(c.get(), f.get());
        while (rc >= 0) {
            rc = avcodec_receive_packet(c.get(), pkt.get());
            if (rc >= 0) ++packets;
            av_packet_unref(pkt.get());
        }
        if (rc != AVERROR(EAGAIN) && rc != AVERROR_EOF) {
            error = av_error(rc);
            return false;
        }
    }
    error = "no output";
    return packets == kFrames;
}
}  // namespace

std::vector<std::string> working_encoders(const std::string& cache_file) {
    route_av_log();
    const std::string key = std::format("{} avcodec {} table 2", platform::gpu_id(), avcodec_version());
    std::vector<std::string> out;
    {
        std::ifstream in(to_path(cache_file), std::ios::binary);
        std::string line;
        if (std::getline(in, line) && line == key)
            while (std::getline(in, line))
                if (find_encoder(line)) out.push_back(line);
        if (!out.empty()) return out;
    }
    const auto t0 = Clock::now();
    quiet_av_log() = true;  // a missing NVIDIA driver is not an error here
    for (const EncoderSpec& e : encoder_table()) {
        std::string error;
        const bool ok = try_encoder(e, error);
        log::info("encoder {}: {}", e.name, ok ? "works" : error);
        if (ok) out.push_back(e.name);
    }
    quiet_av_log() = false;
    log::perf("encoders checked in {:.0f} ms", ms_since(t0));
    std::ofstream f(to_path(cache_file), std::ios::binary);
    f << key << '\n';
    for (const auto& n : out) f << n << '\n';
    return out;
}

}  // namespace ps
