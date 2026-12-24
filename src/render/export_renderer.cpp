#include "render/export_renderer.h"

#include <SDL3/SDL.h>

#include <utility>

#include "render/gl.h"
#include "render/picture.h"

namespace ps {
namespace {
class ExportRenderer final : public FrameEffects {
public:
    ExportRenderer(SDL_Window* window, std::unique_ptr<platform::GlContext> context) : window_(window), context_(std::move(context)) {}
    ~ExportRenderer() override {
        context_.reset();
        SDL_DestroyWindow(window_);
    }
    bool begin(std::string& error) override {
        if (!context_->make_current()) {
            error = "OpenGL";
            return false;
        }
        if (stage_.init()) return true;
        error = "shaders";
        return false;
    }
    void end() override {
        stage_.destroy();
        context_->release();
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
    std::unique_ptr<platform::GlContext> context_;
    PictureStage stage_;
};
}  // namespace

std::unique_ptr<FrameEffects> make_export_renderer(std::string& error) {
    platform::GlContext* const old = platform::GlContext::current();
    std::unique_ptr<FrameEffects> out;
    SDL_Window* w = SDL_CreateWindow("premier-slop export", 16, 16, SDL_WINDOW_HIDDEN | SDL_WINDOW_UTILITY);
    if (!w) error = SDL_GetError();
    auto c = w ? create_gl_context(w, error) : nullptr;
    if (c && load_gl_window() && load_gl_editor()) {
        c->release();  // a context can be current in one thread only
        out = std::make_unique<ExportRenderer>(w, std::move(c));
    } else {
        if (c) error = "OpenGL 3.3";
        c.reset();
        if (w) SDL_DestroyWindow(w);
    }
    if (old) old->make_current();
    return out;
}

}  // namespace ps
