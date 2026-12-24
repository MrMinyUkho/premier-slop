#pragma once
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "app/bench.h"
#include "app/editor_mode.h"
#include "app/settings.h"
#include "platform/platform.h"
#include "render/renderer.h"
#include "ui/player_ui.h"
#include "viewer/folder_list.h"
#include "viewer/viewer.h"

struct SDL_Window;
union SDL_Event;

namespace ps {

struct Options {
    std::string file;
    bool bench = false;
    bool no_warm_up = false;   // for comparison in measurements
    Viewer::MpvOptions mpv;    // --mpv name=value, may be repeated
    bool edit = false;         // --edit: open the editor right after the first frame
    std::string shot;          // --shot out.png: save the window shortly after the first frame and quit
};

class App {
public:
    App(Options options, Settings settings, platform::WarmUp* warm_up);  // warm_up may be null
    ~App();
    int run();
    // Must run before anything can call post_open().
    static void register_events();
    // Called from the single-instance thread.
    static void post_open(const std::string& path);

private:
    bool init(std::string& error);
    void open(const std::string& path);
    bool open_neighbour(int step);
    void repeat_folder();      // opens the next file at the end of this one
    void set_repeat(Repeat repeat);
    void set_shuffle(bool on);
    void show_open_dialog();
    void handle_event(const SDL_Event& e);
    void handle_key(const SDL_Event& e);
    void apply(const UiActions& a);
    void show_editor_message();
    void enter_editor();
    void leave_editor();
    bool confirm_quit();
    void toggle_pause();
    void toggle_fullscreen();
    void change_speed(int direction);
    void set_speed(double speed);
    void set_volume(float volume);
    void update_title();
    bool frame();              // returns true if a new video frame was shown
    void save_shot();
    int wait_timeout() const;

    Options options_;
    Settings settings_;
    std::string settings_path_;
    SDL_Window* window_ = nullptr;
    platform::WarmUp* warm_up_;
    Renderer renderer_;
    PlayerUi ui_;
    Viewer viewer_;
    FolderScanner folder_;
    std::unique_ptr<Bench> bench_;
    EditorMode editor_;

    ViewerState state_;
    std::vector<std::string> files_;
    std::string current_;
    std::vector<std::string> shuffled_;  // files_ in random order, only for shuffle
    std::mt19937 random_{std::random_device{}()};
    bool opened_by_repeat_ = false;      // such a file is skipped if it is broken
    size_t broken_in_row_ = 0;
    int pending_step_ = 0;     // PgUp/PgDn pressed before the folder list was ready
    bool files_ready_ = false;
    double speed_ = 1.0;
    uint64_t seen_error_ = 0;
    int redraw_ = 3;           // UI frames still to draw; ImGui needs a few to settle
    int width_ = 0, height_ = 0;
    bool running_ = true;
    bool imgui_ready_ = false;
    bool in_frame_ = false;
    int frames_shown_ = 0;
};

}  // namespace ps
