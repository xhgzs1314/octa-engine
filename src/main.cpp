#include "core/input.h"
#include "core/log.h"
#include "core/math.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"
#include "script/qot_host.h"
#include "script/scene_config.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace octa;

namespace {

constexpr int kKeyEscape = 0x1B;

// ---------------------------------------------------------------------------
// Shaders
// ---------------------------------------------------------------------------

const char *kCubeVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
uniform mat4 uMVP;
out vec2 vUV;
void main()
{
    vUV = aUV * 2.0;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kCubeFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
out vec4 FragColor;
void main()
{
    FragColor = texture(uTexture, vUV);
}
)GLSL";

const char *kPanelVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uMVP;
void main()
{
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kPanelFragmentShader = R"GLSL(
#version 330 core
uniform vec4 uColor;
out vec4 FragColor;
void main()
{
    FragColor = uColor;
}
)GLSL";

const char *kGridVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
uniform mat4 uMVP;
out vec4 vColor;
void main()
{
    vColor = aColor;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kGridFragmentShader = R"GLSL(
#version 330 core
in vec4 vColor;
out vec4 FragColor;
void main()
{
    FragColor = vColor;
}
)GLSL";

// M5：实例化发光立方体（实例属性：偏移 vec3 f32 + 颜色 vec4 u8 归一化），输出 HDR 亮度 > 1
const char *kGlowVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aOffset;
layout(location = 2) in vec4 aColor;
uniform mat4 uViewProj;
out vec4 vColor;
void main()
{
    vColor = aColor;
    vec3 world = aPos * 0.22 + aOffset;
    gl_Position = uViewProj * vec4(world, 1.0);
}
)GLSL";

const char *kGlowFragmentShader = R"GLSL(
#version 330 core
in vec4 vColor;
out vec4 FragColor;
void main()
{
    FragColor = vec4(vColor.rgb * 4.0, 1.0);
}
)GLSL";

// M5：RGTC1 压缩纹理发光面板（纹理参数 Nearest/Clamp，采样器对象 Linear/Repeat）
const char *kCompressedQuadVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
uniform mat4 uMVP;
out vec2 vUV;
void main()
{
    vUV = aUV;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kCompressedQuadFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
out vec4 FragColor;
void main()
{
    float r = texture(uTexture, vUV * 2.0).r;
    FragColor = vec4(r * 3.5, r * 1.6, r * 0.5, 1.0);
}
)GLSL";

const char *kPostVertexShader = R"GLSL(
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

// params = (vignette, bloom_intensity, bloom_threshold, exposure)
// texel  = (1/src_w, 1/src_h, blur_dir_x, blur_dir_y)
const char *kPostBrightFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uColorTex;
layout(std140) uniform PostParams
{
    vec4 params;
    vec4 texel;
};
out vec4 FragColor;
void main()
{
    vec3 c = texture(uColorTex, vUV).rgb;
    float l = max(c.r, max(c.g, c.b));
    float k = max(l - params.z, 0.0) / max(l, 1e-4);
    FragColor = vec4(c * k, 1.0);
}
)GLSL";

const char *kPostBlurFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uColorTex;
layout(std140) uniform PostParams
{
    vec4 params;
    vec4 texel;
};
out vec4 FragColor;
void main()
{
    vec2 step_uv = texel.xy * texel.zw;
    vec3 c = texture(uColorTex, vUV).rgb * 0.2270270270;
    c += (texture(uColorTex, vUV + step_uv * 1.3846153846).rgb +
          texture(uColorTex, vUV - step_uv * 1.3846153846).rgb) * 0.3162162162;
    c += (texture(uColorTex, vUV + step_uv * 3.2307692308).rgb +
          texture(uColorTex, vUV - step_uv * 3.2307692308).rgb) * 0.0702702703;
    FragColor = vec4(c, 1.0);
}
)GLSL";

const char *kPostCompositeFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uColorTex;
uniform sampler2D uBloomTex;
layout(std140) uniform PostParams
{
    vec4 params;
    vec4 texel;
};
out vec4 FragColor;
void main()
{
    vec3 hdr = texture(uColorTex, vUV).rgb;
    vec3 bloom = texture(uBloomTex, vUV).rgb;
    vec3 c = (hdr + bloom * params.y) * params.w;
    c = c / (vec3(1.0) + c); // Reinhard tone mapping
    vec2 centered = vUV * 2.0 - 1.0;
    float vig = clamp(1.0 - params.x * dot(centered, centered) * 0.5, 0.0, 1.0);
    c *= vig;
    FragColor = vec4(c, 1.0);
}
)GLSL";

// ---- verify 专用测试 shader ----

const char *kTestTextureVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
uniform vec4 uUV;
out vec2 vUV;
void main()
{
    vUV = uUV.xy;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

const char *kTestTextureFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
out vec4 FragColor;
void main()
{
    FragColor = texture(uTexture, vUV);
}
)GLSL";

const char *kTestInstancedVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aOffset;
layout(location = 2) in vec4 aColor;
out vec4 vColor;
void main()
{
    vColor = aColor;
    gl_Position = vec4(aPos * vec2(0.18, 0.7) + aOffset, 1.0);
}
)GLSL";

const char *kTestInstancedFragmentShader = R"GLSL(
#version 330 core
in vec4 vColor;
out vec4 FragColor;
void main()
{
    FragColor = vColor;
}
)GLSL";

const char *kTestSolidVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
void main()
{
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

const char *kTestSolidFragmentShader = R"GLSL(
#version 330 core
uniform vec4 uColor;
out vec4 FragColor;
void main()
{
    FragColor = uColor;
}
)GLSL";

// ---------------------------------------------------------------------------
// Scene data
// ---------------------------------------------------------------------------

struct CubeVertex {
    f32 x, y, z;
    f32 u, v;
};

struct PanelVertex {
    f32 x, y, z;
};

struct GridVertex {
    f32 x, y, z;
    f32 r, g, b, a;
};

struct FullscreenVertex {
    f32 x, y, u, v;
};

struct GlowVertex {
    f32 x, y, z;
};

struct GlowInstance {
    f32 x, y, z;
    u8 r, g, b, a;
};
static_assert(sizeof(GlowInstance) == 16, "GlowInstance layout must be 16 bytes");

struct TexQuadVertex {
    f32 x, y, z, u, v;
};

// std140：两个 vec4，共 32 字节
struct PostParams {
    f32 params[4];  // vignette, bloom_intensity, bloom_threshold, exposure
    f32 texel[4];   // 1/src_w, 1/src_h, blur_dir_x, blur_dir_y
};
static_assert(sizeof(PostParams) == 32, "PostParams std140 layout must be 32 bytes");

struct CameraView {
    vec3 eye{};
    vec3 target{};
    f32 fov_deg = 55.0f;
};

struct OrbitCamera {
    vec3 target{};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    f32 distance = 4.0f;
    f32 fov_deg = 55.0f;
};

struct Scene {
    // HDR / MSAA / bloom 离屏目标
    rhi::FramebufferHandle hdr_framebuffer = kInvalidHandle;
    rhi::TextureHandle hdr_color = kInvalidHandle;  // non-owning: owned by hdr_framebuffer
    rhi::FramebufferHandle msaa_framebuffer = kInvalidHandle;
    rhi::FramebufferHandle bright_framebuffer = kInvalidHandle;
    rhi::TextureHandle bright_color = kInvalidHandle;
    rhi::FramebufferHandle blur_framebuffer_a = kInvalidHandle;
    rhi::TextureHandle blur_color_a = kInvalidHandle;
    rhi::FramebufferHandle blur_framebuffer_b = kInvalidHandle;
    rhi::TextureHandle blur_color_b = kInvalidHandle;
    rhi::BufferHandle fullscreen_vbo = kInvalidHandle;
    rhi::BufferHandle post_ubo = kInvalidHandle;

    rhi::BufferHandle cube_vbo = kInvalidHandle;
    rhi::BufferHandle cube_ibo = kInvalidHandle;
    rhi::BufferHandle panel_vbo = kInvalidHandle;
    rhi::BufferHandle panel_ibo = kInvalidHandle;
    rhi::BufferHandle grid_vbo = kInvalidHandle;
    rhi::BufferHandle glow_vbo = kInvalidHandle;
    rhi::BufferHandle glow_ibo = kInvalidHandle;
    rhi::BufferHandle glow_instance_vbo = kInvalidHandle;
    rhi::BufferHandle texquad_vbo = kInvalidHandle;
    rhi::TextureHandle checker = kInvalidHandle;
    rhi::TextureHandle compressed_tex = kInvalidHandle;
    rhi::SamplerHandle post_sampler = kInvalidHandle;
    rhi::SamplerHandle repeat_sampler = kInvalidHandle;
    rhi::PipelineHandle cube_pipeline = kInvalidHandle;
    rhi::PipelineHandle panel_pipeline = kInvalidHandle;
    rhi::PipelineHandle grid_pipeline = kInvalidHandle;
    rhi::PipelineHandle glow_pipeline = kInvalidHandle;
    rhi::PipelineHandle texquad_pipeline = kInvalidHandle;
    rhi::PipelineHandle post_bright_pipeline = kInvalidHandle;
    rhi::PipelineHandle post_blur_pipeline = kInvalidHandle;
    rhi::PipelineHandle post_composite_pipeline = kInvalidHandle;
    std::vector<u8> checker_pixels;
    std::vector<u8> compressed_pixels;
    u32 grid_vertex_count = 0;
    u32 glow_instance_count = 0;
    u32 render_width = 0;
    u32 render_height = 0;
    u32 render_samples = 1;
};

rhi::PipelineHandle make_pipeline(
    rhi::Device &device, const char *vs_source, const char *fs_source,
    const rhi::VertexAttribute *attributes, u32 attribute_count, u32 stride_bytes,
    bool depth_test, bool depth_write, bool cull_back, bool blend,
    const rhi::UniformBlockBinding *blocks = nullptr, u32 block_count = 0,
    u32 instance_stride_bytes = 0)
{
    rhi::ShaderDesc vs_desc{};
    vs_desc.stage = rhi::ShaderStage::Vertex;
    vs_desc.source = vs_source;
    rhi::ShaderDesc fs_desc{};
    fs_desc.stage = rhi::ShaderStage::Fragment;
    fs_desc.source = fs_source;

    rhi::ShaderHandle vs = device.create_shader(vs_desc);
    rhi::ShaderHandle fs = device.create_shader(fs_desc);
    rhi::PipelineHandle pipeline = kInvalidHandle;
    if (vs != kInvalidHandle && fs != kInvalidHandle) {
        rhi::PipelineDesc desc{};
        desc.vertex_shader = vs;
        desc.fragment_shader = fs;
        desc.attributes = attributes;
        desc.attribute_count = attribute_count;
        desc.stride_bytes = stride_bytes;
        desc.instance_stride_bytes = instance_stride_bytes;
        desc.depth_test = depth_test;
        desc.depth_write = depth_write;
        desc.cull_back = cull_back;
        desc.blend = blend;
        desc.uniform_blocks = blocks;
        desc.uniform_block_count = block_count;
        pipeline = device.create_pipeline(desc);
    }
    if (vs != kInvalidHandle) device.destroy_shader(vs);
    if (fs != kInvalidHandle) device.destroy_shader(fs);
    return pipeline;
}

std::vector<GridVertex> make_grid_vertices()
{
    constexpr f32 kGridY = -1.0f;
    constexpr f32 kStep = 0.6f;
    constexpr int kLines = 9;  // -2.4 .. 2.4
    constexpr f32 kExtent = kStep * static_cast<f32>(kLines / 2);

    std::vector<GridVertex> out;
    out.reserve(static_cast<std::size_t>(kLines) * 4);
    for (int i = 0; i < kLines; ++i) {
        const f32 t = static_cast<f32>(i - kLines / 2) * kStep;
        const bool center = (i == kLines / 2);
        const f32 r = center ? 0.95f : 0.42f;
        const f32 g = center ? 0.72f : 0.55f;
        const f32 b = center ? 0.35f : 0.78f;
        const f32 a = center ? 0.85f : 0.55f;
        out.push_back({t, kGridY, -kExtent, r, g, b, a});
        out.push_back({t, kGridY, kExtent, r, g, b, a});
        out.push_back({-kExtent, kGridY, t, r, g, b, a});
        out.push_back({kExtent, kGridY, t, r, g, b, a});
    }
    return out;
}

void generate_checker_pixels(std::vector<u8> &pixels, u32 size, u32 cells)
{
    pixels.resize(static_cast<std::size_t>(size) * size * 3);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const u32 cx = (x * cells) / size;
            const u32 cy = (y * cells) / size;
            const bool light = ((cx + cy) & 1u) == 0;
            u8 *p = &pixels[(static_cast<std::size_t>(y) * size + x) * 3];
            if (light) {
                p[0] = 235;
                p[1] = 205;
                p[2] = 120;
            } else {
                p[0] = 38;
                p[1] = 96;
                p[2] = 120;
            }
        }
    }
}

// BC4 常值块：endpoint0 == endpoint1 == value，16 个 3-bit 索引全 0 → 解码为 value
void append_bc4_constant_block(std::vector<u8> &out, u8 value)
{
    out.push_back(value);
    out.push_back(value);
    for (int i = 0; i < 6; ++i) out.push_back(0);
}

// 8x8 RGTC1：2x2 个 4x4 块，顺序为 (0,0),(1,0),(0,1),(1,1)，行优先自底向上
void generate_rgtc1_test_pixels(std::vector<u8> &pixels, u8 v00, u8 v10, u8 v01, u8 v11)
{
    pixels.clear();
    append_bc4_constant_block(pixels, v00);
    append_bc4_constant_block(pixels, v10);
    append_bc4_constant_block(pixels, v01);
    append_bc4_constant_block(pixels, v11);
}

// 8x8 RGTC2：每块 = 红 BC4 块 + 绿 BC4 块
void generate_rgtc2_test_pixels(std::vector<u8> &pixels, const u8 rg[4][2])
{
    pixels.clear();
    for (int i = 0; i < 4; ++i) {
        append_bc4_constant_block(pixels, rg[i][0]);
        append_bc4_constant_block(pixels, rg[i][1]);
    }
}

