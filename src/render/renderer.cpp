#include "render/renderer.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "app/log.h"
#include "editor/ffmpeg.h"
#include "render/shaders.h"

namespace ps {
namespace {
struct {
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer;
    PFNGLACTIVETEXTUREPROC ActiveTexture;
    PFNGLCREATESHADERPROC CreateShader;
    PFNGLSHADERSOURCEPROC ShaderSource;
    PFNGLCOMPILESHADERPROC CompileShader;
    PFNGLGETSHADERIVPROC GetShaderiv;
    PFNGLGETSHADERINFOLOGPROC GetShaderInfoLog;
    PFNGLDELETESHADERPROC DeleteShader;
    PFNGLCREATEPROGRAMPROC CreateProgram;
    PFNGLATTACHSHADERPROC AttachShader;
    PFNGLLINKPROGRAMPROC LinkProgram;
    PFNGLGETPROGRAMIVPROC GetProgramiv;
    PFNGLDELETEPROGRAMPROC DeleteProgram;
    PFNGLUSEPROGRAMPROC UseProgram;
    PFNGLGETUNIFORMLOCATIONPROC GetUniformLocation;
    PFNGLUNIFORM1IPROC Uniform1i;
    PFNGLUNIFORM1FPROC Uniform1f;
    PFNGLUNIFORM2FPROC Uniform2f;
    PFNGLUNIFORM3FPROC Uniform3f;
    PFNGLUNIFORMMATRIX2FVPROC UniformMatrix2fv;
    PFNGLUNIFORMMATRIX3FVPROC UniformMatrix3fv;
    PFNGLGENVERTEXARRAYSPROC GenVertexArrays;
    PFNGLBINDVERTEXARRAYPROC BindVertexArray;
    PFNGLDELETEVERTEXARRAYSPROC DeleteVertexArrays;
    PFNGLBINDSAMPLERPROC BindSampler;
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
    if (to_linear_) {
        gl.DeleteProgram(to_linear_);
        gl.DeleteProgram(to_screen_);
        gl.DeleteVertexArrays(1, &vao_);
        gl.DeleteFramebuffers(1, &picture_fbo_);
        glDeleteTextures(1, &picture_);
        glDeleteTextures(3, planes_);
        to_linear_ = 0;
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
Renderer::Rect fit(double aspect, const Renderer::Rect& a) {
    if (a.w <= 0 || a.h <= 0 || aspect <= 0) return a;
    float w = a.w, h = float(a.w / aspect);
    if (h > a.h) { h = a.h; w = float(a.h * aspect); }
    return {std::round(a.x + (a.w - w) / 2), std::round(a.y + (a.h - h) / 2), std::round(w), std::round(h)};
}
}  // namespace

bool Renderer::make_programs() {
    if (to_linear_) return true;
    const bool loaded =
        load(gl.ActiveTexture, "glActiveTexture") && load(gl.CreateShader, "glCreateShader") &&
        load(gl.ShaderSource, "glShaderSource") && load(gl.CompileShader, "glCompileShader") &&
        load(gl.GetShaderiv, "glGetShaderiv") && load(gl.GetShaderInfoLog, "glGetShaderInfoLog") &&
        load(gl.DeleteShader, "glDeleteShader") && load(gl.CreateProgram, "glCreateProgram") &&
        load(gl.AttachShader, "glAttachShader") && load(gl.LinkProgram, "glLinkProgram") &&
        load(gl.GetProgramiv, "glGetProgramiv") && load(gl.DeleteProgram, "glDeleteProgram") &&
        load(gl.UseProgram, "glUseProgram") && load(gl.GetUniformLocation, "glGetUniformLocation") &&
        load(gl.Uniform1i, "glUniform1i") && load(gl.Uniform1f, "glUniform1f") && load(gl.Uniform2f, "glUniform2f") &&
        load(gl.Uniform3f, "glUniform3f") && load(gl.UniformMatrix2fv, "glUniformMatrix2fv") &&
        load(gl.UniformMatrix3fv, "glUniformMatrix3fv") && load(gl.GenVertexArrays, "glGenVertexArrays") &&
        load(gl.BindVertexArray, "glBindVertexArray") && load(gl.DeleteVertexArrays, "glDeleteVertexArrays") &&
        load(gl.BindSampler, "glBindSampler");
    if (!loaded) {
        log::error("OpenGL 3.3 shader functions are missing");
        return false;
    }
    const GLuint a = compile(shaders::kToLinear), b = compile(shaders::kToScreen);
    if (!a || !b) return false;
    to_linear_ = a;
    to_screen_ = b;
    gl.GenVertexArrays(1, &vao_);
    gl.GenFramebuffers(1, &picture_fbo_);
    glGenTextures(1, &picture_);
    glGenTextures(3, planes_);
    return true;
}

bool Renderer::make_picture(int w, int h) {
    if (picture_w_ == w && picture_h_ == h) return true;
    glBindTexture(GL_TEXTURE_2D, picture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.BindFramebuffer(GL_FRAMEBUFFER, picture_fbo_);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, picture_, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        log::error("editor framebuffer {}x{} is incomplete", w, h);
        return false;
    }
    picture_w_ = w;
    picture_h_ = h;
    return true;
}

bool Renderer::upload(const AVFrame& f, int rotation) {
    if (!make_programs()) return false;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f.format));
    if (!d || d->nb_components < 3) return false;
    const int depth = d->comp[0].depth;
    const bool wide = depth > 8, semi = d->comp[1].plane == d->comp[2].plane;

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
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
    if (!make_picture(f.width, f.height)) return false;
    glBindTexture(GL_TEXTURE_2D, planes_[0]);

