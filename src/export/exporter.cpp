#include "export/exporter.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <optional>

#include "app/log.h"
#include "app/util.h"
#include "editor/audio_store.h"
#include "editor/mixer.h"
#include "editor/video_decoder.h"
#include "platform/platform.h"

namespace ps {
namespace {

std::string free_name(const std::string& wanted) {
    const auto p = to_path(wanted);
    std::error_code ec;
    for (int i = 1;; ++i) {
        auto q = p;
        if (i > 1) q.replace_filename(p.stem().native() + to_path(std::format(" {}", i)).native() + p.extension().native());
        if (!std::filesystem::exists(q, ec)) return to_utf8(q);
    }
}

// Timestamps in MKV are rounded to a millisecond: a frame that is visible for less is not visible.
constexpr int64_t kRounding = 1000;

// Frames of the result in order, decoded on a separate thread: decoding and encoding overlap.
class FrameFeed {
public:
    struct Item {
        std::shared_ptr<AVFrame> frame;
        int64_t time = 0;               // timeline, microseconds
        int64_t pts = 0, end = 0;       // when the source shows this frame
        size_t segment = 0;
        int64_t segment_start = 0;
    };
    FrameFeed(VideoDecoder& dec, const Segments& segments) : dec_(dec), segments_(segments), thread_([this] { run(); }) {}
    ~FrameFeed() {
        { std::lock_guard l(m_); stop_ = true; }
        cv_.notify_all();
        thread_.join();
    }
    std::optional<Item> next() {        // nothing at the end or after an error
        std::unique_lock l(m_);
        cv_.wait(l, [this] { return !queue_.empty() || done_; });
        if (queue_.empty()) return {};
        Item i = std::move(queue_.front());
        queue_.pop_front();
        cv_.notify_all();
        return i;
    }
    std::string error() { std::lock_guard l(m_); return error_; }

private:
    bool emit(AVFrame* f, int64_t source_t, int64_t pts, int64_t end, size_t seg, int64_t start) {
        auto mem = VideoDecoder::to_memory(f);
        if (!mem) { fail("copy from GPU"); return false; }
        std::unique_lock l(m_);
        cv_.wait(l, [this] { return queue_.size() < 8 || stop_; });
        if (stop_) return false;
        queue_.push_back({std::move(mem), start + source_t - segments_[seg].src_in, pts, end, seg, start});
        cv_.notify_all();
        return true;
    }
    void fail(std::string e) { std::lock_guard l(m_); error_ = std::move(e); }

    void run() {
        work();
        { std::lock_guard l(m_); done_ = true; }
        cv_.notify_all();
    }
    void work() {
        Av<AVFrame> cur;
        int64_t pts = 0, start = 0;
        for (size_t i = 0; i < segments_.size(); start += segments_[i].length(), ++i) {
            const Segment& s = segments_[i];
            // The first frame after the previous piece is still here: a short gap is just decoded.
            if (!cur || pts > s.src_in + kRounding || s.src_in - pts > 1'000'000) {
                for (int64_t back = 0;; back = back ? back * 2 : 500'000) {
                    const int64_t t = std::max<int64_t>(0, s.src_in - back);
                    if (!dec_.seek(t)) return fail(dec_.error());
                    const auto st = dec_.decode(pts);
                    if (st == VideoDecoder::Status::Error) return fail(dec_.error());
                    cur = st == VideoDecoder::Status::Frame ? dec_.take() : nullptr;
                    if ((cur && pts <= s.src_in + kRounding) || t == 0) break;  // otherwise the index pointed too late
                }
            }
            bool first = true;
            while (cur) {
                const bool early = pts <= s.src_in + kRounding;
                if (!early && pts >= s.src_out - kRounding) break;  // `cur` stays for the next piece
                int64_t next_pts = 0;
                const auto st = dec_.decode(next_pts);
                if (st == VideoDecoder::Status::Error) return fail(dec_.error());
                Av<AVFrame> next = st == VideoDecoder::Status::Frame ? dec_.take() : nullptr;
                // The frame that is on screen at src_in may start earlier: the last such one is taken.
                if (!early || !next || next_pts > s.src_in + kRounding) {
                    if (!emit(cur.get(), first ? s.src_in : pts, pts, next ? next_pts : INT64_MAX, i, start)) return;
                    first = false;
                }
                cur = std::move(next);
                pts = next_pts;
            }
        }
    }

