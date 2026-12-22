#pragma once
// YUV -> linear RGB (RGBA16F) -> tone mapping -> masks -> SDR. The preview and, once there are
// masks, the export use the same shaders.
namespace ps::shaders {

constexpr const char* kVertex = R"(#version 330 core
out vec2 uv;
void main() {
    uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
})";

// Row 0 of the textures is the top of the picture; the target keeps the same order.
constexpr const char* kToLinear = R"(#version 330 core
in vec2 uv;
out vec4 color;
uniform sampler2D plane0, plane1, plane2;
uniform bool semi_planar;
uniform vec2 chroma_shift;   // chroma samples sit on the left luma sample, not between two
uniform float depth_scale;
uniform vec3 offset;
uniform mat3 yuv_to_rgb;
uniform mat3 primaries;      // to BT.709, in linear light
void main() {
    vec2 c = uv + chroma_shift;
    vec3 yuv;
    yuv.x = texture(plane0, uv).r;
    yuv.yz = semi_planar ? texture(plane1, c).rg : vec2(texture(plane1, c).r, texture(plane2, c).r);
    vec3 rgb = clamp(yuv_to_rgb * (yuv * depth_scale - offset), 0.0, 1.0);
    color = vec4(primaries * pow(rgb, vec3(2.4)), 1.0);
})";

constexpr const char* kToScreen = R"(#version 330 core
in vec2 uv;
out vec4 color;
uniform sampler2D picture;
uniform mat2 rotation;
vec3 tone_map(vec3 c) { return c; }   // place for HDR
void main() {
    vec2 p = rotation * (vec2(uv.x, 1.0 - uv.y) - 0.5) + 0.5;
    vec3 c = tone_map(texture(picture, p).rgb);
    color = vec4(pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.4)), 1.0);
})";

}  // namespace ps::shaders
