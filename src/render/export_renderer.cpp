#include "render/export_renderer.h"

#include <SDL3/SDL.h>

#include <utility>

#include "render/gl.h"
#include "render/picture.h"

namespace ps {
namespace {
class ExportRenderer final : public FrameEffects {
public:
    ExportRenderer(SDL_Window* window, SDL_GLContext context) : window_(window), context_(context) {}
    ~ExportRenderer() override {
        SDL_GL_DestroyContext(context_);
        SDL_DestroyWindow(window_);
    }
    bool begin(std::string& error) override {
        if (!SDL_GL_MakeCurrent(window_, context_)) {
            error = SDL_GetError();
            return false;
        }
        if (stage_.init()) return true;
        error = "shaders";
        return false;
    }
    void end() override {
        stage_.destroy();
        SDL_GL_MakeCurrent(window_, nullptr);
    }
    bool submit(size_t slot, const AVFrame& f, std::vector<MaskShape> masks, int rotation) override {
        if (!stage_.upload(f)) return false;
        stage_.set_masks(std::move(masks), rotation);
        return stage_.start_read(slot);
    }
    bool finish(size_t slot, AVFrame& f) override { return stage_.finish_read(slot, f); }

private:
    static_assert(FrameEffects::kSlots <= PictureStage::kSlots);
    SDL_Window* window_;
    SDL_GLContext context_;
    PictureStage stage_;
};
}  // namespace

std::unique_ptr<FrameEffects> make_export_renderer(std::string& error) {
    SDL_Window* const old_window = SDL_GL_GetCurrentWindow();
    const SDL_GLContext old_context = SDL_GL_GetCurrentContext();
    std::unique_ptr<FrameEffects> out;
    SDL_Window* w = SDL_CreateWindow("premier-slop export", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_UTILITY);
    SDL_GLContext c = w ? SDL_GL_CreateContext(w) : nullptr;
    if (c && load_gl_window() && load_gl_editor()) {
        out = std::make_unique<ExportRenderer>(w, c);
    } else {
        error = c ? "OpenGL 3.3" : SDL_GetError();
        if (c) SDL_GL_DestroyContext(c);
        if (w) SDL_DestroyWindow(w);
    }
    if (out) SDL_GL_MakeCurrent(w, nullptr);  // a context can be current in one thread only
    if (old_context) SDL_GL_MakeCurrent(old_window, old_context);
    return out;
}

}  // namespace ps
