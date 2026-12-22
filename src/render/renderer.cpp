#include "render/renderer.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>

#include "app/log.h"

namespace ps {
namespace {
struct {
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer;
} gl;

template <class F>
bool load(F& f, const char* name) {
    f = reinterpret_cast<F>(SDL_GL_GetProcAddress(name));
    return f != nullptr;
}
}  // namespace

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
    if (!load(gl.GenFramebuffers, "glGenFramebuffers") || !load(gl.DeleteFramebuffers, "glDeleteFramebuffers") ||
        !load(gl.BindFramebuffer, "glBindFramebuffer") || !load(gl.FramebufferTexture2D, "glFramebufferTexture2D") ||
        !load(gl.CheckFramebufferStatus, "glCheckFramebufferStatus") || !load(gl.BlitFramebuffer, "glBlitFramebuffer")) {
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

void Renderer::begin_frame(int w, int h) {
    // libmpv does not restore all state, so everything used here is set explicitly.
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (has_video_ && target_.fbo) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(target_.fbo));
        gl.BlitFramebuffer(0, 0, target_.w, target_.h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }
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
