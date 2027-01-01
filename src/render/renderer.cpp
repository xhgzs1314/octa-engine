#include "render/renderer.h"

#include "core/log.h"
#include "platform/paths.h"
#include "rhi/gl/gl_device.h"
#include "script/qot_host.h"

#include <cstdio>
#include <cstdlib>

using namespace octa;

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace octa::render {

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
    int mode = int(texel.z + 0.5);
    if (mode == 1) {
        // ACES Filmic (Narkowicz approximation)
        const float a = 2.51, b = 0.03, cc = 2.43, d = 0.59, e = 0.14;
        c = clamp((c * (a * c + b)) / (c * (cc * c + d) + e), 0.0, 1.0);
    } else if (mode == 2) {
        c = clamp(c, 0.0, 1.0);
    } else {
        c = c / (vec3(1.0) + c); // Reinhard tone mapping
    }
    vec2 centered = vUV * 2.0 - 1.0;
    float vig = clamp(1.0 - params.x * dot(centered, centered) * 0.5, 0.0, 1.0);
    c *= vig;
    FragColor = vec4(c, 1.0);
}
)GLSL";

const char *kPostDownsampleFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uSrc;
layout(std140) uniform PostParams
{
    vec4 params;
    vec4 texel;
};
out vec4 FragColor;
void main()
{
    vec2 d = texel.xy;
    vec3 c = (texture(uSrc, vUV + vec2(-d.x, -d.y)).rgb +
              texture(uSrc, vUV + vec2( d.x, -d.y)).rgb +
              texture(uSrc, vUV + vec2(-d.x,  d.y)).rgb +
              texture(uSrc, vUV + vec2( d.x,  d.y)).rgb) * 0.25;
    FragColor = vec4(c, 1.0);
}
)GLSL";

const char *kPostUpsampleFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uSrcA;
uniform sampler2D uSrcB;
out vec4 FragColor;
void main()
{
    FragColor = vec4(texture(uSrcA, vUV).rgb + texture(uSrcB, vUV).rgb, 1.0);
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
// LegacyScene data
// ---------------------------------------------------------------------------

rhi::PipelineHandle make_pipeline(
    rhi::Device &device, const char *vs_source, const char *fs_source,
    const rhi::VertexAttribute *attributes, u32 attribute_count, u32 stride_bytes,
    bool depth_test, bool depth_write, bool cull_back, bool blend,
    const rhi::UniformBlockBinding *blocks, u32 block_count,
    u32 instance_stride_bytes)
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

void destroy_render_targets(rhi::Device &device, LegacyScene &scene)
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
    const rhi::FramebufferHandle m7_fbos[4] = {
        scene.bloom_down3_fbo, scene.bloom_up2_fbo, scene.bloom_up1_fbo,
        scene.bloom_up0_fbo};
    for (rhi::FramebufferHandle fb : m7_fbos) {
        if (fb != kInvalidHandle) device.destroy_framebuffer(fb);
    }
    scene.bloom_down3_fbo = kInvalidHandle;
    scene.bloom_up2_fbo = kInvalidHandle;
    scene.bloom_up1_fbo = kInvalidHandle;
    scene.bloom_up0_fbo = kInvalidHandle;
    scene.hdr_color = kInvalidHandle;
    scene.bright_color = kInvalidHandle;
    scene.blur_color_a = kInvalidHandle;
    scene.blur_color_b = kInvalidHandle;
    scene.bloom_down3_color = kInvalidHandle;
    scene.bloom_up2_color = kInvalidHandle;
    scene.bloom_up1_color = kInvalidHandle;
    scene.bloom_up0_color = kInvalidHandle;
}