    VideoDecoder& dec_;
    const Segments& segments_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool stop_ = false, done_ = false;
    std::string error_;
    std::thread thread_;
};

struct Muxer {
    AVFormatContext* f = nullptr;
    ~Muxer() {
        if (!f) return;
        if (f->pb) avio_closep(&f->pb);
        avformat_free_context(f);
    }
};

// Errors are texts for the user.
struct PacketWriter {
    Muxer& mux;
    Av<AVPacket> pkt{av_packet_alloc()};
    std::string error;
    bool write_failed = false;

    bool write(AVStream* s) {
        pkt->stream_index = s->index;
        const int rc = av_interleaved_write_frame(mux.f, pkt.get());
        if (rc >= 0) return true;
        write_failed = true;
        error = "ошибка записи: " + av_error(rc);
        return false;
    }
};

// The mix of all tracks as one stream: AAC, or MP3 for a file without video.
class AudioPart {
public:
    AudioPart(const Project& p, const std::atomic<bool>& cancel)
        : project_(p), cancel_(cancel), store_(p.source_path, 256u << 20, true) {
        present_ = !p.tracks.empty() && store_.wait_opened();
        plan_ = build_mix_plan(p, present_ ? store_.streams() : std::vector<int>{});
    }
    bool present() const { return present_; }
    int64_t length() const { return plan_.length; }
    bool add_stream(Muxer& mux, std::string& error, AVCodecID id = AV_CODEC_ID_AAC, int64_t bit_rate = 192'000) {
        if (!present_) return true;
        const AVCodec* codec = avcodec_find_encoder(id);
        if (!codec) {
            error = "нет кодека для звука";
            return false;
        }
        enc_.reset(avcodec_alloc_context3(codec));
        enc_->sample_fmt = AV_SAMPLE_FMT_FLTP;
        enc_->sample_rate = kAudioRate;
        av_channel_layout_default(&enc_->ch_layout, 2);
        enc_->bit_rate = bit_rate;
        enc_->time_base = {1, kAudioRate};
        if (mux.f->oformat->flags & AVFMT_GLOBALHEADER) enc_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (const int rc = avcodec_open2(enc_.get(), codec, nullptr); rc < 0) {
            error = av_error(rc);
            return false;
        }
        stream_ = avformat_new_stream(mux.f, nullptr);
        avcodec_parameters_from_context(stream_->codecpar, enc_.get());
        stream_->time_base = enc_->time_base;
        return true;
    }
    // Writes everything before `end` (timeline samples).
    bool write_until(int64_t end, PacketWriter& out) {
        if (!stream_) return true;
        const int64_t block = enc_->frame_size > 0 ? enc_->frame_size : 1024;
        std::vector<float> buffer(size_t(block) * 2);
        while (mix_.position() < std::min(end, plan_.length)) {
            const int64_t at = mix_.position();
            const int n = int(std::min(block, plan_.length - at));
            auto source = [&](int64_t t) { return us_to_samples(timeline_to_source(project_.segments, samples_to_us(t))); };
            store_.set_cursor(source(at));
            // The limiter reads ahead, so the data right behind this block is needed as well.
            for (int64_t a = at; a < at + n + 1024; a += 512)
                if (!store_.wait_loaded(source(a), source(a) + 1024, cancel_)) {
                    out.error = "не удалось прочитать звук";
                    return false;
                }
            mix_.render(plan_, store_, buffer.data(), n);
            Av<AVFrame> f(av_frame_alloc());
            f->format = AV_SAMPLE_FMT_FLTP;
            f->sample_rate = kAudioRate;
            f->nb_samples = n;
            av_channel_layout_default(&f->ch_layout, 2);
            if (av_frame_get_buffer(f.get(), 0) < 0) return false;
            f->pts = at;
            for (int c = 0; c < 2; ++c) {
                auto* d = reinterpret_cast<float*>(f->data[c]);
                for (int i = 0; i < n; ++i) d[i] = buffer[size_t(i * 2 + c)];
            }
            if (!encode(f.get(), out)) return false;
        }
        return true;
    }
    bool finish(PacketWriter& out) { return write_until(plan_.length, out) && (!stream_ || encode(nullptr, out)); }

private:
    bool encode(const AVFrame* f, PacketWriter& out) {
        int rc = avcodec_send_frame(enc_.get(), f);
        while (rc >= 0) {
            rc = avcodec_receive_packet(enc_.get(), out.pkt.get());
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) break;
            av_packet_rescale_ts(out.pkt.get(), enc_->time_base, stream_->time_base);
            if (!out.write(stream_)) return false;
        }
        out.error = av_error(rc);
        return false;
    }

