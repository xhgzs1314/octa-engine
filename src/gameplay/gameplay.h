#pragma once

#include "core/math.h"
#include "core/types.h"

#include <array>
#include <deque>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace octa::gameplay {

// 坐标约定：z 向上（与 core/math.h 的 ray_cylinder_intersect 及 Cube 一致）。
// 本模块为纯 CPU 原语层：不持有 GPU/资源，不耦合 Scene/Engine/qot；
// 所有策略点以可替换函数钩子暴露，默认实现只是可覆盖的保底策略。

constexpr u32 kMaxActors = 256;
constexpr u32 kMaxWeapons = 64;
constexpr u32 kMaxProjectiles = 512;
constexpr u32 kMaxEvents = 128;
constexpr u32 kMaxSolidBoxes = 4096;

enum class Team : u8 { None = 0, A = 1, B = 2 };
enum class FireMode : u8 { Hitscan, Projectile, Bouncer };

struct WeaponSpec {
    const char *name = "weapon";
    FireMode mode = FireMode::Hitscan;
    f32 damage = 10.0f;
    f32 cooldown = 0.25f;
    f32 spread = 0.0f;       // 弧度尺度
    f32 speed = 0.0f;        // Projectile/Bouncer 初速
    f32 range = 100.0f;
    i32 rays = 1;
    f32 blast_radius = 0.0f; // >0 时命中点触发范围伤害
    f32 knockback = 0.0f;
    f32 projectile_ttl = 3.0f;
    f32 reload_time = 0.0f;
    i32 magazine = 0;        // 0 = 无限弹夹
    f32 self_damage_scale = 0.5f;
};

struct MoveIntent {
    f32 forward = 0.0f;
    f32 strafe = 0.0f;
    f32 yaw_rate = 0.0f;
    f32 pitch_rate = 0.0f;
    bool jump = false;
    bool firing = false;
};

struct MovementParams {
    f32 max_speed = 8.0f;
    f32 air_speed = 0.6f;
    f32 ground_friction = 6.0f;
    f32 air_friction = 0.4f;
    f32 gravity = 20.0f;
    f32 jump_speed = 7.0f;
    f32 step_height = 0.45f;
    f32 slope_limit = 0.5f;
    f32 fixed_step = 0.005f;
    i32 max_substeps = 16;
};

struct Combatant {
    u32 id = 0;
    vec3 pos{};
    vec3 vel{};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    f32 radius = 0.6f;
    f32 height = 1.8f;
    f32 eye_height = 1.6f;
    f32 health = 100.0f;
    f32 max_health = 100.0f;
    f32 armor = 0.0f;
    f32 max_armor = 100.0f;
    f32 armor_ratio = 0.5f;  // 每点伤害由护甲吸收的比例
    bool alive = true;
    bool grounded = true;
    Team team = Team::None;
    u32 weapon = 0;
    i32 ammo = 0;
    f32 cooldown = 0.0f;
    f32 reload = 0.0f;
    f32 respawn_timer = 0.0f;
    u32 life_sequence = 0;
    MoveIntent intent{};
};

struct Projectile {
    u32 owner = 0;
    u32 owner_seq = 0;
    u32 weapon = 0;
    vec3 pos{};
    vec3 vel{};
    f32 damage = 0.0f;
    f32 blast_radius = 0.0f;
    f32 knockback = 0.0f;
    f32 ttl = 0.0f;
    i32 bounces = 0;
    bool active = false;
};

// 世界碰撞由开发者注入；无 provider 时使用 z=0 地面兜底。
struct CollisionProvider {
    // 返回最近几何命中距离 t；无命中返回 t_max。
    f32 (*ray_world)(void *ctx, const vec3 &origin, const vec3 &dir, f32 t_max) = nullptr;
    // 就地修正 delta 为实际位移，out_normal 为碰撞面法线；返回是否发生碰撞。
    bool (*resolve_move)(void *ctx, const vec3 &from, vec3 &delta, vec3 &out_normal) = nullptr;
    // 若提供，用于台阶探测时校验圆柱占用是否合法。
    bool (*can_occupy)(void *ctx, const vec3 &foot, f32 radius, f32 height) = nullptr;
    void *ctx = nullptr;
};

