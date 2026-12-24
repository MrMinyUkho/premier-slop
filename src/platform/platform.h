#pragma once
#include <functional>
#include <memory>
#include <string>

// Everything OS-specific lives behind this header. All strings are UTF-8.
namespace ps::platform {

double process_age_ms();       // time since the OS created the process
std::string exe_path();
std::string data_dir();        // settings and logs; PREMIER_SLOP_DATA_DIR overrides it
uint64_t available_memory();   // free RAM, bytes
std::string gpu_id();          // video cards with driver versions
// Fails if the target exists.
bool rename_no_replace(const std::string& from, const std::string& to);
void show_in_folder(const std::string& path);
std::string absolute_path(const std::string& path);
std::string ui_font_path();
std::string icon_font_path();

// File name order used by the system file manager (clip2 before clip10).
int compare_names(const std::string& a, const std::string& b);

void* load_library(const std::string& path, std::string& error);
void* library_symbol(void* library, const char* name);

// An OpenGL 3.3 core context on an existing window. SDL can only create a window and load the graphics
// driver together; made separately, the window is on screen while the driver is still loading.
class GlContext {
public:
    // Becomes current in the calling thread. The window must outlive the context.
    static std::unique_ptr<GlContext> create(void* native_window, std::string& error);
    ~GlContext();
    static GlContext* current();  // of the calling thread
    static void* proc_address(const char* name);
    bool make_current();
    void release();               // no context is current in this thread any more
    bool set_vsync(bool on);
    void swap();

private:
    GlContext() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Opens the default audio device and a video decoding device in the background while the window is
// being created, and holds them while the program runs. libmpv opens its own ones for every file,
// one after another; with the drivers already awake this is several times faster.
// The OpenGL driver is loaded here too: this is the longest part of the start.
// Create it before anything else touches the graphics drivers.
class WarmUp {
public:
    WarmUp();
    ~WarmUp();
    void first_frame_shown();  // the time for work that would only delay the first frame

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The first process owns the channel; later ones hand their file over to it.
class SingleInstance {
public:
    SingleInstance();
    ~SingleInstance();
    // True if this process is the first one. `on_open` is then called from a background thread.
    bool claim(std::function<void(std::string)> on_open);
    // Sends a path (may be empty: just raise the window) to the first process.
    bool forward(const std::string& path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Adds the program to "Open with" and to Windows default app settings (HKCU only).
// The user still picks the default program in Windows settings.
bool register_associations(std::string& error);
bool unregister_associations(std::string& error);
void open_default_apps_settings();

}  // namespace ps::platform