bool recreate_offscreen(rhi::Device &device, LegacyScene &scene, u32 width, u32 height, u32 samples)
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

    // M7 多级 bloom：4 级降采样 (1/2 → 1/4 → 1/8 → 1/16) + 3 级升采样叠加
    const u32 d0w = half_w, d0h = half_h;
    const u32 d1w = half_dim(d0w), d1h = half_dim(d0h);
    const u32 d2w = half_dim(d1w), d2h = half_dim(d1h);
    const u32 d3w = half_dim(d2w), d3h = half_dim(d2h);

    auto make_bloom_target = [&](u32 w, u32 h, rhi::FramebufferHandle &fb,
                                 rhi::TextureHandle &tex) -> bool {
        rhi::FramebufferDesc bd{};
        bd.width = w;
        bd.height = h;
        bd.color_format = rhi::TextureFormat::RGBA16F;
        bd.depth = false;
        bd.samples = 1;
        fb = device.create_framebuffer(bd);
        if (fb == kInvalidHandle) return false;
        tex = device.framebuffer_color_texture(fb);
        return tex != kInvalidHandle;
    };
    if (!make_bloom_target(d0w, d0h, scene.bright_framebuffer, scene.bright_color) ||
        !make_bloom_target(d1w, d1h, scene.blur_framebuffer_a, scene.blur_color_a) ||
        !make_bloom_target(d2w, d2h, scene.blur_framebuffer_b, scene.blur_color_b) ||
        !make_bloom_target(d3w, d3h, scene.bloom_down3_fbo, scene.bloom_down3_color) ||
        !make_bloom_target(d2w, d2h, scene.bloom_up2_fbo, scene.bloom_up2_color) ||
        !make_bloom_target(d1w, d1h, scene.bloom_up1_fbo, scene.bloom_up1_color) ||
        !make_bloom_target(d0w, d0h, scene.bloom_up0_fbo, scene.bloom_up0_color)) {
        log(LogLevel::Error, "recreate_offscreen: failed to create multi-level bloom chain");
        destroy_render_targets(device, scene);
        return false;
    }

    scene.render_width = width;
    scene.render_height = height;
    scene.render_samples = samples;
    return true;
}

bool rebuild_checker_texture(rhi::Device &device, LegacyScene &scene, u32 cells)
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

bool build_scene(rhi::Device &device, const script::SceneConfig &config, LegacyScene &scene)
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
    scene.post_downsample_pipeline = make_pipeline(
        device, kPostVertexShader, kPostDownsampleFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false, post_blocks, 1);
    scene.post_upsample_pipeline = make_pipeline(
        device, kPostVertexShader, kPostUpsampleFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false);
    if (scene.post_downsample_pipeline == kInvalidHandle ||
        scene.post_upsample_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create multi-level bloom pipelines");
        return false;
    }
    return true;
}

void destroy_scene(rhi::Device &device, LegacyScene &scene)
{
    if (scene.post_upsample_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_upsample_pipeline);
    if (scene.post_downsample_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_downsample_pipeline);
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

    scene = LegacyScene{};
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

bool update_post_ubo(rhi::Device &device, LegacyScene &scene, const PostParams &params)
{
    if (!device.update_buffer(scene.post_ubo, &params,
                              static_cast<u32>(sizeof(PostParams)), 0)) {
        log(LogLevel::Error, "render_frame: failed to update postprocess UBO");
        return false;
    }
    return true;
}

bool render_frame(rhi::Device &device, LegacyScene &scene, const script::SceneConfig &config,
                  const CameraView &camera, u32 window_width, u32 window_height, f32 time_sec,
                  const script::FrameOutput *frame_out)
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

    // ---- Pass 3..5: 多级降采样 (1/2 → 1/4 → 1/8 → 1/16) ----
    const u32 d0w = half_w, d0h = half_h;
    const u32 d1w = half_dim(d0w), d1h = half_dim(d0h);
    const u32 d2w = half_dim(d1w), d2h = half_dim(d1h);
    const u32 d3w = half_dim(d2w), d3h = half_dim(d2h);
    auto downsample = [&](rhi::TextureHandle src, rhi::FramebufferHandle dst,
                          u32 sw, u32 sh, u32 dw, u32 dh) -> bool {
        post.texel[0] = 1.0f / static_cast<f32>(sw);
        post.texel[1] = 1.0f / static_cast<f32>(sh);
        if (!update_post_ubo(device, scene, post)) return false;
        device.bind_framebuffer(dst);
        device.set_viewport(0, 0, dw, dh);
        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        device.bind_pipeline(scene.post_downsample_pipeline);
        device.bind_vertex_buffer(scene.fullscreen_vbo);
        device.bind_texture(0, src);
        device.bind_sampler(0, scene.post_sampler);
        device.set_uniform_i32(scene.post_downsample_pipeline, "uSrc", 0);
        device.draw(rhi::PrimitiveType::TriangleStrip, 4);
        return true;
    };
    if (!downsample(scene.bright_color, scene.blur_framebuffer_a, d0w, d0h, d1w, d1h) ||
        !downsample(scene.blur_color_a, scene.blur_framebuffer_b, d1w, d1h, d2w, d2h) ||
        !downsample(scene.blur_color_b, scene.bloom_down3_fbo, d2w, d2h, d3w, d3h)) {
        return false;
    }

    // ---- Pass 6..8: 逐级升采样叠加 (细级 + 粗级双线性上采样) ----
    auto upsample = [&](rhi::TextureHandle fine, rhi::TextureHandle coarse,
                        rhi::FramebufferHandle dst, u32 dw, u32 dh) {
        device.bind_framebuffer(dst);
        device.set_viewport(0, 0, dw, dh);
        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        device.bind_pipeline(scene.post_upsample_pipeline);
        device.bind_vertex_buffer(scene.fullscreen_vbo);
        device.bind_texture(0, fine);
        device.bind_texture(1, coarse);
        device.bind_sampler(0, scene.post_sampler);
        device.bind_sampler(1, scene.post_sampler);
        device.set_uniform_i32(scene.post_upsample_pipeline, "uSrcA", 0);
        device.set_uniform_i32(scene.post_upsample_pipeline, "uSrcB", 1);
        device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    };
    upsample(scene.blur_color_b, scene.bloom_down3_color, scene.bloom_up2_fbo, d2w, d2h);
    upsample(scene.blur_color_a, scene.bloom_up2_color, scene.bloom_up1_fbo, d1w, d1h);
    upsample(scene.bright_color, scene.bloom_up1_color, scene.bloom_up0_fbo, d0w, d0h);

    // ---- Pass 9: 合成（HDR + 多级 bloom → exposure → tonemap → vignette）默认帧缓冲 ----
    post.texel[0] = 1.0f / static_cast<f32>(scene.render_width);
    post.texel[1] = 1.0f / static_cast<f32>(scene.render_height);
    post.texel[2] = static_cast<f32>(scene.tonemap_mode);
    post.texel[3] = 0.0f;
    if (!update_post_ubo(device, scene, post)) return false;
    device.bind_framebuffer(kInvalidHandle);
    device.set_viewport(0, 0, window_width, window_height);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_composite_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.hdr_color);
    device.bind_texture(1, scene.bloom_up0_color);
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


