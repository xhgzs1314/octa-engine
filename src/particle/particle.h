#pragma once

#include "core/math.h"
#include "core/types.h"

#include <vector>

namespace octa::particle {

// 纯 CPU 粒子原语：固定容量代际粒子池、发射器、力场/固定子步模拟、
// 排序/剔除与 billboard 实例数据构建。不持有 GPU/窗口资源，
// 渲染接入见 particle/particle_renderer.h；所有策略点以可覆盖回调暴露。

struct Color4 {
    f32 r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;

    static Color4 lerp(const Color4 &a, const Color4 &b, f32 t)
    {
        return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
    }
};

struct Particle {
    vec3 pos{};
    vec3 vel{};
    f32 age = 0.0f;
    f32 life = 1.0f;
    f32 size_start = 1.0f;   // 世界空间全宽
    f32 size_end = 1.0f;
    Color4 color_start{};
    Color4 color_end{};
    f32 rotation = 0.0f;     // 弧度
    f32 spin = 0.0f;         // 弧度/秒
    f32 drag = 0.0f;         // 线性阻尼系数（1/s，指数衰减）
    f32 gravity_scale = 1.0f;
    u32 user_flags = 0;
};

// 参数合法性：寿命 > 0、age >= 0、尺寸 >= 0、阻尼 >= 0 且所有浮点有限。
bool particle_params_valid(const Particle &p);

struct ParticleHandle {
    u32 index = 0xFFFFFFFFu;
    u32 generation = 0;
    bool valid() const { return index != 0xFFFFFFFFu && generation != 0; }
    bool operator==(const ParticleHandle &o) const
    {
        return index == o.index && generation == o.generation;
    }
    bool operator!=(const ParticleHandle &o) const { return !(*this == o); }
};

// 固定容量粒子池：槽位带代际，释放后句柄失效，旧句柄不可再访问新粒子。
class ParticlePool {
public:
    explicit ParticlePool(u32 capacity = 1024);
    ParticlePool(const ParticlePool &) = delete;
    ParticlePool &operator=(const ParticlePool &) = delete;

    // 参数非法返回无效句柄并计入 rejected；池满返回无效句柄并计入 dropped。
    ParticleHandle spawn(const Particle &p);
    bool destroy(ParticleHandle h);
    Particle *get(ParticleHandle h);
    const Particle *get(ParticleHandle h) const;
    bool alive(ParticleHandle h) const;

    u32 count() const { return alive_count_; }
    u32 capacity() const { return static_cast<u32>(slots_.size()); }
    u32 reserved_slots() const { return reserved_; }
    u32 dropped_total() const { return dropped_total_; }
    u32 rejected_total() const { return rejected_total_; }
    void clear();