    const Color c = color_of(f);
    const double max = (1 << depth) - 1, unit = 1 << (depth - 8);
    auto at = [&](const char* name) { return gl.GetUniformLocation(to_linear_, name); };
    gl.UseProgram(to_linear_);
    gl.Uniform1i(at("plane0"), 0);
    gl.Uniform1i(at("plane1"), 1);
    gl.Uniform1i(at("plane2"), semi ? 1 : 2);
    gl.Uniform1i(at("semi_planar"), semi);
    const bool left = d->log2_chroma_w == 1 && f.chroma_location != AVCHROMA_LOC_CENTER && f.chroma_location != AVCHROMA_LOC_TOP;
    gl.Uniform2f(at("chroma_shift"), left ? 0.5f / float(f.width) : 0.f, 0.f);
    gl.Uniform1f(at("depth_scale"), wide ? float(65535.0 / (max * (1 << d->comp[0].shift))) : 1.f);
    const float mid = float(128 * unit / max);
    gl.Uniform3f(at("offset"), c.full ? 0.f : float(16 * unit / max), mid, mid);
    set_matrix(at("yuv_to_rgb"), yuv_matrix(c, depth));
    set_matrix(at("primaries"), primaries_matrix(c.primaries));
    gl.BindVertexArray(vao_);
    gl.BindFramebuffer(GL_FRAMEBUFFER, picture_fbo_);
    glViewport(0, 0, f.width, f.height);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl.BindVertexArray(0);
    gl.UseProgram(0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);

    const double sar = f.sample_aspect_ratio.num > 0 && f.sample_aspect_ratio.den > 0 ? av_q2d(f.sample_aspect_ratio) : 1;
    picture_aspect_ = double(f.width) * sar / f.height;
    if (rotation % 180) picture_aspect_ = 1 / picture_aspect_;
    rotation_ = rotation;
    has_picture_ = true;
    return true;
}

void Renderer::begin_editor_frame(int w, int h, const Rect& area, double viewer_aspect) {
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
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glViewport(int(d.x), int(float(h) - d.y - d.h), int(d.w), int(d.h));
    gl.UseProgram(to_screen_);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, picture_);
    gl.Uniform1i(gl.GetUniformLocation(to_screen_, "picture"), 0);
    // From screen to picture coordinates, y down, for a picture turned clockwise.
    static constexpr float kTurns[4][4] = {{1, 0, 0, 1}, {0, -1, 1, 0}, {-1, 0, 0, -1}, {0, 1, -1, 0}};
    gl.UniformMatrix2fv(gl.GetUniformLocation(to_screen_, "rotation"), 1, GL_FALSE, kTurns[rotation_ / 90 % 4]);
    gl.BindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gl.BindVertexArray(0);
    gl.UseProgram(0);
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