    const Project& project_;
    const std::atomic<bool>& cancel_;
    AudioStore store_;
    MixPlan plan_;
    MixStream mix_;
    bool present_ = false;
    Av<AVCodecContext> enc_;
    AVStream* stream_ = nullptr;
};

int open_output(Muxer& mux) {
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    int rc = avio_open(&mux.f->pb, mux.f->url, AVIO_FLAG_WRITE);
    if (rc >= 0) rc = avformat_write_header(mux.f, &opts);
    av_dict_free(&opts);
    return rc;
}

}  // namespace

std::string default_export_path(const std::string& source, const std::string& audio_only) {
    auto p = to_path(source);
    if (!audio_only.empty()) return to_utf8(p.replace_extension("." + audio_only));
    p.replace_filename(p.stem().native() + to_path("_cut.mp4").native());
    return to_utf8(p);
}

Exporter::Exporter(ExportJob job, std::function<void()> wake)
    : job_(std::move(job)), wake_(std::move(wake)), thread_([this] { run(); }) {}
Exporter::~Exporter() {
    cancel_ = true;
    thread_.join();
}
std::string Exporter::encoder() const { std::lock_guard l(m_); return encoder_; }
std::string Exporter::note() const { std::lock_guard l(m_); return note_; }
std::string Exporter::error() const { std::lock_guard l(m_); return error_; }
std::string Exporter::output() const { std::lock_guard l(m_); return output_; }

void Exporter::run() {
    const auto t0 = Clock::now();
    const std::string temp = free_name(job_.output + ".part");
    Result r = Result::Failed;
    std::string error = "нет подходящего энкодера";
    bool encode = true;
    if (!job_.audio_only.empty()) {
        {
            std::lock_guard l(m_);
            encoder_ = kAudioOnly;
        }
        wake_();
        r = audio_file(temp, error);
        finish(r, error, temp, t0);
        return;
    }
    // Without the renderer the file would show what the user wanted to hide: stop instead.
    FrameEffects* const effects = job_.project.masks.empty() ? nullptr : job_.effects.get();
    if (!job_.project.masks.empty()) {
        std::string reason = "нет OpenGL";
        if (!effects || !effects->begin(reason)) {
            error = "не удалось закрыть области: " + reason;
            finish(r, error, temp, t0);
            return;
        }
    }
    if (job_.copy_video && keeps_whole_video(job_.project)) {
        {
            std::lock_guard l(m_);
            encoder_ = kCopyVideo;
        }
        wake_();
        r = copy_video(temp, error);
        encode = r == Result::EncoderFailed;
        if (encode) log::warn("export: the video cannot be copied: {}", error);
    }
    for (size_t i = 0; encode && i < job_.encoders.size(); ++i) {
        const EncoderSpec* spec = find_encoder(job_.encoders[i]);
        if (!spec) continue;
        {
            std::lock_guard l(m_);
            encoder_ = spec->name;
        }
        progress_ = 0;
        wake_();
        r = attempt(*spec, temp, error);
        if (r != Result::EncoderFailed) break;
        log::error("export: {} failed: {}", spec->name, error);
        std::lock_guard l(m_);
        note_ = std::format("{} не справился ({}), экспорт начат заново", renderer_label(*spec), error);
    }
    if (effects) effects->end();
    finish(r, error, temp, t0);
}

void Exporter::finish(Result r, std::string error, const std::string& temp, Clock::time_point t0) {
    std::error_code ec;
    if (r == Result::Ok) {
        std::string target;
        bool moved = false;
        for (int i = 0; i < 20 && !moved; ++i)  // the name may be taken between the check and the rename
            moved = platform::rename_no_replace(temp, target = free_name(job_.output));
        if (moved) {
            log::perf("export: {} done in {:.0f} ms", encoder(), ms_since(t0));
            std::lock_guard l(m_);
            output_ = target;
        } else {
            r = Result::Failed;
            error = "не удалось переименовать готовый файл";
        }
    }
    if (r != Result::Ok) std::filesystem::remove(to_path(temp), ec);
    if (r == Result::Failed || r == Result::EncoderFailed) {
        log::error("export failed: {}", error);
        std::lock_guard l(m_);
        error_ = error;
    }
    state_ = r == Result::Ok ? State::Done : r == Result::Cancelled ? State::Cancelled : State::Failed;
    wake_();
}

