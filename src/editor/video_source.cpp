#include "editor/video_source.h"

#include <algorithm>

#include "app/log.h"
#include "app/util.h"

namespace ps {
namespace {
constexpr int64_t kForever = INT64_MAX;
constexpr int64_t kAheadPlaying = 1'000'000, kAheadPaused = 2'000'000, kBehind = 1'000'000;
constexpr int64_t kKeepBefore = 400'000;  // frames decoded on the way to the target, for stepping back

// The renderer takes NV12, P01x and planar little-endian YUV. RGB, gray and packed video is rare.
std::shared_ptr<AVFrame> displayable(std::shared_ptr<AVFrame> f) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!d) return {};
    const bool packed = d->nb_components >= 3 && d->comp[0].plane == d->comp[1].plane;
    if (!(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_FLOAT)) &&
        d->nb_components >= 3 && !packed && f->linesize[0] > 0)
        return f;
    std::shared_ptr<AVFrame> n(av_frame_alloc(), AvDeleter{});
    n->format = AV_PIX_FMT_YUV420P;
    n->width = f->width;
    n->height = f->height;
    Av<SwsContext> sws(sws_getContext(f->width, f->height, AVPixelFormat(f->format), f->width, f->height,
                                      AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr));
    if (!sws || av_frame_get_buffer(n.get(), 0) < 0 ||
        sws_scale(sws.get(), f->data, f->linesize, 0, f->height, n->data, n->linesize) < 0) {
        log::error("editor: unsupported pixel format {}", d->name);
        return {};
    }
    av_frame_copy_props(n.get(), f.get());
    if (d->flags & AV_PIX_FMT_FLAG_RGB) n->colorspace = AVCOL_SPC_SMPTE170M;  // what swscale produces
    n->color_range = AVCOL_RANGE_MPEG;
    return n;
}
}

VideoSource::VideoSource(std::string path, size_t cache_bytes, bool hardware, std::function<void()> wake)
    : path_(std::move(path)), budget_(cache_bytes), hardware_(hardware), wake_(std::move(wake)),
      thread_([this] { run(); }) {}

VideoSource::~VideoSource() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void VideoSource::set_target(const Segments& segments, int64_t t, bool playing) {
    {
        std::lock_guard lock(m_);
        if (has_target_ && cursor_ == t && playing_ == playing && segments_ == segments) return;
        segments_ = segments;
        cursor_ = t;
        playing_ = playing;
        has_target_ = true;
    }
    cv_.notify_all();
}

const VideoFrame* VideoSource::find(int64_t t) const {
    t = std::clamp(t, first_pts_, final_pts_);
    auto it = cache_.upper_bound(t);
    if (it == cache_.begin()) return nullptr;
    --it;
    return t < it->second.end ? &it->second : nullptr;
}

std::optional<VideoFrame> VideoSource::exact(int64_t t) {
    std::lock_guard lock(m_);
    const VideoFrame* f = find(t);
    return f ? std::optional(*f) : std::nullopt;
}
std::optional<VideoFrame> VideoSource::nearest(int64_t t) {
    std::lock_guard lock(m_);
    if (const VideoFrame* f = find(t)) return *f;
    auto it = cache_.lower_bound(t);
    if (it == cache_.end()) return cache_.empty() ? std::nullopt : std::optional(std::prev(it)->second);
    if (it != cache_.begin() && t - std::prev(it)->first < it->first - t) --it;
    return it->second;
}
std::string VideoSource::error() {
    std::lock_guard lock(m_);
    return error_;
}
size_t VideoSource::cached_bytes() {
    std::lock_guard lock(m_);
    return bytes_;
}

std::vector<VideoSource::Range> VideoSource::wanted_ranges() const {
    std::vector<Range> out;
    int64_t left = playing_ ? kAheadPlaying : kAheadPaused;
    bool inside = false;
    for (const Segment& s : segments_) {
        if (s.src_out <= cursor_ || left <= 0) continue;
        const int64_t from = std::max(s.src_in, cursor_), to = std::min(s.src_out, from + left);
        inside |= from == cursor_;
        out.push_back({from, to});
        left -= to - from;
    }
    // A removed place or the very end: the frame under the cursor is still wanted, first of all.
    if (!inside) out.insert(out.begin(), Range{cursor_, cursor_ + 1});
    if (!playing_) out.push_back({std::max<int64_t>(0, cursor_ - kBehind), cursor_});
    return out;
}

std::optional<int64_t> VideoSource::first_missing() {
    size_t planned = 0;
    for (const Range& r : wanted_ranges()) {
        for (int64_t t = r.from; t < r.to;) {
            const VideoFrame* f = find(t);
            if (!f) return t;
            planned += f->bytes;
            if (planned > budget_ * 3 / 4) return {};  // huge frames: a shorter window
            if (f->end == kForever) break;
            t = f->end;
        }
    }
    return {};
}

