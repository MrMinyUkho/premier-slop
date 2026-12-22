#include "render/picture.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "app/log.h"
#include "editor/ffmpeg.h"
#include "render/gl.h"
#include "render/shaders.h"

namespace ps {
namespace {
GLuint compile(const char* fragment) {
    GLuint p = gl.CreateProgram();
    const std::pair<GLenum, const char*> parts[] = {{GL_VERTEX_SHADER, shaders::kVertex}, {GL_FRAGMENT_SHADER, fragment}};
    for (const auto& [type, text] : parts) {
        const GLuint s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &text, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char msg[1024]{};
            gl.GetShaderInfoLog(s, sizeof msg, nullptr, msg);
            log::error("shader: {}", msg);
        }
        gl.AttachShader(p, s);
        gl.DeleteShader(s);
    }
    gl.LinkProgram(p);
    GLint ok = 0;
    gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok) return p;
    log::error("shader program was not linked");
    gl.DeleteProgram(p);
    return 0;
}

using Mat3 = std::array<double, 9>;  // row major
void set_matrix(GLint location, const Mat3& m) {
    float f[9];
    for (size_t i = 0; i < 9; ++i) f[i] = float(m[i]);
    gl.UniformMatrix3fv(location, 1, GL_TRUE, f);
}

struct Color { AVColorSpace matrix; AVColorPrimaries primaries; bool full; };
// The only place where missing metadata is replaced by a guess.
Color color_of(const AVFrame& f) {
    const bool hd = f.width >= 1280 || f.height > 576;
    Color c{f.colorspace, f.color_primaries, f.color_range == AVCOL_RANGE_JPEG};
    if (c.matrix == AVCOL_SPC_UNSPECIFIED || c.matrix == AVCOL_SPC_RESERVED) c.matrix = hd ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    if (c.primaries == AVCOL_PRI_UNSPECIFIED || c.primaries == AVCOL_PRI_RESERVED)
        c.primaries = f.height == 576 ? AVCOL_PRI_BT470BG
                    : f.height == 480 || f.height == 486 ? AVCOL_PRI_SMPTE170M : AVCOL_PRI_BT709;  // the same as mpv
    return c;
}
Mat3 yuv_matrix(const Color& c, int depth) {
    double kr = 0.2126, kb = 0.0722;
    switch (c.matrix) {
        case AVCOL_SPC_BT470BG: case AVCOL_SPC_SMPTE170M: kr = 0.299; kb = 0.114; break;
        case AVCOL_SPC_SMPTE240M: kr = 0.212; kb = 0.087; break;
        case AVCOL_SPC_FCC: kr = 0.30; kb = 0.11; break;
        case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: kr = 0.2627; kb = 0.0593; break;
        default: break;
    }
    const double kg = 1 - kr - kb, max = (1 << depth) - 1, unit = 1 << (depth - 8);
    const double y = c.full ? 1 : max / (219 * unit), uv = c.full ? 1 : max / (224 * unit);
    return {y, 0, uv * 2 * (1 - kr),
            y, -uv * 2 * kb * (1 - kb) / kg, -uv * 2 * kr * (1 - kr) / kg,
            y, uv * 2 * (1 - kb), 0};
}
Mat3 inverse(const Mat3& m) {
    const double a = m[4] * m[8] - m[5] * m[7], b = m[5] * m[6] - m[3] * m[8], c = m[3] * m[7] - m[4] * m[6];
    const double d = m[0] * a + m[1] * b + m[2] * c;
    return {a / d, (m[2] * m[7] - m[1] * m[8]) / d, (m[1] * m[5] - m[2] * m[4]) / d,
            b / d, (m[0] * m[8] - m[2] * m[6]) / d, (m[2] * m[3] - m[0] * m[5]) / d,
            c / d, (m[1] * m[6] - m[0] * m[7]) / d, (m[0] * m[4] - m[1] * m[3]) / d};
}
// Linear RGB of the source to linear BT.709.
Mat3 primaries_matrix(AVColorPrimaries p) {
    switch (p) {
        case AVCOL_PRI_BT2020:
            return {1.660491, -0.587641, -0.072850, -0.124550, 1.132900, -0.008349, -0.018151, -0.100579, 1.118730};
        case AVCOL_PRI_SMPTE170M: case AVCOL_PRI_SMPTE240M:
            return {0.939542, 0.050181, 0.010277, 0.017772, 0.965793, 0.016435, -0.001622, -0.004370, 1.005991};
        case AVCOL_PRI_BT470BG:
            return {1.044043, -0.044043, 0, 0, 1, 0, 0, 0.011793, 0.988207};
        default: return {1, 0, 0, 0, 1, 0, 0, 0, 1};
    }
}

