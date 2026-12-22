#pragma once
#include <array>
#include <cstddef>
#include <vector>

#include "editor/project.h"

struct AVFrame;

namespace ps {

// One video frame on the GPU: YUV -> linear RGB -> masks -> screen, or back to YUV for the export.
// Belongs to one OpenGL context.
class PictureStage {
public:
    static constexpr size_t kSlots = 3;

    bool init();                          // shaders; load_gl_editor() has to be called before
    void destroy();
    bool upload(const AVFrame& frame);
    bool set_masks(std::vector<MaskShape> masks, int rotation);  // true if something changed
    bool compose();                       // does the work if the frame or the masks changed
    void show(const float* turn);         // into the current framebuffer and viewport; a 2x2 matrix

    // The masked areas of an NV12 frame are drawn and copied to memory without waiting for the GPU.
    // finish_read() writes them into the frame; the rest of it is not touched.
    bool start_read(size_t slot);
    bool finish_read(size_t slot, AVFrame& frame);

private:
    using Mat3 = std::array<double, 9>;
    struct Layer { unsigned texture = 0, fbo = 0; int w = 0, h = 0; };
    struct Slot { unsigned buffer = 0; size_t bytes = 0; std::vector<PixelRect> rects; };
    bool make_layer(Layer& l, int w, int h, int internal);
    bool draw_masks();
    void draw();

    unsigned to_linear_ = 0, to_screen_ = 0, blur_ = 0, pixelate_ = 0, to_yuv_ = 0, vao_ = 0;
    unsigned planes_[3] = {};
    struct PlaneSize { int w = 0, h = 0, format = 0; } plane_size_[3];
    struct Input {
        int width = 0, height = 0;
        bool semi = false;
        float chroma_shift = 0, depth_scale = 1, black = 0, middle = 0;
        Mat3 yuv_to_rgb{}, primaries{};
    } input_;
    Layer picture_, temp_, luma_, chroma_;
    Slot slots_[kSlots];
    std::vector<MaskShape> masks_;
    int rotation_ = 0;
    bool dirty_ = false;
};

}  // namespace ps
