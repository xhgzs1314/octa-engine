#include "render/deferred.h"

#include "core/log.h"
#include "render/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace octa::render {

namespace {

const char *kDeferredShadowVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uModel;
uniform mat4 uLightViewProj;
void main()
{
    gl_Position = uLightViewProj * uModel * vec4(aPos, 1.0);
}
)GLSL";

const char *kDeferredShadowFragmentShader = R"GLSL(
#version 330 core
void main()
{
}
)GLSL";

const char *kDeferredGBufferVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
uniform mat4 uModel;
uniform mat4 uViewProj;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
void main()
{
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = mat3(uModel) * aNormal;
    vUV = aUV;
    gl_Position = uViewProj * wp;
}
)GLSL";

const char *kDeferredGBufferFragmentShader = R"GLSL(
#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
uniform sampler2D uAlbedo;
uniform int uHasTexture;
uniform sampler2D uNormalMap;
uniform int uHasNormalMap;
uniform float uNormalStrength;
uniform vec4 uTint;
uniform float uEmissive;
layout(location = 0) out vec4 gAlbedo;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAux;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uAlbedo, vUV) : vec4(1.0);
    base *= uTint;
    vec3 N = normalize(vNormal);
    if (uHasNormalMap == 1) {
        vec3 nm = texture(uNormalMap, vUV).xyz * 2.0 - 1.0;
        nm.xy *= uNormalStrength;
        vec3 dp1 = dFdx(vWorldPos);
        vec3 dp2 = dFdy(vWorldPos);
        vec2 duv1 = dFdx(vUV);
        vec2 duv2 = dFdy(vUV);
        vec3 T = dp1 * duv2.y - dp2 * duv1.y;
        vec3 B = cross(N, T);
        float tl = length(T);
        float bl = length(B);
        if (tl > 1e-6 && bl > 1e-6) {
            T /= tl;
            B /= bl;
            vec3 nmv = vec3(nm.xy, max(nm.z, 0.05));
            N = normalize(mat3(T, B, N) * normalize(nmv));
        }
    }
    gAlbedo = vec4(base.rgb, base.a);
    gNormal = vec4(N, uHasNormalMap == 1 ? 1.0 : 0.0);
    gAux = vec4(base.rgb * uEmissive, 1.0);
}
)GLSL";

const char *kDeferredLightingVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main()
{
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

const char *kDeferredLightingFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uAlbedo;
uniform sampler2D uNormal;
uniform sampler2D uAux;
uniform sampler2D uDepth;
uniform sampler2D uShadow;
uniform int uShadowEnabled;
uniform mat4 uInvViewProj;
uniform mat4 uLightViewProj;
uniform vec3 uLightDir;
uniform vec3 uLightColor;
uniform float uLightIntensity;
uniform float uAmbient;
uniform int uLightCount;
uniform vec3 uLightPos[8];
uniform vec3 uLightColorArr[8];
uniform float uLightRadius[8];
uniform vec4 uShadowTexel;
uniform vec3 uBackground;
uniform float uBackgroundScale;
out vec4 FragColor;
void main()
{
    float depth = texture(uDepth, vUV).r;
    if (depth >= 0.99999) {
        FragColor = vec4(uBackground * uBackgroundScale, 1.0);
        return;
    }
    vec3 albedo = texture(uAlbedo, vUV).rgb;
    vec3 normal_raw = texture(uNormal, vUV).xyz;
    vec3 aux = texture(uAux, vUV).rgb;
    vec4 ndc = vec4(vUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 wp = uInvViewProj * ndc;
    vec3 world = wp.xyz / wp.w;
    vec3 N = normalize(normal_raw);
    vec3 L = normalize(-uLightDir);
    float shadow = 1.0;
    if (uShadowEnabled == 1) {
        vec4 lp = uLightViewProj * vec4(world, 1.0);
        vec3 proj = lp.xyz / lp.w * 0.5 + 0.5;
        if (proj.x > 0.0 && proj.x < 1.0 && proj.y > 0.0 && proj.y < 1.0 &&
            proj.z > 0.0 && proj.z < 1.0) {
            float bias = 0.0025;
            float sum = 0.0;
            for (int x = -1; x <= 1; ++x) {
                for (int y = -1; y <= 1; ++y) {
                    vec2 uv = proj.xy + vec2(float(x), float(y)) * uShadowTexel.xy;
                    float d = texture(uShadow, uv).r;
                    sum += (proj.z - bias <= d) ? 1.0 : 0.0;
                }
            }
            shadow = sum / 9.0;
        }
    }
    float ndl = max(dot(N, L), 0.0);
    vec3 color = albedo * (uAmbient + uLightColor * uLightIntensity * ndl * shadow) + aux;
    for (int i = 0; i < uLightCount && i < 8; ++i) {
        vec3 toL = uLightPos[i] - world;
        float d2 = dot(toL, toL);
        float r = uLightRadius[i];
        if (d2 < r * r && r > 1e-4) {
            float d = sqrt(d2);
            float att = clamp(1.0 - d / r, 0.0, 1.0);
            att *= att;
            vec3 l = toL / max(d, 1e-3);
            color += albedo * uLightColorArr[i] * att * max(dot(N, l), 0.0);
        }
    }
    FragColor = vec4(color, 1.0);
}
)GLSL";

const char *kDeferredCompositeVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main()
{
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

const char *kDeferredCompositeFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uHdrTex;
uniform float uExposure;
uniform float uVignette;
uniform int uTonemap;
out vec4 FragColor;
void main()
{
    vec3 c = texture(uHdrTex, vUV).rgb * uExposure;
    if (uTonemap == 1) {
        const float a = 2.51, b = 0.03, cc = 2.43, d = 0.59, e = 0.14;
        c = clamp((c * (a * c + b)) / (c * (cc * c + d) + e), 0.0, 1.0);
    } else {
        c = c / (vec3(1.0) + c);
    }
    vec2 centered = vUV * 2.0 - 1.0;
    float vig = clamp(1.0 - uVignette * dot(centered, centered) * 0.5, 0.0, 1.0);
    c *= vig;
    FragColor = vec4(c, 1.0);
}
)GLSL";

const rhi::VertexAttribute kMeshAttrs[3] = {
    {0, 3, 0, rhi::VertexAttribType::Float, 0},
    {1, 3, 12, rhi::VertexAttribType::Float, 0},
    {2, 2, 24, rhi::VertexAttribType::Float, 0},
};

// 实例化布局：32 字节顶点流 + 96 字节实例流（mat4 列 loc3..6，tint loc7，params loc8）
const rhi::VertexAttribute kMeshInstancedAttrs[9] = {
    {0, 3, 0, rhi::VertexAttribType::Float, 0},
    {1, 3, 12, rhi::VertexAttribType::Float, 0},
    {2, 2, 24, rhi::VertexAttribType::Float, 0},
    {3, 4, 0, rhi::VertexAttribType::Float, 1},
    {4, 4, 16, rhi::VertexAttribType::Float, 1},
    {5, 4, 32, rhi::VertexAttribType::Float, 1},
    {6, 4, 48, rhi::VertexAttribType::Float, 1},
    {7, 4, 64, rhi::VertexAttribType::Float, 1},
    {8, 4, 80, rhi::VertexAttribType::Float, 1},
};

const char *kDeferredShadowInstancedVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 3) in mat4 aModel;
uniform mat4 uLightViewProj;
void main()
{
    gl_Position = uLightViewProj * aModel * vec4(aPos, 1.0);
}
)GLSL";

const char *kDeferredGBufferInstancedVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in mat4 aModel;
layout(location = 7) in vec4 aTint;
layout(location = 8) in vec4 aParams;
uniform mat4 uViewProj;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vTint;
out float vEmissive;
void main()
{
    vec4 wp = aModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = mat3(aModel) * aNormal;
    vUV = aUV;
    vTint = aTint;
    vEmissive = aParams.x;
    gl_Position = uViewProj * wp;
}
)GLSL";

const char *kDeferredGBufferInstancedFragmentShader = R"GLSL(
#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vTint;
in float vEmissive;
uniform sampler2D uAlbedo;
uniform int uHasTexture;
uniform sampler2D uNormalMap;
uniform int uHasNormalMap;
uniform float uNormalStrength;
uniform vec4 uTint;
uniform float uEmissive;
layout(location = 0) out vec4 gAlbedo;
layout(location = 1) out vec4 gNormal;
layout(location = 2) out vec4 gAux;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uAlbedo, vUV) : vec4(1.0);
    base *= uTint * vTint;
    vec3 N = normalize(vNormal);
    if (uHasNormalMap == 1) {
        vec3 nm = texture(uNormalMap, vUV).xyz * 2.0 - 1.0;
        nm.xy *= uNormalStrength;
        vec3 dp1 = dFdx(vWorldPos);
        vec3 dp2 = dFdy(vWorldPos);
        vec2 duv1 = dFdx(vUV);
        vec2 duv2 = dFdy(vUV);
        vec3 T = dp1 * duv2.y - dp2 * duv1.y;
        vec3 B = cross(N, T);
        float tl = length(T);
        float bl = length(B);
        if (tl > 1e-6 && bl > 1e-6) {
            T /= tl;
            B /= bl;
            vec3 nmv = vec3(nm.xy, max(nm.z, 0.05));
            N = normalize(mat3(T, B, N) * normalize(nmv));
        }
    }
    gAlbedo = vec4(base.rgb, base.a);
    gNormal = vec4(N, uHasNormalMap == 1 ? 1.0 : 0.0);
    gAux = vec4(base.rgb * (uEmissive * vEmissive), 1.0);
}
)GLSL";

const rhi::VertexAttribute kCubeAttrs[4] = {
    {0, 3, 0, rhi::VertexAttribType::Float, 0},
    {1, 3, 12, rhi::VertexAttribType::Float, 0},
    {2, 2, 24, rhi::VertexAttribType::Float, 0},
    {3, 2, 32, rhi::VertexAttribType::Float, 0},
};

const rhi::VertexAttribute kFullscreenAttrs[2] = {
    {0, 2, 0, rhi::VertexAttribType::Float, 0},
    {1, 2, 8, rhi::VertexAttribType::Float, 0},
};

const char *kCubeShadowVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uLightViewProj;
void main() { gl_Position = uLightViewProj * vec4(aPos, 1.0); }
)GLSL";

const char *kCubeGBufferVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec2 aLmUV;
uniform mat4 uMVP;
uniform mat4 uView;
out vec3 vNormal;
out vec2 vUV;
out vec2 vLmUV;
void main()
{
    vNormal = mat3(uView) * aNormal;
    vUV = aUV;
    vLmUV = aLmUV;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kCubeGBufferFragmentShader = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec2 vUV;
in vec2 vLmUV;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform sampler2D uLightmap;
uniform int uHasLightmap;
uniform vec4 uTint;
layout(location = 0) out vec4 oAlbedo;
layout(location = 1) out vec4 oNormal;
layout(location = 2) out vec4 oAux;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uTexture, vUV) : vec4(1.0);
    vec3 lm = uHasLightmap == 1 ? texture(uLightmap, vLmUV).rgb : vec3(0.75);
    oAlbedo = vec4(base.rgb * uTint.rgb * lm, 1.0);
    oNormal = vec4(normalize(vNormal) * 0.5 + 0.5, 1.0);
    oAux = vec4(0.0, 0.0, 0.0, 1.0);
}
)GLSL";