// 内置静态 AABB 碰撞原语（均匀网格广相 + 上限保护），可直接产出 CollisionProvider。
// 大跨度 box 退化为全表扫描以保证稳健；持有者需保证实例生命周期长于注入的 provider。
class CollisionWorld {
public:
    explicit CollisionWorld(f32 cell_size = 8.0f);
    u32 add_box(const Aabb &bounds);
    bool remove_box(u32 id);
    void clear();
    u32 box_count() const { return active_; }
    f32 cell_size() const { return cell_size_; }
    void set_body(f32 radius, f32 height);

    f32 ray(const vec3 &origin, const vec3 &dir, f32 t_max) const;
    bool resolve(const vec3 &from, vec3 &delta, vec3 &out_normal) const;
    bool can_occupy(const vec3 &foot, f32 radius, f32 height) const;
    CollisionProvider provider();

private:
    struct Box {
        Aabb bounds{};
        u32 gen = 1;
        bool used = false;
    };
    using GridKey = std::tuple<i32, i32, i32>;
    static GridKey cell_of(const vec3 &p, f32 s);
    void index_box(u32 id, const Aabb &b);
    void unindex_box(u32 id, const Aabb &b);
    void query(const Aabb &region, std::vector<u32> &out) const;
    Aabb body_aabb(const vec3 &foot, f32 radius, f32 height) const;

    static f32 ray_thunk(void *ctx, const vec3 &o, const vec3 &d, f32 t_max);
    static bool resolve_thunk(void *ctx, const vec3 &from, vec3 &delta, vec3 &out_normal);
    static bool occupy_thunk(void *ctx, const vec3 &foot, f32 radius, f32 height);

    std::array<Box, kMaxSolidBoxes> boxes_{};
    std::map<GridKey, std::vector<u32>> cells_;
    std::vector<u32> oversized_;
    mutable std::vector<u32> visit_mark_;
    mutable u32 visit_stamp_ = 0;
    f32 cell_size_ = 8.0f;
    f32 body_radius_ = 0.6f;
    f32 body_height_ = 1.8f;
    u32 active_ = 0;
};

struct GameEvent {
    enum class Type : u8 { Fire, Hit, Damage, Kill, Explode, Respawn };
    Type type = Type::Fire;
    u32 actor = 0;
    u32 other = 0;
    u32 weapon = 0;
    f32 value = 0.0f;
    vec3 point{};
};

struct GameRules;
class GameplayWorld;

// 全部策略点可覆盖：返回 true 表示由钩子接管（on_fire/decide），
// 其余钩子返回替代值；为 nullptr 时使用默认原语实现。
struct GameplayHooks {
    bool (*on_fire)(void *ctx, GameplayWorld &w, u32 shooter, u32 weapon,
                    const vec3 &origin, const vec3 &dir) = nullptr;
    f32 (*on_damage)(void *ctx, GameplayWorld &w, u32 target, u32 attacker,
                     f32 amount, const vec3 &point) = nullptr;
    void (*on_kill)(void *ctx, GameplayWorld &w, u32 victim, u32 attacker, u32 weapon) = nullptr;
    void (*on_respawn)(void *ctx, GameplayWorld &w, u32 id) = nullptr;
    u32 (*trace_actor)(void *ctx, const GameplayWorld &w, u32 shooter, const Ray &ray,
                       f32 max_dist, f32 &t_out) = nullptr;
    f32 (*rand01)(void *ctx) = nullptr;
    void *ctx = nullptr;
};

struct GameRules {
    bool team_mode = false;
    i32 score_limit = 0;   // 0 表示不限
    f32 respawn_delay = 2.0f;
    i32 score[2] = {0, 0};
    u32 kills = 0;
    u32 deaths = 0;
    bool intermission = false;
    f32 (*frag_value)(void *ctx, u32 victim, u32 attacker) = nullptr;
    bool (*can_spawn)(void *ctx, u32 actor) = nullptr;
    void *ctx = nullptr;
};