Exporter::Result Exporter::attempt(const EncoderSpec& spec, const std::string& temp, std::string& error) {
    const Project& p = job_.project;
    const int64_t length = timeline_length(p.segments);

    VideoDecoder dec;
    if (!dec.open(p.source_path, job_.hardware_decoding, error)) return Result::Failed;
    if (!dec.info().has_video) {
        error = "в файле нет видео";
        return Result::Failed;
    }
    AudioPart audio(p, cancel_);

    // Time base: a hundredth of a frame. Rounded source timestamps are put back on the frame grid,
    // so a constant frame rate stays constant; a variable one keeps its own times.
    AVRational fps = dec.info().frame_rate;
    if (fps.num <= 0 || fps.den <= 0 || av_q2d(fps) > 1000 || av_q2d(fps) < 1) fps = {60, 1};
    AVRational tb{};
    av_reduce(&tb.num, &tb.den, fps.den, int64_t(fps.num) * 100, INT32_MAX);
    const int64_t per_frame = std::max<int64_t>(1, av_rescale_q(1, av_inv_q(fps), tb));
    auto to_ticks = [&](int64_t us) {
        const int64_t t = av_rescale_q(us, kMicro, tb);
        const int64_t grid = (t + per_frame / 2) / per_frame * per_frame;
        return std::abs(t - grid) <= per_frame / 4 ? grid : t;
    };

    Muxer mux;
    int rc = avformat_alloc_output_context2(&mux.f, nullptr, "mp4", ("file:" + temp).c_str());
    if (rc < 0) { error = av_error(rc); return Result::Failed; }
    const bool global = (mux.f->oformat->flags & AVFMT_GLOBALHEADER) != 0;

    FrameFeed feed(dec, p.segments);
    auto item = feed.next();
    if (!item) {
        error = feed.error().empty() ? "в выбранном месте нет кадров" : feed.error();
        return Result::Failed;
    }

    // ---- streams
    const int w = item->frame->width & ~1, h = item->frame->height & ~1;
    auto venc = open_encoder(spec, job_.quality, w, h, tb, fps, item->frame.get(), global, error);
    if (!venc) return Result::EncoderFailed;
    AVStream* vs = avformat_new_stream(mux.f, nullptr);
    avcodec_parameters_from_context(vs->codecpar, venc.get());
    if (venc->codec_id == AV_CODEC_ID_HEVC) vs->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');  // hev1 does not play everywhere
    vs->time_base = tb;
    vs->avg_frame_rate = fps;
    vs->sample_aspect_ratio = venc->sample_aspect_ratio;
    // A phone video keeps its rotation.
    const AVCodecParameters* in = dec.stream()->codecpar;
    if (const AVPacketSideData* m = av_packet_side_data_get(in->coded_side_data, in->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX))
        if (AVPacketSideData* o = av_packet_side_data_new(&vs->codecpar->coded_side_data, &vs->codecpar->nb_coded_side_data,
                                                          AV_PKT_DATA_DISPLAYMATRIX, m->size, 0))
            std::copy(m->data, m->data + m->size, o->data);

    if (!audio.add_stream(mux, error)) return Result::Failed;
    if ((rc = open_output(mux)) < 0) {
        error = "нет доступа на запись: " + av_error(rc);
        return Result::Failed;
    }

    // ---- encoding
    PacketWriter out{mux};
    AVPacket* pkt = out.pkt.get();
    // Quick Sync derives DTS from the nominal frame rate, which breaks with a variable one. Frames
    // are sent in display order, so the time of the frame sent N frames earlier is a valid DTS.
    const bool own_dts = std::string_view(spec.renderer) == "qsv";
    const int reorder = venc->max_b_frames;
    std::deque<int64_t> sent;
    int64_t first_dts = 0, packets = 0;
    auto encode = [&](const AVFrame* f) {
        int r = avcodec_send_frame(venc.get(), f);
        while (r >= 0) {
            r = avcodec_receive_packet(venc.get(), pkt);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) break;
            if (!pkt->duration) pkt->duration = per_frame;
            if (own_dts && packets < reorder) {
                if (!packets) first_dts = sent.front() - reorder * per_frame;
                pkt->dts = first_dts + packets * per_frame;
            } else if (own_dts) {
                pkt->dts = sent.front();
                sent.pop_front();
            }
            ++packets;
            av_packet_rescale_ts(pkt, venc->time_base, vs->time_base);
            if (!out.write(vs)) return false;
        }
        out.error = av_error(r);
        return false;
    };
    auto failed = [&](Result r) {
        error = out.error;
        return cancel_ ? Result::Cancelled : out.write_failed ? Result::Failed : r;
    };

    Av<SwsContext> sws, to_planar;
    int64_t last = -1;
    int64_t frames = 0, masked = 0;
    // The GPU draws masks while the next frames are prepared; the order of frames stays the same.
    struct Pending { std::shared_ptr<AVFrame> frame; int64_t pts, time; std::optional<size_t> slot; };
    std::deque<Pending> waiting;
    static constexpr const char* kMaskError = "видеокарта не смогла закрыть области";
    auto send_first = [&] {
        const Pending n = std::move(waiting.front());
        waiting.pop_front();
        AVFrame* f = n.frame.get();
        if (n.slot && !job_.effects->finish(*n.slot, *f)) {
            error = kMaskError;
            return Result::Failed;
        }
        Av<AVFrame> planar;
        if (spec.format != AV_PIX_FMT_NV12) {  // the same samples in another order
            planar.reset(av_frame_alloc());
            planar->format = spec.format;
            planar->width = w;
            planar->height = h;
            if (!to_planar) to_planar.reset(sws_getContext(w, h, AV_PIX_FMT_NV12, w, h, spec.format, SWS_POINT, nullptr, nullptr, nullptr));
            if (av_frame_get_buffer(planar.get(), 0) < 0 || av_frame_copy_props(planar.get(), f) < 0 || !to_planar ||
                sws_scale(to_planar.get(), f->data, f->linesize, 0, h, planar->data, planar->linesize) < 0) {
                error = "мало памяти";
                return Result::Failed;
            }
            f = planar.get();
        }
        f->pts = n.pts;
        if (own_dts) sent.push_back(n.pts);
        f->duration = 0;
        f->pict_type = AV_PICTURE_TYPE_NONE;  // the source's key frames mean nothing here
        f->flags &= ~AV_FRAME_FLAG_KEY;
        if (!encode(f)) return failed(Result::EncoderFailed);
        ++frames;
        if (!audio.write_until(us_to_samples(n.time), out)) return failed(Result::Failed);
        const double done = double(n.time) / double(std::max<int64_t>(1, length));
        if (int(done * 200) != int(progress_ * 200)) wake_();
        progress_ = done;
        return Result::Ok;
    };
    for (; item; item = feed.next()) {
        if (cancel_) return Result::Cancelled;
        // Both parts are rounded separately: millisecond timestamps do not add up over many cuts.
        const int64_t pts = to_ticks(item->segment_start) + to_ticks(item->time - item->segment_start);
        if (pts <= last) continue;
        std::shared_ptr<AVFrame> f = item->frame;
        if (f->format != AV_PIX_FMT_NV12 || f->width != w || f->height != h) {
            std::shared_ptr<AVFrame> n(av_frame_alloc(), AvDeleter{});
            n->format = AV_PIX_FMT_NV12;
            n->width = w;
            n->height = h;
            if (av_frame_get_buffer(n.get(), 0) < 0) { error = "мало памяти"; return Result::Failed; }
            av_frame_copy_props(n.get(), f.get());
            sws.reset(sws_getCachedContext(sws.release(), f->width, f->height, AVPixelFormat(f->format), w, h,
                                           AV_PIX_FMT_NV12, SWS_BICUBIC | SWS_ACCURATE_RND, nullptr, nullptr, nullptr));
            if (!sws || sws_scale(sws.get(), f->data, f->linesize, 0, f->height, n->data, n->linesize) < 0) {
                error = "неподдерживаемый формат кадра";
                return Result::Failed;
            }
            f = std::move(n);
        }
        last = pts;
        Pending next{std::move(f), pts, item->time, {}};
        if (!p.masks.empty()) {
            if (waiting.size() == FrameEffects::kSlots)
                if (const Result r = send_first(); r != Result::Ok) return r;
            if (auto shapes = active_masks(p.masks, item->pts, item->end); !shapes.empty()) {
                next.slot = size_t(masked++) % FrameEffects::kSlots;
                // The decoder may still need the original for the frames that follow.
                if (av_frame_make_writable(next.frame.get()) < 0) { error = "мало памяти"; return Result::Failed; }
                if (!job_.effects->submit(*next.slot, *next.frame, std::move(shapes), dec.info().rotation)) {
                    error = kMaskError;
                    return Result::Failed;
                }
            }
        }
        waiting.push_back(std::move(next));
        if (p.masks.empty())
            if (const Result r = send_first(); r != Result::Ok) return r;
    }
    while (!waiting.empty())
        if (const Result r = send_first(); r != Result::Ok) return r;
    if (cancel_) return Result::Cancelled;
    if (const std::string e = feed.error(); !e.empty()) { error = e; return Result::Failed; }
    if (!encode(nullptr)) return failed(Result::EncoderFailed);
    if (!audio.finish(out)) return failed(Result::Failed);
    rc = av_write_trailer(mux.f);
    if (rc >= 0) rc = avio_closep(&mux.f->pb);
    if (rc < 0) { error = "ошибка записи: " + av_error(rc); return Result::Failed; }
    log::info("export: {} frames, {} with masks, {:.3f} s", frames, masked, double(length) / 1e6);
    progress_ = 1;
    return Result::Ok;
}

