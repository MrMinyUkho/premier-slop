#include "render/renderer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

#include "app/log.h"
#include "editor/ffmpeg.h"
#include "render/gl.h"

namespace ps {
void* Renderer::proc_address(void*, const char* name) {
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

bool Renderer::init(SDL_Window* window, std::string& error) {
    window_ = window;
    context_ = SDL_GL_CreateContext(window);
    if (!context_) {
        error = SDL_GetError();
        return false;
    }
    if (!load_gl_window()) {
        error = "OpenGL 3.3 functions are missing";
        return false;
    }
    if (!SDL_GL_SetSwapInterval(1)) log::warn("vsync is not available: {}", SDL_GetError());
    log::info("OpenGL {} / {}", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
              reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    return true;
}

void Renderer::shutdown() {
    if (!context_) return;
    if (target_.fbo) {
        const GLuint fbo = GLuint(target_.fbo);
        gl.DeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &texture_);
    }
    stage_.destroy();
    target_ = {};
    SDL_GL_DestroyContext(context_);
    context_ = nullptr;
}

const Renderer::Target& Renderer::video_target(int w, int h) {
    if (target_.fbo && target_.w == w && target_.h == h) return target_;
    GLuint fbo = GLuint(target_.fbo);
    if (!fbo) {
        gl.GenFramebuffers(1, &fbo);
        glGenTextures(1, &texture_);
    }
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture_, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        log::error("video framebuffer {}x{} is incomplete", w, h);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    target_ = {int(fbo), w, h, GL_RGBA8};
    return target_;
}

void Renderer::clear(int w, int h) {
    // libmpv does not restore all state, so everything used here is set explicitly.
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

void Renderer::begin_frame(int w, int h) {
    clear(w, h);
    if (has_video_ && target_.fbo) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(target_.fbo));
        gl.BlitFramebuffer(0, 0, target_.w, target_.h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }
}

// ---------------------------------------------------------------- editor picture

namespace {
Renderer::Rect fit(double aspect, const Renderer::Rect& a) {
    if (a.w <= 0 || a.h <= 0 || aspect <= 0) return a;
    float w = a.w, h = float(a.w / aspect);
    if (h > a.h) { h = a.h; w = float(a.h * aspect); }
    return {std::round(a.x + (a.w - w) / 2), std::round(a.y + (a.h - h) / 2), std::round(w), std::round(h)};
}
}  // namespace

bool Renderer::upload(const AVFrame& f, int rotation) {
    if (!load_gl_editor() || !stage_.upload(f)) return false;
    const double sar = f.sample_aspect_ratio.num > 0 && f.sample_aspect_ratio.den > 0 ? av_q2d(f.sample_aspect_ratio) : 1;
    picture_aspect_ = double(f.width) * sar / f.height;
    if (rotation % 180) picture_aspect_ = 1 / picture_aspect_;
    rotation_ = rotation;
    has_picture_ = true;
    return true;
}

Renderer::Rect Renderer::picture_rect(const Rect& area) const { return has_picture_ ? fit(picture_aspect_, area) : Rect{}; }

void Renderer::begin_editor_frame(int w, int h, const Rect& area, double viewer_aspect) {
    if (has_picture_ && !stage_.compose()) has_picture_ = false;
    clear(w, h);
    if (!has_picture_) {
        if (!has_video_ || !target_.fbo) return;
        const Rect all{0, 0, float(target_.w), float(target_.h)};
        const double aspect = viewer_aspect > 0 ? viewer_aspect : double(target_.w) / target_.h;
        const Rect s = fit(aspect, all), d = fit(aspect, area);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(target_.fbo));
        gl.BlitFramebuffer(int(s.x), int(s.y), int(s.x + s.w), int(s.y + s.h), int(d.x), int(float(h) - d.y - d.h),
                           int(d.x + d.w), int(float(h) - d.y), GL_COLOR_BUFFER_BIT, GL_LINEAR);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return;
    }
    const Rect d = fit(picture_aspect_, area);
    glViewport(int(d.x), int(float(h) - d.y - d.h), int(d.w), int(d.h));
    // From screen to picture coordinates, y down, for a picture turned clockwise.
    static constexpr float kTurns[4][4] = {{1, 0, 0, 1}, {0, -1, 1, 0}, {-1, 0, 0, -1}, {0, 1, -1, 0}};
    stage_.show(kTurns[rotation_ / 90 % 4]);
    glViewport(0, 0, w, h);
}

void Renderer::swap() { SDL_GL_SwapWindow(window_); }

std::vector<unsigned char> Renderer::read_window(int w, int h) {
    const size_t stride = size_t(w) * 4;
    std::vector<unsigned char> px(stride * size_t(h));
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < h / 2; ++y)
        std::swap_ranges(px.begin() + ptrdiff_t(stride) * y, px.begin() + ptrdiff_t(stride) * (y + 1),
                         px.begin() + ptrdiff_t(stride) * (h - 1 - y));
    return px;
}

}  // namespace ps