// 独立原语：按固定子步推进单个战斗单位；玩家与 AI 共用同一意图结构。
void step_movement(Combatant &c, const MoveIntent &intent, f32 dt,
                   const CollisionProvider &col, const MovementParams &p = {});

class GameplayWorld {
public:
    GameplayWorld();
    GameplayWorld(const GameplayWorld &other);
    GameplayWorld &operator=(const GameplayWorld &other);

    // 武器句柄从 1 起（0 保留给 kInvalidHandle，同时表示未装备）
    u32 add_weapon(const WeaponSpec &spec);
    const WeaponSpec *weapon(u32 id) const;
    u32 weapon_count() const { return static_cast<u32>(weapons_.size()); }
    // 由 World 持有武器名字符串并返回稳定指针（反序列化/动态命名用）
    const char *set_weapon_name(u32 id, std::string name);

    u32 add_actor(const Combatant &c);
    bool restore_actor(const Combatant &c, u32 id); // 按精确句柄恢复（含 slot/gen）
    bool remove_actor(u32 id);
    Combatant *actor(u32 id);
    const Combatant *actor(u32 id) const;
    u32 actor_count() const { return active_actors_; }

    template <typename F>
    void each_actor(F &&fn) const
    {
        for (u32 slot = 0; slot < kMaxActors; ++slot) {
            if (slots_[slot].used) fn(slots_[slot].actor);
        }
    }

    void set_hooks(const GameplayHooks &h) { hooks_ = h; }
    const GameplayHooks &hooks() const { return hooks_; }
    void set_collision(const CollisionProvider &c) { collision_ = c; }
    const CollisionProvider &collision() const { return collision_; }
    GameRules &rules() { return rules_; }
    const GameRules &rules() const { return rules_; }

    bool fire(u32 shooter, u32 weapon, const vec3 &dir);
    f32 apply_damage(u32 target, u32 attacker, f32 amount, const vec3 &point,
                     const vec3 &push_dir = {}, f32 knockback = 0.0f);
    bool respawn(u32 id);
    void update(f32 dt);

    const std::vector<GameEvent> &events() const { return events_; }
    u32 event_count() const { return static_cast<u32>(events_.size()); }
    u32 projectile_count() const;
    const std::vector<Projectile> &projectiles() const { return projectiles_; }
    void set_projectiles(std::vector<Projectile> list);

    f32 rand01();

private:
    struct Slot {
        Combatant actor{};
        u32 gen = 0;
        bool used = false;
    };

    void emit(const GameEvent &e);
    u32 trace_actor(u32 shooter, const Ray &ray, f32 max_dist, f32 &t_out) const;
    void fire_hitscan(u32 shooter, u32 weapon, const WeaponSpec &spec,
                      const vec3 &origin, const vec3 &dir);
    void spawn_projectile(u32 shooter, u32 weapon, const WeaponSpec &spec,
                          const vec3 &origin, const vec3 &dir);
    void explode(const vec3 &point, u32 owner, u32 weapon, const WeaponSpec &spec);
    void explode_params(const vec3 &point, u32 owner, u32 weapon, f32 damage,
                        f32 radius, f32 knockback, f32 self_scale);
    void update_projectiles(f32 dt);
    void update_actors(f32 dt);

    std::array<Slot, kMaxActors> slots_{};
    std::vector<WeaponSpec> weapons_;
    std::deque<std::string> weapon_names_;
    std::vector<Projectile> projectiles_;
    std::vector<GameEvent> events_;
    GameplayHooks hooks_{};
    CollisionProvider collision_{};
    GameRules rules_{};
    u32 active_actors_ = 0;
    u32 rng_state_ = 0x9E3779B9u;
    f32 time_ = 0.0f;
};

}  // namespace octa::gameplay