u32 half_dim(u32 v) { return v > 2 ? v / 2 : 1u; }

void destroy_render_targets(rhi::Device &device, Scene &scene)
{
    if (scene.msaa_framebuffer != kInvalidHandle) {
        device.destroy_framebuffer(scene.msaa_framebuffer);
        scene.msaa_framebuffer = kInvalidHandle;
    }
    if (scene.hdr_framebuffer != kInvalidHandle) {
        device.destroy_framebuffer(scene.hdr_framebuffer);
        scene.hdr_framebuffer = kInvalidHandle;
    }
    if (scene.bright_framebuffer != kInvalidHandle) {
        device.destroy_framebuffer(scene.bright_framebuffer);
        scene.bright_framebuffer = kInvalidHandle;
    }
    if (scene.blur_framebuffer_a != kInvalidHandle) {
        device.destroy_framebuffer(scene.blur_framebuffer_a);
        scene.blur_framebuffer_a = kInvalidHandle;
    }
    if (scene.blur_framebuffer_b != kInvalidHandle) {
        device.destroy_framebuffer(scene.blur_framebuffer_b);
        scene.blur_framebuffer_b = kInvalidHandle;
    }
    scene.hdr_color = kInvalidHandle;
    scene.bright_color = kInvalidHandle;
    scene.blur_color_a = kInvalidHandle;
    scene.blur_color_b = kInvalidHandle;
}

bool recreate_offscreen(rhi::Device &device, Scene &scene, u32 width, u32 height, u32 samples)
{
    if (width == 0 || height == 0) {
        log(LogLevel::Error, "recreate_offscreen: zero size %ux%u",
            static_cast<unsigned>(width), static_cast<unsigned>(height));
        return false;
    }
    destroy_render_targets(device, scene);

    const u32 half_w = half_dim(width);
    const u32 half_h = half_dim(height);

    rhi::FramebufferDesc hdr_desc{};
    hdr_desc.width = width;
    hdr_desc.height = height;
    hdr_desc.color_format = rhi::TextureFormat::RGBA16F;
    hdr_desc.depth = (samples <= 1);
    hdr_desc.samples = 1;
    scene.hdr_framebuffer = device.create_framebuffer(hdr_desc);
    if (scene.hdr_framebuffer == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: failed to create HDR target %ux%u",
            static_cast<unsigned>(width), static_cast<unsigned>(height));
        destroy_render_targets(device, scene);
        return false;
    }
    scene.hdr_color = device.framebuffer_color_texture(scene.hdr_framebuffer);
    if (scene.hdr_color == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: HDR target has no color texture");
        destroy_render_targets(device, scene);
        return false;
    }

    if (samples > 1) {
        rhi::FramebufferDesc msaa_desc{};
        msaa_desc.width = width;
        msaa_desc.height = height;
        msaa_desc.color_format = rhi::TextureFormat::RGBA16F;
        msaa_desc.depth = true;
        msaa_desc.samples = samples;
        scene.msaa_framebuffer = device.create_framebuffer(msaa_desc);
        if (scene.msaa_framebuffer == kInvalidHandle) {
            log(LogLevel::Error, "recreate_offscreen: failed to create %ux MSAA target %ux%u",
                static_cast<unsigned>(samples), static_cast<unsigned>(width),
                static_cast<unsigned>(height));
            destroy_render_targets(device, scene);
            return false;
        }
    }

    rhi::FramebufferDesc bloom_desc{};
    bloom_desc.width = half_w;
    bloom_desc.height = half_h;
    bloom_desc.color_format = rhi::TextureFormat::RGBA16F;
    bloom_desc.depth = false;
    bloom_desc.samples = 1;

    scene.bright_framebuffer = device.create_framebuffer(bloom_desc);
    scene.blur_framebuffer_a = device.create_framebuffer(bloom_desc);
    scene.blur_framebuffer_b = device.create_framebuffer(bloom_desc);
    if (scene.bright_framebuffer == kInvalidHandle || scene.blur_framebuffer_a == kInvalidHandle ||
        scene.blur_framebuffer_b == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: failed to create bloom targets %ux%u",
            static_cast<unsigned>(half_w), static_cast<unsigned>(half_h));
        destroy_render_targets(device, scene);
        return false;
    }
    scene.bright_color = device.framebuffer_color_texture(scene.bright_framebuffer);
    scene.blur_color_a = device.framebuffer_color_texture(scene.blur_framebuffer_a);
    scene.blur_color_b = device.framebuffer_color_texture(scene.blur_framebuffer_b);
    if (scene.bright_color == kInvalidHandle || scene.blur_color_a == kInvalidHandle ||
        scene.blur_color_b == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: bloom target missing color texture");
        destroy_render_targets(device, scene);
        return false;
    }

    scene.render_width = width;
    scene.render_height = height;
    scene.render_samples = samples;
    return true;
}

bool rebuild_checker_texture(rhi::Device &device, Scene &scene, u32 cells)
{
    if (scene.checker != kInvalidHandle) {
        device.destroy_texture(scene.checker);
        scene.checker = kInvalidHandle;
    }
    constexpr u32 kTexSize = 64;
    generate_checker_pixels(scene.checker_pixels, kTexSize, cells);
    rhi::TextureDesc tex_desc{};
    tex_desc.width = kTexSize;
    tex_desc.height = kTexSize;
    tex_desc.format = rhi::TextureFormat::RGB8;
    tex_desc.min_filter = rhi::TextureFilter::Linear;
    tex_desc.mag_filter = rhi::TextureFilter::Linear;
    tex_desc.wrap_u = rhi::TextureWrap::Repeat;
    tex_desc.wrap_v = rhi::TextureWrap::Repeat;
    tex_desc.generate_mipmaps = true;
    tex_desc.data = scene.checker_pixels.data();
    scene.checker = device.create_texture(tex_desc);
    if (scene.checker == kInvalidHandle) {
        log(LogLevel::Error, "failed to create checker texture (cells=%u)",
            static_cast<unsigned>(cells));
        return false;
    }
    return true;
}

bool build_scene(rhi::Device &device, const script::SceneConfig &config, Scene &scene)
{
    if (!recreate_offscreen(device, scene, config.render_width, config.render_height,
                            config.render_msaa)) {
        log(LogLevel::Error, "failed to create offscreen render targets");
        return false;
    }

    // 全屏后处理四边形
    const FullscreenVertex quad_vertices[4] = {
        {-1.0f, -1.0f, 0.0f, 0.0f},
        {1.0f, -1.0f, 1.0f, 0.0f},
        {-1.0f, 1.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    rhi::BufferDesc buf_desc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(quad_vertices));
    scene.fullscreen_vbo = device.create_buffer(buf_desc, quad_vertices);
    if (scene.fullscreen_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create fullscreen quad buffer");
        return false;
    }

    // 后处理参数 UBO（Dynamic，每 pass update_buffer 更新）
    rhi::BufferDesc ubo_desc{};
    ubo_desc.type = rhi::BufferType::Uniform;
    ubo_desc.usage = rhi::BufferUsage::Dynamic;
    ubo_desc.size_bytes = static_cast<u32>(sizeof(PostParams));
    scene.post_ubo = device.create_buffer(ubo_desc, nullptr);
    if (scene.post_ubo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create postprocess uniform buffer");
        return false;
    }

    // 棋盘纹理（格数由脚本配置）
    if (!rebuild_checker_texture(device, scene, config.texture_cells)) return false;

    // 压缩纹理（RGTC1 8x8：2x2 块常值 64/128/192/255），纹理参数 Nearest + ClampToEdge
    generate_rgtc1_test_pixels(scene.compressed_pixels, 64, 128, 192, 255);
    rhi::TextureDesc comp_desc{};
    comp_desc.width = 8;
    comp_desc.height = 8;
    comp_desc.format = rhi::TextureFormat::RGTC1_RED;
    comp_desc.min_filter = rhi::TextureFilter::Nearest;
    comp_desc.mag_filter = rhi::TextureFilter::Nearest;
    comp_desc.wrap_u = rhi::TextureWrap::ClampToEdge;
    comp_desc.wrap_v = rhi::TextureWrap::ClampToEdge;
    comp_desc.generate_mipmaps = false;
    comp_desc.data = scene.compressed_pixels.data();
    scene.compressed_tex = device.create_texture(comp_desc);
    if (scene.compressed_tex == kInvalidHandle) {
        log(LogLevel::Error, "failed to create compressed RGTC1 texture");
        return false;
    }

    // 采样器对象：后处理 Linear+Clamp；压缩面板 Linear+Repeat（覆盖纹理自身参数）
    rhi::SamplerDesc post_sampler_desc{};
    post_sampler_desc.min_filter = rhi::TextureFilter::Linear;
    post_sampler_desc.mag_filter = rhi::TextureFilter::Linear;
    post_sampler_desc.wrap_u = rhi::TextureWrap::ClampToEdge;
    post_sampler_desc.wrap_v = rhi::TextureWrap::ClampToEdge;
    scene.post_sampler = device.create_sampler(post_sampler_desc);
    rhi::SamplerDesc repeat_sampler_desc{};
    repeat_sampler_desc.min_filter = rhi::TextureFilter::Linear;
    repeat_sampler_desc.mag_filter = rhi::TextureFilter::Linear;
    repeat_sampler_desc.wrap_u = rhi::TextureWrap::Repeat;
    repeat_sampler_desc.wrap_v = rhi::TextureWrap::Repeat;
    scene.repeat_sampler = device.create_sampler(repeat_sampler_desc);
    if (scene.post_sampler == kInvalidHandle || scene.repeat_sampler == kInvalidHandle) {
        log(LogLevel::Error, "failed to create sampler objects");
        return false;
    }

    // 立方体 24 顶点 / 36 索引：每面逆时针（从外侧看），用于验证背面剔除
    constexpr f32 h = 0.6f;
    const CubeVertex cube_vertices[24] = {
        // +Z
        {-h, -h, h, 0.0f, 0.0f}, {h, -h, h, 1.0f, 0.0f},
        {h, h, h, 1.0f, 1.0f}, {-h, h, h, 0.0f, 1.0f},
        // -Z
        {h, -h, -h, 0.0f, 0.0f}, {-h, -h, -h, 1.0f, 0.0f},
        {-h, h, -h, 1.0f, 1.0f}, {h, h, -h, 0.0f, 1.0f},
        // +X
        {h, -h, h, 0.0f, 0.0f}, {h, -h, -h, 1.0f, 0.0f},
        {h, h, -h, 1.0f, 1.0f}, {h, h, h, 0.0f, 1.0f},
        // -X
        {-h, -h, -h, 0.0f, 0.0f}, {-h, -h, h, 1.0f, 0.0f},
        {-h, h, h, 1.0f, 1.0f}, {-h, h, -h, 0.0f, 1.0f},
        // +Y
        {-h, h, h, 0.0f, 0.0f}, {h, h, h, 1.0f, 0.0f},
        {h, h, -h, 1.0f, 1.0f}, {-h, h, -h, 0.0f, 1.0f},
        // -Y
        {-h, -h, -h, 0.0f, 0.0f}, {h, -h, -h, 1.0f, 0.0f},
        {h, -h, h, 1.0f, 1.0f}, {-h, -h, h, 0.0f, 1.0f},
    };
    u16 cube_indices[36];
    for (u32 face = 0; face < 6; ++face) {
        const u16 base = static_cast<u16>(face * 4);
        const u32 out = face * 6;
        cube_indices[out + 0] = base;
        cube_indices[out + 1] = static_cast<u16>(base + 1);
        cube_indices[out + 2] = static_cast<u16>(base + 2);
        cube_indices[out + 3] = base;
        cube_indices[out + 4] = static_cast<u16>(base + 2);
        cube_indices[out + 5] = static_cast<u16>(base + 3);
    }

    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(cube_vertices));
    scene.cube_vbo = device.create_buffer(buf_desc, cube_vertices);
    if (scene.cube_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create cube vertex buffer");
        return false;
    }

    // 索引缓冲走空创建 + update_buffer 路径
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Index;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(cube_indices));
    scene.cube_ibo = device.create_buffer(buf_desc, nullptr);
    if (scene.cube_ibo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create cube index buffer");
        return false;
    }
    if (!device.update_buffer(scene.cube_ibo, cube_indices,
                              static_cast<u32>(sizeof(cube_indices)), 0)) {
        log(LogLevel::Error, "failed to fill cube index buffer");
        return false;
    }

    // 半透明背景面板（TriangleStrip，4 顶点）
    const PanelVertex panel_vertices[4] = {
        {-1.7f, -1.15f, -1.3f},
        {-1.7f, 1.75f, -1.3f},
        {1.7f, -1.15f, -1.3f},
        {1.7f, 1.75f, -1.3f},
    };
    const u16 panel_indices[4] = {0, 1, 2, 3};
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(panel_vertices));
    scene.panel_vbo = device.create_buffer(buf_desc, panel_vertices);
    if (scene.panel_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create panel vertex buffer");
        return false;
    }
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Index;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(panel_indices));
    scene.panel_ibo = device.create_buffer(buf_desc, panel_indices);
    if (scene.panel_ibo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create panel index buffer");
        return false;
    }

    // 地面网格（Dynamic 空创建 + update_buffer 填充）
    const std::vector<GridVertex> grid_vertices = make_grid_vertices();
    const u32 grid_bytes = static_cast<u32>(grid_vertices.size() * sizeof(GridVertex));
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Dynamic;
    buf_desc.size_bytes = grid_bytes;
    scene.grid_vbo = device.create_buffer(buf_desc, nullptr);
    if (scene.grid_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create grid vertex buffer");
        return false;
    }
    if (!device.update_buffer(scene.grid_vbo, grid_vertices.data(), grid_bytes, 0)) {
        log(LogLevel::Error, "failed to fill grid vertex buffer");
        return false;
    }
    scene.grid_vertex_count = static_cast<u32>(grid_vertices.size());

    // 实例化发光立方体：顶点流（仅位置）+ 索引 + 实例流（偏移 vec3 + 归一化 u8 颜色）
    GlowVertex glow_vertices[24];
    for (int i = 0; i < 24; ++i) {
        glow_vertices[i] = {cube_vertices[i].x, cube_vertices[i].y, cube_vertices[i].z};
    }
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(glow_vertices));
    scene.glow_vbo = device.create_buffer(buf_desc, glow_vertices);
    if (scene.glow_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create glow vertex buffer");
        return false;
    }
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Index;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(cube_indices));
    scene.glow_ibo = device.create_buffer(buf_desc, cube_indices);
    if (scene.glow_ibo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create glow index buffer");
        return false;
    }
    const GlowInstance glow_instances[4] = {
        {-1.15f, 0.55f, 0.35f, 255, 170, 60, 255},
        {1.05f, 0.70f, -0.35f, 70, 190, 255, 255},
        {0.15f, 1.10f, 0.65f, 255, 80, 140, 255},
        {-0.45f, -0.30f, 1.05f, 130, 255, 120, 255},
    };
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(glow_instances));
    scene.glow_instance_vbo = device.create_buffer(buf_desc, glow_instances);
    if (scene.glow_instance_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create glow instance buffer");
        return false;
    }
    scene.glow_instance_count = 4;

    // 压缩纹理发光面板（4 顶点 TriangleStrip）
    const TexQuadVertex texquad_vertices[4] = {
        {-1.62f, -0.27f, 0.90f, 0.0f, 0.0f},
        {-0.78f, -0.27f, 0.90f, 1.0f, 0.0f},
        {-1.62f, 0.57f, 0.90f, 0.0f, 1.0f},
        {-0.78f, 0.57f, 0.90f, 1.0f, 1.0f},
    };
    buf_desc = rhi::BufferDesc{};
    buf_desc.type = rhi::BufferType::Vertex;
    buf_desc.usage = rhi::BufferUsage::Static;
    buf_desc.size_bytes = static_cast<u32>(sizeof(texquad_vertices));
    scene.texquad_vbo = device.create_buffer(buf_desc, texquad_vertices);
    if (scene.texquad_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create texture quad vertex buffer");
        return false;
    }

    const rhi::VertexAttribute cube_attrs[2] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 2, 12, rhi::VertexAttribType::Float, 0},
    };
    scene.cube_pipeline = make_pipeline(
        device, kCubeVertexShader, kCubeFragmentShader,
        cube_attrs, 2, static_cast<u32>(sizeof(CubeVertex)),
        true, true, true, false);
    if (scene.cube_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create cube pipeline");
        return false;
    }

    const rhi::VertexAttribute panel_attrs[1] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
    };
    scene.panel_pipeline = make_pipeline(
        device, kPanelVertexShader, kPanelFragmentShader,
        panel_attrs, 1, static_cast<u32>(sizeof(PanelVertex)),
        true, false, false, true);
    if (scene.panel_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create panel pipeline");
        return false;
    }

    const rhi::VertexAttribute grid_attrs[2] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 4, 12, rhi::VertexAttribType::Float, 0},
    };
    scene.grid_pipeline = make_pipeline(
        device, kGridVertexShader, kGridFragmentShader,
        grid_attrs, 2, static_cast<u32>(sizeof(GridVertex)),
        true, false, false, true);
    if (scene.grid_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create grid pipeline");
        return false;
    }

    const rhi::VertexAttribute glow_attrs[3] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 3, 0, rhi::VertexAttribType::Float, 1},
        {2, 4, 12, rhi::VertexAttribType::UByteNorm, 1},
    };
    scene.glow_pipeline = make_pipeline(
        device, kGlowVertexShader, kGlowFragmentShader,
        glow_attrs, 3, static_cast<u32>(sizeof(GlowVertex)),
        true, true, false, false, nullptr, 0, static_cast<u32>(sizeof(GlowInstance)));
    if (scene.glow_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create glow instanced pipeline");
        return false;
    }

    const rhi::VertexAttribute texquad_attrs[2] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 2, 12, rhi::VertexAttribType::Float, 0},
    };
    scene.texquad_pipeline = make_pipeline(
        device, kCompressedQuadVertexShader, kCompressedQuadFragmentShader,
        texquad_attrs, 2, static_cast<u32>(sizeof(TexQuadVertex)),
        true, true, false, false);
    if (scene.texquad_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create compressed texture quad pipeline");
        return false;
    }

    const rhi::VertexAttribute post_attrs[2] = {
        {0, 2, 0, rhi::VertexAttribType::Float, 0},
        {1, 2, 8, rhi::VertexAttribType::Float, 0},
    };
    const rhi::UniformBlockBinding post_blocks[1] = {{"PostParams", 0}};
    scene.post_bright_pipeline = make_pipeline(
        device, kPostVertexShader, kPostBrightFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false, post_blocks, 1);
    if (scene.post_bright_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create bright-pass pipeline");
        return false;
    }
    scene.post_blur_pipeline = make_pipeline(
        device, kPostVertexShader, kPostBlurFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false, post_blocks, 1);
    if (scene.post_blur_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create blur pipeline");
        return false;
    }
    scene.post_composite_pipeline = make_pipeline(
        device, kPostVertexShader, kPostCompositeFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false, post_blocks, 1);
    if (scene.post_composite_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create composite pipeline");
        return false;
    }
    return true;
}

