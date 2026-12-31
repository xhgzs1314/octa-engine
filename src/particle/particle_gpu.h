#pragma once

#include "particle/particle.h"
#include "particle/particle_renderer.h"
#include "rhi/rhi.h"

namespace octa::particle {

// GPU 粒子状态：5 x vec4 紧凑布局（80 字节），既是 Transform Feedback 模拟的顶点输入/输出，
// 也是点精灵渲染的顶点流（每顶点一个粒子）。
//   a0 = (pos.x, pos.y, pos.z, life)
//   a1 = (vel.x, vel.y, vel.z, age)
//   a2 = (size_start, size_end, rotation, spin)
//   a3 = (r, g, b, a)   颜色；渲染时 alpha 随 age/life 线性衰减到 0
//   a4 = (drag, gravity_scale, user, flags)
struct GpuParticleState {
    f32 x = 0.0f, y = 0.0f, z = 0.0f, life = 1.0f;
    f32 vx = 0.0f, vy = 0.0f, vz = 0.0f, age = 0.0f;
    f32 size_start = 0.2f, size_end = 0.2f, rotation = 0.0f, spin = 0.0f;
    f32 r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    f32 drag = 0.0f, gravity_scale = 1.0f, user = 0.0f, flags = 0.0f;
};
static_assert(sizeof(GpuParticleState) == 80, "GpuParticleState layout");

// 合法性：全部浮点有限；life >= 0、age >= 0、尺寸 >= 0、drag >= 0。
bool gpu_particle_state_valid(const GpuParticleState &s);
// CPU 粒子 → GPU 初始状态（颜色取 color_start，alpha 在 GPU 中随寿命线性衰减）。
GpuParticleState gpu_particle_state_from_particle(const Particle &p);
// GPU 状态 → CPU 粒子（颜色 start=(rgba) end=(rgb,0)；不检查存活）。
bool gpu_particle_state_to_particle(const GpuParticleState &s, Particle &out);

// GPU 模拟参数：与 CPU step_simulation 相同的固定子步拆分，最多 4 个 ForceField。
struct GpuSimParams {
    vec3 gravity{0.0f, -9.81f, 0.0f};
    f32 global_drag = 0.0f;
    f32 fixed_dt = 1.0f / 120.0f;
    u32 max_substeps = 8;
    f32 max_speed = 0.0f;
    ForceField fields[4]{};
    u32 field_count = 0;
};

// 点精灵渲染参数：世界尺寸按投影缩放与视深度换算成像素（clamp 到设备最大点尺寸）。
struct GpuParticleRenderParams {
    const mat4 *view_proj = nullptr;
    const mat4 *view = nullptr;
    const mat4 *projection = nullptr;
    u32 viewport_height = 0;
    rhi::TextureHandle texture = kInvalidHandle;
    bool use_texture = false;
    bool soft_circle = true;
    f32 softness = 0.6f;
    f32 intensity = 1.0f;
    ParticleBlendMode blend = ParticleBlendMode::Alpha;
};

struct GpuParticleSystemStats {
    u32 capacity = 0;
    u32 active = 0;
    u32 sim_passes = 0;
    u32 draw_points = 0;
};

// GPU 粒子系统：双状态缓冲 ping-pong + Transform Feedback 模拟 + 点精灵渲染 + 状态回读。
// 建议在 Device 关闭前调用 shutdown；未释放资源随 Device 关闭统一回收，析构不访问设备。
class GpuParticleSystem {
public:
    GpuParticleSystem() = default;
    ~GpuParticleSystem() = default;
    GpuParticleSystem(const GpuParticleSystem &) = delete;
    GpuParticleSystem &operator=(const GpuParticleSystem &) = delete;

    bool init(rhi::Device &device, u32 max_particles = 4096);
    void shutdown(rhi::Device &device);
    bool initialized() const { return initialized_; }
    u32 capacity() const { return capacity_; }
    u32 active_count() const { return active_; }

    // 覆盖写入 [0, count) 并令 active=count（count==0 仅清空 active）；states 全部需合法。
    bool upload(rhi::Device &device, const GpuParticleState *states, u32 count);
    // 写入指定区间（发射新粒子/替换回收槽位）；active 至少扩展到 start+count。
    bool upload_range(rhi::Device &device, u32 start, const GpuParticleState *states, u32 count);
    // 设置参与模拟/渲染/回读的活跃粒子数（<= capacity）。
    bool set_active_count(u32 count);

    // GPU 固定子步模拟（Transform Feedback ping-pong）；返回执行的 pass 数。
    u32 simulate(rhi::Device &device, const GpuSimParams &params, f32 dt);
    // 回读 GPU 状态（当前有效缓冲的 [start, start+count)）。
    bool readback(rhi::Device &device, GpuParticleState *out, u32 start, u32 count);
    // 回读并把存活粒子（age < life）转换写入 CPU 粒子池；返回成功写入数。
    u32 readback_to_pool(rhi::Device &device, ParticlePool &pool, u32 start, u32 count);

    // 用点精灵渲染当前 GPU 状态（不经过 CPU 实例数据）。
    bool render_points(rhi::Device &device, const GpuParticleRenderParams &params,
                       GpuParticleSystemStats *stats = nullptr);

private:
    rhi::PipelineHandle sim_pipeline_ = kInvalidHandle;
    rhi::PipelineHandle point_pipeline_[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                              kInvalidHandle};
    rhi::BufferHandle state_vbo_[2] = {kInvalidHandle, kInvalidHandle};
    rhi::BufferHandle sim_ubo_ = kInvalidHandle;
    f32 max_point_size_ = 1.0f;
    u32 capacity_ = 0;
    u32 active_ = 0;
    u32 source_ = 0;
    bool initialized_ = false;
};

}  // namespace octa::particle
