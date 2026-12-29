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

const char *kPostFragmentShader = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uColorTex;
layout(std140) uniform PostParams
{
    vec4 params; // x = vignette strength
};
out vec4 FragColor;
void main()
{
    vec3 color = texture(uColorTex, vUV).rgb;
    vec2 centered = vUV * 2.0 - 1.0;
    float vig = clamp(1.0 - params.x * dot(centered, centered) * 0.5, 0.0, 1.0);
    color *= vig;
    FragColor = vec4(color, 1.0);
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

// std140：至少 16 字节；params.x = 暗角强度
struct PostParams {
    f32 vignette;
    f32 pad[3];
};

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
    rhi::FramebufferHandle framebuffer = kInvalidHandle;
    rhi::TextureHandle color_target = kInvalidHandle;  // non-owning: owned by framebuffer
    rhi::BufferHandle fullscreen_vbo = kInvalidHandle;
    rhi::BufferHandle post_ubo = kInvalidHandle;

    rhi::BufferHandle cube_vbo = kInvalidHandle;
    rhi::BufferHandle cube_ibo = kInvalidHandle;
    rhi::BufferHandle panel_vbo = kInvalidHandle;
    rhi::BufferHandle panel_ibo = kInvalidHandle;
    rhi::BufferHandle grid_vbo = kInvalidHandle;
    rhi::TextureHandle checker = kInvalidHandle;
    rhi::PipelineHandle cube_pipeline = kInvalidHandle;
    rhi::PipelineHandle panel_pipeline = kInvalidHandle;
    rhi::PipelineHandle grid_pipeline = kInvalidHandle;
    rhi::PipelineHandle post_pipeline = kInvalidHandle;
    std::vector<u8> checker_pixels;
    u32 grid_vertex_count = 0;
    u32 render_width = 0;
    u32 render_height = 0;
};

rhi::PipelineHandle make_pipeline(
    rhi::Device &device, const char *vs_source, const char *fs_source,
    const rhi::VertexAttribute *attributes, u32 attribute_count, u32 stride_bytes,
    bool depth_test, bool depth_write, bool cull_back, bool blend,
    const rhi::UniformBlockBinding *blocks = nullptr, u32 block_count = 0)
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

bool recreate_offscreen(rhi::Device &device, Scene &scene, u32 width, u32 height)
{
    if (width == 0 || height == 0) {
        log(LogLevel::Error, "recreate_offscreen: zero size %ux%u",
            static_cast<unsigned>(width), static_cast<unsigned>(height));
        return false;
    }
    if (scene.framebuffer != kInvalidHandle) {
        device.destroy_framebuffer(scene.framebuffer);
        scene.framebuffer = kInvalidHandle;
        scene.color_target = kInvalidHandle;
    }
    rhi::FramebufferDesc desc{};
    desc.width = width;
    desc.height = height;
    desc.color_format = rhi::TextureFormat::RGBA8;
    desc.depth = true;
    scene.framebuffer = device.create_framebuffer(desc);
    if (scene.framebuffer == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: failed to create %ux%u framebuffer",
            static_cast<unsigned>(width), static_cast<unsigned>(height));
        return false;
    }
    scene.color_target = device.framebuffer_color_texture(scene.framebuffer);
    if (scene.color_target == kInvalidHandle) {
        log(LogLevel::Error, "recreate_offscreen: failed to get color texture");
        device.destroy_framebuffer(scene.framebuffer);
        scene.framebuffer = kInvalidHandle;
        return false;
    }
    scene.render_width = width;
    scene.render_height = height;
    return true;
}