void destroy_scene(rhi::Device &device, Scene &scene)
{
    if (scene.post_composite_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_composite_pipeline);
    if (scene.post_blur_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_blur_pipeline);
    if (scene.post_bright_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_bright_pipeline);
    if (scene.texquad_pipeline != kInvalidHandle) device.destroy_pipeline(scene.texquad_pipeline);
    if (scene.glow_pipeline != kInvalidHandle) device.destroy_pipeline(scene.glow_pipeline);
    if (scene.cube_pipeline != kInvalidHandle) device.destroy_pipeline(scene.cube_pipeline);
    if (scene.panel_pipeline != kInvalidHandle) device.destroy_pipeline(scene.panel_pipeline);
    if (scene.grid_pipeline != kInvalidHandle) device.destroy_pipeline(scene.grid_pipeline);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_sampler(1, kInvalidHandle);
    device.bind_uniform_buffer(0, kInvalidHandle);
    // framebuffer 拥有颜色纹理，destroy 时一并释放
    destroy_render_targets(device, scene);
    if (scene.post_sampler != kInvalidHandle) device.destroy_sampler(scene.post_sampler);
    if (scene.repeat_sampler != kInvalidHandle) device.destroy_sampler(scene.repeat_sampler);
    if (scene.checker != kInvalidHandle) device.destroy_texture(scene.checker);
    if (scene.compressed_tex != kInvalidHandle) device.destroy_texture(scene.compressed_tex);
    if (scene.post_ubo != kInvalidHandle) device.destroy_buffer(scene.post_ubo);
    if (scene.fullscreen_vbo != kInvalidHandle) device.destroy_buffer(scene.fullscreen_vbo);
    if (scene.texquad_vbo != kInvalidHandle) device.destroy_buffer(scene.texquad_vbo);
    if (scene.glow_instance_vbo != kInvalidHandle) device.destroy_buffer(scene.glow_instance_vbo);
    if (scene.glow_ibo != kInvalidHandle) device.destroy_buffer(scene.glow_ibo);
    if (scene.glow_vbo != kInvalidHandle) device.destroy_buffer(scene.glow_vbo);
    if (scene.grid_vbo != kInvalidHandle) device.destroy_buffer(scene.grid_vbo);
    if (scene.panel_ibo != kInvalidHandle) device.destroy_buffer(scene.panel_ibo);
    if (scene.panel_vbo != kInvalidHandle) device.destroy_buffer(scene.panel_vbo);
    if (scene.cube_ibo != kInvalidHandle) device.destroy_buffer(scene.cube_ibo);
    if (scene.cube_vbo != kInvalidHandle) device.destroy_buffer(scene.cube_vbo);

    scene = Scene{};
}

// ---------------------------------------------------------------------------
// Camera / input helpers
// ---------------------------------------------------------------------------

OrbitCamera orbit_from_eye_target(const vec3 &eye, const vec3 &target, f32 fov_deg)
{
    OrbitCamera cam;
    cam.target = target;
    cam.fov_deg = fov_deg;
    const vec3 offset = eye - target;
    cam.distance = offset.length() > 0.001f ? offset.length() : 4.0f;
    cam.yaw = std::atan2(offset.x, offset.z);
    cam.pitch = std::asin(clampf(offset.y / cam.distance, -1.0f, 1.0f));
    return cam;
}

vec3 orbit_eye(const OrbitCamera &cam)
{
    const f32 cp = std::cos(cam.pitch);
    return {cam.target.x + cam.distance * cp * std::sin(cam.yaw),
            cam.target.y + cam.distance * std::sin(cam.pitch),
            cam.target.z + cam.distance * cp * std::cos(cam.yaw)};
}

void orbit_update(OrbitCamera &cam, const InputState &input)
{
    if (input.mouse_down(0)) {
        cam.yaw -= input.mouse_delta_x() * 0.008f;
        cam.pitch -= input.mouse_delta_y() * 0.008f;
        cam.pitch = clampf(cam.pitch, -1.35f, 1.35f);
    }
    if (input.wheel_delta() != 0.0f) {
        cam.distance *= std::pow(0.9f, input.wheel_delta());
        cam.distance = clampf(cam.distance, 1.5f, 15.0f);
    }
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

bool init_graphics(platform::Window &window, std::unique_ptr<rhi::Device> &device,
                   const script::SceneConfig &config)
{
    platform::WindowDesc window_desc;
    window_desc.title = config.title.c_str();
    window_desc.width = config.window_width;
    window_desc.height = config.window_height;
    window_desc.resizable = true;
    window_desc.vsync = true;

    if (!window.create(window_desc)) {
        log(LogLevel::Error, "failed to create window");
        return false;
    }
    if (!window.make_context_current()) {
        log(LogLevel::Error, "failed to make OpenGL context current");
        window.destroy();
        return false;
    }
    device.reset(rhi::create_gl_device());
    if (!device || !device->init()) {
        log(LogLevel::Error, "failed to initialize GL RHI device");
        if (device) device->shutdown();
        device.reset();
        window.destroy();
        return false;
    }
    log(LogLevel::Info, "RHI backend: %s", device->backend_name());
    return true;
}

void shutdown_graphics(platform::Window &window, std::unique_ptr<rhi::Device> &device)
{
    if (device) {
        device->shutdown();
        device.reset();
    }
    window.destroy();
}

bool update_post_ubo(rhi::Device &device, Scene &scene, const PostParams &params)
{
    if (!device.update_buffer(scene.post_ubo, &params,
                              static_cast<u32>(sizeof(PostParams)), 0)) {
        log(LogLevel::Error, "render_frame: failed to update postprocess UBO");
        return false;
    }
    return true;
}

bool render_frame(rhi::Device &device, Scene &scene, const script::SceneConfig &config,
                  const CameraView &camera, u32 window_width, u32 window_height, f32 time_sec,
                  const script::FrameOutput *frame_out = nullptr)
{
    if (scene.hdr_framebuffer == kInvalidHandle || scene.hdr_color == kInvalidHandle ||
        scene.bright_framebuffer == kInvalidHandle || scene.blur_framebuffer_a == kInvalidHandle ||
        scene.blur_framebuffer_b == kInvalidHandle || scene.render_width == 0 ||
        scene.render_height == 0 || window_width == 0 || window_height == 0) {
        return false;
    }
    const bool use_msaa = scene.render_samples > 1 && scene.msaa_framebuffer != kInvalidHandle;

    f32 vignette = config.post_vignette;
    f32 speed_mult = 1.0f;
    if (frame_out) {
        if (frame_out->has_vignette_override) {
            vignette = clampf(static_cast<f32>(frame_out->vignette_override), 0.0f, 1.0f);
        }
        speed_mult = clampf(static_cast<f32>(frame_out->cube_speed_multiplier), 0.05f, 4.0f);
    }

    const u32 half_w = half_dim(scene.render_width);
    const u32 half_h = half_dim(scene.render_height);
    PostParams post{};
    post.params[0] = vignette;
    post.params[1] = config.post_bloom;
    post.params[2] = config.post_threshold;
    post.params[3] = config.post_exposure;

    // ---- Pass 1: 场景渲染到 HDR 目标（可选 MSAA 后解析） ----
    device.bind_framebuffer(use_msaa ? scene.msaa_framebuffer : scene.hdr_framebuffer);
    device.set_viewport(0, 0, scene.render_width, scene.render_height);
    device.clear(config.clear_color[0], config.clear_color[1], config.clear_color[2],
                 config.clear_color[3]);

    const f32 render_aspect = static_cast<f32>(scene.render_width) /
                              static_cast<f32>(scene.render_height);
    const mat4 projection = mat4::perspective(radians(camera.fov_deg), render_aspect, 0.1f, 100.0f);
    const mat4 view = mat4::look_at(camera.eye, camera.target, {0.0f, 1.0f, 0.0f});
    const mat4 view_projection = projection * view;

    // 1) 不透明纹理立方体（索引绘制 + 背面剔除 + 深度写入；使用纹理自身采样参数）
    const mat4 cube_model =
        mat4::rotate_y(0.55f + time_sec * config.cube_speed * speed_mult) * mat4::rotate_x(0.28f);
    const mat4 cube_mvp = view_projection * cube_model;
    device.bind_pipeline(scene.cube_pipeline);
    device.bind_vertex_buffer(scene.cube_vbo);
    device.bind_index_buffer(scene.cube_ibo);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_texture(0, scene.checker);
    device.set_uniform_mat4(scene.cube_pipeline, "uMVP", cube_mvp.m);
    device.set_uniform_i32(scene.cube_pipeline, "uTexture", 0);
    device.draw_indexed(rhi::PrimitiveType::Triangles, 36, rhi::IndexType::U16);

    // 2) 半透明面板（TriangleStrip 索引绘制 + 混合 + 关闭深度写入）
    device.bind_pipeline(scene.panel_pipeline);
    device.bind_vertex_buffer(scene.panel_vbo);
    device.bind_index_buffer(scene.panel_ibo);
    device.set_uniform_mat4(scene.panel_pipeline, "uMVP", view_projection.m);
    device.set_uniform_vec4(scene.panel_pipeline, "uColor", 1.0f, 0.55f, 0.22f, 0.38f);
    device.draw_indexed(rhi::PrimitiveType::TriangleStrip, 4, rhi::IndexType::U16);

    // 3) 半透明地面网格（非索引 Lines + 顶点色 vec4）
    device.bind_pipeline(scene.grid_pipeline);
    device.bind_vertex_buffer(scene.grid_vbo);
    device.set_uniform_mat4(scene.grid_pipeline, "uMVP", view_projection.m);
    device.draw(rhi::PrimitiveType::Lines, scene.grid_vertex_count);

    // 4) RGTC1 压缩纹理发光面板（采样器对象 Linear+Repeat 覆盖纹理 Nearest+Clamp）
    device.bind_pipeline(scene.texquad_pipeline);
    device.bind_vertex_buffer(scene.texquad_vbo);
    device.bind_texture(0, scene.compressed_tex);
    device.bind_sampler(0, scene.repeat_sampler);
    device.set_uniform_mat4(scene.texquad_pipeline, "uMVP", view_projection.m);
    device.set_uniform_i32(scene.texquad_pipeline, "uTexture", 0);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);

    // 5) 实例化发光立方体（实例流：偏移 vec3 + 归一化 u8 颜色，输出 HDR > 1）
    device.bind_pipeline(scene.glow_pipeline);
    device.bind_vertex_buffer(scene.glow_vbo);
    device.bind_index_buffer(scene.glow_ibo);
    device.bind_instance_buffer(scene.glow_instance_vbo);
    device.set_uniform_mat4(scene.glow_pipeline, "uViewProj", view_projection.m);
    device.draw_indexed_instanced(rhi::PrimitiveType::Triangles, 36, rhi::IndexType::U16,
                                  scene.glow_instance_count);

    if (use_msaa) {
        if (!device.resolve_framebuffer(scene.msaa_framebuffer, scene.hdr_framebuffer)) {
            log(LogLevel::Error, "render_frame: MSAA resolve failed");
            return false;
        }
    }

    // ---- Pass 2: 亮部提取（半分辨率） ----
    post.texel[0] = 1.0f / static_cast<f32>(half_w);
    post.texel[1] = 1.0f / static_cast<f32>(half_h);
    post.texel[2] = 0.0f;
    post.texel[3] = 0.0f;
    if (!update_post_ubo(device, scene, post)) return false;
    device.bind_uniform_buffer(0, scene.post_ubo);

    device.bind_framebuffer(scene.bright_framebuffer);
    device.set_viewport(0, 0, half_w, half_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_bright_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.hdr_color);
    device.bind_sampler(0, scene.post_sampler);
    device.set_uniform_i32(scene.post_bright_pipeline, "uColorTex", 0);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);

    // ---- Pass 3: 水平高斯模糊 ----
    post.texel[2] = 1.0f;
    post.texel[3] = 0.0f;
    if (!update_post_ubo(device, scene, post)) return false;
    device.bind_framebuffer(scene.blur_framebuffer_a);
    device.set_viewport(0, 0, half_w, half_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_blur_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.bright_color);
    device.bind_sampler(0, scene.post_sampler);
    device.set_uniform_i32(scene.post_blur_pipeline, "uColorTex", 0);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);

    // ---- Pass 4: 垂直高斯模糊 ----
    post.texel[2] = 0.0f;
    post.texel[3] = 1.0f;
    if (!update_post_ubo(device, scene, post)) return false;
    device.bind_framebuffer(scene.blur_framebuffer_b);
    device.set_viewport(0, 0, half_w, half_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_blur_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.blur_color_a);
    device.bind_sampler(0, scene.post_sampler);
    device.set_uniform_i32(scene.post_blur_pipeline, "uColorTex", 0);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);

    // ---- Pass 5: 合成（HDR + bloom → exposure → Reinhard → vignette）输出默认帧缓冲 ----
    post.texel[0] = 1.0f / static_cast<f32>(scene.render_width);
    post.texel[1] = 1.0f / static_cast<f32>(scene.render_height);
    post.texel[2] = 0.0f;
    post.texel[3] = 0.0f;
    if (!update_post_ubo(device, scene, post)) return false;
    device.bind_framebuffer(kInvalidHandle);
    device.set_viewport(0, 0, window_width, window_height);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_composite_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.hdr_color);
    device.bind_texture(1, scene.blur_color_b);
    device.bind_sampler(0, scene.post_sampler);
    device.bind_sampler(1, scene.post_sampler);
    device.set_uniform_i32(scene.post_composite_pipeline, "uColorTex", 0);
    device.set_uniform_i32(scene.post_composite_pipeline, "uBloomTex", 1);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    return true;
}