    // 遍历存活粒子；回调可修改粒子或 destroy 当前句柄（槽位数组不重排）。
    template <typename Fn>
    void for_each(Fn &&fn)
    {
        for (u32 i = 0; i < static_cast<u32>(slots_.size()); ++i) {
            Slot &s = slots_[i];
            if (s.alive) fn(s.p, ParticleHandle{i, s.generation});
        }
    }
    template <typename Fn>
    void for_each(Fn &&fn) const
    {
        for (u32 i = 0; i < static_cast<u32>(slots_.size()); ++i) {
            const Slot &s = slots_[i];
            if (s.alive) fn(s.p, ParticleHandle{i, s.generation});
        }
    }

private:
    struct Slot {
        Particle p{};
        u32 generation = 1;
        bool alive = false;
    };
    std::vector<Slot> slots_;
    std::vector<u32> free_;
    u32 reserved_ = 0;
    u32 alive_count_ = 0;
    u32 dropped_total_ = 0;
    u32 rejected_total_ = 0;
};

enum class EmitterShape : u8 {
    Point,        // 固定在 position
    Sphere,       // position 为中心、radius 半径的实心球（体积均匀）
    SphereShell,  // radius 半径球面
    Hemisphere,   // 以 direction 为轴的上半球面（radius 半径）
    Box,          // position 为中心、box_extent 为半尺寸的盒内均匀
    Cone,         // 顶点 position、沿 direction 高 height、半角 cone_angle 的实心锥
    Disc,         // 垂直 direction 的圆盘（inner_radius..radius，面积均匀）
    Ring,         // 垂直 direction 的圆环（inner_radius..radius，面积均匀）
    Line,         // 从 position 沿 direction 长 height 的线段
};

struct EmitterParams {
    EmitterShape shape = EmitterShape::Point;
    vec3 position{};
    vec3 direction{0.0f, 1.0f, 0.0f};
    vec3 box_extent{1.0f, 1.0f, 1.0f};
    f32 radius = 0.5f;
    f32 inner_radius = 0.0f;
    f32 height = 1.0f;
    f32 cone_angle = 0.5f;     // 弧度，[0, pi/2]
    f32 rate = 0.0f;           // 每秒发射数
    u32 burst_count = 0;       // 单次爆发数量（首次 emit_step 立即触发）
    f32 burst_interval = 0.0f; // >0 时按该周期重复爆发
    f32 speed_min = 1.0f;
    f32 speed_max = 1.0f;
    f32 spread = 0.0f;         // 初速方向扩散半角（弧度，围绕 direction）
    f32 life_min = 1.0f;
    f32 life_max = 1.0f;
    f32 size_start = 0.2f;
    f32 size_end = 0.2f;
    Color4 color_start{};
    Color4 color_end{};
    f32 rotation_min = 0.0f;
    f32 rotation_max = 0.0f;
    f32 spin_min = 0.0f;
    f32 spin_max = 0.0f;
    f32 drag = 0.0f;
    f32 gravity_scale = 1.0f;
    u32 seed = 0x9E3779B9u;
};

// 池满时保留的挂起发射量上限（防止无界累积）
constexpr f32 kMaxEmitBacklog = 65536.0f;
constexpr u32 kMaxBurstBacklog = 65536u;

struct Emitter {
    EmitterParams params{};
    f32 accumulator = 0.0f;
    f32 burst_timer = 0.0f;
    bool burst_initialized = false;
    u32 emitted_total = 0;
    u32 spawn_rejected_total = 0;
    u32 rng_state = 0x9E3779B9u;
    u32 burst_pending = 0;  // 池满时保留的 burst 挂起数（上限 kMaxBurstBacklog）
};

// 参数合法性：有限、非负速率/半径/尺寸/速度区间、life_min>0、cone_angle 在 [0, pi/2]。
bool emitter_params_valid(const EmitterParams &p);

// 重置累积器/爆发状态/随机序列（保留 params，重置统计）。
void init_emitter(Emitter &e, const EmitterParams &p);
void reset_emitter(Emitter &e);

struct SimulationParams {
    vec3 gravity{0.0f, -9.81f, 0.0f};
    f32 global_drag = 0.0f;    // 全局阻尼（1/s）
    f32 fixed_dt = 1.0f / 120.0f;
    u32 max_substeps = 8;      // 单次 step_simulation 最多子步数（超出时间丢弃）
    f32 max_speed = 0.0f;      // >0 时限制速度上限
    bool kill_expired = true;
};

enum class ForceFieldType : u8 { Directional, Radial, Vortex };

struct ForceField {
    ForceFieldType type = ForceFieldType::Directional;
    vec3 origin{};            // Radial/Vortex 中心；Directional 的区域中心（radius>0 时）
    vec3 vector{};            // Directional 加速度
    f32 strength = 0.0f;      // Radial: + 排斥 / - 吸引；Vortex: 切向强度
    f32 radius = 0.0f;        // 影响半径；<=0 表示无区域限制
    vec3 axis{0.0f, 1.0f, 0.0f};  // Vortex 旋转轴
    f32 falloff = 0.0f;       // 0=区域内常数；>0=(1-d/r)^falloff
};

// 全部策略可覆盖：返回 true 表示接管/覆盖默认行为；为 nullptr 使用默认原语。
struct ParticleHooks {
    // 随机数覆盖：返回 [0,1)；为空时使用 Emitter 内部确定性 PRNG。
    f32 (*rand01)(void *ctx) = nullptr;
    // 发射接管：返回 true 表示本次发射已由钩子处理，out_count 为实际发射数。
    bool (*emit)(void *ctx, Emitter &e, ParticlePool &pool, f32 dt, u32 &out_count) = nullptr;
    // 单粒子生成后回调：返回 false 拒绝该粒子（不加入池）。
    bool (*on_spawn)(void *ctx, Particle &p, const EmitterParams &params) = nullptr;
    // 受力覆盖：io_accel 为默认加速度；返回 true 时以其写入值为最终加速度。
    bool (*on_force)(void *ctx, Particle &p, vec3 &io_accel, f32 dt,
                     const SimulationParams &params) = nullptr;
    // 碰撞注入：next_pos 为待提交位置；返回 true 表示发生碰撞（由钩子改写 next_pos/p.vel，
    // out_normal 写碰撞法线）。
    bool (*collide)(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt) = nullptr;
    // 寿命到期：返回 true 默认回收；返回 false 保留（钩子可重置 age/life 复活）。
    bool (*on_death)(void *ctx, Particle &p) = nullptr;
    // 构建实例时过滤：返回 false 跳过该粒子（计入 culled_hook）。
    bool (*render_visible)(void *ctx, const Particle &p) = nullptr;
    void *ctx = nullptr;
};

// 推进发射器：按固定 dt 累积速率与爆发；返回成功加入池的粒子数。
u32 emit_step(Emitter &e, ParticlePool &pool, f32 dt, const ParticleHooks *hooks = nullptr);

// 计算单个力场在 pos 处产生的加速度（非法/空参数返回零向量）。
vec3 evaluate_force_field(const ForceField &f, const vec3 &pos);

// 固定子步推进模拟（子步长度 <= fixed_dt，最多 max_substeps 步）；返回实际子步数。
u32 step_simulation(ParticlePool &pool, const SimulationParams &params,
                    const ForceField *fields, u32 field_count, f32 dt,
                    const ParticleHooks *hooks = nullptr);

// 内置 y 高度平面碰撞：法线 (0,1,0)，friction 为切向速度损失比例 [0,1]。
struct PlaneCollision {
    f32 height = 0.0f;
    f32 restitution = 0.5f;
    f32 friction = 0.0f;
    f32 radius = 0.0f;
};
bool collide_plane_y(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt);

// 球面碰撞：inward=false 时粒子被限制在球外表面（radius+particle_radius），
// inward=true 时限制在球内壁内（radius-particle_radius）；法线指向允许区域。
struct SphereCollision {
    vec3 center{};
    f32 radius = 1.0f;
    f32 restitution = 0.5f;
    f32 friction = 0.0f;
    f32 particle_radius = 0.0f;
    bool inward = false;
};
bool collide_sphere(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt);

// AABB 碰撞：inside=false 时粒子被限制在盒外表面，inside=true 时限制在盒内壁内。
struct BoxCollision {
    Aabb bounds{};
    f32 restitution = 0.5f;
    f32 friction = 0.0f;
    f32 particle_radius = 0.0f;
    bool inside = false;
};
bool collide_box(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt);

// 组合碰撞器：一次回调内依次处理平面、球、盒；数量超过上限的部分忽略。
struct ParticleCollisionSet {
    static constexpr u32 kMaxPlanes = 8;
    static constexpr u32 kMaxSpheres = 8;
    static constexpr u32 kMaxBoxes = 8;
    PlaneCollision planes[kMaxPlanes]{};
    u32 plane_count = 0;
    SphereCollision spheres[kMaxSpheres]{};
    u32 sphere_count = 0;
    BoxCollision boxes[kMaxBoxes]{};
    u32 box_count = 0;
};
bool collide_colliders(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt);

// 实例化 billboard 数据（36 字节）。
struct ParticleInstance {
    f32 x, y, z;
    f32 size;      // 世界空间全宽
    f32 rotation;  // 弧度
    f32 r, g, b, a;
};
static_assert(sizeof(ParticleInstance) == 36, "ParticleInstance layout");

enum class ParticleSortMode : u8 { None, BackToFront, FrontToBack, ByAge };

struct ParticleRenderOptions {
    vec3 eye{};
    const mat4 *view_proj = nullptr;  // 非空且有效时开启视锥球体剔除
    f32 max_distance = 0.0f;          // >0 时剔除中心距超过该值的粒子
    ParticleSortMode sort = ParticleSortMode::BackToFront;
    u32 max_instances = 0;            // 0 不限制
    f32 size_scale = 1.0f;
};

struct ParticleBuildStats {
    u32 alive = 0;
    u32 emitted = 0;
    u32 culled_frustum = 0;
    u32 culled_distance = 0;
    u32 culled_hook = 0;
    u32 culled_invisible = 0;
    u32 truncated = 0;
};

// 构建 billboard 实例：按寿命进度插值尺寸/颜色，执行钩子/距离/视锥剔除与稳定排序。
// out 会先被清空；返回 out.size()。
u32 build_particle_instances(const ParticlePool &pool, const ParticleRenderOptions &opt,
                             std::vector<ParticleInstance> &out,
                             ParticleBuildStats *stats = nullptr,
                             const ParticleHooks *hooks = nullptr);

}  // namespace octa::particle
