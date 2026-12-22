#include "editor/project.h"

#include <algorithm>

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
    return p.segments.size() != 1 || p.segments[0] != Segment{0, p.duration};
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
