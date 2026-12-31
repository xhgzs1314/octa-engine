#pragma once

#include "core/math.h"
#include "core/types.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "world/frustum.h"
#include "world/lightmap.h"
#include "world/pvs.h"

#include <string>
#include <vector>

namespace octa::render {

struct DeferredConfig {
    f32 clear_color[4] = {0.05f, 0.08f, 0.11f, 1.0f};
    u32 shadow_size = 512;
    // 方向光：light_dir 为光传播方向（从光指向场景）
    vec3 light_dir{-0.45f, -0.85f, -0.35f};
    vec3 light_color{1.0f, 0.97f, 0.9f};
    f32 light_intensity = 1.0f;
    f32 ambient = 0.12f;
    bool shadows = true;
    bool normal_maps = true;
    // 合成阶段色调映射：true=ACES, false=Reinhard
    bool tonemap_aces = true;
    f32 exposure = 1.1f;
    f32 vignette = 0.25f;
    f32 background_scale = 1.0f;
};

struct DeferredStats {
    u32 gbuffer_attachments = 0;  // G-buffer 颜色附件数（3）
    u32 lights = 0;               // 参与延迟光照的点光源数（≤8）
    u32 shadow_size = 0;          // 阴影贴图边长
    u32 normal_mapped = 0;        // 使用法线贴图绘制的子网格数
    u32 shadow_casters = 0;       // 阴影 pass 绘制数
    u32 geometry_draws = 0;       // G-buffer pass 绘制数
    f32 gpu_ms = 0.0f;            // 完整延迟渲染 GPU 计时（毫秒）
};

// 延迟路径可选的 cube 世界绑定（与 Scene 静态网格共同进入阴影 pass 与 G-buffer）
struct DeferredCubeBinding {
    const world::CubeWorld *world = nullptr;
    const world::LightmapSet *lightmaps = nullptr;
    const std::vector<rhi::TextureHandle> *lightmap_textures = nullptr;
    const world::Pvs *pvs = nullptr;
    vec3 eye{};
    bool enabled() const { return world != nullptr; }
};

// 延迟渲染器：
// 1) 方向光阴影 pass（深度专用 1024/512 深度纹理 FBO）
// 2) G-buffer MRT pass（albedo / world normal / emissive+aux 三张 RGBA16F + 深度纹理，
//    支持纹理、顶点色、dFdx/dFdy TBN 法线贴图）
// 3) 延迟光照 pass（G-buffer 采样 + ≤8 点光源 + 方向光/环境光 + 3x3 PCF 阴影）输出 HDR
// 4) 合成 pass（Reinhard/ACES + 暗角）输出到默认帧缓冲
class DeferredRenderer {
public:
    DeferredRenderer();
    ~DeferredRenderer();
    DeferredRenderer(const DeferredRenderer &) = delete;
    DeferredRenderer &operator=(const DeferredRenderer &) = delete;

    bool init(rhi::Device &device, u32 width, u32 height, u32 shadow_size = 512);
    void shutdown(rhi::Device &device);
    bool resize(rhi::Device &device, u32 width, u32 height);
    void set_cube_binding(const DeferredCubeBinding &binding) { cube_binding_ = binding; }
    bool has_cube_binding() const { return cube_binding_.enabled(); }

    // 完整链路；win_w/win_h 为默认帧缓冲尺寸（0 表示沿用 width/height）；
    // instances 传入 Scene::build_instance_batches 结果则阴影与 G-buffer 同时绘制实例组
    bool render(rhi::Device &device, const scene::Scene &scene, const world::Frustum &frustum,
                const vec3 &eye, const mat4 &view, const mat4 &proj, u32 win_w, u32 win_h,
                const DeferredConfig &cfg, DeferredStats *stats = nullptr,
                const std::vector<scene::InstanceBatch> *instances = nullptr);

    // 分阶段接口（供 verify 单独检查中间结果）
    bool render_shadow(rhi::Device &device, const scene::Scene &scene, const DeferredConfig &cfg,
                       DeferredStats *stats = nullptr,
                       const std::vector<scene::InstanceBatch> *instances = nullptr);
    bool render_gbuffer(rhi::Device &device, const scene::Scene &scene,
                        const world::Frustum &frustum, const vec3 &eye, const mat4 &view,
                        const mat4 &proj, const DeferredConfig &cfg,
                        DeferredStats *stats = nullptr,
                        const std::vector<scene::InstanceBatch> *instances = nullptr);
    bool render_lighting(rhi::Device &device, const scene::Scene &scene,
                         const DeferredConfig &cfg, DeferredStats *stats = nullptr);
    bool render_composite(rhi::Device &device, u32 win_w, u32 win_h, const DeferredConfig &cfg);

    rhi::FramebufferHandle gbuffer_framebuffer() const { return gbuffer_fbo_; }
    rhi::TextureHandle gbuffer_albedo() const { return gbuffer_albedo_; }
    rhi::TextureHandle gbuffer_normal() const { return gbuffer_normal_; }
    rhi::TextureHandle gbuffer_aux() const { return gbuffer_aux_; }
    rhi::TextureHandle gbuffer_depth() const { return gbuffer_depth_; }
    rhi::FramebufferHandle shadow_framebuffer() const { return shadow_fbo_; }
    rhi::TextureHandle shadow_texture() const { return shadow_tex_; }
    rhi::FramebufferHandle hdr_framebuffer() const { return hdr_fbo_; }
    rhi::TextureHandle hdr_color() const { return hdr_color_; }
    u32 width() const { return width_; }
    u32 height() const { return height_; }
    u32 shadow_size() const { return shadow_size_; }
    bool initialized() const { return initialized_; }

private:
    bool create_targets(rhi::Device &device);
    void destroy_targets(rhi::Device &device);
    void compute_light_matrix(const scene::Scene &scene, const DeferredConfig &cfg);

    rhi::FramebufferHandle gbuffer_fbo_ = kInvalidHandle;
    rhi::TextureHandle gbuffer_albedo_ = kInvalidHandle;
    rhi::TextureHandle gbuffer_normal_ = kInvalidHandle;
    rhi::TextureHandle gbuffer_aux_ = kInvalidHandle;
    rhi::TextureHandle gbuffer_depth_ = kInvalidHandle;

    rhi::FramebufferHandle shadow_fbo_ = kInvalidHandle;
    rhi::TextureHandle shadow_tex_ = kInvalidHandle;

    rhi::FramebufferHandle hdr_fbo_ = kInvalidHandle;
    rhi::TextureHandle hdr_color_ = kInvalidHandle;

    rhi::PipelineHandle shadow_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle gbuffer_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle lighting_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle composite_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle cube_shadow_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle cube_gbuffer_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle shadow_instanced_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle gbuffer_instanced_pipeline_ = kInvalidHandle;
    rhi::BufferHandle fullscreen_vbo_ = kInvalidHandle;
    rhi::BufferHandle instance_vbo_ = kInvalidHandle;
    DeferredCubeBinding cube_binding_;

    mat4 light_view_proj_{};
    mat4 inv_view_proj_{};
    u32 width_ = 0;
    u32 height_ = 0;
    u32 shadow_size_ = 0;
    bool initialized_ = false;
};

}  // namespace octa::render
