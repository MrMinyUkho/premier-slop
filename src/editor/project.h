#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ps {

// All times are microseconds. "Source" time starts at the beginning of the source file,
// "timeline" time is the position in the result, without the removed pieces.
struct Segment {
    int64_t src_in = 0, src_out = 0;  // kept piece [in, out)
    int64_t length() const { return src_out - src_in; }
    bool operator==(const Segment&) const = default;
};
using Segments = std::vector<Segment>;

struct AudioTrack {
    int stream_index = 0;
    bool mute = false, solo = false;
    float gain_db = 0.f;
    bool operator==(const AudioTrack&) const = default;
};

struct Project {
    std::string source_path;
    int64_t duration = 0;          // of the source
    Segments segments;             // ascending, never overlap, never empty
    std::vector<AudioTrack> tracks;
    bool operator==(const Project&) const = default;
};

int64_t timeline_length(const Segments& s);
// Positions outside of the timeline are clamped to the first / last kept moment.
int64_t timeline_to_source(const Segments& s, int64_t t);
// No value for removed places. The end of the last segment maps to the timeline length.
std::optional<int64_t> source_to_timeline(const Segments& s, int64_t t);
// Same, but a removed place maps to the start of the next kept piece (or to the end).
int64_t source_to_timeline_nearest(const Segments& s, int64_t t);
std::optional<size_t> segment_at(const Segments& s, int64_t source_t);

// Which moment to show during playback. The clock jitters by a millisecond or two; when the screen
// and the video run at nearly the same rate, that alone would repeat and skip frames at random.
// Near a border the next frame in order wins. [pts, end) is the frame on screen, `next_end` is the
// end of the one after it.
int64_t steady_time(int64_t t, int64_t pts, int64_t end, int64_t next_end);

// Edits return false and leave the project alone if there is nothing to do.
constexpr int64_t kMinSegment = 10'000;
bool split_at(Project& p, int64_t source_t);
bool remove_segment(Project& p, size_t index);      // the last remaining piece cannot be removed
bool cut_range(Project& p, int64_t from, int64_t to);  // removes [from, to) of the source
enum class Edge { In, Out };
// Moves one edge; it stops at the neighbouring segment, so removed material can be brought back.
bool move_edge(Project& p, size_t index, Edge edge, int64_t source_t);
bool is_edited(const Project& p);

// Undo and redo by whole snapshots: a project is tiny.
class History {
public:
    void reset(const Project& p) { states_ = {p}; at_ = 0; }
    void push(const Project& p);
    bool undo(Project& p);
    bool redo(Project& p);
    bool can_undo() const { return at_ > 0; }
    bool can_redo() const { return at_ + 1 < states_.size(); }

private:
    std::vector<Project> states_;
    size_t at_ = 0;
};

}  // namespace ps
