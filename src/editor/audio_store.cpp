#include "editor/audio_store.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "app/log.h"
#include "app/util.h"
#include "editor/ffmpeg.h"

namespace ps {
namespace {
constexpr int64_t kSlice = kAudioRate;            // frames
constexpr AVRational kSampleBase{1, kAudioRate};
}

AudioStore::AudioStore(std::string path, size_t limit_bytes, bool sequential, std::function<void()> wake)
    : path_(std::move(path)), limit_(limit_bytes), sequential_(sequential), wake_(std::move(wake)), thread_([this] { run(); }) {}

AudioStore::~AudioStore() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
    for (int64_t k = 0; k < slices_count_; ++k) delete[] slices_[size_t(k)].load();
}

bool AudioStore::wait_opened() {
    std::unique_lock lock(m_);
    cv_.wait(lock, [this] { return opened_ || failed_; });
    return opened_;
}

void AudioStore::set_cursor(int64_t frame) {
    {
        std::lock_guard lock(m_);
        const int64_t k = std::max<int64_t>(0, frame) / kSlice;
        if (k == cursor_) return;
        cursor_ = k;
    }
    cv_.notify_all();
}

void AudioStore::read_add(int track, int64_t pos, int n, const float* gain, float* out) const {
    if (!opened()) return;
    readers_.fetch_add(1);  // from here on the loader does not free slices
    while (n > 0) {
        const int64_t k = pos >= 0 ? pos / kSlice : 0;
        const int64_t at = pos - k * kSlice;
        const int m = pos < 0 ? int(std::min<int64_t>(n, -pos)) : int(std::min<int64_t>(n, kSlice - at));
        if (pos >= 0 && k < slices_count_)
            if (const float* s = slices_[size_t(k)].load()) {
                s += (track * kSlice + at) * 2;
                for (int i = 0; i < m; ++i) {
                    out[i * 2] += s[i * 2] * gain[i];
                    out[i * 2 + 1] += s[i * 2 + 1] * gain[i];
                }
            }
        pos += m;
        out += m * 2;
        gain += m;
        n -= m;
    }
    readers_.fetch_sub(1);
}

bool AudioStore::loaded(int64_t from, int64_t to) const {
    if (!opened()) return failed_;
    for (int64_t k = std::max<int64_t>(0, from) / kSlice; k * kSlice < to && k < slices_count_; ++k)
        if (!slices_[size_t(k)].load()) return false;
    return true;
}
bool AudioStore::wait_loaded(int64_t from, int64_t to, const std::atomic<bool>& cancel) {
    std::unique_lock lock(m_);
    while (!cancel && !failed_) {
        if (loaded(from, to)) return true;
        cv_.wait_for(lock, std::chrono::milliseconds(50));
    }
    return false;
}

void AudioStore::window(int64_t& first, int64_t& last) const {
    const int64_t slice_bytes = int64_t(streams_.size()) * kSlice * 2 * int64_t(sizeof(float));
    const int64_t fit = std::max<int64_t>(4, int64_t(limit_) / slice_bytes);
    if (fit >= slices_count_ && !sequential_) {
        first = 0;
        last = slices_count_;
        return;
    }
    first = std::max<int64_t>(0, cursor_ - (sequential_ ? 0 : fit / 4));
    last = std::min(slices_count_, first + fit);
}

int64_t AudioStore::next_slice() const {
    int64_t first, last;
    window(first, last);
    for (int64_t k = std::clamp(cursor_, first, last); k < last; ++k) if (!slices_[size_t(k)].load()) return k;
    for (int64_t k = first; k < std::min(cursor_, last); ++k) if (!slices_[size_t(k)].load()) return k;
    return -1;
}

void AudioStore::drop_outside_window() {
    int64_t first, last;
    {
        std::lock_guard lock(m_);
        window(first, last);
    }
    std::vector<float*> old;
    for (int64_t k = 0; k < slices_count_; ++k)
        if ((k < first || k >= last) && slices_[size_t(k)].load())
            if (float* p = slices_[size_t(k)].exchange(nullptr)) old.push_back(p);
    if (old.empty()) return;
    while (readers_.load() != 0) std::this_thread::yield();  // the callback may still hold a pointer
    for (float* p : old) delete[] p;
}