// ---------------------------------------------------------------------------
// M6/M7 渲染扩展：格式回退链、着色器分段行号诊断、场景渲染列表消费
// ---------------------------------------------------------------------------

ColorTarget create_color_target(rhi::Device &device, u32 width, u32 height,
                                const std::vector<rhi::TextureFormat> &preferred,
                                bool depth, u32 samples)
{
    ColorTarget result;
    for (std::size_t i = 0; i < preferred.size(); ++i) {
        rhi::FramebufferDesc desc{};
        desc.width = width;
        desc.height = height;
        desc.color_format = preferred[i];
        desc.depth = depth;
        desc.samples = samples;
        const rhi::FramebufferHandle fb = device.create_framebuffer(desc);
        if (fb == kInvalidHandle) {
            log(LogLevel::Warn, "create_color_target: candidate %zu failed, trying next format",
                i);
            continue;
        }
        const rhi::TextureHandle color = device.framebuffer_color_texture(fb);
        if (samples == 1 && color == kInvalidHandle) {
            log(LogLevel::Warn, "create_color_target: candidate %zu has no color texture", i);
            device.destroy_framebuffer(fb);
            continue;
        }
        if (i > 0) {
            log(LogLevel::Info, "create_color_target: fell back to candidate %zu (format=%u)",
                i, static_cast<unsigned>(preferred[i]));
        }
        result.fbo = fb;
        result.color = color;
        result.format = preferred[i];
        return result;
    }
    log(LogLevel::Error, "create_color_target: all %zu format candidates failed",
        preferred.size());
    return result;
}

rhi::ShaderHandle compile_shader_diagnostic(rhi::Device &device, rhi::ShaderStage stage,
                                            const char *source, const char *label)
{
    if (!source || !*source) return kInvalidHandle;
    const std::string tag = label ? label : "shader";
    rhi::ShaderDesc desc{};
    desc.stage = stage;
    desc.source = source;
    const rhi::ShaderHandle h = device.create_shader(desc);
    if (h == kInvalidHandle) {
        const auto lines = log_history();
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            const std::size_t p = it->find("ERROR: 0:");
            if (p == std::string::npos) continue;
            const std::size_t colon = it->find(':', p + 9);
            if (colon == std::string::npos) break;
            const std::string num = it->substr(p + 9, colon - (p + 9));
            log(LogLevel::Error, "[shader] %s line %s: %s", tag.c_str(), num.c_str(),
                it->c_str());
            break;
        }
    }
    return h;
}

