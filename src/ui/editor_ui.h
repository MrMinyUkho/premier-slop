#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/project.h"

namespace ps {

struct EncoderChoice { std::string name, label; };

struct ExportView {
    enum class State { None, Running, Done, Failed } state = State::None;
    double progress = 0;
    std::string encoder;     // label of the one in use
    std::string note;
    std::string text;        // file name after Done, message after Failed
};

struct EditorView {
    const Project& project;
    bool ready;
    int64_t cursor;          // source time
    bool playing, can_undo, can_redo;
    std::optional<size_t> selected;
    const std::vector<EncoderChoice>& encoders;  // working ones; empty while they are being checked
    std::string encoder;     // from the settings, "auto" or a name
    int quality;             // 0 high, 1 medium, 2 small
    const ExportView& exporting;
    std::vector<std::string> track_names = {};
    // Highest sample of a track between two moments of the source, 0..1 or more.
    std::function<float(size_t track, int64_t from, int64_t to)> peak = {};
};

struct EditorActions {
    bool toggle_play = false, split = false, remove = false, undo = false, redo = false, exit = false;
    std::optional<int64_t> seek;                 // source time
    std::optional<size_t> select;
    struct EdgeDrag { size_t index; Edge edge; int64_t t; };
    std::optional<EdgeDrag> drag;
    struct TrackEdit { size_t index; AudioTrack track; };
    std::optional<TrackEdit> track;              // new settings of one track
    bool commit_track = false;                   // the change is finished: one undo step
    bool drop = false;                           // the edge was released
    bool start_export = false, cancel_export = false, show_file = false, close_export = false;
    std::optional<std::string> encoder;
    std::optional<int> quality;
};

// Timeline and buttons under the video. The axis is source time: removed pieces stay visible
// in their places and can be brought back by moving the edges.
class EditorUi {
public:
    void set_scale(float scale) { scale_ = scale; }
    void reset();                                // new file: show it whole
    // Buttons, timeline and one lane per audio track.
    float height(size_t tracks, float window_height) const {
        return 138.f * scale_ + lane_height(tracks, window_height) * float(tracks);
    }
    // Keys on the active track (the one clicked last), for the keyboard. Nothing if there is no change.
    std::optional<EditorActions::TrackEdit> add_key(const Project& p, int64_t cursor);
    std::optional<EditorActions::TrackEdit> delete_key(const Project& p);
    void clear_key() { key_.reset(); }
    EditorActions draw(const EditorView& in);
    bool dragging() const { return mode_ != Mode::None || lane_mode_ != Mode::None; }

private:
    void draw_timeline(const EditorView& in, EditorActions& out);
    void draw_lanes(const EditorView& in, EditorActions& out);
    void draw_track_header(const EditorView& in, EditorActions& out, size_t i, float width, float height);
    float lane_height(size_t tracks, float window_height) const;
    float to_x(int64_t t) const { return view_x_ + float((double(t) - from_) / length_ * view_w_); }
    int64_t to_t(float x, int64_t duration) const;
    void draw_buttons(const EditorView& in, EditorActions& out);
    void draw_export(const EditorView& in, EditorActions& out);

    enum class Mode { None, Pressed, Scrub, Edge, Pan, Key };
    float scale_ = 1.f;
    Mode mode_ = Mode::None;
    std::optional<EditorActions::EdgeDrag> edge_;
    int64_t grab_offset_ = 0;
    float press_x_ = 0;
    double from_ = 0, length_ = 0;               // visible part, microseconds; length 0: everything
    int64_t last_cursor_ = -1;
    float view_x_ = 0, view_w_ = 1;              // the time axis on screen

    struct KeyRef { size_t track, index; };
    std::optional<KeyRef> key_;                  // selected key
    size_t active_track_ = 0;
    Mode lane_mode_ = Mode::None;
    size_t lane_ = 0;                            // where the mouse was pressed
    bool key_moved_ = false;
    std::optional<size_t> reset_gain_;           // double click on a slider, until the button is released
};

// Place of a level in a lane, 0 bottom .. 1 top: a fader curve, fine near 0 dB.
float level_to_height(float db);
float height_to_level(float h);
std::string format_time_ms(int64_t us);          // 1:02.345

}  // namespace ps
