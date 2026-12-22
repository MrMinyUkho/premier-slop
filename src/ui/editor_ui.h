#pragma once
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
};

struct EditorActions {
    bool toggle_play = false, split = false, remove = false, undo = false, redo = false, exit = false;
    std::optional<int64_t> seek;                 // source time
    std::optional<size_t> select;
    struct EdgeDrag { size_t index; Edge edge; int64_t t; };
    std::optional<EdgeDrag> drag;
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
    float height() const { return 138.f * scale_; }
    EditorActions draw(const EditorView& in);
    bool dragging() const { return mode_ != Mode::None; }

private:
    void draw_timeline(const EditorView& in, EditorActions& out);
    void draw_buttons(const EditorView& in, EditorActions& out);
    void draw_export(const EditorView& in, EditorActions& out);

    enum class Mode { None, Pressed, Scrub, Edge, Pan };
    float scale_ = 1.f;
    Mode mode_ = Mode::None;
    std::optional<EditorActions::EdgeDrag> edge_;
    int64_t grab_offset_ = 0;
    float press_x_ = 0;
    double from_ = 0, length_ = 0;               // visible part, microseconds; length 0: everything
    int64_t last_cursor_ = -1;
};

std::string format_time_ms(int64_t us);          // 1:02.345

}  // namespace ps