namespace {

const char *kMeshVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
uniform mat4 uMVP;
out vec3 vNormal;
out vec2 vUV;
void main()
{
    vNormal = mat3(uMVP) * aNormal;
    vUV = aUV;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kMeshInstancedVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in mat4 aModel;
layout(location = 7) in vec4 aTint;
layout(location = 8) in vec4 aParams;
uniform mat4 uVP;
out vec3 vNormal;
out vec2 vUV;
out vec4 vTint;
out float vEmissive;
void main()
{
    vNormal = mat3(aModel) * aNormal;
    vUV = aUV;
    vTint = aTint;
    vEmissive = aParams.x;
    gl_Position = uVP * aModel * vec4(aPos, 1.0);
}
)GLSL";

const char *kMeshInstancedFragmentShader = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec2 vUV;
in vec4 vTint;
in float vEmissive;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform vec4 uTint;
uniform float uEmissive;
out vec4 FragColor;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uTexture, vUV) : vec4(1.0);
    vec3 n = normalize(vNormal);
    float diff = 0.45 + 0.55 * max(dot(n, normalize(vec3(0.35, 0.8, 0.45))), 0.0);
    vec4 tint = uTint * vTint;
    FragColor = vec4(base.rgb * tint.rgb * diff * uEmissive * vEmissive, base.a * tint.a);
}
)GLSL";

const char *kMeshFragmentShader = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec2 vUV;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform vec4 uTint;
uniform float uEmissive;
out vec4 FragColor;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uTexture, vUV) : vec4(1.0);
    vec3 n = normalize(vNormal);
    float diff = 0.45 + 0.55 * max(dot(n, normalize(vec3(0.35, 0.8, 0.45))), 0.0);
    FragColor = vec4(base.rgb * uTint.rgb * diff * uEmissive, base.a * uTint.a);
}
)GLSL";

const char *kCubeLitFragmentShader = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec2 vUV;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform vec4 uTint;
uniform float uEmissive;
out vec4 FragColor;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uTexture, vUV) : vec4(1.0);
    vec3 n = normalize(vNormal);
    float diff = 0.25 + 0.75 * max(dot(n, normalize(vec3(0.35, 0.8, 0.45))), 0.0);
    FragColor = vec4(base.rgb * uTint.rgb * diff * 0.85 * uEmissive, base.a * uTint.a);
}
)GLSL";

const char *kCubeLmLitVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec2 aLmUV;
uniform mat4 uMVP;
out vec3 vNormal;
out vec2 vUV;
out vec2 vLmUV;
void main()
{
    vNormal = mat3(uMVP) * aNormal;
    vUV = aUV;
    vLmUV = aLmUV;
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)GLSL";

const char *kCubeLmLitFragmentShader = R"GLSL(
#version 330 core
in vec3 vNormal;
in vec2 vUV;
in vec2 vLmUV;
uniform sampler2D uTexture;
uniform int uHasTexture;
uniform sampler2D uLightmap;
uniform int uHasLightmap;
uniform sampler2D uDirectionMap;
uniform int uHasDirection;
uniform vec4 uTint;
uniform float uEmissive;
out vec4 FragColor;
void main()
{
    vec4 base = uHasTexture == 1 ? texture(uTexture, vUV) : vec4(1.0);
    vec3 lm = uHasLightmap == 1 ? texture(uLightmap, vLmUV).rgb : vec3(0.75);
    // 内嵌 lightmap 通常较暗，抬升最小环境光保证可读性
    lm = lm * 1.65 + vec3(0.10);
    float ndl = 0.9 + 0.1 * max(dot(normalize(vNormal), normalize(vec3(0.35, 0.8, 0.45))), 0.0);
    float dir_mod = 1.0;
    if (uHasDirection == 1) {
        vec4 d = texture(uDirectionMap, vLmUV);
        vec3 ld = normalize(d.rgb * 2.0 - 1.0);
        dir_mod = 0.72 + 0.28 * max(dot(normalize(vNormal), ld), 0.0) + 0.22 * d.a;
    }
    FragColor = vec4(base.rgb * uTint.rgb * lm * dir_mod * ndl * uEmissive, base.a * uTint.a);
}
)GLSL";

}  // namespace