// 延迟路径消费的网格名：MeshRendererComponent 或 AnimationComponent（动态网格）
const std::string *deferred_mesh_name(const scene::Scene &scene, scene::EntityId id)
{
    if (const auto *mr = scene.get_mesh_renderer(id)) {
        if (!mr->mesh_name.empty()) return &mr->mesh_name;
    }
    if (const auto *anim = scene.get_animation(id)) {
        if (!anim->mesh_name.empty()) return &anim->mesh_name;
    }
    return nullptr;
}

bool create_cube_gpu_buffers(rhi::Device &device, const DeferredCubeBinding &b,
                             world::LightmappedCubeMesh &mesh,
                             rhi::BufferHandle &vbo, rhi::BufferHandle &ibo)
{
    vbo = ibo = kInvalidHandle;
    if (!b.enabled()) return false;
    const world::LightmapSet empty_lm;
    if (!world::build_lightmapped_cube_mesh(*b.world,
                                            b.lightmaps ? *b.lightmaps : empty_lm,
                                            mesh, 1.0f, b.pvs, b.eye)) {
        return false;
    }
    rhi::BufferDesc vd{};
    vd.type = rhi::BufferType::Vertex;
    vd.usage = rhi::BufferUsage::Static;
    vd.size_bytes = static_cast<u32>(mesh.vertices.size() * sizeof(world::CubeVertex));
    vbo = device.create_buffer(vd, mesh.vertices.data());
    if (vbo == kInvalidHandle) return false;
    rhi::BufferDesc id{};
    id.type = rhi::BufferType::Index;
    id.usage = rhi::BufferUsage::Static;
    id.size_bytes = static_cast<u32>(mesh.indices.size() * sizeof(u32));
    ibo = device.create_buffer(id, mesh.indices.data());
    if (ibo == kInvalidHandle) {
        device.destroy_buffer(vbo);
        vbo = kInvalidHandle;
        return false;
    }
    return true;
}

}  // namespace

DeferredRenderer::DeferredRenderer() = default;

DeferredRenderer::~DeferredRenderer() = default;

bool DeferredRenderer::create_targets(rhi::Device &device)
{
    // G-buffer：3 张 RGBA16F 颜色附件 + 可采样深度纹理
    rhi::FramebufferDesc gb{};
    gb.width = width_;
    gb.height = height_;
    gb.color_format = rhi::TextureFormat::RGBA16F;
    gb.color_attachment_count = 3;
    gb.color_formats[0] = rhi::TextureFormat::RGBA16F;
    gb.color_formats[1] = rhi::TextureFormat::RGBA16F;
    gb.color_formats[2] = rhi::TextureFormat::RGBA16F;
    gb.depth = true;
    gb.depth_texture = true;
    gb.samples = 1;
    gbuffer_fbo_ = device.create_framebuffer(gb);
    if (gbuffer_fbo_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create G-buffer MRT framebuffer %ux%u", width_,
            height_);
        return false;
    }
    gbuffer_albedo_ = device.framebuffer_color_texture(gbuffer_fbo_, 0);
    gbuffer_normal_ = device.framebuffer_color_texture(gbuffer_fbo_, 1);
    gbuffer_aux_ = device.framebuffer_color_texture(gbuffer_fbo_, 2);
    gbuffer_depth_ = device.framebuffer_depth_texture(gbuffer_fbo_);
    if (gbuffer_albedo_ == kInvalidHandle || gbuffer_normal_ == kInvalidHandle ||
        gbuffer_aux_ == kInvalidHandle || gbuffer_depth_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: G-buffer attachments incomplete");
        destroy_targets(device);
        return false;
    }

    // HDR 光照结果目标
    rhi::FramebufferDesc hdr{};
    hdr.width = width_;
    hdr.height = height_;
    hdr.color_format = rhi::TextureFormat::RGBA16F;
    hdr.color_attachment_count = 1;
    hdr.depth = false;
    hdr.samples = 1;
    hdr_fbo_ = device.create_framebuffer(hdr);
    if (hdr_fbo_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create HDR target");
        destroy_targets(device);
        return false;
    }
    hdr_color_ = device.framebuffer_color_texture(hdr_fbo_, 0);
    if (hdr_color_ == kInvalidHandle) {
        destroy_targets(device);
        return false;
    }

    // 阴影深度贴图（深度专用 FBO + 可采样深度纹理）
    rhi::FramebufferDesc sh{};
    sh.width = shadow_size_;
    sh.height = shadow_size_;
    sh.color_attachment_count = 0;
    sh.depth = false;
    sh.depth_texture = true;
    sh.samples = 1;
    shadow_fbo_ = device.create_framebuffer(sh);
    if (shadow_fbo_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create shadow depth framebuffer %ux%u",
            shadow_size_, shadow_size_);
        destroy_targets(device);
        return false;
    }
    shadow_tex_ = device.framebuffer_depth_texture(shadow_fbo_);
    if (shadow_tex_ == kInvalidHandle) {
        destroy_targets(device);
        return false;
    }
    return true;
}

void DeferredRenderer::destroy_targets(rhi::Device &device)
{
    if (shadow_fbo_ != kInvalidHandle) {
        device.destroy_framebuffer(shadow_fbo_);
        shadow_fbo_ = kInvalidHandle;
        shadow_tex_ = kInvalidHandle;
    }
    if (hdr_fbo_ != kInvalidHandle) {
        device.destroy_framebuffer(hdr_fbo_);
        hdr_fbo_ = kInvalidHandle;
        hdr_color_ = kInvalidHandle;
    }
    if (gbuffer_fbo_ != kInvalidHandle) {
        device.destroy_framebuffer(gbuffer_fbo_);
        gbuffer_fbo_ = kInvalidHandle;
        gbuffer_albedo_ = kInvalidHandle;
        gbuffer_normal_ = kInvalidHandle;
        gbuffer_aux_ = kInvalidHandle;
        gbuffer_depth_ = kInvalidHandle;
    }
}

