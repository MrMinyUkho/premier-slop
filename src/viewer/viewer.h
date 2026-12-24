#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/settings.h"
#include "app/util.h"
#include "render/renderer.h"

struct mpv_handle;
struct mpv_render_context;
struct mpv_event;

namespace ps {

struct AudioTrackInfo {
    int64_t id = 0;
    std::string label;
    bool mix = false;       // the sum of the other tracks
};

struct ViewerState {
    std::string path;
    bool loading = false;   // open() was called, the file is not ready yet
    bool loaded = false;
    bool has_video = false;
    bool paused = false;
    bool eof = false;
    double time = 0, duration = 0;
    double width = 0, height = 0;   // display size of the video
    std::vector<AudioTrackInfo> audio;
    int64_t audio_id = 0;   // 0: all tracks are mixed
    std::string error;      // text for the user; error_serial changes with every new error
    uint64_t error_serial = 0;
};

// Playback through libmpv. mpv events are handled on a separate thread, and every command
// is asynchronous, so the main thread never waits for the player core.
class Viewer {
public:
    // `wake` is called from arbitrary threads when the main loop has something to do.
    explicit Viewer(std::function<void()> wake) : wake_(std::move(wake)) {}
    ~Viewer();

    // Any thread, no OpenGL needed. `extra` are mpv options from the command line, for experiments;
    // the name "renderer" selects gpu or gpu-next.
    using MpvOptions = std::vector<std::pair<std::string, std::string>>;
    bool start(float volume, const MpvOptions& extra, std::string& error);
    bool init_render(std::string& error);       // main thread, OpenGL context is current
    void stop();                                // main thread, OpenGL context is current

    void open(const std::string& path);
    void set_paused(bool paused);
    void seek_to(double seconds, bool exact);
    void seek_by(double seconds);
    void step_frame(int direction);
    void set_speed(double speed);
    void set_volume(float volume);
    void set_repeat(Repeat repeat);             // Folder: the end does not pause, the caller opens the next file
    void set_audio(int64_t id);                 // 0: mix all tracks

    ViewerState state();
    // What changed since the last call. `important` is false for plain playback progress.
    bool take_changes(bool& important);

    bool poll_frame();                          // true if a new video frame is waiting
    // Draws the waiting frame, or with `redraw` the current one again. False if there is none.
    bool render(const Renderer::Target& target, bool redraw);
    void skip_frame();
    void report_swap();

    bool first_frame_shown() const { return !first_frame_pending_.load(); }

private:
    void run_events();
    void handle(const mpv_event& e);
    void on_preloaded();
    void on_property(const mpv_event& e);
    void changed(bool important);
    void fail(const std::string& text);
    bool command(std::initializer_list<const char*> args);
    void set(const char* name, const std::string& value);
    std::vector<AudioTrackInfo> read_audio_tracks();

    std::function<void()> wake_;
    mpv_handle* mpv_ = nullptr;
    mpv_render_context* render_ = nullptr;
    std::string renderer_;
    std::thread events_;
    std::atomic<bool> stop_{false};

    std::mutex m_;                 // guards state_ and render_ready_
    std::condition_variable cv_;
    ViewerState state_;
    bool render_ready_ = false;

    std::atomic<bool> dirty_{false}, important_{false};

    // Timers for AGENTS.md section 10.
    std::atomic<Clock::rep> opened_at_{0};
    std::atomic<bool> first_frame_pending_{false};
    std::atomic<bool> loaded_{false};
};

}  // namespace ps