bool create_mesh_pipelines(rhi::Device &device, MeshMaterialPipelines &out)
{
    const rhi::VertexAttribute attrs[3] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 3, 12, rhi::VertexAttribType::Float, 0},
        {2, 2, 24, rhi::VertexAttribType::Float, 0},
    };
    const rhi::VertexAttribute lm_attrs[4] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 3, 12, rhi::VertexAttribType::Float, 0},
        {2, 2, 24, rhi::VertexAttribType::Float, 0},
        {3, 2, 32, rhi::VertexAttribType::Float, 0},
    };
    // instanced 布局：32 字节顶点流 + 96 字节实例流（mat4 列 loc3..6，tint loc7，params loc8）
    const rhi::VertexAttribute inst_attrs[9] = {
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
    out.textured = make_pipeline(device, kMeshVertexShader, kMeshFragmentShader,
                                 attrs, 3, 32, true, true, true, false);
    out.solid = make_pipeline(device, kMeshVertexShader, kMeshFragmentShader,
                              attrs, 3, 32, true, true, false, true);
    out.glow = make_pipeline(device, kMeshVertexShader, kMeshFragmentShader,
                             attrs, 3, 32, true, true, false, false);
    out.cube_lit = make_pipeline(device, kMeshVertexShader, kCubeLitFragmentShader,
                                 attrs, 3, 32, true, true, false, false);
    out.cube_lit_lm = make_pipeline(device, kCubeLmLitVertexShader, kCubeLmLitFragmentShader,
                                    lm_attrs, 4, 40, true, true, false, false);
    out.textured_instanced = make_pipeline(device, kMeshInstancedVertexShader,
                                           kMeshInstancedFragmentShader, inst_attrs, 9, 32,
                                           true, true, true, false, nullptr, 0, 96);
    out.solid_instanced = make_pipeline(device, kMeshInstancedVertexShader,
                                        kMeshInstancedFragmentShader, inst_attrs, 9, 32,
                                        true, true, false, true, nullptr, 0, 96);
    out.glow_instanced = make_pipeline(device, kMeshInstancedVertexShader,
                                       kMeshInstancedFragmentShader, inst_attrs, 9, 32,
                                       true, true, false, false, nullptr, 0, 96);
    out.cube_lit_instanced = make_pipeline(device, kMeshInstancedVertexShader,
                                           kCubeLitFragmentShader, inst_attrs, 9, 32,
                                           true, true, false, false, nullptr, 0, 96);
    return out.textured != kInvalidHandle && out.solid != kInvalidHandle &&
           out.glow != kInvalidHandle && out.cube_lit != kInvalidHandle &&
           out.cube_lit_lm != kInvalidHandle && out.textured_instanced != kInvalidHandle &&
           out.solid_instanced != kInvalidHandle && out.glow_instanced != kInvalidHandle &&
           out.cube_lit_instanced != kInvalidHandle;
}

void destroy_mesh_pipelines(rhi::Device &device, MeshMaterialPipelines &pipes)
{
    const rhi::PipelineHandle all[9] = {pipes.textured, pipes.solid, pipes.glow,
                                        pipes.cube_lit, pipes.cube_lit_lm,
                                        pipes.textured_instanced, pipes.solid_instanced,
                                        pipes.glow_instanced, pipes.cube_lit_instanced};
    for (rhi::PipelineHandle p : all) {
        if (p != kInvalidHandle) device.destroy_pipeline(p);
    }
    pipes = MeshMaterialPipelines{};
}

bool render_instance_batches(rhi::Device &device, const scene::Scene &scene,
                             const std::vector<scene::InstanceBatch> &batches,
                             const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                             InstanceBatchStats *stats)
{
    InstanceBatchStats local;
    if (stats) *stats = local;

    rhi::BufferDesc ib_desc;
    ib_desc.type = rhi::BufferType::Vertex;
    ib_desc.usage = rhi::BufferUsage::Dynamic;
    ib_desc.size_bytes = sizeof(scene::InstanceItem) * scene::kInstanceChunkSize;
    const rhi::BufferHandle instance_vbo = device.create_buffer(ib_desc, nullptr);
    if (instance_vbo == kInvalidHandle) return false;

    bool ok = true;
    for (const scene::InstanceBatch &batch : batches) {
        const auto *mesh = scene.registry().find_mesh(batch.mesh_name);
        if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle ||
            batch.submesh_index >= mesh->cpu.submeshes.size() || batch.instances.empty()) {
            continue;
        }
        rhi::PipelineHandle pipe = pipes.textured_instanced;
        if (batch.pipeline_kind == "glow") pipe = pipes.glow_instanced;
        else if (batch.pipeline_kind == "solid" || batch.pipeline_kind == "panel") {
            pipe = pipes.solid_instanced;
        }
        if (pipe == kInvalidHandle) {
            ok = false;
            break;
        }
        const auto &sub = mesh->cpu.submeshes[batch.submesh_index];
        const auto *mat = scene.registry().find_material(batch.material_name);
        const bool has_tex = mat && mat->texture != kInvalidHandle &&
                             batch.pipeline_kind != "solid" && batch.pipeline_kind != "panel";

        device.bind_pipeline(pipe);
        device.bind_sampler(0, kInvalidHandle);
        device.bind_texture(0, has_tex ? mat->texture : kInvalidHandle);
        device.set_uniform_mat4(pipe, "uVP", view_proj.m);
        device.set_uniform_vec4(pipe, "uTint", batch.tint.x, batch.tint.y, batch.tint.z,
                                batch.tint.w);
        const f32 emissive = (mat ? mat->slot.emissive : 1.0f) *
                             (batch.emissive ? batch.emissive_scale : 1.0f);
        device.set_uniform_f32(pipe, "uEmissive", emissive);
        device.set_uniform_i32(pipe, "uHasTexture", has_tex ? 1 : 0);
        device.set_uniform_i32(pipe, "uTexture", 0);

        const u32 total = static_cast<u32>(batch.instances.size());
        for (u32 first = 0; first < total; first += scene::kInstanceChunkSize) {
            const u32 count = std::min(scene::kInstanceChunkSize, total - first);
            if (!device.update_buffer(instance_vbo, batch.instances.data() + first,
                                      count * static_cast<u32>(sizeof(scene::InstanceItem)),
                                      0)) {
                ok = false;
                break;
            }
            device.bind_vertex_buffer(mesh->vbo);
            device.bind_instance_buffer(instance_vbo);
            device.bind_index_buffer(mesh->ibo);
            device.draw_indexed_instanced(rhi::PrimitiveType::Triangles, sub.index_count,
                                          rhi::IndexType::U32, count,
                                          sub.index_offset * sizeof(u32));
            local.instances += count;
            ++local.draw_calls;
        }
        if (!ok) break;
        ++local.batches;
    }
    device.bind_instance_buffer(kInvalidHandle);
    device.bind_texture(0, kInvalidHandle);
    device.destroy_buffer(instance_vbo);
    if (stats) *stats = local;
    return ok;
}

