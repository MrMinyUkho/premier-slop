#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/settings.h"
#include "editor/project.h"

namespace ps {

// What the export panel offers. Renderers that do not work here are shown, but cannot be chosen.
struct ExportChoices {
    struct Renderer { std::string id, label; bool works = false; };
    struct Codec { std::string id, label; std::vector<Renderer> renderers; };
    std::vector<Codec> codecs;                   // empty while the encoders are being checked
};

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
    const ExportChoices& choices;
    const ExportSettings& settings;
    const ExportView& exporting;
    std::vector<std::string> track_names = {};
    // Highest sample of a track between two moments of the source, 0..1 or more.
    std::function<float(size_t track, int64_t from, int64_t to)> peak = {};
    struct Picture { float x = 0, y = 0, w = 0, h = 0; };
    Picture picture = {};                        // where the video frame is on screen; empty: nowhere
    int64_t frame_pts = 0, frame_end = 0;        // the frame that is shown, source time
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
    std::optional<std::vector<Mask>> masks;      // all of them after a change
    bool commit_masks = false;                   // like commit_track
    bool pause = false;
    bool drop = false;                           // the edge was released
    bool start_export = false, cancel_export = false, show_file = false, close_export = false;
    std::optional<ExportSettings> settings;      // of the export, after a change
};

// Timeline and buttons under the video. The axis is source time: removed pieces stay visible
// in their places and can be brought back by moving the edges.
class EditorUi {
public:
    void set_scale(float scale) { scale_ = scale; }
    void reset();                                // new file: show it whole
    // Buttons, timeline, one row per mask and one lane per audio track.
    float height(size_t tracks, float window_height, size_t masks = 0) const {
        return 138.f * scale_ + lane_height(tracks, window_height) * float(tracks) + mask_height(masks, window_height) * float(masks);
    }
    float height(const Project& p, float window_height) const { return height(p.tracks.size(), window_height, p.masks.size()); }
    // Keys on the active track (the one clicked last), for the keyboard. Nothing if there is no change.
    std::optional<EditorActions::TrackEdit> add_key(const Project& p, int64_t cursor);
    std::optional<EditorActions::TrackEdit> delete_key(const Project& p);
    // Hiding a part of the picture: the next drag over the video draws it.
    void set_drawing(bool on) { drawing_ = on; }
    bool drawing() const { return drawing_; }
    // K: a key on the selected mask at the shown frame. Nothing if no mask is selected.
    bool mask_selected(const Project& p) const { return mask_ && *mask_ < p.masks.size(); }
    std::optional<std::vector<Mask>> add_mask_key(const Project& p, int64_t pts, int64_t end);
    // Delete: the selected key of a mask or the whole mask, if that was clicked last.
    std::optional<std::vector<Mask>> delete_mask(const Project& p);
    EditorActions draw(const EditorView& in);
    // Esc: true if the export panel was open.
    bool close_panel() { return std::exchange(panel_open_, false); }
    bool dragging() const { return mode_ != Mode::None || lane_mode_ != Mode::None || row_mode_ != RowMode::None || video_mode_ != VideoMode::None; }

private:
    void draw_timeline(const EditorView& in, EditorActions& out);
    void draw_video(const EditorView& in, EditorActions& out);
    void draw_mask_rows(const EditorView& in, EditorActions& out);
    void draw_mask_menu(const EditorView& in, EditorActions& out, size_t i);
    float mask_height(size_t masks, float window_height) const;
    void select_mask(std::optional<size_t> i);
    void draw_lanes(const EditorView& in, EditorActions& out);
    void draw_track_header(const EditorView& in, EditorActions& out, size_t i, float width, float height);
    float lane_height(size_t tracks, float window_height) const;
    float to_x(int64_t t) const { return view_x_ + float((double(t) - from_) / length_ * view_w_); }
    int64_t to_t(float x, int64_t duration) const;
    void draw_buttons(const EditorView& in, EditorActions& out);
    void draw_export(const EditorView& in, EditorActions& out);
    void draw_export_panel(const EditorView& in, EditorActions& out);
    bool panel_open_ = false;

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
    // Masks: src/ui/mask_ui.cpp
    enum class RowMode { None, Scrub, In, Out, Key, Pan };
    enum class VideoMode { None, Draw, Move };
    bool drawing_ = false;
    std::optional<size_t> mask_, mask_key_;      // selected mask and its key
    bool mask_focus_ = false;                    // Delete belongs to the mask, not to the piece of video
    RowMode row_mode_ = RowMode::None;
    size_t row_ = 0;
    bool mask_moved_ = false;
    VideoMode video_mode_ = VideoMode::None;
    int handle_ = 0;                             // edges that move: 1 left, 2 right, 4 top, 8 bottom; 0: all
    float video_x_ = 0, video_y_ = 0;            // where the button was pressed
    RectKey pressed_rect_;

    std::optional<size_t> reset_gain_;           // double click on a slider, until the button is released
};

// Place of a level in a lane, 0 bottom .. 1 top: a fader curve, fine near 0 dB.
float level_to_height(float db);
float height_to_level(float h);
std::string format_time_ms(int64_t us);          // 1:02.345

}  // namespace ps