// ---------------------------------------------------------------------------
// Demo
// ---------------------------------------------------------------------------

bool run_demo(const script::SceneConfig &initial_config, script::SceneRuntime &runtime,
              i32 max_frames, bool hot_reload)
{
    script::SceneConfig config = initial_config;
    platform::Window window;
    std::unique_ptr<rhi::Device> device;
    if (!init_graphics(window, device, config)) return false;

    Scene scene;
    bool ok = build_scene(*device, config, scene);
    if (ok) {
        OrbitCamera orbit = orbit_from_eye_target(
            {config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
            {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
            config.camera_fov_deg);

        const f32 render_scale_x = static_cast<f32>(initial_config.render_width) /
                                   static_cast<f32>(initial_config.window_width);
        const f32 render_scale_y = static_cast<f32>(initial_config.render_height) /
                                   static_cast<f32>(initial_config.window_height);
        u32 last_window_w = window.width();
        u32 last_window_h = window.height();

        i32 frames = 0;
        u32 frame_index = 0;
        const auto start = std::chrono::steady_clock::now();
        auto last_frame_time = start;
        auto last_reload_poll = start;
        f32 time_sec = 0.0f;
        while (true) {
            if (!window.pump_events()) break;
            const InputState &input = window.input();
            if (input.key_pressed(kKeyEscape)) break;

            const u32 width = window.width();
            const u32 height = window.height();
            if (width == 0 || height == 0) {
                window.swap_buffers();
                continue;
            }

            if (hot_reload) {
                const auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration<f32>(now - last_reload_poll).count() >= 0.2f) {
                    last_reload_poll = now;
                    script::SceneConfig reloaded = config;
                    if (runtime.reload_if_changed(reloaded)) {
                        const bool targets_changed =
                            reloaded.render_width != config.render_width ||
                            reloaded.render_height != config.render_height ||
                            reloaded.render_msaa != config.render_msaa;
                        const bool cells_changed = reloaded.texture_cells != config.texture_cells;
                        config = reloaded;
                        if (targets_changed) {
                            if (!recreate_offscreen(*device, scene, config.render_width,
                                                    config.render_height, config.render_msaa)) {
                                log(LogLevel::Error, "hot reload: failed to rebuild render targets");
                                ok = false;
                                break;
                            }
                        }
                        if (cells_changed) {
                            if (!rebuild_checker_texture(*device, scene, config.texture_cells)) {
                                log(LogLevel::Error, "hot reload: failed to rebuild checker texture");
                                ok = false;
                                break;
                            }
                        }
                        orbit.fov_deg = config.camera_fov_deg;
                        window.set_title(config.title.c_str());
                        log(LogLevel::Info, "hot reload: demo applied new scene config");
                    }
                }
            }

            if (width != last_window_w || height != last_window_h) {
                const u32 rw = static_cast<u32>(clampf(static_cast<f32>(width) * render_scale_x, 16.0f, 4096.0f));
                const u32 rh = static_cast<u32>(clampf(static_cast<f32>(height) * render_scale_y, 16.0f, 4096.0f));
                if (!recreate_offscreen(*device, scene, rw, rh, config.render_msaa)) {
                    log(LogLevel::Error, "failed to resize offscreen framebuffer on window resize");
                    ok = false;
                    break;
                }
                last_window_w = width;
                last_window_h = height;
            }

            orbit_update(orbit, input);
            const CameraView camera{orbit_eye(orbit), orbit.target, orbit.fov_deg};

            const auto now = std::chrono::steady_clock::now();
            time_sec = std::chrono::duration<f32>(now - start).count();
            const f32 dt_sec = std::chrono::duration<f32>(now - last_frame_time).count();
            last_frame_time = now;

            script::FrameOutput frame_out;
            if (!runtime.invoke_frame(time_sec, dt_sec, frame_index, width, height, frame_out)) {
                log(LogLevel::Error, "run_demo: qot frame callback failed");
                ok = false;
                break;
            }

            if (!render_frame(*device, scene, config, camera, width, height, time_sec, &frame_out)) {
                log(LogLevel::Error, "render_frame failed");
                ok = false;
                break;
            }
            window.swap_buffers();
            ++frames;
            ++frame_index;
            if (max_frames > 0 && frames >= max_frames) break;
        }
        log(LogLevel::Info, "rendered %d frame(s), qot frame callbacks=%llu, hot reloads=%u",
            static_cast<int>(frames),
            static_cast<unsigned long long>(runtime.frame_callback_count()),
            static_cast<unsigned>(runtime.reload_count()));
    } else {
        log(LogLevel::Error, "M5 scene resource creation failed");
    }

    destroy_scene(*device, scene);
    shutdown_graphics(window, device);
    return ok;
}

// ---------------------------------------------------------------------------
// Verify mode: HDR/MSAA/bloom, instancing, textures/samplers, callbacks, hot reload, negatives
// ---------------------------------------------------------------------------

struct Verifier {
    u32 passed = 0;
    u32 failed = 0;

    bool check(bool cond, const char *name)
    {
        if (cond) {
            ++passed;
            log(LogLevel::Info, "[verify] PASS %s", name);
        } else {
            ++failed;
            log(LogLevel::Error, "[verify] FAIL %s", name);
        }
        return cond;
    }
};

u8 float_to_byte(f32 value)
{
    return static_cast<u8>(clampf(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

f32 pixel_luma(const u8 *p)
{
    return 0.2126f * static_cast<f32>(p[0]) + 0.7152f * static_cast<f32>(p[1]) +
           0.0722f * static_cast<f32>(p[2]);
}

f32 non_clear_ratio(const std::vector<u8> &pixels, u32 w, u32 h, const u8 clear_rgb[3])
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    std::size_t count = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const u8 *p = &pixels[i * 4];
        const int diff = std::abs(static_cast<int>(p[0]) - static_cast<int>(clear_rgb[0])) +
                         std::abs(static_cast<int>(p[1]) - static_cast<int>(clear_rgb[1])) +
                         std::abs(static_cast<int>(p[2]) - static_cast<int>(clear_rgb[2]));
        if (diff > 12) ++count;
    }
    return static_cast<f32>(static_cast<double>(count) / static_cast<double>(total));
}

f32 non_clear_ratio_f32(const std::vector<f32> &pixels, u32 w, u32 h, const f32 clear_rgb[3],
                        f32 threshold = 0.05f)
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    std::size_t count = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const f32 *p = &pixels[i * 4];
        const f32 diff = std::fabs(p[0] - clear_rgb[0]) + std::fabs(p[1] - clear_rgb[1]) +
                         std::fabs(p[2] - clear_rgb[2]);
        if (diff > threshold) ++count;
    }
    return static_cast<f32>(static_cast<double>(count) / static_cast<double>(total));
}

f32 average_luma_box(const std::vector<u8> &pixels, u32 w, u32 h,
                     u32 x0, u32 y0, u32 bw, u32 bh)
{
    if (w == 0 || h == 0 || bw == 0 || bh == 0 ||
        pixels.size() < static_cast<std::size_t>(w) * h * 4) {
        return 0.0f;
    }
    const u32 x1 = std::min(x0 + bw, w);
    const u32 y1 = std::min(y0 + bh, h);
    if (x0 >= x1 || y0 >= y1) return 0.0f;
    f64 sum = 0.0;
    u32 count = 0;
    for (u32 y = y0; y < y1; ++y) {
        for (u32 x = x0; x < x1; ++x) {
            sum += pixel_luma(&pixels[(static_cast<std::size_t>(y) * w + x) * 4]);
            ++count;
        }
    }
    return count > 0 ? static_cast<f32>(sum / static_cast<f64>(count)) : 0.0f;
}

f32 corner_luma(const std::vector<u8> &pixels, u32 w, u32 h, u32 box)
{
    if (w < box * 2 || h < box * 2) box = std::min(w / 2, h / 2);
    if (box == 0) return 0.0f;
    const f32 a = average_luma_box(pixels, w, h, 0, 0, box, box);
    const f32 b = average_luma_box(pixels, w, h, w - box, 0, box, box);
    const f32 c = average_luma_box(pixels, w, h, 0, h - box, box, box);
    const f32 d = average_luma_box(pixels, w, h, w - box, h - box, box, box);
    return (a + b + c + d) * 0.25f;
}

f32 center_luma(const std::vector<u8> &pixels, u32 w, u32 h, u32 box)
{
    box = std::min(box, std::min(w, h));
    if (box == 0) return 0.0f;
    return average_luma_box(pixels, w, h, (w - box) / 2, (h - box) / 2, box, box);
}

f32 mean_luma(const std::vector<u8> &pixels, u32 w, u32 h)
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    f64 sum = 0.0;
    for (std::size_t i = 0; i < total; ++i) sum += pixel_luma(&pixels[i * 4]);
    return static_cast<f32>(sum / static_cast<f64>(total));
}

bool read_pixel_u8(rhi::Device &device, rhi::FramebufferHandle fbo, u32 x, u32 y, u8 out[4])
{
    device.bind_framebuffer(fbo);
    const bool ok = device.read_pixels(x, y, 1, 1, out, 4);
    device.bind_framebuffer(kInvalidHandle);
    return ok;
}

bool read_pixel_f32(rhi::Device &device, rhi::FramebufferHandle fbo, u32 x, u32 y, f32 out[4])
{
    device.bind_framebuffer(fbo);
    const bool ok = device.read_pixels_f32(x, y, 1, 1, out, 16);
    device.bind_framebuffer(kInvalidHandle);
    return ok;
}