void AudioStore::measure(int64_t k, const float* data) {
    if (sequential_ || k >= slices_count_ || measured_[size_t(k)].load()) return;
    for (size_t t = 0; t < streams_.size(); ++t) {
        const float* s = data + int64_t(t) * kSlice * 2;
        for (int64_t c = 0; c < kSlice / kCoarse; ++c) {
            float top = 0;
            for (int64_t f = 0; f < kCoarse / kFine; ++f) {
                float v = 0;
                for (int i = 0; i < kFine * 2; ++i) v = std::max(v, std::abs(*s++));
                fine_[t][size_t((k * kSlice + c * kCoarse) / kFine + f)] = v;
                top = std::max(top, v);
            }
            coarse_[t][size_t(k * kSlice / kCoarse + c)] = top;
        }
    }
    measured_[size_t(k)] = true;
    ++peaks_version_;
    if (wake_) wake_();
}

float AudioStore::peak(size_t track, int64_t from, int64_t to) const {
    if (!opened() || sequential_ || track >= streams_.size()) return 0;
    const int64_t step = to - from >= 2 * kCoarse ? kCoarse : kFine;
    const auto& values = step == kCoarse ? coarse_[track] : fine_[track];
    float v = 0;
    const int64_t end = std::min<int64_t>((std::max(to, from + 1) + step - 1) / step, int64_t(values.size()));
    for (int64_t i = std::max<int64_t>(0, from / step); i < end; ++i)
        if (measured_[size_t(i * step / kSlice)].load(std::memory_order_acquire)) v = std::max(v, values[size_t(i)]);
    return v;
}

void AudioStore::publish(int64_t k, std::unique_ptr<float[]> data) {
    measure(k, data.get());
    if (only_measure_) return;
    if (k < slices_count_ && !slices_[size_t(k)].load()) slices_[size_t(k)].store(data.release());
    cv_.notify_all();
}

// ---------------------------------------------------------------- loading

struct AudioStore::Loader {
    struct Track {
        AVStream* stream = nullptr;
        Av<AVCodecContext> codec;
        Av<SwrContext> swr;
        AVChannelLayout layout{};
        int format = -1, rate = 0;
        int64_t pos = INT64_MIN;      // where the next converted frame goes; unknown right after a seek
        ~Track() { av_channel_layout_uninit(&layout); }
    };
    AudioStore& store;
    Av<AVFormatContext> format;
    Av<AVPacket> packet{av_packet_alloc()};
    Av<AVFrame> frame{av_frame_alloc()};
    std::vector<std::unique_ptr<Track>> tracks;
    std::map<int64_t, std::unique_ptr<float[]>> open;  // slices being filled
    std::vector<float> buffer;
    int64_t next = 0;                 // the first slice that is not finished
    int64_t demuxed = 0;              // position of the demuxer
    bool end = true, touched = false;

    explicit Loader(AudioStore& s) : store(s) {}