bool DeferredRenderer::init(rhi::Device &device, u32 width, u32 height, u32 shadow_size)
{
    shutdown(device);
    if (width == 0 || height == 0 || shadow_size == 0) {
        log(LogLevel::Error, "deferred: invalid target size %ux%u shadow=%u", width, height,
            shadow_size);
        return false;
    }
    width_ = width;
    height_ = height;
    shadow_size_ = shadow_size;

    shadow_pipeline_ = make_pipeline(device, kDeferredShadowVertexShader,
                                     kDeferredShadowFragmentShader, kMeshAttrs, 1, 32, true, true,
                                     false, false);
    gbuffer_pipeline_ = make_pipeline(device, kDeferredGBufferVertexShader,
                                      kDeferredGBufferFragmentShader, kMeshAttrs, 3, 32, true,
                                      true, true, false);
    lighting_pipeline_ = make_pipeline(device, kDeferredLightingVertexShader,
                                       kDeferredLightingFragmentShader, kFullscreenAttrs, 2, 16,
                                       false, false, false, false);
    composite_pipeline_ = make_pipeline(device, kDeferredCompositeVertexShader,
                                        kDeferredCompositeFragmentShader, kFullscreenAttrs, 2, 16,
                                        false, false, false, false);
    cube_shadow_pipeline_ = make_pipeline(device, kCubeShadowVertexShader,
                                          kDeferredShadowFragmentShader, kCubeAttrs, 1, 40,
                                          true, true, false, false);
    cube_gbuffer_pipeline_ = make_pipeline(device, kCubeGBufferVertexShader,
                                           kCubeGBufferFragmentShader, kCubeAttrs, 4, 40,
                                           true, true, true, false);
    shadow_instanced_pipeline_ = make_pipeline(device, kDeferredShadowInstancedVertexShader,
                                               kDeferredShadowFragmentShader,
                                               kMeshInstancedAttrs, 9, 32, true, true,
                                               false, false, nullptr, 0, 96);
    gbuffer_instanced_pipeline_ = make_pipeline(device,
                                                kDeferredGBufferInstancedVertexShader,
                                                kDeferredGBufferInstancedFragmentShader,
                                                kMeshInstancedAttrs, 9, 32, true, true,
                                                true, false, nullptr, 0, 96);
    if (shadow_pipeline_ == kInvalidHandle || gbuffer_pipeline_ == kInvalidHandle ||
        lighting_pipeline_ == kInvalidHandle || composite_pipeline_ == kInvalidHandle ||
        cube_shadow_pipeline_ == kInvalidHandle || cube_gbuffer_pipeline_ == kInvalidHandle ||
        shadow_instanced_pipeline_ == kInvalidHandle ||
        gbuffer_instanced_pipeline_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create pipelines");
        shutdown(device);
        return false;
    }

    const FullscreenVertex quad[4] = {
        {-1.0f, -1.0f, 0.0f, 0.0f},
        {1.0f, -1.0f, 1.0f, 0.0f},
        {-1.0f, 1.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    rhi::BufferDesc vd{};
    vd.type = rhi::BufferType::Vertex;
    vd.usage = rhi::BufferUsage::Static;
    vd.size_bytes = sizeof(quad);
    fullscreen_vbo_ = device.create_buffer(vd, quad);
    if (fullscreen_vbo_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create fullscreen quad buffer");
        shutdown(device);
        return false;
    }

    rhi::BufferDesc ivd{};
    ivd.type = rhi::BufferType::Vertex;
    ivd.usage = rhi::BufferUsage::Dynamic;
    ivd.size_bytes = sizeof(scene::InstanceItem) * scene::kInstanceChunkSize;
    instance_vbo_ = device.create_buffer(ivd, nullptr);
    if (instance_vbo_ == kInvalidHandle) {
        log(LogLevel::Error, "deferred: failed to create instance buffer");
        shutdown(device);
        return false;
    }

    if (!create_targets(device)) {
        shutdown(device);
        return false;
    }
    initialized_ = true;
    log(LogLevel::Info, "deferred renderer initialized: %ux%u, G-buffer 3xRGBA16F + depth tex, "
                        "shadow %ux%u depth tex", width_, height_, shadow_size_, shadow_size_);
    return true;
}

void DeferredRenderer::shutdown(rhi::Device &device)
{
    destroy_targets(device);
    if (fullscreen_vbo_ != kInvalidHandle) {
        device.destroy_buffer(fullscreen_vbo_);
        fullscreen_vbo_ = kInvalidHandle;
    }
    if (instance_vbo_ != kInvalidHandle) {
        device.destroy_buffer(instance_vbo_);
        instance_vbo_ = kInvalidHandle;
    }
    const rhi::PipelineHandle pipes[8] = {shadow_pipeline_, gbuffer_pipeline_,
                                          lighting_pipeline_, composite_pipeline_,
                                          cube_shadow_pipeline_, cube_gbuffer_pipeline_,
                                          shadow_instanced_pipeline_,
                                          gbuffer_instanced_pipeline_};
    for (rhi::PipelineHandle p : pipes) {
        if (p != kInvalidHandle) device.destroy_pipeline(p);
    }
    shadow_pipeline_ = gbuffer_pipeline_ = lighting_pipeline_ = composite_pipeline_ =
        cube_shadow_pipeline_ = cube_gbuffer_pipeline_ = shadow_instanced_pipeline_ =
            gbuffer_instanced_pipeline_ = kInvalidHandle;
    initialized_ = false;
}

bool DeferredRenderer::resize(rhi::Device &device, u32 width, u32 height)
{
    if (!initialized_) return false;
    if (width == 0 || height == 0) return false;
    width_ = width;
    height_ = height;
    // 只重建 G-buffer 与 HDR，阴影贴图尺寸不变
    if (hdr_fbo_ != kInvalidHandle) {
        device.destroy_framebuffer(hdr_fbo_);
        hdr_fbo_ = kInvalidHandle;
        hdr_color_ = kInvalidHandle;
    }
    if (gbuffer_fbo_ != kInvalidHandle) {
        device.destroy_framebuffer(gbuffer_fbo_);
        gbuffer_fbo_ = kInvalidHandle;
        gbuffer_albedo_ = gbuffer_normal_ = gbuffer_aux_ = gbuffer_depth_ = kInvalidHandle;
    }
    rhi::FramebufferDesc gb{};
    gb.width = width_;
    gb.height = height_;
    gb.color_format = rhi::TextureFormat::RGBA16F;
    gb.color_attachment_count = 3;
    gb.color_formats[0] = rhi::TextureFormat::RGBA16F;
    gb.color_formats[1] = rhi::TextureFormat::RGBA16F;
    gb.color_formats[2] = rhi::TextureFormat::RGBA16F;
    gb.depth = true;
    gb.depth_texture = true;
    gb.samples = 1;
    gbuffer_fbo_ = device.create_framebuffer(gb);
    if (gbuffer_fbo_ == kInvalidHandle) return false;
    gbuffer_albedo_ = device.framebuffer_color_texture(gbuffer_fbo_, 0);
    gbuffer_normal_ = device.framebuffer_color_texture(gbuffer_fbo_, 1);
    gbuffer_aux_ = device.framebuffer_color_texture(gbuffer_fbo_, 2);
    gbuffer_depth_ = device.framebuffer_depth_texture(gbuffer_fbo_);
    rhi::FramebufferDesc hdr{};
    hdr.width = width_;
    hdr.height = height_;
    hdr.color_format = rhi::TextureFormat::RGBA16F;
    hdr.color_attachment_count = 1;
    hdr.depth = false;
    hdr.samples = 1;
    hdr_fbo_ = device.create_framebuffer(hdr);
    if (hdr_fbo_ == kInvalidHandle) return false;
    hdr_color_ = device.framebuffer_color_texture(hdr_fbo_, 0);
    return gbuffer_albedo_ != kInvalidHandle && gbuffer_normal_ != kInvalidHandle &&
           gbuffer_aux_ != kInvalidHandle && gbuffer_depth_ != kInvalidHandle &&
           hdr_color_ != kInvalidHandle;
}

void DeferredRenderer::compute_light_matrix(const scene::Scene &scene, const DeferredConfig &cfg)
{
    Aabb bounds;
    for (scene::EntityId id : scene.entities()) {
        if (!deferred_mesh_name(scene, id)) continue;
        const Aabb wb = scene.world_bounds(id);
        if (wb.valid()) bounds.expand(wb);
    }
    if (!bounds.valid()) {
        bounds.lo = {-2.0f, -2.0f, -2.0f};
        bounds.hi = {2.0f, 2.0f, 2.0f};
    }
    const vec3 center = bounds.center();
    vec3 ext = bounds.extent();
    f32 radius = std::max({ext.x, ext.y, ext.z, 1.0f}) * 1.8f;
    vec3 dir = cfg.light_dir;
    if (dir.length() < 1e-5f) dir = {0.0f, -1.0f, 0.0f};
    dir = dir.normalized();
    const vec3 eye = center - dir * (radius * 2.0f + 2.0f);
    const vec3 up = std::fabs(dir.y) > 0.98f ? vec3{0.0f, 0.0f, 1.0f} : vec3{0.0f, 1.0f, 0.0f};
    const mat4 light_view = mat4::look_at(eye, center, up);
    const mat4 light_proj = mat4::ortho(-radius, radius, -radius, radius, 0.05f,
                                         radius * 4.0f + 8.0f);
    light_view_proj_ = light_proj * light_view;
}

bool DeferredRenderer::render_shadow(rhi::Device &device, const scene::Scene &scene,
                                     const DeferredConfig &cfg, DeferredStats *stats,
                                     const std::vector<scene::InstanceBatch> *instances)
{
    if (!initialized_) return false;
    compute_light_matrix(scene, cfg);
    device.bind_framebuffer(shadow_fbo_);
    device.set_viewport(0, 0, shadow_size_, shadow_size_);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    u32 draws = 0;
    device.bind_pipeline(shadow_pipeline_);
    for (scene::EntityId id : scene.entities()) {
        // 阴影投射同时包含静态 MeshRenderer 与动画动态网格（AnimationComponent）
        const std::string *mesh_name = deferred_mesh_name(scene, id);
        if (!mesh_name) continue;
        const resource::MeshResource *mesh = scene.registry().find_mesh(*mesh_name);
        if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle) continue;
        const mat4 model = scene.world_matrix(id);
        device.bind_vertex_buffer(mesh->vbo);
        device.bind_index_buffer(mesh->ibo);
        device.set_uniform_mat4(shadow_pipeline_, "uModel", model.m);
        device.set_uniform_mat4(shadow_pipeline_, "uLightViewProj", light_view_proj_.m);
        for (const auto &sub : mesh->cpu.submeshes) {
            device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                                rhi::IndexType::U32, sub.index_offset * sizeof(u32));
            ++draws;
        }
    }
    if (instances && instance_vbo_ != kInvalidHandle) {
        device.bind_pipeline(shadow_instanced_pipeline_);
        device.set_uniform_mat4(shadow_instanced_pipeline_, "uLightViewProj",
                                light_view_proj_.m);
        for (const scene::InstanceBatch &batch : *instances) {
            if (batch.instances.empty()) continue;
            const resource::MeshResource *mesh = scene.registry().find_mesh(batch.mesh_name);
            if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle ||
                batch.submesh_index >= mesh->cpu.submeshes.size()) {
                continue;
            }
            const auto &sub = mesh->cpu.submeshes[batch.submesh_index];
            const u32 total = static_cast<u32>(batch.instances.size());
            for (u32 first = 0; first < total; first += scene::kInstanceChunkSize) {
                const u32 count = std::min(scene::kInstanceChunkSize, total - first);
                if (!device.update_buffer(instance_vbo_, batch.instances.data() + first,
                                          count * static_cast<u32>(sizeof(scene::InstanceItem)),
                                          0)) {
                    break;
                }
                device.bind_vertex_buffer(mesh->vbo);
                device.bind_instance_buffer(instance_vbo_);
                device.bind_index_buffer(mesh->ibo);
                device.draw_indexed_instanced(rhi::PrimitiveType::Triangles, sub.index_count,
                                              rhi::IndexType::U32, count,
                                              sub.index_offset * sizeof(u32));
                ++draws;
            }
        }
        device.bind_pipeline(shadow_pipeline_);
    }
    if (cube_binding_.enabled()) {
        world::LightmappedCubeMesh cm;
        rhi::BufferHandle vbo, ibo;
        if (create_cube_gpu_buffers(device, cube_binding_, cm, vbo, ibo)) {
            device.bind_pipeline(cube_shadow_pipeline_);
            device.bind_vertex_buffer(vbo);
            device.bind_index_buffer(ibo);
            device.set_uniform_mat4(cube_shadow_pipeline_, "uLightViewProj", light_view_proj_.m);
            for (const auto &sub : cm.submeshes) {
                device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                                    rhi::IndexType::U32, sub.index_offset * sizeof(u32));
                ++draws;
            }
            device.destroy_buffer(ibo);
            device.destroy_buffer(vbo);
        }
    }
    device.bind_framebuffer(kInvalidHandle);
    if (stats) {
        stats->shadow_size = shadow_size_;
        stats->shadow_casters = draws;
    }
    return true;
}

