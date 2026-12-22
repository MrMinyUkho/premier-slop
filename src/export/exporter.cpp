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
    bool emit(AVFrame* f, int64_t source_t, size_t seg, int64_t start) {
        auto mem = VideoDecoder::to_memory(f);
        if (!mem) { fail("copy from GPU"); return false; }
        std::unique_lock l(m_);
        cv_.wait(l, [this] { return queue_.size() < 8 || stop_; });
        if (stop_) return false;
        queue_.push_back({std::move(mem), start + source_t - segments_[seg].src_in, seg, start});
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
            Av<AVFrame> before;       // the frame that is on screen at src_in may start earlier
            bool first = true;
            while (cur) {
                if (pts <= s.src_in + kRounding) {
                    before = std::move(cur);
                } else {
                    if (before) {
                        if (!emit(before.get(), s.src_in, i, start)) return;
                        before.reset();
                        first = false;
                    }
                    if (pts >= s.src_out - kRounding) break;  // `cur` stays for the next piece
                    if (!emit(cur.get(), first ? s.src_in : pts, i, start)) return;
                    first = false;
                }
                const auto st = dec_.decode(pts);
                if (st == VideoDecoder::Status::Error) return fail(dec_.error());
                cur = st == VideoDecoder::Status::Frame ? dec_.take() : nullptr;
            }
            if (before && !emit(before.get(), s.src_in, i, start)) return;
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

}  // namespace