bool build_scene(rhi::Device &device, const script::SceneConfig &config, Scene &scene)
{
    if (!recreate_offscreen(device, scene, config.render_width, config.render_height)) {
        log(LogLevel::Error, "failed to create offscreen framebuffer");
        return false;
    }

    // 全屏后处理四边形
    const FullscreenVertex quad_vertices[4] = {
        {-1.0f, -1.0f, 0.0f, 0.0f},
        {1.0f, -1.0f, 1.0f, 0.0f},
        {-1.0f, 1.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    rhi::BufferDesc quad_buf_desc{};
    quad_buf_desc.type = rhi::BufferType::Vertex;
    quad_buf_desc.usage = rhi::BufferUsage::Static;
    quad_buf_desc.size_bytes = static_cast<u32>(sizeof(quad_vertices));
    scene.fullscreen_vbo = device.create_buffer(quad_buf_desc, quad_vertices);
    if (scene.fullscreen_vbo == kInvalidHandle) {
        log(LogLevel::Error, "failed to create fullscreen quad buffer");
        return false;
    }

    // 后处理参数 UBO（Dynamic，每帧 update_buffer 更新）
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
    constexpr u32 kTexSize = 64;
    generate_checker_pixels(scene.checker_pixels, kTexSize, config.texture_cells);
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
        log(LogLevel::Error, "failed to create checker texture");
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

    rhi::BufferDesc buf_desc{};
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

    const rhi::VertexAttribute cube_attrs[2] = {{0, 3, 0}, {1, 2, 12}};
    scene.cube_pipeline = make_pipeline(
        device, kCubeVertexShader, kCubeFragmentShader,
        cube_attrs, 2, static_cast<u32>(sizeof(CubeVertex)),
        true, true, true, false);
    if (scene.cube_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create cube pipeline");
        return false;
    }

    const rhi::VertexAttribute panel_attrs[1] = {{0, 3, 0}};
    scene.panel_pipeline = make_pipeline(
        device, kPanelVertexShader, kPanelFragmentShader,
        panel_attrs, 1, static_cast<u32>(sizeof(PanelVertex)),
        true, false, false, true);
    if (scene.panel_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create panel pipeline");
        return false;
    }

    const rhi::VertexAttribute grid_attrs[2] = {{0, 3, 0}, {1, 4, 12}};
    scene.grid_pipeline = make_pipeline(
        device, kGridVertexShader, kGridFragmentShader,
        grid_attrs, 2, static_cast<u32>(sizeof(GridVertex)),
        true, false, false, true);
    if (scene.grid_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create grid pipeline");
        return false;
    }

    const rhi::VertexAttribute post_attrs[2] = {{0, 2, 0}, {1, 2, 8}};
    const rhi::UniformBlockBinding post_blocks[1] = {{"PostParams", 0}};
    scene.post_pipeline = make_pipeline(
        device, kPostVertexShader, kPostFragmentShader,
        post_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false, post_blocks, 1);
    if (scene.post_pipeline == kInvalidHandle) {
        log(LogLevel::Error, "failed to create postprocess pipeline");
        return false;
    }
    return true;
}

void destroy_scene(rhi::Device &device, Scene &scene)
{
    if (scene.post_pipeline != kInvalidHandle) device.destroy_pipeline(scene.post_pipeline);
    if (scene.cube_pipeline != kInvalidHandle) device.destroy_pipeline(scene.cube_pipeline);
    if (scene.panel_pipeline != kInvalidHandle) device.destroy_pipeline(scene.panel_pipeline);
    if (scene.grid_pipeline != kInvalidHandle) device.destroy_pipeline(scene.grid_pipeline);
    device.bind_uniform_buffer(0, kInvalidHandle);
    // framebuffer 拥有 color_target 纹理，destroy 时一并释放
    if (scene.framebuffer != kInvalidHandle) device.destroy_framebuffer(scene.framebuffer);
    if (scene.checker != kInvalidHandle) device.destroy_texture(scene.checker);
    if (scene.post_ubo != kInvalidHandle) device.destroy_buffer(scene.post_ubo);
    if (scene.fullscreen_vbo != kInvalidHandle) device.destroy_buffer(scene.fullscreen_vbo);
    if (scene.grid_vbo != kInvalidHandle) device.destroy_buffer(scene.grid_vbo);
    if (scene.panel_ibo != kInvalidHandle) device.destroy_buffer(scene.panel_ibo);
    if (scene.panel_vbo != kInvalidHandle) device.destroy_buffer(scene.panel_vbo);
    if (scene.cube_ibo != kInvalidHandle) device.destroy_buffer(scene.cube_ibo);
    if (scene.cube_vbo != kInvalidHandle) device.destroy_buffer(scene.cube_vbo);

    scene.framebuffer = kInvalidHandle;
    scene.color_target = kInvalidHandle;
    scene.post_pipeline = kInvalidHandle;
    scene.cube_pipeline = kInvalidHandle;
    scene.panel_pipeline = kInvalidHandle;
    scene.grid_pipeline = kInvalidHandle;
    scene.checker = kInvalidHandle;
    scene.post_ubo = kInvalidHandle;
    scene.fullscreen_vbo = kInvalidHandle;
    scene.grid_vbo = kInvalidHandle;
    scene.panel_ibo = kInvalidHandle;
    scene.panel_vbo = kInvalidHandle;
    scene.cube_ibo = kInvalidHandle;
    scene.cube_vbo = kInvalidHandle;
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

bool render_frame(rhi::Device &device, Scene &scene, const script::SceneConfig &config,
                  const CameraView &camera, u32 window_width, u32 window_height, f32 time_sec)
{
    if (scene.framebuffer == kInvalidHandle || scene.render_width == 0 || scene.render_height == 0 ||
        window_width == 0 || window_height == 0) {
        return false;
    }

    PostParams post_params{};
    post_params.vignette = config.post_vignette;
    if (!device.update_buffer(scene.post_ubo, &post_params,
                              static_cast<u32>(sizeof(PostParams)), 0)) {
        log(LogLevel::Error, "render_frame: failed to update postprocess UBO");
        return false;
    }

    // ---- Pass 1: 离屏场景渲染（FBO 尺寸独立于窗口） ----
    device.bind_framebuffer(scene.framebuffer);
    device.set_viewport(0, 0, scene.render_width, scene.render_height);
    device.clear(config.clear_color[0], config.clear_color[1], config.clear_color[2],
                 config.clear_color[3]);

    const f32 render_aspect = static_cast<f32>(scene.render_width) /
                              static_cast<f32>(scene.render_height);
    const mat4 projection = mat4::perspective(radians(camera.fov_deg), render_aspect, 0.1f, 100.0f);
    const mat4 view = mat4::look_at(camera.eye, camera.target, {0.0f, 1.0f, 0.0f});
    const mat4 view_projection = projection * view;

    // 1) 不透明纹理立方体（索引绘制 + 背面剔除 + 深度写入）
    const mat4 cube_model =
        mat4::rotate_y(0.55f + time_sec * config.cube_speed) * mat4::rotate_x(0.28f);
    const mat4 cube_mvp = view_projection * cube_model;
    device.bind_pipeline(scene.cube_pipeline);
    device.bind_vertex_buffer(scene.cube_vbo);
    device.bind_index_buffer(scene.cube_ibo);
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

    // ---- Pass 2: 全屏后处理输出到默认帧缓冲（参数走 UBO） ----
    device.bind_framebuffer(kInvalidHandle);
    device.set_viewport(0, 0, window_width, window_height);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(scene.post_pipeline);
    device.bind_vertex_buffer(scene.fullscreen_vbo);
    device.bind_texture(0, scene.color_target);
    device.set_uniform_i32(scene.post_pipeline, "uColorTex", 0);
    device.bind_uniform_buffer(0, scene.post_ubo);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    return true;
}

// ---------------------------------------------------------------------------
// Demo
// ---------------------------------------------------------------------------

bool run_demo(const script::SceneConfig &config, i32 max_frames)
{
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

        const f32 render_scale_x = static_cast<f32>(config.render_width) /
                                   static_cast<f32>(config.window_width);
        const f32 render_scale_y = static_cast<f32>(config.render_height) /
                                   static_cast<f32>(config.window_height);
        u32 last_window_w = window.width();
        u32 last_window_h = window.height();

        i32 frames = 0;
        const auto start = std::chrono::steady_clock::now();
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
            if (width != last_window_w || height != last_window_h) {
                const u32 rw = static_cast<u32>(clampf(static_cast<f32>(width) * render_scale_x, 16.0f, 4096.0f));
                const u32 rh = static_cast<u32>(clampf(static_cast<f32>(height) * render_scale_y, 16.0f, 4096.0f));
                if (!recreate_offscreen(*device, scene, rw, rh)) {
                    log(LogLevel::Error, "failed to resize offscreen framebuffer on window resize");
                    ok = false;
                    break;
                }
                last_window_w = width;
                last_window_h = height;
            }

            orbit_update(orbit, input);
            const CameraView camera{orbit_eye(orbit), orbit.target, orbit.fov_deg};
            if (!render_frame(*device, scene, config, camera, width, height, time_sec)) {
                log(LogLevel::Error, "render_frame failed");
                ok = false;
                break;
            }
            window.swap_buffers();
            ++frames;
            if (max_frames > 0 && frames >= max_frames) break;

            const auto now = std::chrono::steady_clock::now();
            time_sec = std::chrono::duration<f32>(now - start).count();
        }
        log(LogLevel::Info, "rendered %d frame(s)", static_cast<int>(frames));
    } else {
        log(LogLevel::Error, "M4 scene resource creation failed");
    }

    destroy_scene(*device, scene);
    shutdown_graphics(window, device);
    return ok;
}

// ---------------------------------------------------------------------------
// Verify mode: readback + UBO/vignette + resize + RHI negative checks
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

bool run_verify(const script::SceneConfig &config)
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

    // ---- 1) 确定性单帧渲染 + 回读校验 ----
    const bool frame_ok = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f);
    v.check(frame_ok, "render_frame(time=0) succeeds");

    const u32 fbo_w = scene.render_width;
    const u32 fbo_h = scene.render_height;
    std::vector<u8> fbo_pixels(static_cast<std::size_t>(fbo_w) * fbo_h * 4, 0);
    std::vector<u8> out_pixels(static_cast<std::size_t>(win_w) * win_h * 4, 0);
    bool read_fbo = false;
    bool read_out = false;
    if (frame_ok) {
        device->bind_framebuffer(scene.framebuffer);
        read_fbo = device->read_pixels(0, 0, fbo_w, fbo_h, fbo_pixels.data(),
                                       static_cast<u32>(fbo_pixels.size()));
        device->bind_framebuffer(kInvalidHandle);
        read_out = device->read_pixels(0, 0, win_w, win_h, out_pixels.data(),
                                       static_cast<u32>(out_pixels.size()));
    }
    v.check(read_fbo, "offscreen framebuffer read_pixels succeeds");
    v.check(read_out, "default framebuffer read_pixels succeeds");

    if (read_fbo && read_out) {
        const u8 clear_rgb[3] = {float_to_byte(config.clear_color[0]),
                                 float_to_byte(config.clear_color[1]),
                                 float_to_byte(config.clear_color[2])};
        const f32 fbo_ratio = non_clear_ratio(fbo_pixels, fbo_w, fbo_h, clear_rgb);
        const f32 out_ratio = non_clear_ratio(out_pixels, win_w, win_h, clear_rgb);
        const u32 center_box = 64;
        const u32 fbo_center_box = static_cast<u32>(
            static_cast<f32>(center_box) * static_cast<f32>(fbo_w) / static_cast<f32>(win_w));
        const f32 fbo_center = center_luma(fbo_pixels, fbo_w, fbo_h, fbo_center_box > 0 ? fbo_center_box : 1);
        const f32 out_center = center_luma(out_pixels, win_w, win_h, center_box);
        const u32 corner_box = 8;
        const f32 fbo_corner = corner_luma(fbo_pixels, fbo_w, fbo_h, corner_box);
        const f32 out_corner = corner_luma(out_pixels, win_w, win_h, corner_box);
        const f32 center_ratio = fbo_center > 0.0f ? out_center / fbo_center : 0.0f;
        const f32 corner_ratio = fbo_corner > 0.0f ? out_corner / fbo_corner : 0.0f;
        log(LogLevel::Info,
            "[verify] metrics: fbo_non_clear=%.3f post_non_clear=%.3f center_ratio=%.3f corner_ratio=%.3f",
            fbo_ratio, out_ratio, center_ratio, corner_ratio);

        v.check(fbo_ratio > 0.05f, "offscreen scene has rendered geometry (non-clear > 5%)");
        v.check(out_ratio > 0.05f, "postprocess output has content (non-clear > 5%)");
        v.check(center_ratio > 0.75f && center_ratio < 1.25f,
                "postprocess center luminance matches offscreen center");
        v.check(corner_ratio > 0.15f && corner_ratio < 0.70f,
                "vignette darkens corners (UBO postprocess active)");
    }

    // ---- 2) RHI 负例（预期错误日志在调用前标明） ----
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

    log(LogLevel::Info, "[verify] expected error case: create_framebuffer zero size");
    rhi::FramebufferDesc bad_fb{};
    v.check(device->create_framebuffer(bad_fb) == kInvalidHandle,
            "create_framebuffer rejects zero size");

    // ---- 3) depth=false framebuffer 路径 ----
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

    // ---- 4) resize 离屏目标并重新渲染回读 ----
    const bool resized = recreate_offscreen(*device, scene, 320, 200);
    v.check(resized && scene.render_width == 320 && scene.render_height == 200 &&
                scene.color_target != kInvalidHandle,
            "recreate_offscreen updates target size/color texture");
    bool resize_frame_ok = false;
    bool resize_read_ok = false;
    f32 resize_non_clear = 0.0f;
    if (resized) {
        resize_frame_ok = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f);
        if (resize_frame_ok) {
            std::vector<u8> small_pixels(320u * 200u * 4u, 0);
            device->bind_framebuffer(scene.framebuffer);
            resize_read_ok = device->read_pixels(0, 0, 320, 200, small_pixels.data(),
                                                 static_cast<u32>(small_pixels.size()));
            device->bind_framebuffer(kInvalidHandle);
            if (resize_read_ok) {
                const u8 clear_rgb[3] = {float_to_byte(config.clear_color[0]),
                                         float_to_byte(config.clear_color[1]),
                                         float_to_byte(config.clear_color[2])};
                resize_non_clear = non_clear_ratio(small_pixels, 320, 200, clear_rgb);
            }
        }
    }
    log(LogLevel::Info, "[verify] resize metrics: resized_non_clear=%.3f", resize_non_clear);
    v.check(resize_frame_ok && resize_read_ok && resize_non_clear > 0.05f,
            "resized offscreen target renders and reads back");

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
    std::printf("usage: octa [--frames N] [--script PATH] [--verify] [--self-test] [--help]\n"
                "  --frames N   render N frames then exit (0 = until window closed)\n"
                "  --script P   qot scene module path (default: <exe dir>\\scene_module.dll)\n"
                "  --verify     deterministic render/readback + RHI negative checks (needs script)\n"
                "  --self-test  run CPU math + input state self-test without creating a window\n");
}

}  // namespace

int main(int argc, char **argv)
{
    log(LogLevel::Info, "octa-engine v%d: M4 consolidation - verify / input / UBO / paths",
        script::octa_version());

    i32 max_frames = 0;
    bool self_test = false;
    bool verify_mode = false;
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
    if (script_path.empty()) {
        script_path = platform::join_path(exe_dir, "scene_module.dll");
    } else {
        script_path = platform::absolute_path(script_path);
    }

    script::SceneConfig config;
    if (!script::load_scene_config(script_path.c_str(), bridge_path.c_str(), config)) {
        log(LogLevel::Error, "failed to load scene config from qot module: %s", script_path.c_str());
        return 1;
    }

    if (verify_mode) {
        const bool ok = run_verify(config);
        if (ok) {
            log(LogLevel::Info, "M4 verify finished OK");
            return 0;
        }
        log(LogLevel::Error, "M4 verify failed");
        return 1;
    }

    const bool ok = run_demo(config, max_frames);
    if (ok) {
        log(LogLevel::Info, "M4 demo finished OK");
        return 0;
    }
    log(LogLevel::Error, "M4 demo failed");
    return 1;
}
