#pragma once

// 点精灵共享 GLSL 源码（ParticleRenderer 点精灵路径与 GpuParticleSystem 共用）。
namespace octa::particle::detail {

inline const char kPointFragmentShader[] = R"GLSL(
#version 330 core
in vec4 vColor;
in float vRotation;
uniform sampler2D uTexture;
uniform int uUseTexture;
uniform int uSoftCircle;
uniform float uSoftness;
uniform float uIntensity;
uniform int uModulateColor;
out vec4 FragColor;
void main()
{
    vec2 p = gl_PointCoord * 2.0 - 1.0;
    float c = cos(-vRotation);
    float s = sin(-vRotation);
    vec2 q = vec2(p.x * c - p.y * s, p.x * s + p.y * c);
    float r = length(q);
    float falloff = 1.0;
    if (uSoftCircle != 0) {
        if (r > 1.0) discard;
        float edge0 = clamp(1.0 - uSoftness, 0.0, 0.999);
        falloff = 1.0 - smoothstep(edge0, 1.0, r);
    }
    vec4 col = vColor;
    if (uUseTexture != 0) {
        col *= texture(uTexture, q * 0.5 + 0.5);
    }
    float a = clamp(col.a * falloff, 0.0, 1.0);
    if (a <= 0.0) discard;
    vec3 rgb = col.rgb * uIntensity;
    if (uModulateColor != 0) rgb *= a;
    FragColor = vec4(rgb, a);
}
)GLSL";

inline const char kInstancePointVertexShader[] = R"GLSL(
#version 330 core
layout(location = 1) in vec3 aPos;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec2 aSizeRot;
uniform mat4 uViewProj;
uniform mat4 uView;
uniform float uProjScale;
uniform float uMaxPointSize;
out vec4 vColor;
out float vRotation;
void main()
{
    vec4 vp = uView * vec4(aPos, 1.0);
    float dist = max(-vp.z, 1e-4);
    float size_px = aSizeRot.x * uProjScale / dist;
    gl_Position = uViewProj * vec4(aPos, 1.0);
    gl_PointSize = clamp(size_px, 1.0, uMaxPointSize);
    vColor = aColor;
    vRotation = aSizeRot.y;
}
)GLSL";

inline const char kStatePointVertexShader[] = R"GLSL(
#version 330 core
layout(location = 0) in vec4 a0;
layout(location = 1) in vec4 a1;
layout(location = 2) in vec4 a2;
layout(location = 3) in vec4 a3;
layout(location = 4) in vec4 a4;
uniform mat4 uViewProj;
uniform mat4 uView;
uniform float uProjScale;
uniform float uMaxPointSize;
out vec4 vColor;
out float vRotation;
void main()
{
    float life = a0.w;
    float age = a1.w;
    if (!(life > 0.0) || age >= life) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        gl_PointSize = 1.0;
        vColor = vec4(0.0);
        vRotation = 0.0;
        return;
    }
    float t = clamp(age / life, 0.0, 1.0);
    float size = mix(a2.x, a2.y, t);
    vec4 vp = uView * vec4(a0.xyz, 1.0);
    float dist = max(-vp.z, 1e-4);
    float size_px = size * uProjScale / dist;
    gl_Position = uViewProj * vec4(a0.xyz, 1.0);
    gl_PointSize = clamp(size_px, 1.0, uMaxPointSize);
    vColor = vec4(a3.rgb, a3.a * (1.0 - t));
    vRotation = a2.z + a2.w * age;
}
)GLSL";

}  // namespace octa::particle::detail
