#pragma once

#include "core/config.h"
#include "core/input.h"
#include "core/math.h"
#include "core/types.h"
#include "platform/window.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "script/scene_config.h"
#include "world/cube_world.h"
#include "world/lightmap.h"
#include "world/pvs.h"
#include "world/visibility.h"

#include <memory>
#include <string>
#include <vector>

namespace octa::render {

extern const char *kCubeVertexShader;
extern const char *kCubeFragmentShader;
extern const char *kPanelVertexShader;
extern const char *kPanelFragmentShader;
extern const char *kGridVertexShader;
extern const char *kGridFragmentShader;
extern const char *kGlowVertexShader;
extern const char *kGlowFragmentShader;
extern const char *kCompressedQuadVertexShader;
extern const char *kCompressedQuadFragmentShader;
extern const char *kPostVertexShader;
extern const char *kPostBrightFragmentShader;
extern const char *kPostBlurFragmentShader;
extern const char *kPostCompositeFragmentShader;
extern const char *kPostDownsampleFragmentShader;
extern const char *kPostUpsampleFragmentShader;
extern const char *kTestTextureVertexShader;
extern const char *kTestTextureFragmentShader;
extern const char *kTestInstancedVertexShader;
extern const char *kTestInstancedFragmentShader;
extern const char *kTestSolidVertexShader;
extern const char *kTestSolidFragmentShader;

struct CubeVertex { f32 x, y, z, u, v; };
struct PanelVertex { f32 x, y, z; };
struct GridVertex { f32 x, y, z, r, g, b, a; };
struct FullscreenVertex { f32 x, y, u, v; };
struct GlowVertex { f32 x, y, z; };
struct GlowInstance { f32 x, y, z; u8 r, g, b, a; };
struct TexQuadVertex { f32 x, y, z, u, v; };
struct PostParams {
    f32 params[4];  // vignette, bloom_intensity, bloom_threshold, exposure
    f32 texel[4];   // 1/src_w, 1/src_h, blur_dir_x, blur_dir_y (合成时 texel.z = tonemap mode)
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

// M5 演示与 verify 的直接句柄场景（Renderer 内部消费）
struct LegacyScene {
    rhi::FramebufferHandle hdr_framebuffer = kInvalidHandle;
    rhi::TextureHandle hdr_color = kInvalidHandle;
    rhi::FramebufferHandle msaa_framebuffer = kInvalidHandle;
    rhi::FramebufferHandle bright_framebuffer = kInvalidHandle;
    rhi::TextureHandle bright_color = kInvalidHandle;
    rhi::FramebufferHandle blur_framebuffer_a = kInvalidHandle;
    rhi::TextureHandle blur_color_a = kInvalidHandle;
    rhi::FramebufferHandle blur_framebuffer_b = kInvalidHandle;
    rhi::TextureHandle blur_color_b = kInvalidHandle;
    // M7 多级 bloom 链：down3 + up2/up1/up0（up0 为合成输入）
    rhi::FramebufferHandle bloom_down3_fbo = kInvalidHandle;
    rhi::TextureHandle bloom_down3_color = kInvalidHandle;
    rhi::FramebufferHandle bloom_up2_fbo = kInvalidHandle;
    rhi::TextureHandle bloom_up2_color = kInvalidHandle;
    rhi::FramebufferHandle bloom_up1_fbo = kInvalidHandle;
    rhi::TextureHandle bloom_up1_color = kInvalidHandle;
    rhi::FramebufferHandle bloom_up0_fbo = kInvalidHandle;
    rhi::TextureHandle bloom_up0_color = kInvalidHandle;
    rhi::PipelineHandle post_downsample_pipeline = kInvalidHandle;
    rhi::PipelineHandle post_upsample_pipeline = kInvalidHandle;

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
    // 可配置色调映射：0=Reinhard, 1=ACES Filmic, 2=Linear
    u32 tonemap_mode = 0;
};

rhi::PipelineHandle make_pipeline(
    rhi::Device &device, const char *vs_source, const char *fs_source,
    const rhi::VertexAttribute *attributes, u32 attribute_count, u32 stride_bytes,
    bool depth_test, bool depth_write, bool cull_back, bool blend,
    const rhi::UniformBlockBinding *blocks = nullptr, u32 block_count = 0,
    u32 instance_stride_bytes = 0);
std::vector<GridVertex> make_grid_vertices();
void generate_checker_pixels(std::vector<u8> &pixels, u32 size, u32 cells);
void append_bc4_constant_block(std::vector<u8> &out, u8 value);
void generate_rgtc1_test_pixels(std::vector<u8> &pixels, u8 v00, u8 v10, u8 v01, u8 v11);
void generate_rgtc2_test_pixels(std::vector<u8> &pixels, const u8 rg[4][2]);
u32 half_dim(u32 v);
void destroy_render_targets(rhi::Device &device, LegacyScene &scene);
bool recreate_offscreen(rhi::Device &device, LegacyScene &scene, u32 width, u32 height,
                        u32 samples);
bool rebuild_checker_texture(rhi::Device &device, LegacyScene &scene, u32 cells);
bool build_scene(rhi::Device &device, const script::SceneConfig &config, LegacyScene &scene);
void destroy_scene(rhi::Device &device, LegacyScene &scene);

OrbitCamera orbit_from_eye_target(const vec3 &eye, const vec3 &target, f32 fov_deg);
vec3 orbit_eye(const OrbitCamera &cam);
void orbit_update(OrbitCamera &cam, const InputState &input);
bool init_graphics(platform::Window &window, std::unique_ptr<rhi::Device> &device,
                   const script::SceneConfig &config);
void shutdown_graphics(platform::Window &window, std::unique_ptr<rhi::Device> &device);
bool update_post_ubo(rhi::Device &device, LegacyScene &scene, const PostParams &params);
bool render_frame(rhi::Device &device, LegacyScene &scene, const script::SceneConfig &config,
                  const CameraView &camera, u32 win_w, u32 win_h, f32 time_sec,
                  const script::FrameOutput *frame_out = nullptr);

// M6/M7 新增：格式回退链、着色器分段行号诊断、场景渲染列表消费
struct ColorTarget {
    rhi::FramebufferHandle fbo = kInvalidHandle;
    rhi::TextureHandle color = kInvalidHandle;
    rhi::TextureFormat format = rhi::TextureFormat::RGBA8;
};
// 按优先级尝试颜色格式直到 framebuffer 完整；返回首个成功目标并记录 fallback
ColorTarget create_color_target(rhi::Device &device, u32 width, u32 height,
                                const std::vector<rhi::TextureFormat> &preferred,
                                bool depth = false, u32 samples = 1);
// 带分段行号诊断的着色器创建；出错时在日志中输出片段标签与行号
rhi::ShaderHandle compile_shader_diagnostic(rhi::Device &device, rhi::ShaderStage stage,
                                            const char *source, const char *label);
struct MeshMaterialPipelines {
    rhi::PipelineHandle textured = kInvalidHandle;
    rhi::PipelineHandle solid = kInvalidHandle;
    rhi::PipelineHandle glow = kInvalidHandle;
    rhi::PipelineHandle cube_lit = kInvalidHandle;     // 旧版 cube 世界管线（UV 假采样）
    rhi::PipelineHandle cube_lit_lm = kInvalidHandle;  // 图集 lightmap（texcoord1）管线
    // instanced 变体：模型矩阵来自实例流（mat4，location 3..6，instance_divisor=1）
    rhi::PipelineHandle textured_instanced = kInvalidHandle;
    rhi::PipelineHandle solid_instanced = kInvalidHandle;
    rhi::PipelineHandle glow_instanced = kInvalidHandle;
    rhi::PipelineHandle cube_lit_instanced = kInvalidHandle;
};
bool create_mesh_pipelines(rhi::Device &device, MeshMaterialPipelines &out);
void destroy_mesh_pipelines(rhi::Device &device, MeshMaterialPipelines &pipes);
// 从 Scene::build_render_list 结果消费并渲染标准网格材质（VSlot 逐段绘制）
bool render_scene_items(rhi::Device &device, const scene::Scene &scene,
                        const std::vector<scene::RenderItem> &items,
                        const mat4 &view_proj, const MeshMaterialPipelines &pipes);

struct InstanceBatchStats {
    u32 batches = 0;
    u32 instances = 0;
    u32 draw_calls = 0;
};
// 消费 Scene::build_instance_batches 结果：每批一次 draw_indexed_instanced
bool render_instance_batches(rhi::Device &device, const scene::Scene &scene,
                             const std::vector<scene::InstanceBatch> &batches,
                             const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                             InstanceBatchStats *stats = nullptr);

// M8：cube 世界渲染统计
struct CubeRenderStats {
    u32 triangles = 0;
    u32 draw_calls = 0;
    u32 culled_by_pvs = 0;
    u32 occlusion_samples = 0;
    bool occlusion_ready = false;
};
// 构建 cube 网格（面剔除 + 水/草/天空特殊几何）并按 VSlot 逐段绘制；
// 可选 lightmap 纹理、PVS 粗剔除统计与 GPU 遮挡查询
bool render_cube_world(rhi::Device &device, const world::CubeWorld &world,
                       const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                       rhi::TextureHandle lightmap_tex = kInvalidHandle,
                       const world::Pvs *pvs = nullptr,
                       rhi::OcclusionQueryHandle query = kInvalidHandle,
                       CubeRenderStats *stats = nullptr);

// 完整图集 lightmap + 方向图 + 视线格 PVS / 渐进遮挡调度路径
struct CubeRenderDesc {
    const world::LightmapSet *lightmaps = nullptr;
    const std::vector<rhi::TextureHandle> *lightmap_textures = nullptr;
    const std::vector<rhi::TextureHandle> *direction_textures = nullptr;
    const std::vector<rhi::TextureHandle> *slot_textures = nullptr;  // cube_mat_<id> 漫反射贴图
    const world::Pvs *pvs = nullptr;
    world::VisibilityScheduler *visibility = nullptr;
    u32 visibility_id_base = 0;
    vec3 eye{0, 0, 0};
    bool cull_by_pvs = true;
    rhi::OcclusionQueryHandle query = kInvalidHandle;
};
bool render_cube_world(rhi::Device &device, const world::CubeWorld &world,
                       const mat4 &view_proj, const MeshMaterialPipelines &pipes,
                       const CubeRenderDesc &desc, CubeRenderStats *stats = nullptr);

}  // namespace octa::render
