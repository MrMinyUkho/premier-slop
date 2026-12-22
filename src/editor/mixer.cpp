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
        if (it == streams.end() || t.mute || (any_solo && !t.solo) || t.gain_db <= -60.f) continue;
        plan.tracks.push_back({int(it - streams.begin()), std::pow(10.f, std::min(t.gain_db, 20.f) / 20.f)});
    }
    return plan;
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
        for (const auto& t : plan.tracks) reader.read_add(t.index, seg->src + at, count, t.gain, dst);
        const int64_t fade = std::min<int64_t>(kSeamFade, seg->len / 2);
        if (fade <= 0) continue;
        for (int i = 0; i < count; ++i) {
            const int64_t a = at + i, left = seg->len - 1 - a;
            float g = 1.f;
            if (seg->fade_in && a < fade) g = (float(a) + 0.5f) / float(fade);
            if (seg->fade_out && left < fade) g *= (float(left) + 0.5f) / float(fade);
            if (g < 1.f) {
                g = g * g * (3 - 2 * g);
                dst[i * 2] *= g;
                dst[i * 2 + 1] *= g;
            }
        }
    }
}

void MixStream::fetch(const MixPlan& plan, const AudioReader& reader, int offset, int n) {
    float* m = mix_.data() + offset * 2;
    mix_raw(plan, reader, pos_ + offset, n, m);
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
