#pragma once

#include "particle/particle.h"
#include "rhi/rhi.h"

namespace octa::particle {

// 渲染混合模式：与 RHI BlendMode 一一对应；Premultiplied/Multiply 由着色器输出预乘颜色。
enum class ParticleBlendMode : u8 { Alpha, Additive, Premultiplied, Multiply };

// 粒子渲染参数：view_proj 为列主序 4x4；相机 right/up 定义 billboard 朝向。
struct ParticleRenderParams {
    const f32 *view_proj = nullptr;
    vec3 camera_right{1.0f, 0.0f, 0.0f};
    vec3 camera_up{0.0f, 1.0f, 0.0f};
    rhi::TextureHandle texture = kInvalidHandle;
    bool use_texture = false;
    bool soft_circle = true;
    f32 softness = 0.55f;  // [0,1]，越大边缘越柔
    f32 intensity = 1.0f;  // 亮度倍率
    ParticleBlendMode blend = ParticleBlendMode::Alpha;

    // 点精灵路径（gl_PointSize；draw_instanced(Points, 1, count)）：需提供 view/projection/viewport_height
    bool point_sprites = false;
    const mat4 *view = nullptr;
    const mat4 *projection = nullptr;
    u32 viewport_height = 0;

    // 可选方向光受光：球面伪法线（相机基）与光方向做 N·L，乘 ambient + light_color*N·L。
    bool lit = false;
    vec3 light_dir{0.35f, 0.65f, 0.65f};  // 世界空间，指向光源方向
    vec3 light_color{1.0f, 1.0f, 1.0f};
    vec3 ambient{0.25f, 0.25f, 0.25f};

    // 可选阴影：shadow_depth 为深度值 [0,1] 的可采样纹理（如 Depth24），与 light_view_proj
    // 同时提供时启用；阴影区域颜色乘 (1 - shadow_strength)。
    rhi::TextureHandle shadow_depth = kInvalidHandle;
    const f32 *light_view_proj = nullptr;  // 列主序 4x4
    f32 shadow_bias = 0.002f;
    f32 shadow_strength = 0.6f;            // [0,1]
};

struct ParticleRenderStats {
    u32 submitted = 0;
    u32 drawn = 0;
    u32 draw_calls = 0;
    bool custom_draw = false;
};

// 可覆盖渲染回调：在 ParticleRenderer::render 调用期内生效。
struct ParticleRenderHooks {
    // 绘制前回调（如绑定目标/设置状态）；返回 false 中止本次绘制。
    bool (*pre_render)(void *ctx, rhi::Device &device, const ParticleRenderParams &params) = nullptr;
    // 非空时完全接管绘制（不执行内建实例化绘制）；返回 false 视为失败。
    bool (*render_instances)(void *ctx, rhi::Device &device, const ParticleInstance *instances,
                             u32 count, const ParticleRenderParams &params) = nullptr;
    // 绘制后回调；pre_render 通过后即使绘制失败也会调用。
    void (*post_render)(void *ctx, rhi::Device &device, const ParticleRenderParams &params) = nullptr;
    void *ctx = nullptr;
};

// RHI 实例化 billboard 渲染后端：实例流为 ParticleInstance（36 字节，divisor=1），
// 以相机 right/up 展开四边形；深度测试、不写深度，按 ParticleBlendMode 预建 4 条管线。
// 建议在 Device 关闭前调用 shutdown 释放资源；未 shutdown 时 Device 关闭会统一回收。
class ParticleRenderer {
public:
    ParticleRenderer() = default;
    ~ParticleRenderer() = default;
    ParticleRenderer(const ParticleRenderer &) = delete;
    ParticleRenderer &operator=(const ParticleRenderer &) = delete;

    bool init(rhi::Device &device, u32 max_instances = 8192);
    void shutdown(rhi::Device &device);
    bool initialized() const { return initialized_; }
    u32 capacity() const { return capacity_; }

    // count==0 时不做绘制并返回 true；参数非法/超容量/未初始化返回 false。
    bool render(rhi::Device &device, const ParticleInstance *instances, u32 count,
                const ParticleRenderParams &params, ParticleRenderStats *stats = nullptr,
                const ParticleRenderHooks *hooks = nullptr);

private:
    rhi::PipelineHandle pipeline_[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                        kInvalidHandle};
    rhi::PipelineHandle point_pipeline_[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                              kInvalidHandle};
    rhi::BufferHandle quad_vbo_ = kInvalidHandle;
    rhi::BufferHandle instance_vbo_ = kInvalidHandle;
    f32 max_point_size_ = 1.0f;
    u32 capacity_ = 0;
    bool initialized_ = false;
};

}  // namespace octa::particle