void VideoSource::evict() {
    if (bytes_ <= budget_) return;
    // The order is the same as in first_missing(): what is loaded last is dropped first. Otherwise
    // the thread would drop frames it wants and decode them again forever.
    const auto ranges = wanted_ranges();
    auto distance = [&](const VideoFrame& f) {
        constexpr int64_t kOutside = int64_t(1) << 50;
        if (f.pts <= cursor_ && cursor_ - f.pts < 200'000) return int64_t(0);  // may be the shown one
        int64_t before = 0;
        for (const Range& r : ranges) {
            if (f.pts < r.to && f.end > r.from)
                return before + (r.to <= cursor_ ? cursor_ - f.pts : std::max<int64_t>(0, f.pts - r.from));
            before += r.to - r.from;
        }
        return kOutside + std::abs(f.pts - cursor_);
    };
    while (bytes_ > budget_ && cache_.size() > 2) {
        auto victim = cache_.begin();
        int64_t worst = -1;
        for (auto it = cache_.begin(); it != cache_.end(); ++it)
            if (const int64_t d = distance(it->second); d > worst) { worst = d; victim = it; }
        bytes_ -= victim->second.bytes;
        cache_.erase(victim);
    }
}

void VideoSource::store(int64_t pts, std::shared_ptr<AVFrame> f) {
    f = displayable(std::move(f));
    if (!f) return;
    size_t bytes = 0;
    for (const AVBufferRef* b : f->buf) if (b) bytes += b->size;
    std::lock_guard lock(m_);
    auto [it, added] = cache_.try_emplace(pts);
    if (!added) return;
    it->second = {std::move(f), pts, pts + 1, bytes};  // the real end is known when the next frame arrives
    bytes_ += bytes;
    evict();
}

void VideoSource::run() {
    VideoDecoder dec;
    std::string error;
    const auto t0 = Clock::now();
    if (!dec.open(path_, hardware_, error)) {
        log::error("editor: {}: {}", path_, error);
        std::lock_guard lock(m_);
        error_ = error;
        wake_();
        return;
    }
    info_ = dec.info();
    opened_ = true;
    log::perf("editor: video opened in {:.1f} ms", ms_since(t0));
    wake_();
    if (!info_.has_video) return;

    int64_t last = INT64_MIN;      // pts of the last decoded frame
    bool last_stored = false;
    bool at_end = false, lost = true;
    int64_t back_off = 0;          // extra distance for indexes that point too late
    bool fresh = false;            // the next frame is the first one after a seek
    int64_t seek_t = 0;
    int64_t jumped_for = INT64_MIN;  // the last seek was made for this target: a second one cannot do better

    std::unique_lock lock(m_);
    while (!stop_) {
        const auto need = has_target_ ? first_missing() : std::nullopt;
        if (!need) {
            cv_.wait(lock);
            continue;
        }
        const int64_t target = std::clamp<int64_t>(*need, 0, std::max<int64_t>(0, final_pts_));
        lock.unlock();

        // Going on is cheaper than seeking if the target is just ahead.
        const bool ahead = !lost && !at_end && last != INT64_MIN && target > last;
        bool jump = !ahead;
        if (ahead && target - last > 500'000 && target > jumped_for) {
            // Is there a key frame between here and the target?
            AVStream* st = const_cast<AVStream*>(dec.stream());
            const auto to_ts = [&](int64_t t) { return av_rescale_q(t, kMicro, st->time_base); };
            const AVIndexEntry* a = avformat_index_get_entry_from_timestamp(st, to_ts(last), AVSEEK_FLAG_BACKWARD);
            const AVIndexEntry* b = avformat_index_get_entry_from_timestamp(st, to_ts(target), AVSEEK_FLAG_BACKWARD);
            jump = !a || !b || b->timestamp > a->timestamp;
        }
        if (jump) {
            seek_t = std::max<int64_t>(0, target - back_off);
            if (!dec.seek(seek_t)) {
                lock.lock();
                error_ = dec.error();
                wake_();
                return;
            }
            jumped_for = target;
            lost = at_end = last_stored = false;
            last = INT64_MIN;
            fresh = true;
        }

        int64_t pts = 0;
        const auto status = dec.decode(pts);
        if (status == VideoDecoder::Status::Error) {
            log::error("editor: decoding: {}", dec.error());
            lock.lock();
            error_ = dec.error();
            wake_();
            return;
        }
        if (status == VideoDecoder::Status::End) {
            at_end = true;
            lock.lock();
            // The last frame stays on screen until the end of the file.
            if (last != INT64_MIN) final_pts_ = last;
            if (last_stored) {
                if (auto it = cache_.find(last); it != cache_.end()) it->second.end = kForever;
            } else if (last == INT64_MIN && seek_t > 0) {
                back_off = back_off ? back_off * 2 : 500'000;  // nothing after this key frame: start earlier
            } else if (cache_.empty()) {
                error_ = "no frames";
                wake_();
                return;
            }
            wake_();
            lost = true;
            continue;
        }

        if (fresh) {
            fresh = false;
            if (seek_t == 0) {
                lock.lock();
                first_pts_ = pts;
                lock.unlock();
            } else if (pts > target) {  // landed after the target
                back_off = back_off ? back_off * 2 : 500'000;
                lost = true;
                lock.lock();
                continue;
            }
            back_off = 0;
            // The key frame is worth showing at once if the way to the target is long.
            last_stored = target - pts > kKeepBefore;
            if (last_stored)
                if (auto f = dec.to_memory()) { store(pts, std::move(f)); wake_(); }
            if (last_stored) {
                last = pts;
                lock.lock();
                continue;
            }
        }
        if (last_stored) {
            std::lock_guard l(m_);
            if (auto it = cache_.find(last); it != cache_.end() && it->second.end != kForever) it->second.end = pts;
        }
        last_stored = false;
        if (pts >= target - kKeepBefore) {
            if (auto f = dec.to_memory()) {
                store(pts, std::move(f));
                last_stored = true;
            }
        }
        last = pts;
        lock.lock();
        // The previous frame is complete now: its end is known.
        wake_();
    }
}

}  // namespace ps
