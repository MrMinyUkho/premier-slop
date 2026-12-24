#include "render/gl.h"

#include <SDL3/SDL.h>

namespace ps {

GlApi gl;

namespace {
template <class F>
bool load(F& f, const char* name) {
    f = reinterpret_cast<F>(platform::GlContext::proc_address(name));
    return f != nullptr;
}
}  // namespace

std::unique_ptr<platform::GlContext> create_gl_context(SDL_Window* window, std::string& error) {
    void* native = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    return platform::GlContext::create(native, error);
}

bool load_gl_window() {
    return load(gl.GenFramebuffers, "glGenFramebuffers") &&
           load(gl.DeleteFramebuffers, "glDeleteFramebuffers") &&
           load(gl.BindFramebuffer, "glBindFramebuffer") &&
           load(gl.FramebufferTexture2D, "glFramebufferTexture2D") &&
           load(gl.CheckFramebufferStatus, "glCheckFramebufferStatus") &&
           load(gl.BlitFramebuffer, "glBlitFramebuffer");
}
bool load_gl_editor() {
    static const bool ok =
           load(gl.ActiveTexture, "glActiveTexture") &&
           load(gl.CreateShader, "glCreateShader") &&
           load(gl.ShaderSource, "glShaderSource") &&
           load(gl.CompileShader, "glCompileShader") &&
           load(gl.GetShaderiv, "glGetShaderiv") &&
           load(gl.GetShaderInfoLog, "glGetShaderInfoLog") &&
           load(gl.DeleteShader, "glDeleteShader") &&
           load(gl.CreateProgram, "glCreateProgram") &&
           load(gl.AttachShader, "glAttachShader") &&
           load(gl.LinkProgram, "glLinkProgram") &&
           load(gl.GetProgramiv, "glGetProgramiv") &&
           load(gl.DeleteProgram, "glDeleteProgram") &&
           load(gl.UseProgram, "glUseProgram") &&
           load(gl.GetUniformLocation, "glGetUniformLocation") &&
           load(gl.Uniform1i, "glUniform1i") &&
           load(gl.Uniform1f, "glUniform1f") &&
           load(gl.Uniform2f, "glUniform2f") &&
           load(gl.Uniform3f, "glUniform3f") &&
           load(gl.UniformMatrix2fv, "glUniformMatrix2fv") &&
           load(gl.UniformMatrix3fv, "glUniformMatrix3fv") &&
           load(gl.GenVertexArrays, "glGenVertexArrays") &&
           load(gl.BindVertexArray, "glBindVertexArray") &&
           load(gl.DeleteVertexArrays, "glDeleteVertexArrays") &&
           load(gl.BindSampler, "glBindSampler") &&
           load(gl.GenerateMipmap, "glGenerateMipmap") &&
           load(gl.GenBuffers, "glGenBuffers") &&
           load(gl.DeleteBuffers, "glDeleteBuffers") &&
           load(gl.BindBuffer, "glBindBuffer") &&
           load(gl.BufferData, "glBufferData") &&
           load(gl.MapBufferRange, "glMapBufferRange") &&
           load(gl.UnmapBuffer, "glUnmapBuffer");
    return ok;
}

}  // namespace ps