bool DeferredRenderer::render_gbuffer(rhi::Device &device, const scene::Scene &scene,
                                      const world::Frustum &frustum, const vec3 &eye,
                                      const mat4 &view, const mat4 &proj,
                                      const DeferredConfig &cfg, DeferredStats *stats,
                                      const std::vector<scene::InstanceBatch> *instances)
{
    if (!initialized_) return false;
    const mat4 view_proj = proj * view;
    inv_view_proj_ = view_proj.invert();
    std::vector<scene::RenderItem> items;
    scene.build_render_list(frustum, eye, items);

    device.bind_framebuffer(gbuffer_fbo_);
    device.set_viewport(0, 0, width_, height_);
    device.clear(cfg.clear_color[0], cfg.clear_color[1], cfg.clear_color[2], cfg.clear_color[3]);
    device.bind_pipeline(gbuffer_pipeline_);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_sampler(1, kInvalidHandle);
    device.set_uniform_i32(gbuffer_pipeline_, "uAlbedo", 0);
    device.set_uniform_i32(gbuffer_pipeline_, "uNormalMap", 1);
    device.set_uniform_mat4(gbuffer_pipeline_, "uViewProj", view_proj.m);
    u32 draws = 0;
    u32 normal_mapped = 0;
    for (const scene::RenderItem &item : items) {
        const resource::MeshResource *mesh = scene.registry().find_mesh(item.mesh_name);
        if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle ||
            item.submesh_index >= mesh->cpu.submeshes.size()) {
            continue;
        }
        const auto &sub = mesh->cpu.submeshes[item.submesh_index];
        const resource::MaterialResource *mat = scene.registry().find_material(item.material_name);
        const bool has_tex = mat && mat->texture != kInvalidHandle &&
                             item.pipeline_kind != "solid" && item.pipeline_kind != "panel";
        const bool has_nmap = cfg.normal_maps && mat && mat->normal_texture != kInvalidHandle;
        vec4 tint = item.tint;
        if (mat) {
            tint.x *= mat->slot.tint.x;
            tint.y *= mat->slot.tint.y;
            tint.z *= mat->slot.tint.z;
            tint.w *= mat->slot.tint.w;
        }
        f32 emissive = (mat ? mat->slot.emissive : 1.0f) *
                       (item.emissive ? item.emissive_scale : 1.0f);
        f32 extra = std::max(emissive - 1.0f, 0.0f);
        device.bind_vertex_buffer(mesh->vbo);
        device.bind_index_buffer(mesh->ibo);
        device.bind_texture(0, has_tex ? mat->texture : kInvalidHandle);
        device.bind_texture(1, has_nmap ? mat->normal_texture : kInvalidHandle);
        device.set_uniform_mat4(gbuffer_pipeline_, "uModel", item.model.m);
        device.set_uniform_vec4(gbuffer_pipeline_, "uTint", tint.x, tint.y, tint.z, tint.w);
        device.set_uniform_f32(gbuffer_pipeline_, "uEmissive", extra);
        device.set_uniform_i32(gbuffer_pipeline_, "uHasTexture", has_tex ? 1 : 0);
        device.set_uniform_i32(gbuffer_pipeline_, "uHasNormalMap", has_nmap ? 1 : 0);
        device.set_uniform_f32(gbuffer_pipeline_, "uNormalStrength",
                               mat ? mat->slot.normal_strength : 1.0f);
        device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count, rhi::IndexType::U32,
                            sub.index_offset * sizeof(u32));
        ++draws;
        if (has_nmap) ++normal_mapped;
    }
    if (instances && instance_vbo_ != kInvalidHandle) {
        device.bind_pipeline(gbuffer_instanced_pipeline_);
        device.set_uniform_mat4(gbuffer_instanced_pipeline_, "uViewProj", view_proj.m);
        device.set_uniform_i32(gbuffer_instanced_pipeline_, "uAlbedo", 0);
        device.set_uniform_i32(gbuffer_instanced_pipeline_, "uNormalMap", 1);
        for (const scene::InstanceBatch &batch : *instances) {
            if (batch.instances.empty()) continue;
            const resource::MeshResource *mesh = scene.registry().find_mesh(batch.mesh_name);
            if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle ||
                batch.submesh_index >= mesh->cpu.submeshes.size()) {
                continue;
            }
            const auto &sub = mesh->cpu.submeshes[batch.submesh_index];
            const resource::MaterialResource *mat =
                scene.registry().find_material(batch.material_name);
            const bool has_tex = mat && mat->texture != kInvalidHandle &&
                                 batch.pipeline_kind != "solid" &&
                                 batch.pipeline_kind != "panel";
            const bool has_nmap = cfg.normal_maps && mat &&
                                  mat->normal_texture != kInvalidHandle;
            vec4 tint = batch.tint;
            if (mat) {
                tint.x *= mat->slot.tint.x;
                tint.y *= mat->slot.tint.y;
                tint.z *= mat->slot.tint.z;
                tint.w *= mat->slot.tint.w;
            }
            const f32 emissive = (mat ? mat->slot.emissive : 1.0f) *
                                 (batch.emissive ? batch.emissive_scale : 1.0f);

            device.bind_texture(0, has_tex ? mat->texture : kInvalidHandle);
            device.bind_texture(1, has_nmap ? mat->normal_texture : kInvalidHandle);
            device.set_uniform_vec4(gbuffer_instanced_pipeline_, "uTint", tint.x, tint.y,
                                    tint.z, tint.w);
            device.set_uniform_f32(gbuffer_instanced_pipeline_, "uEmissive",
                                   std::max(emissive - 1.0f, 0.0f));
            device.set_uniform_i32(gbuffer_instanced_pipeline_, "uHasTexture",
                                   has_tex ? 1 : 0);
            device.set_uniform_i32(gbuffer_instanced_pipeline_, "uHasNormalMap",
                                   has_nmap ? 1 : 0);
            device.set_uniform_f32(gbuffer_instanced_pipeline_, "uNormalStrength",
                                   mat ? mat->slot.normal_strength : 1.0f);
            const u32 total = static_cast<u32>(batch.instances.size());
            for (u32 first = 0; first < total; first += scene::kInstanceChunkSize) {
                const u32 count = std::min(scene::kInstanceChunkSize, total - first);
                if (!device.update_buffer(instance_vbo_, batch.instances.data() + first,
                                          count * static_cast<u32>(sizeof(scene::InstanceItem)),
                                          0)) {
                    break;
                }
                device.bind_vertex_buffer(mesh->vbo);
                device.bind_instance_buffer(instance_vbo_);
                device.bind_index_buffer(mesh->ibo);
                device.draw_indexed_instanced(rhi::PrimitiveType::Triangles, sub.index_count,
                                              rhi::IndexType::U32, count,
                                              sub.index_offset * sizeof(u32));
                ++draws;
            }
            if (has_nmap) ++normal_mapped;
        }
        device.bind_pipeline(gbuffer_pipeline_);
    }
    if (cube_binding_.enabled()) {
        world::LightmappedCubeMesh cm;
        rhi::BufferHandle vbo, ibo;
        if (create_cube_gpu_buffers(device, cube_binding_, cm, vbo, ibo)) {
            device.bind_pipeline(cube_gbuffer_pipeline_);
            device.bind_vertex_buffer(vbo);
            device.bind_index_buffer(ibo);
            device.set_uniform_mat4(cube_gbuffer_pipeline_, "uMVP", view_proj.m);
            device.set_uniform_mat4(cube_gbuffer_pipeline_, "uView", view.m);
            device.set_uniform_i32(cube_gbuffer_pipeline_, "uHasTexture", 0);
            device.set_uniform_i32(cube_gbuffer_pipeline_, "uTexture", 0);
            device.set_uniform_vec4(cube_gbuffer_pipeline_, "uTint",
                                    1.0f, 1.0f, 1.0f, 1.0f);
            for (const auto &sub : cm.submeshes) {
                bool has_lm = false;
                if (cube_binding_.lightmap_textures &&
                    sub.atlas_id < cube_binding_.lightmap_textures->size()) {
                    const rhi::TextureHandle tex = (*cube_binding_.lightmap_textures)[sub.atlas_id];
                    if (tex != kInvalidHandle) {
                        device.bind_texture(1, tex);
                        has_lm = true;
                    }
                }
                if (!has_lm) device.bind_texture(1, kInvalidHandle);
                device.set_uniform_i32(cube_gbuffer_pipeline_, "uHasLightmap", has_lm ? 1 : 0);
                device.set_uniform_i32(cube_gbuffer_pipeline_, "uLightmap", 1);
                device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                                    rhi::IndexType::U32, sub.index_offset * sizeof(u32));
                ++draws;
            }
            device.destroy_buffer(ibo);
            device.destroy_buffer(vbo);
        }
    }
    device.bind_texture(0, kInvalidHandle);
    device.bind_texture(1, kInvalidHandle);
    device.bind_framebuffer(kInvalidHandle);
    if (stats) {
        stats->gbuffer_attachments = 3;
        stats->geometry_draws = draws;
        stats->normal_mapped = normal_mapped;
    }
    return true;
}

