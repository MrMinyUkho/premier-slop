#pragma once
#include <string>
#include <vector>

struct SDL_Window;
struct SDL_GLContextState;
struct AVFrame;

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
    // Editor: the uploaded frame, or the last frame of the viewer until there is one, fitted into
    // `area` (pixels, top left origin). `viewer_aspect` is the shape of the viewer's video.
    struct Rect { float x = 0, y = 0, w = 0, h = 0; };
    void begin_editor_frame(int w, int h, const Rect& area, double viewer_aspect);
    bool upload(const AVFrame& frame, int rotation);  // degrees clockwise: 0, 90, 180, 270
    void drop_picture() { has_picture_ = false; }
    void swap();
    void clear_video() { has_video_ = false; }
    void set_has_video() { has_video_ = true; }
    bool has_video() const { return has_video_; }
    std::vector<unsigned char> read_window(int w, int h);  // RGBA, top row first

private:
    void clear(int w, int h);
    bool make_programs();
    bool make_picture(int w, int h);

    unsigned to_linear_ = 0, to_screen_ = 0, vao_ = 0, picture_fbo_ = 0, picture_ = 0;
    unsigned planes_[3] = {};
    struct PlaneSize { int w = 0, h = 0, format = 0; } plane_size_[3];
    int picture_w_ = 0, picture_h_ = 0, rotation_ = 0;
    double picture_aspect_ = 1;
    bool has_picture_ = false;

    SDL_Window* window_ = nullptr;
    SDL_GLContextState* context_ = nullptr;
    Target target_;
    unsigned texture_ = 0;
    bool has_video_ = false;
};

}  // namespace ps
