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

enum class Interp { Hold, Linear };
constexpr float kMinDb = -60.f, kMaxDb = 20.f;   // kMinDb is silence
struct GainKey {
    int64_t t = 0;                               // source time
    float db = 0.f;
    Interp interp = Interp::Linear;              // until the next key
    bool operator==(const GainKey&) const = default;
};
using GainKeys = std::vector<GainKey>;           // ascending by time, times are unique

// The envelope is interpolated in dB; before the first and after the last key it stays constant.
float envelope_db(const GainKeys& keys, int64_t t);
// Adds a key or replaces the one at the same place. Returns its index.
size_t set_key(GainKeys& keys, const GainKey& key);
// The key stays between its neighbours, inside [0, duration] and inside the range of levels.
void move_key(GainKeys& keys, size_t index, int64_t t, float db, int64_t duration);

struct AudioTrack {
    int stream_index = 0;
    bool mute = false, solo = false;
    float gain_db = 0.f;                         // of the whole track
    GainKeys keys;
    bool operator==(const AudioTrack&) const = default;
};

// Hides a part of the picture. The rectangle is relative to the picture as the viewer sees it (after
// the rotation of a phone video), 0..1. With one key it stays in place, with more it moves.
enum class MaskType { Fill, Blur, Pixelate };
struct RectKey {
    int64_t t = 0;                               // source time
    float x = 0, y = 0, w = 0, h = 0;
    Interp interp = Interp::Linear;              // until the next key
    bool operator==(const RectKey&) const = default;
};
struct Mask {
    int64_t t_in = 0, t_out = 0;                 // [in, out), source time
    MaskType type = MaskType::Fill;
    float strength = 0.5f;                       // of blur and pixels, 0..1
    std::vector<RectKey> keys;                   // ascending by time, at least one
    bool operator==(const Mask&) const = default;
};
RectKey mask_rect(const Mask& m, int64_t t);
// Adds a key or changes the place of the one that is there already. Returns its index.
size_t set_rect_key(Mask& m, const RectKey& key);
void move_rect_key(Mask& m, size_t index, int64_t t, int64_t duration);
// The user moved the rectangle while the frame `rect.t` was on screen.
void place_mask(Mask& m, const RectKey& rect);

// What has to be hidden on one frame. Used by the preview and by the export.
struct MaskShape {
    MaskType type;
    float strength, x, y, w, h;
    bool operator==(const MaskShape&) const = default;
};
// A frame shown during [pts, end) is covered if any part of that time is inside of the mask.
std::vector<MaskShape> active_masks(const std::vector<Mask>& masks, int64_t pts, int64_t end);
// The same rectangle in pixels of the stored (not rotated) picture: [x0, x1) x [y0, y1). Grows to even
// pixels, because a colour sample is shared by 2x2 of them.
struct PixelRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
    bool operator==(const PixelRect&) const = default;
};
PixelRect mask_pixels(const MaskShape& m, int width, int height, int rotation);

struct Project {
    std::string source_path;
    int64_t duration = 0;          // of the source
    Segments segments;             // ascending, never overlap, never empty
    std::vector<AudioTrack> tracks;
    std::vector<Mask> masks;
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
// True if the picture is the whole source: nothing is removed or hidden, splits do not count.
bool keeps_whole_video(const Project& p);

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