bool render_scene_items(rhi::Device &device, const scene::Scene &scene,
                        const std::vector<scene::RenderItem> &items,
                        const mat4 &view_proj, const MeshMaterialPipelines &pipes)
{
    for (const auto &item : items) {
        const auto *mesh = scene.registry().find_mesh(item.mesh_name);
        if (!mesh || mesh->vbo == kInvalidHandle || mesh->ibo == kInvalidHandle ||
            item.submesh_index >= mesh->cpu.submeshes.size()) {
            continue;
        }
        const auto &sub = mesh->cpu.submeshes[item.submesh_index];
        const auto *mat = scene.registry().find_material(item.material_name);
        rhi::PipelineHandle pipe = pipes.textured;
        if (item.pipeline_kind == "glow") pipe = pipes.glow;
        else if (item.pipeline_kind == "solid" || item.pipeline_kind == "panel") pipe = pipes.solid;
        if (pipe == kInvalidHandle) continue;

        const bool has_tex = mat && mat->texture != kInvalidHandle &&
                             (item.pipeline_kind != "solid" && item.pipeline_kind != "panel");
        device.bind_pipeline(pipe);
        device.bind_vertex_buffer(mesh->vbo);
        device.bind_index_buffer(mesh->ibo);
        device.bind_sampler(0, kInvalidHandle);
        device.bind_texture(0, has_tex ? mat->texture : kInvalidHandle);
        device.set_uniform_mat4(pipe, "uMVP", (view_proj * item.model).m);
        device.set_uniform_vec4(pipe, "uTint", item.tint.x, item.tint.y, item.tint.z,
                                item.tint.w);
        const f32 emissive = (mat ? mat->slot.emissive : 1.0f) *
                             (item.emissive ? item.emissive_scale : 1.0f);
        device.set_uniform_f32(pipe, "uEmissive", emissive);
        device.set_uniform_i32(pipe, "uHasTexture", has_tex ? 1 : 0);
        device.set_uniform_i32(pipe, "uTexture", 0);
        device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                            rhi::IndexType::U32, sub.index_offset * sizeof(u32));
    }
    return true;
}

