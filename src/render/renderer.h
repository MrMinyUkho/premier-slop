#pragma once
#include <string>
#include <vector>

struct SDL_Window;
struct SDL_GLContextState;

namespace ps {

// The only place with OpenGL calls, apart from the ImGui backend and libmpv itself.
class Renderer {
public:
    struct Target { int fbo = 0, w = 0, h = 0, internal_format = 0; };

    bool init(SDL_Window* window, std::string& error);
    void shutdown();
    static void* proc_address(void* ctx, const char* name);  // signature required by mpv

    // Offscreen target for the video, recreated when the size changes.
    const Target& video_target(int w, int h);
    void begin_frame(int w, int h);  // clears the window and draws the last video frame, if any
    void swap();
    void clear_video() { has_video_ = false; }
    void set_has_video() { has_video_ = true; }
    bool has_video() const { return has_video_; }
    std::vector<unsigned char> read_window(int w, int h);  // RGBA, top row first

private:
    SDL_Window* window_ = nullptr;
    SDL_GLContextState* context_ = nullptr;
    Target target_;
    unsigned texture_ = 0;
    bool has_video_ = false;
};

}  // namespace ps
