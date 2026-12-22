#include "editor/project.h"

#include <algorithm>
#include <cmath>

namespace ps {

int64_t timeline_length(const Segments& s) {
    int64_t n = 0;
    for (const Segment& g : s) n += g.length();
    return n;
}

int64_t timeline_to_source(const Segments& s, int64_t t) {
    if (s.empty()) return 0;
    if (t < 0) return s.front().src_in;
    for (const Segment& g : s) {
        if (t < g.length()) return g.src_in + t;
        t -= g.length();
    }
    return s.back().src_out;
}

std::optional<int64_t> source_to_timeline(const Segments& s, int64_t t) {
    int64_t start = 0;
    for (const Segment& g : s) {
        if (t < g.src_in) return {};
        if (t < g.src_out) return start + t - g.src_in;
        start += g.length();
    }
    if (!s.empty() && t == s.back().src_out) return start;
    return {};
}

int64_t source_to_timeline_nearest(const Segments& s, int64_t t) {
    int64_t start = 0;
    for (const Segment& g : s) {
        if (t < g.src_in) return start;
        if (t < g.src_out) return start + t - g.src_in;
        start += g.length();
    }
    return start;
}

std::optional<size_t> segment_at(const Segments& s, int64_t t) {
    for (size_t i = 0; i < s.size(); ++i)
        if (t >= s[i].src_in && t < s[i].src_out) return i;
    return {};
}

int64_t steady_time(int64_t t, int64_t pts, int64_t end, int64_t next_end) {
    const int64_t slack = std::min<int64_t>(5000, (end - pts) * 35 / 100);
    if (t >= pts && t < end) return end - t < slack ? end : t;
    if (t >= next_end && t - next_end < slack) return end;
    if (t < pts && pts - t < 2 * slack) return pts;  // shown a little early: never go back
    return t;
}

bool split_at(Project& p, int64_t t) {
    const auto i = segment_at(p.segments, t);
    if (!i) return false;
    const Segment g = p.segments[*i];
    if (t - g.src_in < kMinSegment || g.src_out - t < kMinSegment) return false;
    p.segments[*i].src_out = t;
    p.segments.insert(p.segments.begin() + ptrdiff_t(*i) + 1, Segment{t, g.src_out});
    return true;
}

bool remove_segment(Project& p, size_t index) {
    if (index >= p.segments.size() || p.segments.size() < 2) return false;
    p.segments.erase(p.segments.begin() + ptrdiff_t(index));
    return true;
}

bool cut_range(Project& p, int64_t from, int64_t to) {
    if (to <= from) return false;
    Segments out;
    for (const Segment& g : p.segments) {
        if (g.src_out <= from || g.src_in >= to) {
            out.push_back(g);
            continue;
        }
        if (from - g.src_in >= kMinSegment) out.push_back({g.src_in, from});
        if (g.src_out - to >= kMinSegment) out.push_back({to, g.src_out});
    }
    if (out.empty() || out == p.segments) return false;
    p.segments = std::move(out);
    return true;
}

bool move_edge(Project& p, size_t i, Edge edge, int64_t t) {
    if (i >= p.segments.size()) return false;
    Segment g = p.segments[i];
    if (edge == Edge::In) {
        const int64_t lo = i ? p.segments[i - 1].src_out : 0;
        g.src_in = std::clamp(t, lo, std::max(lo, g.src_out - kMinSegment));
    } else {
        const int64_t hi = i + 1 < p.segments.size() ? p.segments[i + 1].src_in : p.duration;
        g.src_out = std::clamp(t, std::min(hi, g.src_in + kMinSegment), hi);
    }
    if (g == p.segments[i]) return false;
    p.segments[i] = g;
    return true;
}

bool is_edited(const Project& p) {
    return !p.masks.empty() || p.segments.size() != 1 || p.segments[0] != Segment{0, p.duration};
}

bool keeps_whole_video(const Project& p) {
    if (!p.masks.empty()) return false;
    int64_t t = 0;
    for (const Segment& s : p.segments) {
        if (s.src_in != t) return false;
        t = s.src_out;
    }
    return t == p.duration;
}

// ---------------------------------------------------------------- volume

float envelope_db(const GainKeys& keys, int64_t t) {
    if (keys.empty()) return 0.f;
    const auto next = std::upper_bound(keys.begin(), keys.end(), t, [](int64_t v, const GainKey& k) { return v < k.t; });
    if (next == keys.begin()) return next->db;
    const GainKey& k = *std::prev(next);
    if (next == keys.end() || k.interp == Interp::Hold) return k.db;
    return k.db + (next->db - k.db) * float(double(t - k.t) / double(next->t - k.t));
}

namespace { constexpr int64_t kKeyGap = 1000; }

size_t set_key(GainKeys& keys, const GainKey& key) {
    auto it = std::lower_bound(keys.begin(), keys.end(), key.t - kKeyGap + 1, [](const GainKey& k, int64_t v) { return k.t < v; });
    if (it != keys.end() && it->t < key.t + kKeyGap) {
        it->db = key.db;
        it->interp = key.interp;
    } else {
        it = keys.insert(it, key);
    }
    it->db = std::clamp(it->db, kMinDb, kMaxDb);
    return size_t(it - keys.begin());
}

void move_key(GainKeys& keys, size_t i, int64_t t, float db, int64_t duration) {
    if (i >= keys.size()) return;
    const int64_t lo = i ? keys[i - 1].t + kKeyGap : 0;
    const int64_t hi = i + 1 < keys.size() ? keys[i + 1].t - kKeyGap : duration;
    keys[i].t = std::clamp(t, lo, std::max(lo, hi));
    keys[i].db = std::clamp(db, kMinDb, kMaxDb);
}

// ---------------------------------------------------------------- masks

RectKey mask_rect(const Mask& m, int64_t t) {
    RectKey r;
    if (!m.keys.empty()) {
        const auto next = std::upper_bound(m.keys.begin(), m.keys.end(), t, [](int64_t v, const RectKey& k) { return v < k.t; });
        r = next == m.keys.begin() ? *next : *std::prev(next);
        if (next != m.keys.begin() && next != m.keys.end() && r.interp == Interp::Linear) {
            const float k = float(double(t - r.t) / double(next->t - r.t));
            r.x += (next->x - r.x) * k;
            r.y += (next->y - r.y) * k;
            r.w += (next->w - r.w) * k;
            r.h += (next->h - r.h) * k;
        }
    }
    r.t = t;
    return r;
}

size_t set_rect_key(Mask& m, const RectKey& key) {
    auto it = std::lower_bound(m.keys.begin(), m.keys.end(), key.t - kKeyGap + 1, [](const RectKey& k, int64_t v) { return k.t < v; });
    if (it != m.keys.end() && it->t < key.t + kKeyGap) {
        const RectKey old = *it;
        *it = key;
        it->t = old.t;
        it->interp = old.interp;
    } else {
        const Interp interp = it == m.keys.begin() ? Interp::Linear : std::prev(it)->interp;
        it = m.keys.insert(it, key);
        it->interp = interp;
    }
    return size_t(it - m.keys.begin());
}

void move_rect_key(Mask& m, size_t i, int64_t t, int64_t duration) {
    if (i >= m.keys.size()) return;
    const int64_t lo = i ? m.keys[i - 1].t + kKeyGap : 0;
    const int64_t hi = i + 1 < m.keys.size() ? m.keys[i + 1].t - kKeyGap : duration;
    m.keys[i].t = std::clamp(t, lo, std::max(lo, hi));
}

void place_mask(Mask& m, const RectKey& rect) {
    if (m.keys.size() == 1) {
        const RectKey old = m.keys[0];
        m.keys[0] = rect;
        m.keys[0].t = old.t;
        m.keys[0].interp = old.interp;
    } else {
        set_rect_key(m, rect);
    }
}

std::vector<MaskShape> active_masks(const std::vector<Mask>& masks, int64_t pts, int64_t end) {
    std::vector<MaskShape> out;
    for (const Mask& m : masks) {
        if (pts >= m.t_out || end <= m.t_in) continue;
        const RectKey r = mask_rect(m, pts);
        out.push_back({m.type, m.strength, r.x, r.y, r.w, r.h});
    }
    return out;
}

PixelRect mask_pixels(const MaskShape& m, int width, int height, int rotation) {
    double x0 = m.x, y0 = m.y, x1 = double(m.x) + m.w, y1 = double(m.y) + m.h;
    switch (rotation) {
        case 90: { const double a = 1 - x1, b = 1 - x0; x0 = y0; x1 = y1; y0 = a; y1 = b; break; }
        case 180: { const double a = 1 - x1, b = 1 - y1; x1 = 1 - x0; y1 = 1 - y0; x0 = a; y0 = b; break; }
        case 270: { const double a = 1 - y1, b = 1 - y0; y0 = x0; y1 = x1; x0 = a; x1 = b; break; }
        default: break;
    }
    auto low = [](double v, int size) { return std::clamp(int(std::floor(v * size / 2)) * 2, 0, size); };
    auto high = [](double v, int size) { return std::clamp(int(std::ceil(v * size / 2)) * 2, 0, size); };
    return {low(x0, width), low(y0, height), high(x1, width), high(y1, height)};
}

void History::push(const Project& p) {
    if (!states_.empty() && states_[at_] == p) return;
    states_.resize(std::min(states_.size(), at_ + 1));
    states_.push_back(p);
    constexpr size_t kMax = 1000;
    if (states_.size() > kMax) states_.erase(states_.begin());
    at_ = states_.size() - 1;
}
bool History::undo(Project& p) {
    if (!can_undo()) return false;
    p = states_[--at_];
    return true;
}
bool History::redo(Project& p) {
    if (!can_redo()) return false;
    p = states_[++at_];
    return true;
}

}  // namespace ps