std::string default_export_path(const std::string& source) {
    auto p = to_path(source);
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
    for (size_t i = 0; i < job_.encoders.size(); ++i) {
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
        note_ = std::format("{} не справился ({}), экспорт начат заново", spec->label, error);
    }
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
    AudioStore audio(p.source_path, 256u << 20, true);
    const bool has_audio = !p.tracks.empty() && audio.wait_opened();
    const MixPlan plan = build_mix_plan(p, has_audio ? audio.streams() : std::vector<int>{});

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
    vs->time_base = tb;
    vs->avg_frame_rate = fps;
    vs->sample_aspect_ratio = venc->sample_aspect_ratio;
    // A phone video keeps its rotation.
    const AVCodecParameters* in = dec.stream()->codecpar;
    if (const AVPacketSideData* m = av_packet_side_data_get(in->coded_side_data, in->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX))
        if (AVPacketSideData* o = av_packet_side_data_new(&vs->codecpar->coded_side_data, &vs->codecpar->nb_coded_side_data,
                                                          AV_PKT_DATA_DISPLAYMATRIX, m->size, 0))
            std::copy(m->data, m->data + m->size, o->data);

    Av<AVCodecContext> aenc;
    AVStream* as = nullptr;
    Av<AVFrame> aframe;
    if (has_audio) {
        const AVCodec* aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
        aenc.reset(avcodec_alloc_context3(aac));
        aenc->sample_fmt = AV_SAMPLE_FMT_FLTP;
        aenc->sample_rate = kAudioRate;
        av_channel_layout_default(&aenc->ch_layout, 2);
        aenc->bit_rate = 192'000;
        aenc->time_base = {1, kAudioRate};
        if (global) aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if ((rc = avcodec_open2(aenc.get(), aac, nullptr)) < 0) { error = av_error(rc); return Result::Failed; }
        as = avformat_new_stream(mux.f, nullptr);
        avcodec_parameters_from_context(as->codecpar, aenc.get());
        as->time_base = aenc->time_base;
    }
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    rc = avio_open(&mux.f->pb, mux.f->url, AVIO_FLAG_WRITE);
    if (rc >= 0) rc = avformat_write_header(mux.f, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
        error = "нет доступа на запись: " + av_error(rc);
        return Result::Failed;
    }

    // ---- encoding
    Av<AVPacket> pkt(av_packet_alloc());
    bool write_failed = false;
    // Quick Sync derives DTS from the nominal frame rate, which breaks with a variable one. Frames
    // are sent in display order, so the time of the frame sent N frames earlier is a valid DTS.
    const bool own_dts = std::string_view(spec.name) == "h264_qsv";
    std::deque<int64_t> sent;
    int64_t first_dts = 0, packets = 0;
    auto encode = [&](AVCodecContext* c, AVStream* s, const AVFrame* f) {
        int r = avcodec_send_frame(c, f);
        while (r >= 0) {
            r = avcodec_receive_packet(c, pkt.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) break;
            if (s == vs) {
                if (!pkt->duration) pkt->duration = per_frame;
                if (own_dts && packets < kQsvBFrames) {
                    if (!packets) first_dts = sent.front() - kQsvBFrames * per_frame;
                    pkt->dts = first_dts + packets * per_frame;
                } else if (own_dts) {
                    pkt->dts = sent.front();
                    sent.pop_front();
                }
                ++packets;
            }
            av_packet_rescale_ts(pkt.get(), c->time_base, s->time_base);
            pkt->stream_index = s->index;
            if (const int e = av_interleaved_write_frame(mux.f, pkt.get()); e < 0) {
                write_failed = true;
                error = "ошибка записи: " + av_error(e);
                return false;
            }
        }
        error = av_error(r);
        return false;
    };

    MixStream mix;
    std::vector<float> buffer(2048);
    auto audio_until = [&](int64_t end) {  // timeline samples
        while (as && mix.position() < std::min(end, plan.length)) {
            const int n = int(std::min<int64_t>(1024, plan.length - mix.position()));
            // The limiter reads ahead, so the data right behind this block is needed as well.
            const int64_t from = us_to_samples(timeline_to_source(p.segments, samples_to_us(mix.position())));
            audio.set_cursor(from);
            for (int64_t a = mix.position(); a < mix.position() + n + 1024; a += 512) {
                const int64_t src = us_to_samples(timeline_to_source(p.segments, samples_to_us(a)));
                if (!audio.wait_loaded(src, src + 1024, cancel_)) {
                    error = "не удалось прочитать звук";
                    return false;
                }
            }
            const int64_t at = mix.position();
            mix.render(plan, audio, buffer.data(), n);
            aframe.reset(av_frame_alloc());
            aframe->format = AV_SAMPLE_FMT_FLTP;
            aframe->sample_rate = kAudioRate;
            aframe->nb_samples = n;
            av_channel_layout_default(&aframe->ch_layout, 2);
            if (av_frame_get_buffer(aframe.get(), 0) < 0) return false;
            aframe->pts = at;
            for (int c = 0; c < 2; ++c) {
                auto* d = reinterpret_cast<float*>(aframe->data[c]);
                for (int i = 0; i < n; ++i) d[i] = buffer[size_t(i * 2 + c)];
            }
            if (!encode(aenc.get(), as, aframe.get())) return false;
        }
        return true;
    };

    Av<SwsContext> sws;
    int64_t last = -1;
    int64_t frames = 0;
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
        f->pts = pts;
        if (own_dts) sent.push_back(pts);
        f->duration = 0;
        f->pict_type = AV_PICTURE_TYPE_NONE;  // the source's key frames mean nothing here
        f->flags &= ~AV_FRAME_FLAG_KEY;
        if (!encode(venc.get(), vs, f.get())) return write_failed ? Result::Failed : Result::EncoderFailed;
        last = pts;
        ++frames;
        if (!audio_until(us_to_samples(item->time))) return cancel_ ? Result::Cancelled : Result::Failed;
        const double done = double(item->time) / double(std::max<int64_t>(1, length));
        if (int(done * 200) != int(progress_ * 200)) wake_();
        progress_ = done;
    }
    if (cancel_) return Result::Cancelled;
    if (const std::string e = feed.error(); !e.empty()) { error = e; return Result::Failed; }
    if (!encode(venc.get(), vs, nullptr)) return write_failed ? Result::Failed : Result::EncoderFailed;
    if (!audio_until(plan.length)) return cancel_ ? Result::Cancelled : Result::Failed;
    if (as && !encode(aenc.get(), as, nullptr)) return Result::Failed;
    rc = av_write_trailer(mux.f);
    if (rc >= 0) rc = avio_closep(&mux.f->pb);
    if (rc < 0) { error = "ошибка записи: " + av_error(rc); return Result::Failed; }
    log::info("export: {} frames, {:.3f} s", frames, double(length) / 1e6);
    progress_ = 1;
    return Result::Ok;
}

}  // namespace ps