bool DeferredRenderer::render_lighting(rhi::Device &device, const scene::Scene &scene,
                                       const DeferredConfig &cfg, DeferredStats *stats)
{
    if (!initialized_) return false;
    // 收集点光源（最多 8 个）
    struct LightData {
        vec3 pos;
        vec3 color;
        f32 radius;
    };
    std::vector<LightData> lights;
    for (scene::EntityId id : scene.entities()) {
        const auto *light = scene.get_light(id);
        if (!light || lights.size() >= 8) continue;
        const auto *tr = scene.get_transform(id);
        const vec3 pos = tr ? tr->position : vec3{};
        lights.push_back({pos, {light->color.x * light->intensity, light->color.y * light->intensity,
                                light->color.z * light->intensity},
                          light->radius});
    }

    device.bind_framebuffer(hdr_fbo_);
    device.set_viewport(0, 0, width_, height_);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(lighting_pipeline_);
    device.bind_vertex_buffer(fullscreen_vbo_);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_sampler(1, kInvalidHandle);
    device.bind_sampler(2, kInvalidHandle);
    device.bind_sampler(3, kInvalidHandle);
    device.bind_sampler(4, kInvalidHandle);
    device.bind_texture(0, gbuffer_albedo_);
    device.bind_texture(1, gbuffer_normal_);
    device.bind_texture(2, gbuffer_aux_);
    device.bind_texture(3, gbuffer_depth_);
    device.bind_texture(4, shadow_tex_);
    device.set_uniform_i32(lighting_pipeline_, "uAlbedo", 0);
    device.set_uniform_i32(lighting_pipeline_, "uNormal", 1);
    device.set_uniform_i32(lighting_pipeline_, "uAux", 2);
    device.set_uniform_i32(lighting_pipeline_, "uDepth", 3);
    device.set_uniform_i32(lighting_pipeline_, "uShadow", 4);
    device.set_uniform_i32(lighting_pipeline_, "uShadowEnabled", cfg.shadows ? 1 : 0);
    device.set_uniform_mat4(lighting_pipeline_, "uInvViewProj", inv_view_proj_.m);
    device.set_uniform_mat4(lighting_pipeline_, "uLightViewProj", light_view_proj_.m);
    const vec3 dir = cfg.light_dir.length() > 1e-5f ? cfg.light_dir.normalized()
                                                    : vec3{0.0f, -1.0f, 0.0f};
    device.set_uniform_vec3(lighting_pipeline_, "uLightDir", dir.x, dir.y, dir.z);
    device.set_uniform_vec3(lighting_pipeline_, "uLightColor", cfg.light_color.x,
                            cfg.light_color.y, cfg.light_color.z);
    device.set_uniform_f32(lighting_pipeline_, "uLightIntensity", cfg.light_intensity);
    device.set_uniform_f32(lighting_pipeline_, "uAmbient", cfg.ambient);
    const f32 stexel = shadow_size_ > 0 ? 1.0f / static_cast<f32>(shadow_size_) : 0.0f;
    device.set_uniform_vec4(lighting_pipeline_, "uShadowTexel", stexel, stexel, 0.0f, 0.0f);
    device.set_uniform_vec3(lighting_pipeline_, "uBackground", cfg.clear_color[0],
                            cfg.clear_color[1], cfg.clear_color[2]);
    device.set_uniform_f32(lighting_pipeline_, "uBackgroundScale", cfg.background_scale);
    device.set_uniform_i32(lighting_pipeline_, "uLightCount", static_cast<i32>(lights.size()));
    for (std::size_t i = 0; i < lights.size(); ++i) {
        char name[64];
        std::snprintf(name, sizeof(name), "uLightPos[%zu]", i);
        device.set_uniform_vec3(lighting_pipeline_, name, lights[i].pos.x, lights[i].pos.y,
                                lights[i].pos.z);
        std::snprintf(name, sizeof(name), "uLightColorArr[%zu]", i);
        device.set_uniform_vec3(lighting_pipeline_, name, lights[i].color.x, lights[i].color.y,
                                lights[i].color.z);
        std::snprintf(name, sizeof(name), "uLightRadius[%zu]", i);
        device.set_uniform_f32(lighting_pipeline_, name, lights[i].radius);
    }
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    device.bind_texture(0, kInvalidHandle);
    device.bind_texture(1, kInvalidHandle);
    device.bind_texture(2, kInvalidHandle);
    device.bind_texture(3, kInvalidHandle);
    device.bind_texture(4, kInvalidHandle);
    device.bind_framebuffer(kInvalidHandle);
    if (stats) stats->lights = static_cast<u32>(lights.size());
    return true;
}