void plain_state() {  // libmpv and ImGui leave their own
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}
void scissor(const PixelRect& r) { glScissor(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0); }
}  // namespace

bool PictureStage::init() {
    if (to_linear_) return true;
    const GLuint a = compile(shaders::kToLinear), b = compile(shaders::kToScreen), c = compile(shaders::kBlur),
                 d = compile(shaders::kPixelate), e = compile(shaders::kToYuv);
    if (!a || !b || !c || !d || !e) return false;
    to_linear_ = a;
    to_screen_ = b;
    blur_ = c;
    pixelate_ = d;
    to_yuv_ = e;
    gl.GenVertexArrays(1, &vao_);
    glGenTextures(3, planes_);
    return true;
}

void PictureStage::destroy() {
    if (!to_linear_) return;
    for (const unsigned p : {to_linear_, to_screen_, blur_, pixelate_, to_yuv_}) gl.DeleteProgram(p);
    gl.DeleteVertexArrays(1, &vao_);
    glDeleteTextures(3, planes_);
    for (Layer* l : {&picture_, &temp_, &luma_, &chroma_}) {
        if (l->texture) glDeleteTextures(1, &l->texture);
        if (l->fbo) gl.DeleteFramebuffers(1, &l->fbo);
        *l = {};
    }
    for (Slot& s : slots_) {
        if (s.buffer) gl.DeleteBuffers(1, &s.buffer);
        s = {};
    }
    for (PlaneSize& s : plane_size_) s = {};
    to_linear_ = 0;
}

bool PictureStage::make_layer(Layer& l, int w, int h, int internal) {
    if (l.w == w && l.h == h) return true;
    if (!l.texture) {
        glGenTextures(1, &l.texture);
        gl.GenFramebuffers(1, &l.fbo);
    }
    glBindTexture(GL_TEXTURE_2D, l.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, l.fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, l.texture, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        log::error("editor framebuffer {}x{} is incomplete", w, h);
        return false;
    }
    l.w = w;
    l.h = h;
    return true;
}

void PictureStage::draw() {
    gl.BindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl.BindVertexArray(0);
}

bool PictureStage::upload(const AVFrame& f) {
    if (!init()) return false;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f.format));
    if (!d || d->nb_components < 3) return false;
    const int depth = d->comp[0].depth;
    const bool wide = depth > 8, semi = d->comp[1].plane == d->comp[2].plane;

    plain_state();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int i = 0; i < 3; ++i) {
        gl.ActiveTexture(GLenum(GL_TEXTURE0 + i));
        gl.BindSampler(GLuint(i), 0);
        glBindTexture(GL_TEXTURE_2D, planes_[i]);
        if (i == 2 && semi) break;
        const int channels = i && semi ? 2 : 1;
        const int pw = i ? AV_CEIL_RSHIFT(f.width, d->log2_chroma_w) : f.width;
        const int ph = i ? AV_CEIL_RSHIFT(f.height, d->log2_chroma_h) : f.height;
        const int internal = channels == 2 ? (wide ? GL_RG16 : GL_RG8) : (wide ? GL_R16 : GL_R8);
        const GLenum format = channels == 2 ? GL_RG : GL_RED, type = wide ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
        PlaneSize& s = plane_size_[i];
        if (s.w != pw || s.h != ph || s.format != internal) {
            glTexImage2D(GL_TEXTURE_2D, 0, internal, pw, ph, 0, format, type, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            s = {pw, ph, internal};
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, f.linesize[i] / (channels * (wide ? 2 : 1)));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, format, type, f.data[i]);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.ActiveTexture(GL_TEXTURE0);

    const Color c = color_of(f);
    const double max = (1 << depth) - 1, unit = 1 << (depth - 8);
    const bool left = d->log2_chroma_w == 1 && f.chroma_location != AVCHROMA_LOC_CENTER && f.chroma_location != AVCHROMA_LOC_TOP;
    input_.width = f.width;
    input_.height = f.height;
    input_.semi = semi;
    input_.chroma_shift = left ? 0.5f / float(f.width) : 0.f;
    input_.depth_scale = wide ? float(65535.0 / (max * (1 << d->comp[0].shift))) : 1.f;
    input_.black = c.full ? 0.f : float(16 * unit / max);
    input_.middle = float(128 * unit / max);
    input_.yuv_to_rgb = yuv_matrix(c, depth);
    input_.primaries = primaries_matrix(c.primaries);
    dirty_ = true;
    return true;
}