bool draw_texture_sample(rhi::Device &device, rhi::PipelineHandle pipeline, rhi::BufferHandle quad_vbo,
                         rhi::FramebufferHandle target, u32 target_w, u32 target_h,
                         rhi::TextureHandle tex, rhi::SamplerHandle sampler, f32 u, f32 v)
{
    device.bind_framebuffer(target);
    device.set_viewport(0, 0, target_w, target_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(pipeline);
    device.bind_vertex_buffer(quad_vbo);
    device.bind_texture(0, tex);
    device.bind_sampler(0, sampler);
    device.set_uniform_i32(pipeline, "uTexture", 0);
    device.set_uniform_vec4(pipeline, "uUV", u, v, 0.0f, 0.0f);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    device.bind_framebuffer(kInvalidHandle);
    return true;
}

bool run_verify(const script::SceneConfig &config, script::SceneRuntime &runtime,
                const std::string &bridge_path, const std::string &script_path,
                const std::string &alt_module_path)
{
    platform::Window window;
    std::unique_ptr<rhi::Device> device;
    if (!init_graphics(window, device, config)) {
        log(LogLevel::Error, "verify: graphics init failed");
        return false;
    }

    Verifier v;
    Scene scene;
    if (!build_scene(*device, config, scene)) {
        log(LogLevel::Error, "verify: scene build failed");
        destroy_scene(*device, scene);
        shutdown_graphics(window, device);
        return false;
    }

    const u32 win_w = window.width();
    const u32 win_h = window.height();
    const OrbitCamera orbit = orbit_from_eye_target(
        {config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
        {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
        config.camera_fov_deg);
    const CameraView camera{orbit_eye(orbit), orbit.target, orbit.fov_deg};

    // ---- 1) 确定性单帧渲染 + HDR/MSAA/bloom 回读校验 ----
    const bool frame_ok = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr);
    v.check(frame_ok, "render_frame(time=0) succeeds (HDR + MSAA + multi-effect chain)");

    const u32 fbo_w = scene.render_width;
    const u32 fbo_h = scene.render_height;
    const u32 half_w = half_dim(fbo_w);
    const u32 half_h = half_dim(fbo_h);
    std::vector<f32> hdr_pixels(static_cast<std::size_t>(fbo_w) * fbo_h * 4, 0.0f);
    std::vector<u8> out_pixels(static_cast<std::size_t>(win_w) * win_h * 4, 0);
    std::vector<f32> bloom_pixels(static_cast<std::size_t>(half_w) * half_h * 4, 0.0f);
    bool read_hdr = false;
    bool read_out = false;
    bool read_bloom = false;
    if (frame_ok) {
        device->bind_framebuffer(scene.hdr_framebuffer);
        read_hdr = device->read_pixels_f32(0, 0, fbo_w, fbo_h, hdr_pixels.data(),
                                           static_cast<u32>(hdr_pixels.size() * sizeof(f32)));
        device->bind_framebuffer(scene.blur_framebuffer_b);
        read_bloom = device->read_pixels_f32(0, 0, half_w, half_h, bloom_pixels.data(),
                                             static_cast<u32>(bloom_pixels.size() * sizeof(f32)));
        device->bind_framebuffer(kInvalidHandle);
        read_out = device->read_pixels(0, 0, win_w, win_h, out_pixels.data(),
                                       static_cast<u32>(out_pixels.size()));
    }
    v.check(read_hdr, "HDR framebuffer read_pixels_f32 succeeds");
    v.check(read_bloom, "bloom framebuffer read_pixels_f32 succeeds");
    v.check(read_out, "default framebuffer read_pixels succeeds");
    v.check(scene.render_samples == config.render_msaa && scene.msaa_framebuffer != kInvalidHandle,
            "scene renders through MSAA framebuffer + resolve target");

    if (read_hdr && read_out && read_bloom) {
        const f32 clear_rgb[3] = {config.clear_color[0], config.clear_color[1],
                                  config.clear_color[2]};
        const f32 hdr_non_clear = non_clear_ratio_f32(hdr_pixels, fbo_w, fbo_h, clear_rgb);
        f32 hdr_max = 0.0f;
        std::size_t hdr_hot = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(fbo_w) * fbo_h; ++i) {
            const f32 *p = &hdr_pixels[i * 4];
            const f32 m = std::max(p[0], std::max(p[1], p[2]));
            if (m > hdr_max) hdr_max = m;
            if (m > 1.0f) ++hdr_hot;
        }
        const f32 hdr_hot_ratio = static_cast<f32>(hdr_hot) /
                                  static_cast<f32>(static_cast<std::size_t>(fbo_w) * fbo_h);
        f64 bloom_energy = 0.0;
        std::size_t bloom_nonzero = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(half_w) * half_h; ++i) {
            const f32 *p = &bloom_pixels[i * 4];
            const f32 m = std::max(p[0], std::max(p[1], p[2]));
            bloom_energy += static_cast<f64>(m);
            if (m > 1e-4f) ++bloom_nonzero;
        }
        const f32 bloom_nonzero_ratio = static_cast<f32>(bloom_nonzero) /
                                        static_cast<f32>(static_cast<std::size_t>(half_w) * half_h);
        const u8 clear_rgb8[3] = {float_to_byte(config.clear_color[0]),
                                  float_to_byte(config.clear_color[1]),
                                  float_to_byte(config.clear_color[2])};
        const f32 out_non_clear = non_clear_ratio(out_pixels, win_w, win_h, clear_rgb8);
        const f32 out_center = center_luma(out_pixels, win_w, win_h, 64);
        const f32 out_corner = corner_luma(out_pixels, win_w, win_h, 8);
        log(LogLevel::Info,
            "[verify] metrics: hdr_non_clear=%.3f hdr_max=%.3f hdr_hot_ratio=%.4f bloom_nonzero=%.4f bloom_energy=%.3f out_non_clear=%.3f out_center=%.2f out_corner=%.2f",
            hdr_non_clear, hdr_max, hdr_hot_ratio, bloom_nonzero_ratio,
            static_cast<f32>(bloom_energy), out_non_clear, out_center, out_corner);

        v.check(hdr_non_clear > 0.05f, "HDR scene has rendered geometry (non-clear > 5%)");
        v.check(hdr_max > 1.5f && hdr_hot_ratio > 0.0005f,
                "HDR target contains values > 1 (emissive/instanced glow)");
        v.check(bloom_energy > 0.05 && bloom_nonzero_ratio > 0.005f,
                "bloom bright-pass + blur chain produces energy");
        v.check(out_non_clear > 0.05f, "composite output has content (non-clear > 5%)");
        v.check(out_center > 20.0f, "composite center luminance present after tone mapping");
        v.check(out_corner < out_center * 0.75f, "vignette darkens corners in composite output");

        // bloom 开/关两帧对比：合成确实叠加 bloom
        script::SceneConfig no_bloom_cfg = config;
        no_bloom_cfg.post_bloom = 0.0f;
        std::vector<u8> out_no_bloom(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        bool bloom_off_ok = render_frame(*device, scene, no_bloom_cfg, camera, win_w, win_h, 0.0f,
                                         nullptr);
        if (bloom_off_ok) {
            bloom_off_ok = device->read_pixels(0, 0, win_w, win_h, out_no_bloom.data(),
                                               static_cast<u32>(out_no_bloom.size()));
        }
        const f32 luma_on = mean_luma(out_pixels, win_w, win_h);
        const f32 luma_off = mean_luma(out_no_bloom, win_w, win_h);
        log(LogLevel::Info, "[verify] bloom on/off mean luma: on=%.3f off=%.3f", luma_on, luma_off);
        v.check(bloom_off_ok && luma_on > luma_off + 0.02f,
                "bloom composite adds luminance vs bloom disabled");
    }

    // 帧回调覆盖值接入渲染器：vignette=0.0 与 1.0 四角亮度差
    {
        script::FrameOutput vig_none;
        vig_none.has_vignette_override = true;
        vig_none.vignette_override = 0.0;
        script::FrameOutput vig_max;
        vig_max.has_vignette_override = true;
        vig_max.vignette_override = 1.0;
        std::vector<u8> out_a(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        std::vector<u8> out_b(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        bool ok_a = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, &vig_none);
        if (ok_a) ok_a = device->read_pixels(0, 0, win_w, win_h, out_a.data(),
                                             static_cast<u32>(out_a.size()));
        bool ok_b = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, &vig_max);
        if (ok_b) ok_b = device->read_pixels(0, 0, win_w, win_h, out_b.data(),
                                             static_cast<u32>(out_b.size()));
        const f32 corner_a = corner_luma(out_a, win_w, win_h, 8);
        const f32 corner_b = corner_luma(out_b, win_w, win_h, 8);
        log(LogLevel::Info, "[verify] frame override vignette corner luma: 0.0=%.3f 1.0=%.3f",
            corner_a, corner_b);
        v.check(ok_a && ok_b && corner_a > corner_b * 2.0f + 1.0f,
                "frame output vignette override is applied by renderer");
    }

    // ---- 2) qot 双向逐帧回调（宿主 → qot 参数/状态，qot → 宿主返回值/覆盖键） ----
    {
        script::FrameOutput fo;
        const bool cb_ok = runtime.invoke_frame(1.0, 0.016, 10, win_w, win_h, fo);
        log(LogLevel::Info,
            "[verify] frame callback: ok=%d speed_mult=%.5f vignette_override=%s %.5f count=%llu",
            cb_ok ? 1 : 0, fo.cube_speed_multiplier, fo.has_vignette_override ? "yes" : "no",
            fo.vignette_override,
            static_cast<unsigned long long>(runtime.frame_callback_count()));
        v.check(cb_ok && std::fabs(fo.cube_speed_multiplier - 1.26) < 1e-3 &&
                    fo.has_vignette_override && std::fabs(fo.vignette_override - 0.59) < 1e-3,
                "qot frame callback reads host.frame_index and returns 1.26 / overrides vignette 0.59");
        v.check(runtime.frame_callback_count() >= 1,
                "qot frame callback counter incremented");
    }

    // ---- 3) 实例化 + 归一化整数属性（独立小 FBO 精确回读） ----
    {
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 96;
        fb_desc.height = 32;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        const f32 quad_pos[12] = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f,
                                  1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f};
        const u16 quad_idx[6] = {0, 1, 2, 0, 2, 3};
        const GlowInstance instances[3] = {
            {-0.66f, 0.0f, 0.0f, 255, 0, 0, 255},
            {0.0f, 0.0f, 0.0f, 128, 64, 0, 255},
            {0.66f, 0.0f, 0.0f, 0, 0, 255, 255},
        };
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(quad_pos))};
        rhi::BufferHandle vbo = device->create_buffer(vb_desc, quad_pos);
        rhi::BufferDesc ib_desc{rhi::BufferType::Index, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(quad_idx))};
        rhi::BufferHandle ibo = device->create_buffer(ib_desc, quad_idx);
        rhi::BufferDesc inst_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                  static_cast<u32>(sizeof(instances))};
        rhi::BufferHandle inst_vbo = device->create_buffer(inst_desc, instances);
        const rhi::VertexAttribute attrs[3] = {
            {0, 3, 0, rhi::VertexAttribType::Float, 0},
            {1, 3, 0, rhi::VertexAttribType::Float, 1},
            {2, 4, 12, rhi::VertexAttribType::UByteNorm, 1},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestInstancedVertexShader, kTestInstancedFragmentShader,
            attrs, 3, 12, false, false, false, false, nullptr, 0, 16);
        bool inst_ok = fb != kInvalidHandle && vbo != kInvalidHandle && ibo != kInvalidHandle &&
                       inst_vbo != kInvalidHandle && pipe != kInvalidHandle;
        v.check(inst_ok, "instanced/normalized pipeline + buffers created");
        if (inst_ok) {
            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 96, 32);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->bind_index_buffer(ibo);
            log(LogLevel::Info, "[verify] expected error case: draw_indexed_instanced without instance buffer");
            device->draw_indexed_instanced(rhi::PrimitiveType::Triangles, 6, rhi::IndexType::U16, 3);
            u8 no_inst_px[4] = {255, 255, 255, 255};
            const bool no_inst_read = read_pixel_u8(*device, fb, 16, 16, no_inst_px);
            v.check(no_inst_read && no_inst_px[0] == 0 && no_inst_px[1] == 0 && no_inst_px[2] == 0,
                    "draw_indexed_instanced rejected without instance buffer");

            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 96, 32);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->bind_index_buffer(ibo);
            device->bind_instance_buffer(inst_vbo);
            device->draw_indexed_instanced(rhi::PrimitiveType::Triangles, 6, rhi::IndexType::U16, 3);
            device->bind_framebuffer(kInvalidHandle);
            u8 px0[4] = {}, px1[4] = {}, px2[4] = {}, px_gap[4] = {};
            const bool r0 = read_pixel_u8(*device, fb, 16, 16, px0);
            const bool r1 = read_pixel_u8(*device, fb, 48, 16, px1);
            const bool r2 = read_pixel_u8(*device, fb, 79, 16, px2);
            const bool rg = read_pixel_u8(*device, fb, 32, 16, px_gap);
            log(LogLevel::Info,
                "[verify] instanced pixels: [%u,%u,%u] [%u,%u,%u] [%u,%u,%u] gap=[%u,%u,%u]",
                px0[0], px0[1], px0[2], px1[0], px1[1], px1[2], px2[0], px2[1], px2[2],
                px_gap[0], px_gap[1], px_gap[2]);
            const bool colors_ok = r0 && r1 && r2 && px0[0] > 200 && px0[1] < 30 && px0[2] < 30 &&
                                   std::abs(static_cast<int>(px1[0]) - 128) <= 2 &&
                                   std::abs(static_cast<int>(px1[1]) - 64) <= 2 && px1[2] < 10 &&
                                   px2[2] > 200 && px2[0] < 30 && px2[1] < 30;
            v.check(colors_ok, "draw_indexed_instanced draws 3 instances with distinct colors");
            v.check(rg && px_gap[0] == 0 && px_gap[1] == 0 && px_gap[2] == 0,
                    "instance offsets separate instances (gap pixel black)");
            v.check(r1 && std::abs(static_cast<int>(px1[0]) - 128) <= 2 &&
                        std::abs(static_cast<int>(px1[1]) - 64) <= 2,
                    "UByteNorm instance attributes decode 128/64 correctly");
        }
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (inst_vbo != kInvalidHandle) device->destroy_buffer(inst_vbo);
        if (ibo != kInvalidHandle) device->destroy_buffer(ibo);
        if (vbo != kInvalidHandle) device->destroy_buffer(vbo);
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
    }

    // ---- 4) 采样器对象（纹理参数 Nearest/Clamp vs 采样器 Linear/Repeat） ----
    {
        const u8 tex_px[2 * 2 * 4] = {
            255, 0, 0, 255,     0, 255, 0, 255,       // row 0 (v=0)
            0, 0, 255, 255,     255, 255, 255, 255,   // row 1 (v=1)
        };
        rhi::TextureDesc td{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA8;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.generate_mipmaps = false;
        td.data = tex_px;
        rhi::TextureHandle tex = device->create_texture(td);
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 16;
        fb_desc.height = 16;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        const rhi::VertexAttribute attrs[2] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 2, 8, rhi::VertexAttribType::Float, 0},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestTextureVertexShader, kTestTextureFragmentShader,
            attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
            false, false, false, false);
        rhi::SamplerDesc repeat_desc{};
        repeat_desc.min_filter = rhi::TextureFilter::Linear;
        repeat_desc.mag_filter = rhi::TextureFilter::Linear;
        repeat_desc.wrap_u = rhi::TextureWrap::Repeat;
        repeat_desc.wrap_v = rhi::TextureWrap::Repeat;
        rhi::SamplerHandle repeat_sampler = device->create_sampler(repeat_desc);
        rhi::SamplerDesc clamp_desc = repeat_desc;
        clamp_desc.wrap_u = rhi::TextureWrap::ClampToEdge;
        clamp_desc.wrap_v = rhi::TextureWrap::ClampToEdge;
        rhi::SamplerHandle clamp_sampler = device->create_sampler(clamp_desc);
        bool setup_ok = tex != kInvalidHandle && fb != kInvalidHandle && pipe != kInvalidHandle &&
                        repeat_sampler != kInvalidHandle && clamp_sampler != kInvalidHandle;
        v.check(setup_ok, "sampler objects + test texture/pipeline created");
        if (setup_ok) {
            u8 px_nearest[4] = {};
            u8 px_linear[4] = {};
            u8 px_repeat[4] = {};
            u8 px_clamp[4] = {};
            // A: 无采样器 → 纹理自身 Nearest/Clamp；UV(0.5,0.5) 最近邻取右上白
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                kInvalidHandle, 0.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_nearest);
            const bool nearest_ok = px_nearest[0] > 240 && px_nearest[1] > 240 && px_nearest[2] > 240;
            // B: Linear+Repeat 采样器；UV(0.5,0.5) 四纹素等权平均 → ~128 灰
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                repeat_sampler, 0.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_linear);
            const bool linear_ok = std::abs(static_cast<int>(px_linear[0]) - 128) <= 4 &&
                                   std::abs(static_cast<int>(px_linear[1]) - 128) <= 4 &&
                                   std::abs(static_cast<int>(px_linear[2]) - 128) <= 4;
            // C: Repeat 采样器 UV(1.5,0.5) → 环绕到 (0.5,0.5) → ~128 灰
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                repeat_sampler, 1.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_repeat);
            // D: Clamp+Linear 采样器 UV(1.5,0.5) → u 夹到右列、v=0.5 平均 → (128,255,128)
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                clamp_sampler, 1.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_clamp);
            log(LogLevel::Info,
                "[verify] sampler pixels: nearest=%u,%u,%u linear=%u,%u,%u repeat_wrap=%u,%u,%u clamp_linear=%u,%u,%u",
                px_nearest[0], px_nearest[1], px_nearest[2], px_linear[0], px_linear[1],
                px_linear[2], px_repeat[0], px_repeat[1], px_repeat[2], px_clamp[0],
                px_clamp[1], px_clamp[2]);
            v.check(nearest_ok, "unbound sampler uses texture Nearest params (white texel)");
            v.check(linear_ok, "Linear sampler overrides texture Nearest (avg ~128)");
            v.check(std::abs(static_cast<int>(px_repeat[0]) - 128) <= 4 &&
                        std::abs(static_cast<int>(px_repeat[1]) - 128) <= 4 &&
                        std::abs(static_cast<int>(px_repeat[2]) - 128) <= 4,
                    "Repeat sampler wraps UV 1.5 to 0.5 (~128 gray)");
            v.check(std::abs(static_cast<int>(px_clamp[0]) - 128) <= 5 &&
                        px_clamp[1] > 240 &&
                        std::abs(static_cast<int>(px_clamp[2]) - 128) <= 5,
                    "ClampToEdge sampler clamps UV 1.5 (~128,255,128)");
        }
        if (clamp_sampler != kInvalidHandle) device->destroy_sampler(clamp_sampler);
        if (repeat_sampler != kInvalidHandle) device->destroy_sampler(repeat_sampler);
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
        if (tex != kInvalidHandle) device->destroy_texture(tex);
    }

    // ---- 5) 压缩纹理（RGTC1/RGTC2）与浮点纹理（RGBA16F/RGBA32F） ----
    {
        rhi::FramebufferDesc fb8_desc{};
        fb8_desc.width = 16;
        fb8_desc.height = 16;
        fb8_desc.color_format = rhi::TextureFormat::RGBA8;
        fb8_desc.depth = false;
        rhi::FramebufferHandle fb8 = device->create_framebuffer(fb8_desc);
        rhi::FramebufferDesc fbf_desc{};
        fbf_desc.width = 8;
        fbf_desc.height = 8;
        fbf_desc.color_format = rhi::TextureFormat::RGBA32F;
        fbf_desc.depth = false;
        rhi::FramebufferHandle fbf = device->create_framebuffer(fbf_desc);
        const rhi::VertexAttribute attrs[2] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 2, 8, rhi::VertexAttribType::Float, 0},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestTextureVertexShader, kTestTextureFragmentShader,
            attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
            false, false, false, false);
        bool setup_ok = fb8 != kInvalidHandle && fbf != kInvalidHandle && pipe != kInvalidHandle;
        v.check(setup_ok, "texture format test targets/pipeline created");

        // RGTC1
        std::vector<u8> rgtc1;
        generate_rgtc1_test_pixels(rgtc1, 64, 128, 192, 255);
        rhi::TextureDesc td{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC1_RED;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = rgtc1.data();
        rhi::TextureHandle t1 = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(t1 != kInvalidHandle, "RGTC1 compressed texture created");
        if (setup_ok && t1 != kInvalidHandle) {
            const f32 uvs[4][2] = {{0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}};
            const u8 expect[4] = {64, 128, 192, 255};
            bool ok_all = true;
            for (int i = 0; i < 4; ++i) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, t1,
                                    kInvalidHandle, uvs[i][0], uvs[i][1]);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                if (!rok || std::abs(static_cast<int>(px[0]) - expect[i]) > 2 || px[1] > 2 ||
                    px[2] > 2 || px[3] < 253) {
                    ok_all = false;
                }
            }
            v.check(ok_all, "RGTC1 compressed blocks sample 64/128/192/255");
            device->destroy_texture(t1);
        }

        // RGTC2
        const u8 rg[4][2] = {{64, 192}, {128, 64}, {192, 128}, {255, 255}};
        std::vector<u8> rgtc2;
        generate_rgtc2_test_pixels(rgtc2, rg);
        td = rhi::TextureDesc{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC2_RG;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = rgtc2.data();
        rhi::TextureHandle t2 = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(t2 != kInvalidHandle, "RGTC2 compressed texture created");
        if (setup_ok && t2 != kInvalidHandle) {
            const f32 uvs[4][2] = {{0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}};
            bool ok_all = true;
            for (int i = 0; i < 4; ++i) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, t2,
                                    kInvalidHandle, uvs[i][0], uvs[i][1]);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                if (!rok || std::abs(static_cast<int>(px[0]) - rg[i][0]) > 2 ||
                    std::abs(static_cast<int>(px[1]) - rg[i][1]) > 2 || px[2] > 2 || px[3] < 253) {
                    ok_all = false;
                }
            }
            v.check(ok_all, "RGTC2 compressed blocks sample red/green channels");
            device->destroy_texture(t2);
        }

        // 负例：压缩纹理空数据 / 非 4 倍数尺寸
        log(LogLevel::Info, "[verify] expected error case: compressed texture null data / bad size");
        td = rhi::TextureDesc{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC1_RED;
        td.data = nullptr;
        v.check(device->create_texture(td) == kInvalidHandle,
                "create_texture rejects compressed format with null data");
        td.data = rgtc1.data();
        td.width = 6;
        td.height = 8;
        v.check(device->create_texture(td) == kInvalidHandle,
                "create_texture rejects compressed format non-multiple-of-4 size");

        // RGBA32F 浮点纹理上传 + 采样 + RGBA32F FBO 浮点回读
        const f32 float_px[2 * 2 * 4] = {
            0.25f, 0.5f, 0.75f, 1.0f,    1.25f, 0.0f, 0.5f, 1.0f,
            0.0f, 1.0f, 0.0f, 1.0f,      2.0f, 0.5f, 0.25f, 1.0f,
        };
        td = rhi::TextureDesc{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA32F;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = float_px;
        rhi::TextureHandle tf = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(tf != kInvalidHandle, "RGBA32F float texture created");
        if (setup_ok && tf != kInvalidHandle) {
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fbf, 8, 8, tf,
                                kInvalidHandle, 0.75f, 0.25f);
            f32 px[4] = {};
            const bool rok = read_pixel_f32(*device, fbf, 4, 4, px);
            log(LogLevel::Info, "[verify] RGBA32F sample: %.3f %.3f %.3f %.3f",
                px[0], px[1], px[2], px[3]);
            v.check(rok && std::fabs(px[0] - 1.25f) < 1e-3f && std::fabs(px[1] - 0.0f) < 1e-3f &&
                        std::fabs(px[2] - 0.5f) < 1e-3f && std::fabs(px[3] - 1.0f) < 1e-3f,
                    "RGBA32F float texture upload/sample preserves 1.25 via float FBO readback");
            device->destroy_texture(tf);
        }

        // RGBA16F 浮点纹理上传 + 采样
        const f32 half_px[2 * 2 * 4] = {
            0.5f, 0.25f, 0.125f, 1.0f,  0.75f, 0.5f, 0.25f, 1.0f,
            0.25f, 0.75f, 0.5f, 1.0f,   1.0f, 1.0f, 1.0f, 1.0f,
        };
        td = rhi::TextureDesc{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA16F;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = half_px;
        rhi::TextureHandle th = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(th != kInvalidHandle, "RGBA16F float texture created");
        if (setup_ok && th != kInvalidHandle) {
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fbf, 8, 8, th,
                                kInvalidHandle, 0.75f, 0.25f);
            f32 px[4] = {};
            const bool rok = read_pixel_f32(*device, fbf, 4, 4, px);
            v.check(rok && std::fabs(px[0] - 0.75f) < 2e-3f && std::fabs(px[1] - 0.5f) < 2e-3f &&
                        std::fabs(px[2] - 0.25f) < 2e-3f && std::fabs(px[3] - 1.0f) < 2e-3f,
                    "RGBA16F float texture upload/sample matches");
            device->destroy_texture(th);
        }

        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (fbf != kInvalidHandle) device->destroy_framebuffer(fbf);
        if (fb8 != kInvalidHandle) device->destroy_framebuffer(fb8);
    }

    // ---- 6) MSAA 4x 边缘抗锯齿 + 解析 + 负例 ----
    {
        rhi::FramebufferDesc msaa_desc{};
        msaa_desc.width = 64;
        msaa_desc.height = 64;
        msaa_desc.color_format = rhi::TextureFormat::RGBA8;
        msaa_desc.depth = false;
        msaa_desc.samples = 4;
        rhi::FramebufferHandle msaa_fb = device->create_framebuffer(msaa_desc);
        rhi::FramebufferDesc plain_desc = msaa_desc;
        plain_desc.samples = 1;
        rhi::FramebufferHandle resolve_fb = device->create_framebuffer(plain_desc);
        rhi::FramebufferHandle plain_fb = device->create_framebuffer(plain_desc);
        const f32 tri[6] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f};
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(tri))};
        rhi::BufferHandle vbo = device->create_buffer(vb_desc, tri);
        const rhi::VertexAttribute attrs[1] = {{0, 2, 0, rhi::VertexAttribType::Float, 0}};
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestSolidVertexShader, kTestSolidFragmentShader,
            attrs, 1, 8, false, false, false, false);
        bool setup_ok = msaa_fb != kInvalidHandle && resolve_fb != kInvalidHandle &&
                        plain_fb != kInvalidHandle && vbo != kInvalidHandle && pipe != kInvalidHandle;
        v.check(setup_ok, "MSAA framebuffers + solid pipeline created");
        if (setup_ok) {
            log(LogLevel::Info, "[verify] expected error case: framebuffer_color_texture on MSAA target");
            v.check(device->framebuffer_color_texture(msaa_fb) == kInvalidHandle,
                    "MSAA framebuffer has no color texture handle");
            const rhi::FramebufferHandle targets[2] = {msaa_fb, plain_fb};
            for (int i = 0; i < 2; ++i) {
                device->bind_framebuffer(targets[i]);
                device->set_viewport(0, 0, 64, 64);
                device->clear(0.0f, 0.0f, 0.0f, 1.0f);
                device->bind_pipeline(pipe);
                device->bind_vertex_buffer(vbo);
                device->set_uniform_vec4(pipe, "uColor", 1.0f, 0.0f, 0.0f, 1.0f);
                device->draw(rhi::PrimitiveType::Triangles, 3);
            }
            device->bind_framebuffer(kInvalidHandle);
            log(LogLevel::Info, "[verify] expected error case: resolve_framebuffer invalid usage");
            v.check(!device->resolve_framebuffer(resolve_fb, resolve_fb),
                    "resolve_framebuffer rejects non-MSAA source");
            v.check(!device->resolve_framebuffer(msaa_fb, msaa_fb),
                    "resolve_framebuffer rejects MSAA destination");
            const bool resolved = device->resolve_framebuffer(msaa_fb, resolve_fb);
            v.check(resolved, "resolve_framebuffer blits MSAA 4x color to single-sampled target");
            std::vector<u8> msaa_px(64 * 64 * 4, 0);
            std::vector<u8> plain_px(64 * 64 * 4, 0);
            device->bind_framebuffer(resolve_fb);
            const bool r_msaa = device->read_pixels(0, 0, 64, 64, msaa_px.data(), 64 * 64 * 4);
            device->bind_framebuffer(plain_fb);
            const bool r_plain = device->read_pixels(0, 0, 64, 64, plain_px.data(), 64 * 64 * 4);
            device->bind_framebuffer(kInvalidHandle);
            u32 partial_msaa = 0;
            u32 partial_plain = 0;
            for (std::size_t i = 0; i < 64u * 64u; ++i) {
                const u8 r_a = msaa_px[i * 4];
                const u8 r_p = plain_px[i * 4];
                if (r_a > 8 && r_a < 247) ++partial_msaa;
                if (r_p > 8 && r_p < 247) ++partial_plain;
            }
            log(LogLevel::Info, "[verify] MSAA edge intermediate pixels: msaa4x=%u plain=%u",
                static_cast<unsigned>(partial_msaa), static_cast<unsigned>(partial_plain));
            v.check(r_msaa && r_plain && partial_msaa > 8 && partial_plain == 0,
                    "MSAA 4x resolve produces antialiased edge pixels vs non-MSAA");
            u8 center[4] = {};
            u8 corner[4] = {};
            read_pixel_u8(*device, resolve_fb, 8, 8, center);
            read_pixel_u8(*device, resolve_fb, 60, 60, corner);
            v.check(center[0] > 240 && corner[0] == 0,
                    "MSAA resolved content matches triangle coverage");
        }
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (vbo != kInvalidHandle) device->destroy_buffer(vbo);
        if (plain_fb != kInvalidHandle) device->destroy_framebuffer(plain_fb);
        if (resolve_fb != kInvalidHandle) device->destroy_framebuffer(resolve_fb);
        if (msaa_fb != kInvalidHandle) device->destroy_framebuffer(msaa_fb);
    }

    // ---- 7) RHI 负例（含不完整 FBO 强制失败分支、非法采样数、非法属性布局） ----
    u8 dummy[8] = {};
    const u32 cube_bytes = 24 * static_cast<u32>(sizeof(CubeVertex));

    log(LogLevel::Info, "[verify] expected error case: create_buffer zero size");
    rhi::BufferDesc zero_buf{};
    zero_buf.size_bytes = 0;
    v.check(device->create_buffer(zero_buf, nullptr) == kInvalidHandle,
            "create_buffer rejects zero size");

    log(LogLevel::Info, "[verify] expected error case: update_buffer out-of-bounds range");
    v.check(!device->update_buffer(scene.cube_vbo, dummy, cube_bytes, 16),
            "update_buffer rejects out-of-bounds range");

    log(LogLevel::Info, "[verify] expected error case: update_buffer null data");
    v.check(!device->update_buffer(scene.cube_vbo, nullptr, 4, 0),
            "update_buffer rejects null data");

    log(LogLevel::Info, "[verify] expected error case: read_pixels null/undersized output");
    v.check(!device->read_pixels(0, 0, 4, 4, nullptr, 64), "read_pixels rejects null output");
    v.check(!device->read_pixels(0, 0, 4, 4, dummy, 1), "read_pixels rejects undersized output");
    log(LogLevel::Info, "[verify] expected error case: read_pixels_f32 null/undersized output");
    f32 dummy_f[4] = {};
    v.check(!device->read_pixels_f32(0, 0, 4, 4, nullptr, 256),
            "read_pixels_f32 rejects null output");
    v.check(!device->read_pixels_f32(0, 0, 4, 4, dummy_f, 16),
            "read_pixels_f32 rejects undersized output");

    log(LogLevel::Info, "[verify] expected error case: create_texture zero/oversized");
    rhi::TextureDesc bad_tex{};
    bad_tex.width = 0;
    bad_tex.height = 4;
    v.check(device->create_texture(bad_tex) == kInvalidHandle,
            "create_texture rejects zero width");
    bad_tex.width = 100000;
    bad_tex.height = 1;
    v.check(device->create_texture(bad_tex) == kInvalidHandle,
            "create_texture rejects oversized texture");

    log(LogLevel::Info, "[verify] expected error case: invalid shader/pipeline handles");
    rhi::ShaderDesc bad_shader{};
    v.check(device->create_shader(bad_shader) == kInvalidHandle,
            "create_shader rejects empty source");
    rhi::PipelineDesc bad_pipe{};
    bad_pipe.vertex_shader = 9999;
    bad_pipe.fragment_shader = 9998;
    v.check(device->create_pipeline(bad_pipe) == kInvalidHandle,
            "create_pipeline rejects invalid shader handles");

    log(LogLevel::Info, "[verify] expected error case: invalid vertex attribute layouts");
    {
        rhi::ShaderDesc vs_desc{};
        vs_desc.stage = rhi::ShaderStage::Vertex;
        vs_desc.source = kTestSolidVertexShader;
        rhi::ShaderDesc fs_desc{};
        fs_desc.stage = rhi::ShaderStage::Fragment;
        fs_desc.source = kTestSolidFragmentShader;
        rhi::ShaderHandle vs = device->create_shader(vs_desc);
        rhi::ShaderHandle fs = device->create_shader(fs_desc);
        if (vs != kInvalidHandle && fs != kInvalidHandle) {
            rhi::PipelineDesc pd{};
            pd.vertex_shader = vs;
            pd.fragment_shader = fs;
            pd.stride_bytes = 16;
            const rhi::VertexAttribute bad_comp[1] = {
                {0, 5, 0, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_comp;
            pd.attribute_count = 1;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute components > 4");

            const rhi::VertexAttribute bad_stride[1] = {
                {0, 4, 12, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_stride;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute exceeding stride");

            const rhi::VertexAttribute bad_inst[1] = {
                {0, 4, 14, rhi::VertexAttribType::UByteNorm, 1}};
            pd.attributes = bad_inst;
            pd.stride_bytes = 16;
            pd.instance_stride_bytes = 16;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects instanced attribute exceeding instance stride");

            const rhi::VertexAttribute bad_loc[1] = {
                {1000, 2, 0, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_loc;
            pd.instance_stride_bytes = 0;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute location beyond max");
        }
        if (vs != kInvalidHandle) device->destroy_shader(vs);
        if (fs != kInvalidHandle) device->destroy_shader(fs);
    }

    log(LogLevel::Info, "[verify] expected error case: create_framebuffer zero size");
    rhi::FramebufferDesc bad_fb{};
    v.check(device->create_framebuffer(bad_fb) == kInvalidHandle,
            "create_framebuffer rejects zero size");

    log(LogLevel::Info, "[verify] expected error case: create_framebuffer invalid samples");
    rhi::FramebufferDesc bad_samples{};
    bad_samples.width = 32;
    bad_samples.height = 32;
    bad_samples.samples = 3;
    v.check(device->create_framebuffer(bad_samples) == kInvalidHandle,
            "create_framebuffer rejects unsupported sample count 3");
    bad_samples.samples = 100;
    v.check(device->create_framebuffer(bad_samples) == kInvalidHandle,
            "create_framebuffer rejects sample count beyond max");

    log(LogLevel::Info, "[verify] expected error case: forced incomplete framebuffer");
    rhi::FramebufferDesc inc_desc{};
    inc_desc.width = 64;
    inc_desc.height = 64;
    inc_desc.color_format = rhi::TextureFormat::RGBA8;
    inc_desc.depth = true;
    inc_desc.samples = 1;
    inc_desc.force_incomplete = true;
    v.check(device->create_framebuffer(inc_desc) == kInvalidHandle,
            "forced incomplete framebuffer fails through CheckFramebufferStatus branch");
    // 失败后绑定状态与后续渲染应保持正常
    device->bind_framebuffer(kInvalidHandle);
    v.check(render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr),
            "rendering still works after incomplete framebuffer cleanup");

    // ---- 8) depth=false framebuffer 路径 ----
    rhi::FramebufferDesc nd_fb{};
    nd_fb.width = 64;
    nd_fb.height = 64;
    nd_fb.color_format = rhi::TextureFormat::RGBA8;
    nd_fb.depth = false;
    rhi::FramebufferHandle fb_no_depth = device->create_framebuffer(nd_fb);
    v.check(fb_no_depth != kInvalidHandle, "create_framebuffer depth=false succeeds");
    if (fb_no_depth != kInvalidHandle) {
        rhi::TextureHandle nd_tex = device->framebuffer_color_texture(fb_no_depth);
        v.check(nd_tex != kInvalidHandle, "depth=false framebuffer exposes color texture");
        device->bind_framebuffer(fb_no_depth);
        device->set_viewport(0, 0, 64, 64);
        device->clear(0.25f, 0.5f, 0.75f, 1.0f);
        u8 px[4] = {};
        const bool read_ok = device->read_pixels(32, 32, 1, 1, px, 4);
        const bool color_ok = read_ok &&
                              std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                              std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                              std::abs(static_cast<int>(px[2]) - 191) <= 2;
        v.check(color_ok, "depth=false framebuffer clear/readback matches");
        device->bind_framebuffer(kInvalidHandle);
        device->destroy_framebuffer(fb_no_depth);
    }
    device->bind_framebuffer(kInvalidHandle);

    // ---- 9) resize 离屏目标（samples=1 与 samples=4 两种路径） ----
    {
        bool resize_ok_all = true;
        f32 ratios[2] = {0.0f, 0.0f};
        const u32 sample_opts[2] = {1, 4};
        for (int i = 0; i < 2; ++i) {
            const bool resized = recreate_offscreen(*device, scene, 320, 200, sample_opts[i]);
            bool frame_r = false;
            bool read_r = false;
            if (resized) {
                frame_r = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr);
                if (frame_r) {
                    std::vector<u8> small_pixels(320u * 200u * 4u, 0);
                    device->bind_framebuffer(scene.hdr_framebuffer);
                    read_r = device->read_pixels(0, 0, 320, 200, small_pixels.data(),
                                                 static_cast<u32>(small_pixels.size()));
                    device->bind_framebuffer(kInvalidHandle);
                    if (read_r) {
                        const u8 clear_rgb[3] = {float_to_byte(config.clear_color[0]),
                                                 float_to_byte(config.clear_color[1]),
                                                 float_to_byte(config.clear_color[2])};
                        ratios[i] = non_clear_ratio(small_pixels, 320, 200, clear_rgb);
                    }
                }
            }
            const bool msaa_expected = sample_opts[i] > 1;
            const bool handle_ok = msaa_expected ? (scene.msaa_framebuffer != kInvalidHandle)
                                                 : (scene.msaa_framebuffer == kInvalidHandle);
            const bool ok_one = resized && frame_r && read_r && ratios[i] > 0.05f && handle_ok &&
                                scene.render_width == 320 && scene.render_height == 200 &&
                                scene.render_samples == sample_opts[i];
            if (!ok_one) resize_ok_all = false;
        }
        log(LogLevel::Info, "[verify] resize metrics: samples1_non_clear=%.3f samples4_non_clear=%.3f",
            ratios[0], ratios[1]);
        v.check(resize_ok_all,
                "recreate_offscreen renders/reads back at 320x200 for samples=1 and samples=4");
    }

    // ---- 10) 热重载（ALT 模块成功替换 / 非法模块保持旧配置 / 恢复重载 / 卸载） ----
    {
        const std::string temp_src = platform::temp_file_path("octa_verify_hot", 1, ".dll");
        script::SceneRuntime hot_rt;
        script::SceneConfig hot_cfg;
        const bool copied = platform::copy_file(script_path, temp_src);
        const bool loaded = copied && hot_rt.load(temp_src.c_str(), bridge_path.c_str(), hot_cfg);
        v.check(loaded, "hot reload: temp copy of scene_module loads");
        if (loaded) {
            const bool init_cfg_ok = hot_cfg.title.find("M5") != std::string::npos &&
                                     std::fabs(hot_cfg.post_vignette - 0.65f) < 1e-3f &&
                                     std::fabs(hot_cfg.cube_speed - 0.8f) < 1e-3f &&
                                     hot_cfg.texture_cells == 5;
            v.check(init_cfg_ok, "hot reload: initial config matches scene.qot");
            script::FrameOutput fo0;
            const bool cb0 = hot_rt.invoke_frame(1.0, 0.016, 10, win_w, win_h, fo0);
            v.check(cb0 && std::fabs(fo0.cube_speed_multiplier - 1.26) < 1e-3 &&
                        fo0.has_vignette_override && std::fabs(fo0.vignette_override - 0.59) < 1e-3,
                    "hot reload: initial callback values match scene.qot");

            const bool copied_alt = platform::copy_file(alt_module_path, temp_src);
            const bool reloaded = hot_rt.reload_if_changed(hot_cfg);
            const bool alt_cfg_ok = hot_cfg.title.find("ALT") != std::string::npos &&
                                    std::fabs(hot_cfg.post_vignette - 0.25f) < 1e-3f &&
                                    std::fabs(hot_cfg.cube_speed - 1.6f) < 1e-3f &&
                                    hot_cfg.texture_cells == 8 &&
                                    std::fabs(hot_cfg.post_bloom - 0.4f) < 1e-3f &&
                                    std::fabs(hot_cfg.post_exposure - 0.9f) < 1e-3f;
            v.check(copied_alt && reloaded && hot_rt.reload_count() == 1 && alt_cfg_ok,
                    "hot reload: ALT module replaces config (title/vignette/speed/cells/bloom/exposure)");
            script::FrameOutput fo_alt;
            const bool cb_alt = hot_rt.invoke_frame(2.0, 0.016, 10, win_w, win_h, fo_alt);
            v.check(cb_alt && std::fabs(fo_alt.cube_speed_multiplier - 3.02) < 1e-3 &&
                        fo_alt.has_vignette_override && std::fabs(fo_alt.vignette_override - 0.21) < 1e-3,
                    "hot reload: ALT callback returns 3.02 / overrides vignette 0.21");

            // 写入非法模块文件：重载失败，旧模块与旧配置保留
            {
                std::FILE *f = std::fopen(temp_src.c_str(), "wb");
                if (f) {
                    std::fputs("this is not a valid qot module dll", f);
                    std::fclose(f);
                }
            }
            const bool bad_reload = hot_rt.reload_if_changed(hot_cfg);
            v.check(!bad_reload && hot_rt.reload_count() == 1 && hot_rt.loaded() &&
                        hot_cfg.title.find("ALT") != std::string::npos &&
                        std::fabs(hot_cfg.post_vignette - 0.25f) < 1e-3f,
                    "hot reload: invalid module rejected, previous module/config kept");

            const bool copied_alt2 = platform::copy_file(alt_module_path, temp_src);
            const bool reloaded2 = hot_rt.reload_if_changed(hot_cfg);
            v.check(copied_alt2 && reloaded2 && hot_rt.reload_count() == 2,
                    "hot reload: recovery reload succeeds after valid module restored");
            script::FrameOutput fo_rec;
            const bool cb_rec = hot_rt.invoke_frame(2.0, 0.016, 10, win_w, win_h, fo_rec);
            v.check(cb_rec && std::fabs(fo_rec.cube_speed_multiplier - 3.02) < 1e-3,
                    "hot reload: frame callback works after recovery");
        }
        hot_rt.unload();
        platform::remove_file(temp_src);
        v.check(!hot_rt.loaded(), "hot reload: unload releases module and temp copy");
    }

    destroy_scene(*device, scene);
    shutdown_graphics(window, device);

    const bool all_ok = v.failed == 0;
    log(all_ok ? LogLevel::Info : LogLevel::Error,
        "[verify] RESULT: %u passed, %u failed",
        static_cast<unsigned>(v.passed), static_cast<unsigned>(v.failed));
    return all_ok;
}

// ---------------------------------------------------------------------------
// CPU self-test
// ---------------------------------------------------------------------------

bool expect_near(const char *name, f32 actual, f32 expected, f32 eps = 1e-4f)
{
    if (std::fabs(actual - expected) <= eps) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s (expected %.6f, got %.6f)", name, expected, actual);
    return false;
}

bool expect_point(const char *name, const vec3 &actual, const vec3 &expected, f32 eps = 1e-4f)
{
    if (std::fabs(actual.x - expected.x) <= eps &&
        std::fabs(actual.y - expected.y) <= eps &&
        std::fabs(actual.z - expected.z) <= eps) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s (expected (%.5f, %.5f, %.5f), got (%.5f, %.5f, %.5f))",
        name, expected.x, expected.y, expected.z, actual.x, actual.y, actual.z);
    return false;
}

bool expect_true(const char *name, bool cond)
{
    if (cond) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s", name);
    return false;
}

bool run_self_test()
{
    bool ok = true;

    const mat4 identity{};
    ok = expect_point("identity maps point", identity.transform_point({1.0f, 2.0f, 3.0f}),
                      {1.0f, 2.0f, 3.0f}) && ok;

    const f32 near = 0.1f;
    const f32 far = 100.0f;
    const f32 fovy = radians(60.0f);
    const mat4 proj = mat4::perspective(fovy, 16.0f / 9.0f, near, far);
    ok = expect_near("perspective m[15] == 0", proj.m[15], 0.0f) && ok;
    ok = expect_point("perspective near plane -> z=-1", proj.transform_point({0.0f, 0.0f, -near}),
                      {0.0f, 0.0f, -1.0f}, 1e-3f) && ok;
    ok = expect_point("perspective far plane -> z=+1", proj.transform_point({0.0f, 0.0f, -far}),
                      {0.0f, 0.0f, 1.0f}, 1e-3f) && ok;
    const f32 near_half_h = near * std::tan(fovy * 0.5f);
    ok = expect_point("perspective near top edge -> y=1",
                      proj.transform_point({0.0f, near_half_h, -near}), {0.0f, 1.0f, -1.0f}, 1e-3f) && ok;

    const mat4 t1 = mat4::translate({1.0f, 2.0f, 3.0f});
    const mat4 t2 = mat4::translate({4.0f, 5.0f, 6.0f});
    ok = expect_point("mat4 multiply translations", (t1 * t2).transform_point({10.0f, -1.0f, 0.0f}),
                      {15.0f, 6.0f, 9.0f}) && ok;
    ok = expect_point("mat4 scale", mat4::scale({2.0f, 3.0f, 4.0f}).transform_point({1.0f, 2.0f, 3.0f}),
                      {2.0f, 6.0f, 12.0f}) && ok;

    ok = expect_point("rotate_z 90deg", mat4::rotate_z(kPi * 0.5f).transform_point({1.0f, 0.0f, 0.0f}),
                      {0.0f, 1.0f, 0.0f}) && ok;
    ok = expect_point("rotate_y 90deg", mat4::rotate_y(kPi * 0.5f).transform_point({1.0f, 0.0f, 0.0f}),
                      {0.0f, 0.0f, -1.0f}) && ok;
    ok = expect_point("rotate_x 90deg", mat4::rotate_x(kPi * 0.5f).transform_point({0.0f, 1.0f, 0.0f}),
                      {0.0f, 0.0f, 1.0f}) && ok;

    const mat4 view = mat4::look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    ok = expect_point("look_at maps target to (0,0,-5)", view.transform_point({0.0f, 0.0f, 0.0f}),
                      {0.0f, 0.0f, -5.0f}) && ok;
    ok = expect_point("look_at maps eye to origin", view.transform_point({0.0f, 0.0f, 5.0f}),
                      {0.0f, 0.0f, 0.0f}) && ok;

    const mat4 ortho = mat4::ortho(-1.0f, 1.0f, -2.0f, 2.0f, 0.1f, 10.0f);
    ok = expect_point("ortho maps near corner", ortho.transform_point({1.0f, 2.0f, -0.1f}),
                      {1.0f, 1.0f, -1.0f}, 1e-3f) && ok;
    ok = expect_point("ortho maps far corner", ortho.transform_point({-1.0f, -2.0f, -10.0f}),
                      {-1.0f, -1.0f, 1.0f}, 1e-3f) && ok;

    const vec3 a{1.0f, 2.0f, 3.0f};
    const vec3 b{4.0f, 5.0f, 6.0f};
    ok = expect_near("vec3 dot", a.dot(b), 32.0f) && ok;
    ok = expect_point("vec3 cross", a.cross(b), {-3.0f, 6.0f, -3.0f}) && ok;
    ok = expect_near("vec3 normalized length", b.normalized().length(), 1.0f) && ok;
    ok = expect_point("vec3 normalize direction", b.normalized(), b / b.length()) && ok;
    ok = expect_near("clampf upper bound", clampf(5.0f, 0.0f, 1.0f), 1.0f) && ok;
    ok = expect_near("radians 180", radians(180.0f), kPi) && ok;

    // ---- InputState 断言 ----
    InputState input;
    input.begin_frame();
    input.on_key_down(0x41);
    ok = expect_true("input key_down+key_pressed",
                     input.key_down(0x41) && input.key_pressed(0x41) && !input.key_released(0x41)) && ok;
    input.on_key_down(0x41);
    ok = expect_true("input repeated key_down keeps pressed once", input.key_pressed(0x41)) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears pressed but keeps down",
                     input.key_down(0x41) && !input.key_pressed(0x41)) && ok;
    input.on_key_up(0x41);
    ok = expect_true("input key_up sets released",
                     !input.key_down(0x41) && input.key_released(0x41)) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears released", !input.key_released(0x41)) && ok;

    input.on_mouse_move(10.0f, 20.0f);
    ok = expect_true("input first mouse move has zero delta",
                     input.mouse_delta_x() == 0.0f && input.mouse_delta_y() == 0.0f &&
                         input.mouse_x() == 10.0f && input.mouse_y() == 20.0f) && ok;
    input.on_mouse_move(15.0f, 14.0f);
    ok = expect_near("input mouse delta x", input.mouse_delta_x(), 5.0f) && ok;
    ok = expect_near("input mouse delta y", input.mouse_delta_y(), -6.0f) && ok;
    input.on_mouse_button_down(0);
    ok = expect_true("input mouse button down/pressed",
                     input.mouse_down(0) && input.mouse_pressed(0)) && ok;
    input.on_mouse_wheel(1.0f);
    input.on_mouse_wheel(0.5f);
    ok = expect_near("input wheel accumulates", input.wheel_delta(), 1.5f) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears mouse transients",
                     input.mouse_down(0) && !input.mouse_pressed(0) &&
                         input.mouse_delta_x() == 0.0f && input.wheel_delta() == 0.0f) && ok;
    input.on_mouse_button_up(0);
    input.on_key_down(0x30);
    input.reset();
    ok = expect_true("input reset clears all states",
                     !input.mouse_down(0) && !input.mouse_released(0) &&
                         !input.key_down(0x30) && !input.key_pressed(0x30) &&
                         input.mouse_x() == 0.0f) && ok;
    input.on_key_down(-1);
    input.on_key_down(999);
    ok = expect_true("input out-of-range key ignored",
                     !input.key_down(-1) && !input.key_down(999)) && ok;
    input.on_mouse_move(1.0f, 2.0f);
    ok = expect_true("input first mouse move after reset has zero delta",
                     input.mouse_delta_x() == 0.0f && input.mouse_delta_y() == 0.0f) && ok;

    // ---- Orbit camera helper 断言 ----
    const vec3 orbit_eye_cfg{2.2f, 1.9f, 3.2f};
    const vec3 orbit_target{0.0f, -0.05f, 0.0f};
    const OrbitCamera orbit = orbit_from_eye_target(orbit_eye_cfg, orbit_target, 50.0f);
    ok = expect_point("orbit camera reconstructs configured eye", orbit_eye(orbit), orbit_eye_cfg, 1e-3f) && ok;
    InputState cam_input;
    cam_input.begin_frame();
    cam_input.on_mouse_button_down(0);
    cam_input.on_mouse_move(100.0f, 100.0f);
    cam_input.on_mouse_move(110.0f, 95.0f);  // dx = +10, dy = -5
    OrbitCamera moved = orbit;
    orbit_update(moved, cam_input);
    ok = expect_near("orbit drag updates yaw", moved.yaw, orbit.yaw - 10.0f * 0.008f) && ok;
    ok = expect_near("orbit drag updates pitch", moved.pitch,
                     clampf(orbit.pitch + 5.0f * 0.008f, -1.35f, 1.35f)) && ok;
    cam_input.begin_frame();
    cam_input.on_mouse_wheel(100.0f);
    OrbitCamera zoomed = orbit;
    orbit_update(zoomed, cam_input);
    ok = expect_near("orbit wheel zoom clamps min distance", zoomed.distance, 1.5f) && ok;
    cam_input.begin_frame();
    cam_input.on_mouse_wheel(-100.0f);
    orbit_update(zoomed, cam_input);
    ok = expect_near("orbit wheel zoom clamps max distance", zoomed.distance, 15.0f) && ok;

    if (ok) {
        log(LogLevel::Info, "[self-test] ALL PASSED");
    } else {
        log(LogLevel::Error, "[self-test] FAILED");
    }
    return ok;
}

