#pragma once
// YUV -> linear RGB (RGBA16F) -> tone mapping -> masks -> SDR. The preview and the export share all of
// it but the last step: the screen or YUV of the source's own kind. Solid masks are plain clears.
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
vec3 tone_map(vec3 c) { return c; }   // place for HDR
void main() {
    vec2 c = uv + chroma_shift;
    vec3 yuv;
    yuv.x = texture(plane0, uv).r;
    yuv.yz = semi_planar ? texture(plane1, c).rg : vec2(texture(plane1, c).r, texture(plane2, c).r);
    vec3 rgb = clamp(yuv_to_rgb * (yuv * depth_scale - offset), 0.0, 1.0);
    color = vec4(tone_map(primaries * pow(rgb, vec3(2.4))), 1.0);
})";

constexpr const char* kToScreen = R"(#version 330 core
in vec2 uv;
out vec4 color;
uniform sampler2D picture;
uniform mat2 rotation;
void main() {
    vec2 p = rotation * (vec2(uv.x, 1.0 - uv.y) - 0.5) + 0.5;
    vec3 c = texture(picture, p).rgb;
    color = vec4(pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.4)), 1.0);
})";

// One direction of a Gaussian blur. The source is read from a mip level that is as coarse as the step.
constexpr const char* kBlur = R"(#version 330 core
in vec2 uv;
out vec4 color;
uniform sampler2D picture;
uniform vec2 step_uv;
uniform float lod, falloff;
void main() {
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int i = -12; i <= 12; ++i) {
        float k = exp(-float(i * i) * falloff);
        sum += textureLod(picture, uv + step_uv * float(i), lod).rgb * k;
        total += k;
    }
    color = vec4(sum / total, 1.0);
})";

// The grid belongs to the picture, not to the mask: a moving mask does not show more details.
constexpr const char* kPixelate = R"(#version 330 core
out vec4 color;
uniform sampler2D picture;
uniform vec2 size;
uniform float block;
void main() {
    vec2 middle = (floor(gl_FragCoord.xy / block) + 0.5) * block;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            sum += textureLod(picture, (middle + (vec2(x, y) - 1.5) * block / 4.0) / size, log2(block / 4.0)).rgb;
    color = vec4(sum / 16.0, 1.0);
})";

constexpr const char* kToYuv = R"(#version 330 core
in vec2 uv;
out vec4 color;
uniform sampler2D picture;
uniform mat3 primaries;      // from BT.709, in linear light
uniform mat3 rgb_to_yuv;
uniform vec3 offset;
uniform bool chroma;
void main() {
    vec3 rgb = pow(clamp(primaries * texture(picture, uv).rgb, 0.0, 1.0), vec3(1.0 / 2.4));
    vec3 yuv = rgb_to_yuv * rgb + offset;
    color = chroma ? vec4(yuv.yz, 0.0, 1.0) : vec4(yuv.x, 0.0, 0.0, 1.0);
})";

}  // namespace ps::shaders