    bool init(std::string& error) {
        format = open_input(store.path_, error);
        if (!format) return false;
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            AVStream* st = format->streams[i];
            st->discard = AVDISCARD_ALL;
            if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
            const AVCodec* c = avcodec_find_decoder(st->codecpar->codec_id);
            auto t = std::make_unique<Track>();
            t->stream = st;
            t->codec.reset(avcodec_alloc_context3(c));
            int rc = c ? avcodec_parameters_to_context(t->codec.get(), st->codecpar) : AVERROR_DECODER_NOT_FOUND;
            if (rc >= 0) {
                t->codec->pkt_timebase = st->time_base;
                rc = avcodec_open2(t->codec.get(), c, nullptr);
            }
            if (rc < 0) {
                log::error("editor: audio stream {}: {}", i, av_error(rc));
                continue;
            }
            st->discard = AVDISCARD_DEFAULT;
            store.streams_.push_back(int(i));
            tracks.push_back(std::move(t));
        }
        if (tracks.empty()) {
            error = "no audio";
            return false;
        }
        const int64_t duration = format->duration == AV_NOPTS_VALUE ? 0 : format->duration;
        store.slices_count_ = us_to_samples(duration) / kSlice + 2;
        store.slices_ = std::make_unique<std::atomic<float*>[]>(size_t(store.slices_count_));
        if (!store.sequential_) {
            store.measured_ = std::make_unique<std::atomic<bool>[]>(size_t(store.slices_count_));
            store.fine_.assign(tracks.size(), std::vector<float>(size_t(store.slices_count_ * kSlice / kFine)));
            store.coarse_.assign(tracks.size(), std::vector<float>(size_t(store.slices_count_ * kSlice / kCoarse)));
        }
        return true;
    }

    void seek(int64_t slice) {
        // A little earlier: codecs need some packets before their output is right.
        const int64_t t = std::max<int64_t>(0, slice * 1'000'000 - 300'000) + start_offset(format.get());
        AVStream* st = tracks[0]->stream;
        // AAC and Opus start with a service packet before time zero; without it the first 20 ms are
        // wrong. A freshly opened file is already there, otherwise ask for a negative time.
        const int64_t begin = start_offset(format.get());
        int rc = slice == 0 && !touched ? 0
               : slice == 0 ? av_seek_frame(format.get(), st->index, av_rescale_q(begin - 1'000'000, kMicro, st->time_base), AVSEEK_FLAG_BACKWARD)
                            : av_seek_frame(format.get(), st->index, av_rescale_q(t, kMicro, st->time_base), AVSEEK_FLAG_BACKWARD);
        if (rc < 0) rc = av_seek_frame(format.get(), -1, t, AVSEEK_FLAG_BACKWARD);
        touched = true;
        if (rc < 0) log::warn("editor: audio seek: {}", av_error(rc));
        for (auto& tr : tracks) {
            avcodec_flush_buffers(tr->codec.get());
            tr->swr.reset();
            tr->format = -1;
            tr->pos = INT64_MIN;
        }
        open.clear();
        next = slice;
        demuxed = slice * kSlice;
        end = false;
    }

    void write(size_t track, int64_t pos, const float* data, int64_t n) {
        while (n > 0) {
            const int64_t k = pos >= 0 ? pos / kSlice : -1;
            const int64_t at = pos - k * kSlice;
            const int64_t m = pos < 0 ? std::min(n, -pos) : std::min(n, kSlice - at);
            if (k >= next && k < store.slices_count_ && !store.slices_[size_t(k)].load()) {
                auto& s = open[k];
                if (!s) s = std::make_unique<float[]>(tracks.size() * size_t(kSlice) * 2);  // zeroed: gaps are silence
                std::copy(data, data + m * 2, s.get() + (int64_t(track) * kSlice + at) * 2);
            }
            pos += m;
            data += m * 2;
            n -= m;
        }
    }

    void convert(size_t i, const AVFrame* f) {  // null flushes the resampler
        Track& t = *tracks[i];
        if (!t.swr) return;
        const int room = int(swr_get_delay(t.swr.get(), kAudioRate)) + 64 +
                         (f ? int(av_rescale_rnd(f->nb_samples, kAudioRate, f->sample_rate, AV_ROUND_UP)) : 0);
        buffer.resize(size_t(room) * 2);
        auto* out = reinterpret_cast<uint8_t*>(buffer.data());
        const int n = swr_convert(t.swr.get(), &out, room, f ? const_cast<const uint8_t**>(f->extended_data) : nullptr,
                                  f ? f->nb_samples : 0);
        if (n <= 0) return;
        write(i, t.pos, buffer.data(), n);
        t.pos += n;
    }

    void take(size_t i, AVFrame* f) {
        Track& t = *tracks[i];
        const int64_t ts = f->best_effort_timestamp;
        const int64_t at = ts == AV_NOPTS_VALUE ? t.pos
            : av_rescale_q(ts, t.stream->time_base, kSampleBase) - av_rescale_q(start_offset(format.get()), kMicro, kSampleBase);
        if (at == INT64_MIN) return;
        const bool new_format = f->format != t.format || f->sample_rate != t.rate ||
                                av_channel_layout_compare(&f->ch_layout, &t.layout) != 0;
        const int64_t expected = t.pos == INT64_MIN ? at : t.pos + (t.swr ? swr_get_delay(t.swr.get(), kAudioRate) : 0);
        // Rounded container timestamps jitter by a millisecond; a real gap or overlap is larger.
        const bool gap = std::abs(at - expected) > kAudioRate / 50;
        if (new_format || gap || t.pos == INT64_MIN) {
            convert(i, nullptr);
            if (new_format || !t.swr || gap) {
                SwrContext* s = nullptr;
                AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO, in{};
                av_channel_layout_copy(&in, &f->ch_layout);
                if (in.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&in, in.nb_channels);
                int rc = swr_alloc_set_opts2(&s, &stereo, AV_SAMPLE_FMT_FLT, kAudioRate, &in,
                                             AVSampleFormat(f->format), f->sample_rate, 0, nullptr);
                av_channel_layout_uninit(&in);
                t.swr.reset(s);
                if (rc >= 0) rc = swr_init(s);
                if (rc < 0) {
                    log::error("editor: resampler: {}", av_error(rc));
                    t.swr.reset();
                    return;
                }
                t.format = f->format;
                t.rate = f->sample_rate;
                av_channel_layout_uninit(&t.layout);
                av_channel_layout_copy(&t.layout, &f->ch_layout);
            }
            t.pos = at;
        }
        convert(i, f);
    }

    void decode(size_t i, const AVPacket* p) {
        AVCodecContext* c = tracks[i]->codec.get();
        int rc = avcodec_send_packet(c, p);
        while (rc >= 0 || rc == AVERROR(EAGAIN)) {
            rc = avcodec_receive_frame(c, frame.get());
            if (rc < 0) break;
            take(i, frame.get());
        }
    }

    // Reads one packet and publishes the slices that are complete after it.
    void step() {
        const int rc = av_read_frame(format.get(), packet.get());
        if (rc < 0) {
            for (size_t i = 0; i < tracks.size(); ++i) { decode(i, nullptr); convert(i, nullptr); }
            end = true;
            // Everything up to the end of the file is known now, silent slices included.
            for (; next < store.slices_count_; ++next) finish(next);
            return;
        }
        for (size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i]->stream->index != packet->stream_index) continue;
            const int64_t ts = packet->dts != AV_NOPTS_VALUE ? packet->dts : packet->pts;
            if (ts != AV_NOPTS_VALUE)
                demuxed = av_rescale_q(ts, tracks[i]->stream->time_base, kSampleBase) -
                          av_rescale_q(start_offset(format.get()), kMicro, kSampleBase);
            decode(i, packet.get());
        }
        av_packet_unref(packet.get());
        auto done = [&](int64_t limit) {
            for (const auto& t : tracks)
                // A track that ended early must not hold the others back forever.
                if (t->pos < limit && demuxed < limit + 5 * kAudioRate) return false;
            return true;
        };
        while (next < store.slices_count_ && done((next + 1) * kSlice)) finish(next++);
    }

    void finish(int64_t k) {
        auto it = open.find(k);
        std::unique_ptr<float[]> data;
        if (it != open.end()) {
            data = std::move(it->second);
            open.erase(it);
        }
        if (store.slices_[size_t(k)].load()) return;
        if (!data) data = std::make_unique<float[]>(tracks.size() * size_t(kSlice) * 2);
        store.publish(k, std::move(data));
    }
};

