#include "editor/mixer.h"

#include <algorithm>
#include <cmath>

namespace ps {

MixPlan build_mix_plan(const Project& p, const std::vector<int>& streams) {
    MixPlan plan;
    for (size_t i = 0; i < p.segments.size(); ++i) {
        const Segment& g = p.segments[i];
        // A plain split keeps the sound continuous: fade only where material is missing.
        const bool joined_in = i > 0 && p.segments[i - 1].src_out == g.src_in;
        const bool joined_out = i + 1 < p.segments.size() && p.segments[i + 1].src_in == g.src_out;
        const int64_t in = us_to_samples(g.src_in), out = us_to_samples(g.src_out);
        plan.segments.push_back({in, out - in, plan.length, !joined_in && g.src_in > 0,
                                 !joined_out && g.src_out < p.duration});
        plan.length += out - in;
    }
    const bool any_solo = std::any_of(p.tracks.begin(), p.tracks.end(), [](const AudioTrack& t) { return t.solo; });
    for (const AudioTrack& t : p.tracks) {
        const auto it = std::find(streams.begin(), streams.end(), t.stream_index);
        if (it == streams.end() || t.mute || (any_solo && !t.solo) || t.gain_db <= kMinDb) continue;
        GainKeys keys = t.keys;
        for (GainKey& k : keys) k.t = us_to_samples(k.t);
        plan.tracks.push_back({int(it - streams.begin()), t.gain_db, std::move(keys)});
    }
    return plan;
}

namespace {
float amplitude(float db) { return db <= kMinDb ? 0.f : std::exp(std::min(db, kMaxDb) * 0.115129255f); }  // ln(10) / 20
float smooth(float x) { return x * x * (3 - 2 * x); }
}

bool track_gain(const MixPlan::Track& t, int64_t pos, int n, float* g) {
    const GainKeys& keys = t.keys;
    size_t next = size_t(std::upper_bound(keys.begin(), keys.end(), pos, [](int64_t v, const GainKey& k) { return v < k.t; }) - keys.begin());
    bool audible = false;
    for (int i = 0; i < n;) {
        // Everything up to the next key follows one formula.
        const int64_t p = pos + i;
        const int64_t until = next < keys.size() ? keys[next].t : INT64_MAX;
        const int end = int(std::min<int64_t>(n, until - pos));
        const float db = keys.empty() ? 0.f : keys[next ? next - 1 : 0].db;
        if (next == 0 || next == keys.size() || keys[next - 1].interp == Interp::Hold || keys[next].db == db) {
            const float a = amplitude(t.gain_db + db);
            std::fill(g + i, g + end, a);
        } else {
            const GainKey &a = keys[next - 1], &b = keys[next];
            const double slope = double(b.db - a.db) / double(b.t - a.t);
            for (int k = i; k < end; ++k) g[k] = amplitude(t.gain_db + float(a.db + slope * double(pos + k - a.t)));
        }
        if (next >= 2 && keys[next - 2].interp == Interp::Hold) {
            const float old = amplitude(t.gain_db + keys[next - 2].db);
            const int64_t start = keys[next - 1].t, ramp = std::min<int64_t>(kSeamFade, until - start);
            for (int k = i; k < end && pos + k < start + ramp; ++k)
                g[k] = old + (g[k] - old) * smooth(float(pos + k - start) / float(ramp));
        }
        for (int k = i; k < end && !audible; ++k) audible = g[k] > 0;
        i = end;
        if (p < until) ++next;
    }
    return audible;
}

void mix_raw(const MixPlan& plan, const AudioReader& reader, int64_t pos, int n, float* out) {
    std::fill(out, out + size_t(n) * 2, 0.f);
    auto seg = std::upper_bound(plan.segments.begin(), plan.segments.end(), pos,
                                [](int64_t p, const MixPlan::Seg& s) { return p < s.start + s.len; });
    for (; seg != plan.segments.end() && seg->start < pos + n; ++seg) {
        const int64_t from = std::max(pos, seg->start), to = std::min(pos + n, seg->start + seg->len);
        if (to <= from) continue;
        float* dst = out + (from - pos) * 2;
        const int count = int(to - from);
        const int64_t at = from - seg->start;  // inside the segment
        constexpr int kChunk = 256;
        float gain[kChunk];
        for (const auto& t : plan.tracks)
            for (int i = 0; i < count; i += kChunk) {
                const int m = std::min(kChunk, count - i);
                if (track_gain(t, seg->src + at + i, m, gain)) reader.read_add(t.index, seg->src + at + i, m, gain, dst + i * 2);
            }
        const int64_t fade = std::min<int64_t>(kSeamFade, seg->len / 2);
        if (fade <= 0) continue;
        for (int i = 0; i < count; ++i) {
            const int64_t a = at + i, left = seg->len - 1 - a;
            float g = 1.f;
            if (seg->fade_in && a < fade) g = (float(a) + 0.5f) / float(fade);
            if (seg->fade_out && left < fade) g *= (float(left) + 0.5f) / float(fade);
            if (g < 1.f) {
                g = smooth(g);
                dst[i * 2] *= g;
                dst[i * 2 + 1] *= g;
            }
        }
    }
}

void MixStream::fetch(const MixPlan& plan, const AudioReader& reader, int offset, int n) {
    float* m = mix_.data() + offset * 2;
    mix_raw(plan, reader, pos_ + offset, n, m);
    if (last_ && last_ != &plan) {
        float old[kBlock * 2];
        const int ramp = std::min(n, kSeamFade);
        mix_raw(*last_, reader, pos_ + offset, ramp, old);
        for (int i = 0; i < ramp * 2; ++i) m[i] = old[i] + (m[i] - old[i]) * smooth((float(i / 2) + 0.5f) / float(ramp));
    }
    last_ = &plan;
    for (int i = 0; i < n; ++i) {
        const float peak = std::max(std::abs(m[i * 2]), std::abs(m[i * 2 + 1]));
        need_[size_t(offset + i)] = peak > kCeiling ? kCeiling / peak : 1.f;
    }
}

void MixStream::render(const MixPlan& plan, const AudioReader& reader, float* out, int n) {
    if (!primed_) {
        fetch(plan, reader, 0, kLook);
        // Right after a seek there is no past to ramp down in: start at the needed level.
        release_ = *std::min_element(need_.begin(), need_.begin() + kLook);
        history_.fill(release_);
        sum_ = release_ * double(history_.size());
        primed_ = true;
    }
    static const double kRelease = 1.0 - std::exp(-1.0 / (0.1 * kAudioRate));  // 100 ms
    while (n > 0) {
        const int m = std::min(n, kBlock);
        fetch(plan, reader, kLook, m);
        for (int i = 0; i < m; ++i) {
            // Minimum over the look-ahead window, slow recovery, then a moving average as long as the
            // window: the gain is already down when the peak arrives and never jumps.
            const float low = *std::min_element(need_.begin() + i, need_.begin() + i + kLook + 1);
            release_ = std::min(double(low), release_ + (1.0 - release_) * kRelease);
            if (release_ > 0.999999) release_ = low;
            sum_ += release_ - history_[size_t(at_)];
            history_[size_t(at_)] = release_;
            at_ = (at_ + 1) % int(history_.size());
            const float g = float(std::min(1.0, sum_ / double(history_.size())));
            for (int c = 0; c < 2; ++c)  // the clamp only catches rounding errors
                out[i * 2 + c] = std::clamp(mix_[size_t(i * 2 + c)] * g, -kCeiling, kCeiling);
        }
        std::copy(mix_.begin() + m * 2, mix_.begin() + (m + kLook) * 2, mix_.begin());
        std::copy(need_.begin() + m, need_.begin() + m + kLook, need_.begin());
        pos_ += m;
        out += m * 2;
        n -= m;
    }
}

}  // namespace ps