bool PictureStage::set_masks(std::vector<MaskShape> masks, int rotation) {
    if (masks == masks_ && rotation == rotation_) return false;
    masks_ = std::move(masks);
    rotation_ = rotation;
    dirty_ = true;
    return true;
}

bool PictureStage::compose() {
    if (!dirty_) return true;
    const int w = input_.width, h = input_.height;
    if (!make_layer(picture_, w, h, GL_RGBA16F)) return false;
    plain_state();
    for (int i = 0; i < 3; ++i) {
        gl.ActiveTexture(GLenum(GL_TEXTURE0 + i));
        gl.BindSampler(GLuint(i), 0);
        glBindTexture(GL_TEXTURE_2D, planes_[i]);
    }
    gl.ActiveTexture(GL_TEXTURE0);
    auto at = [&](const char* name) { return gl.GetUniformLocation(to_linear_, name); };
    gl.UseProgram(to_linear_);
    gl.Uniform1i(at("plane0"), 0);
    gl.Uniform1i(at("plane1"), 1);
    gl.Uniform1i(at("plane2"), input_.semi ? 1 : 2);
    gl.Uniform1i(at("semi_planar"), input_.semi);
    gl.Uniform2f(at("chroma_shift"), input_.chroma_shift, 0.f);
    gl.Uniform1f(at("depth_scale"), input_.depth_scale);
    gl.Uniform3f(at("offset"), input_.black, input_.middle, input_.middle);
    set_matrix(at("yuv_to_rgb"), input_.yuv_to_rgb);
    set_matrix(at("primaries"), input_.primaries);
    gl.BindFramebuffer(GL_FRAMEBUFFER, picture_.fbo);
    glViewport(0, 0, w, h);
    draw();
    const bool ok = draw_masks();
    gl.UseProgram(0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    dirty_ = !ok;
    return ok;
}

// Solid areas come first: blur and pixels next to them must not pick up what they hide. They are
// repeated at the end, so that an area under two masks stays solid.
bool PictureStage::draw_masks() {
    if (masks_.empty()) return true;
    const int w = input_.width, h = input_.height;
    auto fills = [&] {
        gl.BindFramebuffer(GL_FRAMEBUFFER, picture_.fbo);
        glClearColor(0, 0, 0, 1);
        for (const MaskShape& m : masks_) {
            const PixelRect r = mask_pixels(m, w, h, rotation_);
            if (m.type != MaskType::Fill || r.empty()) continue;
            scissor(r);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    };
    glEnable(GL_SCISSOR_TEST);
    fills();
    bool soft = false, ok = true;
    for (const MaskShape& m : masks_) {
        const PixelRect r = mask_pixels(m, w, h, rotation_);
        if (m.type == MaskType::Fill || r.empty()) continue;
        if (!make_layer(temp_, w, h, GL_RGBA16F)) { ok = false; break; }
        soft = true;
        const float strength = std::clamp(m.strength, 0.f, 1.f), side = float(std::min(w, h));
        glBindTexture(GL_TEXTURE_2D, picture_.texture);
        gl.GenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        if (m.type == MaskType::Blur) {
            const float sigma = side * (0.01f + 0.05f * strength), step = std::max(1.f, sigma / 4);
            const int reach = int(step * 12) + 2;
            gl.UseProgram(blur_);
            gl.Uniform1i(gl.GetUniformLocation(blur_, "picture"), 0);
            gl.Uniform1f(gl.GetUniformLocation(blur_, "lod"), std::log2(step));
            gl.Uniform1f(gl.GetUniformLocation(blur_, "falloff"), step * step / (2 * sigma * sigma));
            gl.Uniform2f(gl.GetUniformLocation(blur_, "step_uv"), step / float(w), 0.f);
            gl.BindFramebuffer(GL_FRAMEBUFFER, temp_.fbo);
            scissor({r.x0, std::max(0, r.y0 - reach), r.x1, std::min(h, r.y1 + reach)});
            draw();
            glBindTexture(GL_TEXTURE_2D, temp_.texture);
            gl.Uniform1f(gl.GetUniformLocation(blur_, "lod"), 0.f);
            gl.Uniform2f(gl.GetUniformLocation(blur_, "step_uv"), 0.f, step / float(h));
            gl.BindFramebuffer(GL_FRAMEBUFFER, picture_.fbo);
            scissor(r);
            draw();
        } else {
            const float block = std::max(4.f, std::round(side * (0.015f + 0.06f * strength)));
            gl.UseProgram(pixelate_);
            gl.Uniform1i(gl.GetUniformLocation(pixelate_, "picture"), 0);
            gl.Uniform1f(gl.GetUniformLocation(pixelate_, "block"), block);
            gl.Uniform2f(gl.GetUniformLocation(pixelate_, "size"), float(w), float(h));
            gl.BindFramebuffer(GL_FRAMEBUFFER, temp_.fbo);
            scissor(r);
            draw();
            gl.BindFramebuffer(GL_READ_FRAMEBUFFER, temp_.fbo);
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, picture_.fbo);
            gl.BlitFramebuffer(r.x0, r.y0, r.x1, r.y1, r.x0, r.y0, r.x1, r.y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
    if (soft) {
        fills();
        glBindTexture(GL_TEXTURE_2D, picture_.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glDisable(GL_SCISSOR_TEST);
    return ok;
}

void PictureStage::show(const float* turn) {
    plain_state();
    gl.UseProgram(to_screen_);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, picture_.texture);
    gl.Uniform1i(gl.GetUniformLocation(to_screen_, "picture"), 0);
    gl.UniformMatrix2fv(gl.GetUniformLocation(to_screen_, "rotation"), 1, GL_FALSE, turn);
    draw();
    gl.UseProgram(0);
}

// ---------------------------------------------------------------- back to YUV, for the export

bool PictureStage::start_read(size_t slot) {
    const int w = input_.width, h = input_.height;
    if (!compose() || !make_layer(luma_, w, h, GL_R8) || !make_layer(chroma_, w / 2, h / 2, GL_RG8)) return false;
    Slot& s = slots_[slot];
    s.rects.clear();
    size_t bytes = 0;
    for (const MaskShape& m : masks_) {
        const PixelRect r = mask_pixels(m, w, h, rotation_);
        if (r.empty()) continue;
        s.rects.push_back(r);
        bytes += size_t(r.x1 - r.x0) * size_t(r.y1 - r.y0) * 3 / 2;
    }
    if (s.rects.empty()) return true;

    plain_state();
    glEnable(GL_SCISSOR_TEST);
    gl.UseProgram(to_yuv_);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, picture_.texture);
    gl.Uniform1i(gl.GetUniformLocation(to_yuv_, "picture"), 0);
    gl.Uniform3f(gl.GetUniformLocation(to_yuv_, "offset"), input_.black, input_.middle, input_.middle);
    set_matrix(gl.GetUniformLocation(to_yuv_, "rgb_to_yuv"), inverse(input_.yuv_to_rgb));
    set_matrix(gl.GetUniformLocation(to_yuv_, "primaries"), inverse(input_.primaries));
    if (!s.buffer) gl.GenBuffers(1, &s.buffer);
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, s.buffer);
    gl.BufferData(GL_PIXEL_PACK_BUFFER, GLsizeiptr(bytes), nullptr, GL_STREAM_READ);
    s.bytes = bytes;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    size_t offset = 0;
    for (const int k : {1, 2}) {
        const Layer& l = k == 1 ? luma_ : chroma_;
        gl.BindFramebuffer(GL_FRAMEBUFFER, l.fbo);
        glViewport(0, 0, l.w, l.h);
        gl.Uniform1i(gl.GetUniformLocation(to_yuv_, "chroma"), k == 2);
        for (const PixelRect& r : s.rects) {
            const int rw = (r.x1 - r.x0) / k, rh = (r.y1 - r.y0) / k;
            glScissor(r.x0 / k, r.y0 / k, rw, rh);
            draw();
            glReadPixels(r.x0 / k, r.y0 / k, rw, rh, k == 1 ? GL_RED : GL_RG, GL_UNSIGNED_BYTE, reinterpret_cast<void*>(offset));
            offset += size_t(rw) * size_t(rh) * size_t(k);
        }
    }
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.UseProgram(0);
    glDisable(GL_SCISSOR_TEST);
    glFlush();
    const GLenum e = glGetError();
    if (e != GL_NO_ERROR) log::error("export: OpenGL error {:#x}", e);
    return e == GL_NO_ERROR;
}

bool PictureStage::finish_read(size_t slot, AVFrame& f) {
    Slot& s = slots_[slot];
    if (s.rects.empty()) return true;
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, s.buffer);
    const auto* from = static_cast<const uint8_t*>(gl.MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, GLsizeiptr(s.bytes), GL_MAP_READ_BIT));
    if (from) {
        for (const int k : {1, 2})
            for (const PixelRect& r : s.rects) {
                const size_t row = size_t(r.x1 - r.x0);  // chroma: half as many samples, two bytes each
                for (int y = r.y0 / k; y < r.y1 / k; ++y, from += row)
                    std::copy_n(from, row, f.data[k - 1] + ptrdiff_t(y) * f.linesize[k - 1] + r.x0);
            }
    }
    const bool ok = from && gl.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return ok;
}

}  // namespace ps