bool render_cube_world(rhi::Device &device, const world::CubeWorld &world,
                       const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                       rhi::TextureHandle lightmap_tex, const world::Pvs *pvs,
                       rhi::OcclusionQueryHandle query, CubeRenderStats *stats)
{
    CubeRenderStats local_stats;
    if (stats) *stats = CubeRenderStats{};
    if (pvs && pvs->valid()) {
        const u32 center = pvs->cell_of(static_cast<i32>(world.extent() / 2),
                                        static_cast<i32>(world.extent() / 2),
                                        static_cast<i32>(world.extent() / 2));
        local_stats.culled_by_pvs = pvs->cell_count() - pvs->visible_count(center);
    }
    resource::MeshData mesh;
    if (!world.build_mesh(mesh)) return false;

    rhi::BufferDesc vbo_desc;
    vbo_desc.type = rhi::BufferType::Vertex;
    vbo_desc.usage = rhi::BufferUsage::Static;
    vbo_desc.size_bytes = static_cast<u32>(mesh.vertices.size() * sizeof(resource::ObjVertex));
    const rhi::BufferHandle vbo = device.create_buffer(vbo_desc, mesh.vertices.data());
    if (vbo == kInvalidHandle) return false;
    rhi::BufferDesc ibo_desc;
    ibo_desc.type = rhi::BufferType::Index;
    ibo_desc.usage = rhi::BufferUsage::Static;
    ibo_desc.size_bytes = static_cast<u32>(mesh.indices.size() * sizeof(u32));
    const rhi::BufferHandle ibo = device.create_buffer(ibo_desc, mesh.indices.data());
    if (ibo == kInvalidHandle) {
        device.destroy_buffer(vbo);
        return false;
    }

    const bool query_started = query != kInvalidHandle &&
                               device.begin_occlusion_query(query);
    bool ok = true;
    for (const auto &sub : mesh.submeshes) {
        rhi::PipelineHandle pipe = pipes.cube_lit;
        if (sub.vslot_name == "cube_water" || sub.vslot_name == "cube_grass" ||
            sub.vslot_name == "cube_sky") {
            pipe = pipes.glow;
        }
        if (pipe == kInvalidHandle) { ok = false; break; }
        device.bind_pipeline(pipe);
        device.bind_vertex_buffer(vbo);
        device.bind_index_buffer(ibo);
        device.bind_sampler(0, kInvalidHandle);
        device.bind_sampler(1, kInvalidHandle);
        device.bind_texture(0, kInvalidHandle);
        const bool has_lm = pipe == pipes.cube_lit && lightmap_tex != kInvalidHandle;
        device.bind_texture(1, has_lm ? lightmap_tex : kInvalidHandle);
        device.set_uniform_mat4(pipe, "uMVP", view_proj.m);
        device.set_uniform_vec4(pipe, "uTint", 1.0f, 1.0f, 1.0f, 1.0f);
        device.set_uniform_f32(pipe, "uEmissive", 1.0f);
        device.set_uniform_i32(pipe, "uHasTexture", 0);
        device.set_uniform_i32(pipe, "uTexture", 0);
        (void)has_lm;
        device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                            rhi::IndexType::U32, sub.index_offset * sizeof(u32));
        local_stats.triangles += sub.index_count / 3u;
        ++local_stats.draw_calls;
    }
    if (query_started) {
        device.end_occlusion_query(query);
        local_stats.occlusion_ready =
            device.occlusion_query_result(query, local_stats.occlusion_samples);
        if (!local_stats.occlusion_ready) {
            for (int tries = 0; tries < 16 && !local_stats.occlusion_ready; ++tries) {
                local_stats.occlusion_ready =
                    device.occlusion_query_result(query, local_stats.occlusion_samples);
            }
        }
    }
    device.destroy_buffer(ibo);
    device.destroy_buffer(vbo);
    device.bind_texture(0, kInvalidHandle);
    device.bind_texture(1, kInvalidHandle);
    if (stats) *stats = local_stats;
    return ok;
}