void AudioStore::run() {
    Loader l(*this);
    std::string error;
    const auto t0 = Clock::now();
    if (!l.init(error)) {
        log::info("editor: audio: {}", error);
        std::lock_guard lock(m_);
        failed_ = true;
        cv_.notify_all();
        return;
    }
    {
        std::lock_guard lock(m_);
        opened_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
    bool logged = false;
    int64_t unmeasured = 0;
    while (!stop_) {
        int64_t want, first, last;
        only_measure_ = false;
        {
            std::unique_lock lock(m_);
            want = next_slice();
            window(first, last);
            if (want < 0) {
                if (!logged && last - first == slices_count_) {
                    logged = complete_ = true;
                    log::perf("editor: {} audio tracks, {} s, loaded in {:.0f} ms", streams_.size(), slices_count_, ms_since(t0));
                }
                // The window is ready: the rest of a long file is only needed for the waveform.
                while (!sequential_ && unmeasured < slices_count_ && measured_[size_t(unmeasured)]) ++unmeasured;
                if (sequential_ || unmeasured >= slices_count_) {
                    cv_.wait(lock);
                    continue;
                }
                want = unmeasured;
                only_measure_ = true;
            }
        }
        drop_outside_window();
        // Reading on is cheaper than seeking when the wanted slice is close.
        if (l.end || want < l.next || want > l.next + 5) l.seek(want);
        for (int i = 0; i < 32 && !l.end && !stop_ && !(only_measure_ ? measured_[size_t(want)].load() : slices_[size_t(want)].load() != nullptr); ++i) l.step();
    }
}

}  // namespace ps
