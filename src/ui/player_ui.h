#pragma once
#include <optional>
#include <string>

#include "app/settings.h"
#include "app/util.h"
#include "viewer/viewer.h"

namespace ps {

// What the user did with the mouse during one UI frame.
struct UiActions {
    bool toggle_pause = false, previous = false, next = false, fullscreen = false, open = false;
    std::optional<double> seek_fast, seek_exact;  // while dragging / on release
    std::optional<float> volume;
    std::optional<double> speed;
    std::optional<int64_t> audio;
    std::optional<Repeat> repeat;
    std::optional<bool> shuffle;
};

struct UiInput {
    const ViewerState& state;
    float volume;
    double speed;
    bool fullscreen;
    bool has_file;
    Repeat repeat = Repeat::Off;
    bool shuffle = false;
};

class PlayerUi {
public:
    void load_fonts();
    void set_scale(float scale);

    void poke();                         // show the panel for a while
    void hide();
    void toast(std::string text, bool is_error = false);

    // Builds the UI inside an ImGui frame.
    UiActions draw(const UiInput& in);
    void draw_messages();                // only the toast, for the editor
    // True if there is something to draw besides the video.
    bool visible() const;
    bool dragging() const { return dragging_; }  // the seek bar
    // Milliseconds until the picture changes by itself, or -1.
    int next_change_ms() const;

private:
    void draw_panel(const UiInput& in, UiActions& out);
    void draw_seek_bar(const UiInput& in, UiActions& out, float width);
    void draw_toast();

    float scale_ = 1.f;
    bool icons_ = false;
    bool held_ = false;                  // the mouse is over the panel or a menu is open
    Clock::time_point show_until_{};
    std::string toast_;
    bool toast_error_ = false;
    Clock::time_point toast_until_{};
    bool dragging_ = false;
    double drag_time_ = 0;
    Clock::time_point drag_released_{};
};

inline Repeat next_repeat(Repeat r) { return Repeat((int(r) + 1) % 3); }
std::string format_time(double seconds, bool with_hours);

}  // namespace ps