void print_usage()
{
    std::printf("usage: octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test] [--help]\n"
                "  --frames N    render N frames then exit (0 = until window closed)\n"
                "  --script P    qot scene module path (default: <exe dir>\\scene_module.dll)\n"
                "  --hot-reload  poll the scene module file and hot reload config/callback on change\n"
                "  --verify      deterministic render/readback + RHI negative + feature checks (needs script)\n"
                "  --self-test   run CPU math + input state self-test without creating a window\n");
}

}  // namespace

int main(int argc, char **argv)
{
    log(LogLevel::Info,
        "octa-engine v%d: M5 leftovers - instancing/normalized attrs, compressed/float textures, samplers, qot callbacks/hot reload, MSAA/HDR/post chain, incomplete FBO",
        script::octa_version());

    i32 max_frames = 0;
    bool self_test = false;
    bool verify_mode = false;
    bool hot_reload = false;
    std::string script_path;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0) {
            if (i + 1 >= argc) {
                log(LogLevel::Error, "--frames requires a value");
                print_usage();
                return 2;
            }
            const char *value = argv[++i];
            char *end = nullptr;
            const long parsed = std::strtol(value, &end, 10);
            if (!end || *end != '\0' || parsed < 1 || parsed > 1000000) {
                log(LogLevel::Error, "invalid --frames value: %s", value);
                print_usage();
                return 2;
            }
            max_frames = static_cast<i32>(parsed);
        } else if (std::strcmp(argv[i], "--script") == 0) {
            if (i + 1 >= argc) {
                log(LogLevel::Error, "--script requires a value");
                print_usage();
                return 2;
            }
            script_path = argv[++i];
        } else if (std::strcmp(argv[i], "--hot-reload") == 0) {
            hot_reload = true;
        } else if (std::strcmp(argv[i], "--verify") == 0) {
            verify_mode = true;
        } else if (std::strcmp(argv[i], "--self-test") == 0) {
            self_test = true;
        } else if (std::strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            log(LogLevel::Error, "unknown argument: %s", argv[i]);
            print_usage();
            return 2;
        }
    }

    if (self_test) {
        return run_self_test() ? 0 : 1;
    }

    const std::string exe_dir = platform::executable_dir();
    const std::string bridge_path = platform::join_path(exe_dir, "octa_bridge.dll");
    const std::string alt_module_path = platform::join_path(exe_dir, "scene_module_alt.dll");
    if (script_path.empty()) {
        script_path = platform::join_path(exe_dir, "scene_module.dll");
    } else {
        script_path = platform::absolute_path(script_path);
    }

    script::SceneRuntime runtime;
    script::SceneConfig config;
    if (!runtime.load(script_path.c_str(), bridge_path.c_str(), config)) {
        log(LogLevel::Error, "failed to load scene config from qot module: %s", script_path.c_str());
        runtime.unload();
        return 1;
    }

    if (verify_mode) {
        const bool ok = run_verify(config, runtime, bridge_path, script_path, alt_module_path);
        runtime.unload();
        if (ok) {
            log(LogLevel::Info, "M5 verify finished OK");
            return 0;
        }
        log(LogLevel::Error, "M5 verify failed");
        return 1;
    }

    const bool ok = run_demo(config, runtime, max_frames, hot_reload);
    runtime.unload();
    if (ok) {
        log(LogLevel::Info, "M5 demo finished OK");
        return 0;
    }
    log(LogLevel::Error, "M5 demo failed");
    return 1;
}