Exporter::Result Exporter::audio_file(const std::string& temp, std::string& error) {
    const bool mp3 = job_.audio_only == "mp3";
    AudioPart audio(job_.project, cancel_);
    if (!audio.present() || !audio.length()) {
        error = "в файле нет звука";
        return Result::Failed;
    }
    Muxer mux;
    int rc = avformat_alloc_output_context2(&mux.f, nullptr, mp3 ? "mp3" : "ipod", ("file:" + temp).c_str());
    if (rc < 0) { error = av_error(rc); return Result::Failed; }
    if (!audio.add_stream(mux, error, mp3 ? AV_CODEC_ID_MP3 : AV_CODEC_ID_AAC, 256'000)) return Result::Failed;
    if ((rc = open_output(mux)) < 0) { error = "нет доступа на запись: " + av_error(rc); return Result::Failed; }
    PacketWriter out{mux};
    for (int64_t at = 0; at < audio.length();) {
        at = std::min(audio.length(), at + kAudioRate);
        if (cancel_ || !audio.write_until(at, out)) {
            error = out.error;
            return cancel_ ? Result::Cancelled : Result::Failed;
        }
        progress_ = double(at) / double(audio.length());
        wake_();
    }
    if (!audio.finish(out)) { error = out.error; return cancel_ ? Result::Cancelled : Result::Failed; }
    rc = av_write_trailer(mux.f);
    if (rc >= 0) rc = avio_closep(&mux.f->pb);
    if (rc < 0) { error = "ошибка записи: " + av_error(rc); return Result::Failed; }
    log::info("export: sound only, {:.3f} s", double(audio.length()) / kAudioRate);
    return Result::Ok;
}

// Only the sound was changed: the video packets go to the new file as they are.
// EncoderFailed means "not possible for this file", the video is encoded then.
Exporter::Result Exporter::copy_video(const std::string& temp, std::string& error) {
    const Project& p = job_.project;
    const int64_t length = timeline_length(p.segments);
    auto in = open_input(p.source_path, error);
    if (!in) return Result::Failed;
    const int v = av_find_best_stream(in.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (v < 0) { error = "в файле нет видео"; return Result::Failed; }
    AVStream* src = in->streams[v];
    const AVCodecID id = src->codecpar->codec_id;
    if (id != AV_CODEC_ID_H264 && id != AV_CODEC_ID_HEVC && id != AV_CODEC_ID_AV1) {
        error = "формат видео не для копирования в MP4";
        return Result::EncoderFailed;
    }
    for (unsigned i = 0; i < in->nb_streams; ++i) if (int(i) != v) in->streams[i]->discard = AVDISCARD_ALL;

    Muxer mux;
    int rc = avformat_alloc_output_context2(&mux.f, nullptr, "mp4", ("file:" + temp).c_str());
    if (rc < 0) { error = av_error(rc); return Result::Failed; }
    AVStream* vs = avformat_new_stream(mux.f, nullptr);
    if ((rc = avcodec_parameters_copy(vs->codecpar, src->codecpar)) < 0) { error = av_error(rc); return Result::Failed; }
    vs->codecpar->codec_tag = id == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;  // hev1 does not play everywhere
    vs->time_base = src->time_base;
    vs->avg_frame_rate = src->avg_frame_rate;
    vs->sample_aspect_ratio = src->sample_aspect_ratio;
    AudioPart audio(p, cancel_);
    if (!audio.add_stream(mux, error)) return Result::Failed;
    if ((rc = open_output(mux)) < 0) { error = av_error(rc); return Result::EncoderFailed; }

    PacketWriter out{mux};
    AVPacket* pkt = out.pkt.get();
    const int64_t offset = av_rescale_q(start_offset(in.get()), kMicro, src->time_base);
    int64_t packets = 0;
    auto write = [&](int64_t& at) {
        pkt->pts -= offset;
        pkt->dts -= offset;
        pkt->pos = -1;
        at = av_rescale_q(pkt->dts, src->time_base, kMicro);
        av_packet_rescale_ts(pkt, src->time_base, vs->time_base);
        ++packets;
        return out.write(vs);
    };
    // MKV has no DTS for the first packets of a stream with B-frames. They are counted back from the
    // first known one, a frame at a time.
    std::vector<Av<AVPacket>> waiting;
    const AVRational fps = av_guess_frame_rate(in.get(), src, nullptr);
    const int64_t frame = fps.num > 0 && fps.den > 0 ? std::max<int64_t>(1, av_rescale_q(1, av_inv_q(fps), src->time_base)) : 1;
    while ((rc = av_read_frame(in.get(), pkt)) >= 0) {
        if (cancel_) return Result::Cancelled;
        if (pkt->stream_index != v) { av_packet_unref(pkt); continue; }
        // Frames hidden by the source's edit list would become part of the new file.
        if ((pkt->flags & (AV_PKT_FLAG_DISCARD | AV_PKT_FLAG_CORRUPT)) || pkt->pts == AV_NOPTS_VALUE ||
            (pkt->dts == AV_NOPTS_VALUE && (packets || waiting.size() >= 32))) {
            error = "в файле есть скрытые или повреждённые кадры";
            return Result::EncoderFailed;
        }
        if (pkt->dts == AV_NOPTS_VALUE) {
            waiting.emplace_back(av_packet_alloc());
            av_packet_move_ref(waiting.back().get(), pkt);
            continue;
        }
        int64_t at = 0;
        if (!waiting.empty()) {
            Av<AVPacket> current(av_packet_alloc());
            av_packet_move_ref(current.get(), pkt);
            for (size_t i = 0; i < waiting.size(); ++i) {
                av_packet_move_ref(pkt, waiting[i].get());
                pkt->dts = current->dts - int64_t(waiting.size() - i) * frame;
                if (!write(at)) { error = out.error; return Result::EncoderFailed; }
            }
            waiting.clear();
            av_packet_move_ref(pkt, current.get());
        }
        if (!write(at)) { error = out.error; return Result::EncoderFailed; }
        if (!audio.write_until(us_to_samples(at), out)) {
            error = out.error;
            return cancel_ ? Result::Cancelled : Result::Failed;
        }
        const double done = std::clamp(double(at) / double(std::max<int64_t>(1, length)), 0.0, 1.0);
        if (int(done * 200) != int(progress_ * 200)) wake_();
        progress_ = done;
    }
    if (rc != AVERROR_EOF || !packets) { error = av_error(rc); return Result::EncoderFailed; }
    if (!audio.finish(out)) {
        error = out.error;
        return cancel_ ? Result::Cancelled : Result::Failed;
    }
    rc = av_write_trailer(mux.f);
    if (rc >= 0) rc = avio_closep(&mux.f->pb);
    if (rc < 0) { error = "ошибка записи: " + av_error(rc); return Result::Failed; }
    log::info("export: {} packets copied, {:.3f} s", packets, double(length) / 1e6);
    progress_ = 1;
    return Result::Ok;
}

}  // namespace ps