bool DeferredRenderer::render_composite(rhi::Device &device, u32 win_w, u32 win_h,
                                        const DeferredConfig &cfg)
{
    if (!initialized_) return false;
    if (win_w == 0 || win_h == 0) {
        win_w = width_;
        win_h = height_;
    }
    device.bind_framebuffer(kInvalidHandle);
    device.set_viewport(0, 0, win_w, win_h);
    device.clear(cfg.clear_color[0], cfg.clear_color[1], cfg.clear_color[2], cfg.clear_color[3]);
    device.bind_pipeline(composite_pipeline_);
    device.bind_vertex_buffer(fullscreen_vbo_);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_texture(0, hdr_color_);
    device.set_uniform_i32(composite_pipeline_, "uHdrTex", 0);
    device.set_uniform_f32(composite_pipeline_, "uExposure", cfg.exposure);
    device.set_uniform_f32(composite_pipeline_, "uVignette", cfg.vignette);
    device.set_uniform_i32(composite_pipeline_, "uTonemap", cfg.tonemap_aces ? 1 : 0);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    device.bind_texture(0, kInvalidHandle);
    return true;
}

bool DeferredRenderer::render(rhi::Device &device, const scene::Scene &scene,
                              const world::Frustum &frustum, const vec3 &eye, const mat4 &view,
                              const mat4 &proj, u32 win_w, u32 win_h, const DeferredConfig &cfg,
                              DeferredStats *stats,
                              const std::vector<scene::InstanceBatch> *instances)
{
    if (!initialized_) return false;
    DeferredStats local;
    DeferredStats *s = stats ? stats : &local;
    *s = DeferredStats{};
    if (cfg.shadows) {
        render_shadow(device, scene, cfg, s, instances);
        // 阴影 pass 会覆盖 light_view_proj_，这里已由 render_shadow 计算
    } else {
        compute_light_matrix(scene, cfg);
    }
    render_gbuffer(device, scene, frustum, eye, view, proj, cfg, s, instances);
    render_lighting(device, scene, cfg, s);
    render_composite(device, win_w, win_h, cfg);
    return true;
}

}  // namespace octa::render