bool render_cube_world(rhi::Device &device, const world::CubeWorld &world,
                       const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                       const CubeRenderDesc &desc, CubeRenderStats *stats)
{
    CubeRenderStats local_stats;
    if (stats) *stats = CubeRenderStats{};
    if (!desc.lightmaps || pipes.cube_lit_lm == kInvalidHandle) return false;

    world::LightmappedCubeMesh mesh;
    const world::Pvs *pvs = desc.cull_by_pvs ? desc.pvs : nullptr;
    if (!build_lightmapped_cube_mesh(world, *desc.lightmaps, mesh, 1.0f, pvs, desc.eye)) {
        return false;
    }
    local_stats.culled_by_pvs = mesh.culled_faces * 2u;

    rhi::BufferDesc vbo_desc;
    vbo_desc.type = rhi::BufferType::Vertex;
    vbo_desc.usage = rhi::BufferUsage::Static;
    vbo_desc.size_bytes = static_cast<u32>(mesh.vertices.size() * sizeof(world::CubeVertex));
    const rhi::BufferHandle vbo = device.create_buffer(vbo_desc, mesh.vertices.data());
    if (vbo == kInvalidHandle) return false;
    rhi::BufferDesc ibo_desc;
    ibo_desc.type = rhi::BufferType::Index;
    ibo_desc.usage = rhi::BufferUsage::Static;
    ibo_desc.size_bytes = static_cast<u32>(mesh.indices.size() * sizeof(u32));
    const rhi::BufferHandle ibo = device.create_buffer(ibo_desc, mesh.indices.data());
    if (ibo == kInvalidHandle) {
        device.destroy_buffer(vbo);
        return false;
    }

    const bool query_started = desc.query != kInvalidHandle &&
                               device.begin_occlusion_query(desc.query);
    bool ok = true;
    for (std::size_t si = 0; si < mesh.submeshes.size(); ++si) {
        const auto &sub = mesh.submeshes[si];
        rhi::PipelineHandle pipe = pipes.cube_lit_lm;
        if (sub.vslot_name == "cube_water" || sub.vslot_name == "cube_grass" ||
            sub.vslot_name == "cube_sky") {
            pipe = pipes.glow;
        }
        if (pipe == kInvalidHandle) { ok = false; break; }
        // 渐进遮挡调度：PVS + 动态遮挡 + 跳帧 GPU 查询预算
        bool vis_query = false;
        const u32 vid = desc.visibility_id_base + static_cast<u32>(si);
        if (desc.visibility) {
            const Aabb bounds = si < mesh.submesh_bounds.size()
                                    ? mesh.submesh_bounds[si] : Aabb{};
            if (!desc.visibility->should_render(vid, bounds)) continue;
            vis_query = desc.visibility->begin_query(vid, device);
        }
        device.bind_pipeline(pipe);
        device.bind_vertex_buffer(vbo);
        device.bind_index_buffer(ibo);
        device.bind_sampler(0, kInvalidHandle);
        device.bind_sampler(1, kInvalidHandle);
        device.bind_sampler(2, kInvalidHandle);
        rhi::TextureHandle diffuse = kInvalidHandle;
        if (desc.slot_textures && sub.vslot_name.rfind("cube_mat_", 0) == 0) {
            const int slot = std::atoi(sub.vslot_name.c_str() + 9);
            if (slot >= 0 && static_cast<std::size_t>(slot) < desc.slot_textures->size()) {
                diffuse = (*desc.slot_textures)[static_cast<std::size_t>(slot)];
            }
        }
        device.bind_texture(0, diffuse);
        bool has_lm = false;
        if (pipe == pipes.cube_lit_lm && desc.lightmap_textures &&
            sub.atlas_id < desc.lightmap_textures->size()) {
            const rhi::TextureHandle tex = (*desc.lightmap_textures)[sub.atlas_id];
            if (tex != kInvalidHandle) {
                device.bind_texture(1, tex);
                has_lm = true;
            }
        }
        if (!has_lm) device.bind_texture(1, kInvalidHandle);
        bool has_dir = false;
        if (pipe == pipes.cube_lit_lm && desc.direction_textures &&
            sub.atlas_id < desc.direction_textures->size()) {
            const rhi::TextureHandle dtex = (*desc.direction_textures)[sub.atlas_id];
            if (dtex != kInvalidHandle) {
                device.bind_texture(2, dtex);
                has_dir = true;
            }
        }
        if (!has_dir) device.bind_texture(2, kInvalidHandle);
        device.set_uniform_mat4(pipe, "uMVP", view_proj.m);
        device.set_uniform_vec4(pipe, "uTint", 1.0f, 1.0f, 1.0f, 1.0f);
        device.set_uniform_f32(pipe, "uEmissive", 1.0f);
        device.set_uniform_i32(pipe, "uHasTexture", diffuse != kInvalidHandle ? 1 : 0);
        device.set_uniform_i32(pipe, "uTexture", 0);
        if (pipe == pipes.cube_lit_lm) {
            device.set_uniform_i32(pipe, "uHasLightmap", has_lm ? 1 : 0);
            device.set_uniform_i32(pipe, "uLightmap", 1);
            device.set_uniform_i32(pipe, "uHasDirection", has_dir ? 1 : 0);
            device.set_uniform_i32(pipe, "uDirectionMap", 2);
        }
        device.draw_indexed(rhi::PrimitiveType::Triangles, sub.index_count,
                            rhi::IndexType::U32, sub.index_offset * sizeof(u32));
        if (vis_query) desc.visibility->end_query(vid, device);
        local_stats.triangles += sub.index_count / 3u;
        ++local_stats.draw_calls;
    }
    if (query_started) {
        device.end_occlusion_query(desc.query);
        local_stats.occlusion_ready =
            device.occlusion_query_result(desc.query, local_stats.occlusion_samples);
        for (int tries = 0; tries < 16 && !local_stats.occlusion_ready; ++tries) {
            local_stats.occlusion_ready =
                device.occlusion_query_result(desc.query, local_stats.occlusion_samples);
        }
    }
    device.destroy_buffer(ibo);
    device.destroy_buffer(vbo);
    device.bind_texture(0, kInvalidHandle);
    device.bind_texture(1, kInvalidHandle);
    device.bind_texture(2, kInvalidHandle);
    if (stats) *stats = local_stats;
    return ok;
}

}  // namespace octa::render
