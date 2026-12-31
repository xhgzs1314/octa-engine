#include "gameplay/ai.h"
#include "gameplay/gameplay.h"
#include "gameplay/nav.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace octa;
using namespace octa::gameplay;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(cond)) {                                                                   \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #cond);                        \
        }                                                                                \
    } while (0)

struct WallCtx {
    f32 wall_x = 1e30f;
    bool allow_step = false;
    bool block_move = false;
};

static f32 ray_wall(void *ctx, const vec3 &o, const vec3 &d, f32 t_max)
{
    const auto *c = static_cast<WallCtx *>(ctx);
    if (d.x <= 1e-6f) return t_max;
    const f32 t = (c->wall_x - o.x) / d.x;
    return (t >= 0.0f && t <= t_max) ? t : t_max;
}

static bool resolve_wall(void *ctx, const vec3 &from, vec3 &delta, vec3 &out_normal)
{
    const auto *c = static_cast<WallCtx *>(ctx);
    (void)from;
    if (!c->block_move) return false;
    if (delta.x > 0.0f) {
        delta.x = 0.0f;
        out_normal = {-1.0f, 0.0f, 0.0f};
        return true;
    }
    return false;
}

static bool can_occupy_step(void *ctx, const vec3 &foot, f32 radius, f32 height)
{
    const auto *c = static_cast<WallCtx *>(ctx);
    (void)radius;
    (void)height;
    return c->allow_step && foot.z >= 0.4f;
}

static f32 half_rand(void *) { return 0.5f; }

static Combatant make_actor(const vec3 &pos, Team team = Team::None)
{
    Combatant c;
    c.pos = pos;
    c.team = team;
    return c;
}

static WeaponSpec make_spec(FireMode mode, f32 damage, f32 speed = 0.0f)
{
    WeaponSpec s;
    s.mode = mode;
    s.damage = damage;
    s.speed = speed;
    s.cooldown = 0.0f;
    s.spread = 0.0f;
    s.range = 200.0f;
    s.projectile_ttl = 3.0f;
    return s;
}

static bool has_event(const GameplayWorld &w, GameEvent::Type type)
{
    for (const GameEvent &e : w.events()) if (e.type == type) return true;
    return false;
}

int main()
{
    std::printf("[gameplay-test] M10 primitives + override hooks\n");

    // 1. 武器表 / 战斗单位句柄与代际
    {
        GameplayWorld w;
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 10.0f));
        CHECK(gun != kInvalidHandle);
        CHECK(w.weapon_count() == 1);
        CHECK(w.weapon(gun) != nullptr);
        CHECK(w.weapon(99) == nullptr);
        const u32 a = w.add_actor(make_actor({0, 0, 0}));
        CHECK(a != kInvalidHandle && w.actor(a) != nullptr);
        CHECK(w.actor_count() == 1);
        CHECK(w.remove_actor(a));
        CHECK(w.actor(a) == nullptr && !w.remove_actor(a));
        const u32 b = w.add_actor(make_actor({1, 0, 0}));
        CHECK(b != a && w.actor(b) != nullptr);
        CHECK(w.actor(0) == nullptr && w.actor(0xFFFFFFFFu) == nullptr);
        for (u32 i = 1; i < kMaxWeapons; ++i) CHECK(w.add_weapon(make_spec(FireMode::Hitscan, 1)) != kInvalidHandle);
        CHECK(w.add_weapon(make_spec(FireMode::Hitscan, 1)) == kInvalidHandle);
    }

    // 2. Hitscan 圆柱命中 / 多射线聚合 / 护甲吸收
    {
        GameplayWorld w;
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 20.0f));
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 target = w.add_actor(make_actor({10, 0, 0}, Team::B));
        w.actor(shooter)->weapon = gun;
        CHECK(w.fire(shooter, gun, {1, 0, 0}));
        CHECK(std::fabs(w.actor(target)->health - 80.0f) < 1e-4f);
        CHECK(has_event(w, GameEvent::Type::Hit) && has_event(w, GameEvent::Type::Damage));
        CHECK(!w.fire(shooter, kInvalidHandle, {1, 0, 0}));
    }
    {
        GameplayWorld w;
        GameplayHooks h;
        h.rand01 = half_rand;
        w.set_hooks(h);
        WeaponSpec s = make_spec(FireMode::Hitscan, 5.0f);
        s.rays = 4;
        const u32 gun = w.add_weapon(s);
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        const u32 target = w.add_actor(make_actor({10, 0, 0}));
        w.fire(shooter, gun, {1, 0, 0});
        CHECK(std::fabs(w.actor(target)->health - 80.0f) < 1e-4f);
    }
    {
        GameplayWorld w;
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 20.0f));
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        const u32 target = w.add_actor(make_actor({10, 0, 0}));
        w.actor(target)->armor = 20.0f;
        w.actor(target)->armor_ratio = 0.5f;
        w.fire(shooter, gun, {1, 0, 0});
        CHECK(std::fabs(w.actor(target)->health - 90.0f) < 1e-4f);
        CHECK(std::fabs(w.actor(target)->armor - 10.0f) < 1e-4f);
    }

    // 3. 冷却 / 弹夹 / 装填 / 同队过滤
    {
        GameplayWorld w;
        WeaponSpec s = make_spec(FireMode::Hitscan, 5.0f);
        s.cooldown = 0.5f;
        s.magazine = 1;
        s.reload_time = 0.2f;
        const u32 gun = w.add_weapon(s);
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 ally = w.add_actor(make_actor({10, 0, 0}, Team::A));
        w.actor(shooter)->ammo = 1;
        CHECK(w.fire(shooter, gun, {1, 0, 0}));
        CHECK(w.actor(ally)->health == 100.0f);  // 同队不伤
        CHECK(!w.fire(shooter, gun, {1, 0, 0})); // 冷却中
        w.update(0.25f);
        w.update(0.25f);  // update 有 0.25s 单步上限，两次推进 0.5s
        CHECK(!w.fire(shooter, gun, {1, 0, 0})); // 弹夹空
        w.actor(shooter)->reload = 0.2f;
        w.update(0.2f);
        CHECK(w.actor(shooter)->ammo == 1);
        CHECK(w.fire(shooter, gun, {1, 0, 0}));
    }

    // 4. 覆盖改写：trace_actor / on_fire / on_damage / on_kill / rand01
    {
        GameplayWorld w;
        GameplayHooks h;
        h.trace_actor = [](void *, const GameplayWorld &, u32, const Ray &, f32, f32 &t_out) {
            t_out = 9.0f;
            return 777u;
        };
        w.set_hooks(h);
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 10.0f));
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        CHECK(w.fire(shooter, gun, {1, 0, 0}));  // 钩子接管目标，不存在的 777 不崩溃
        bool hit_event = false;
        for (const GameEvent &e : w.events()) if (e.type == GameEvent::Type::Hit) hit_event = true;
        CHECK(hit_event);
    }
    {
        GameplayWorld w;
        struct Ctx { bool fire_called = false; bool kill_called = false; bool respawn_called = false; } ctx;
        GameplayHooks h;
        h.ctx = &ctx;
        h.on_fire = [](void *c, GameplayWorld &, u32, u32, const vec3 &, const vec3 &) {
            static_cast<Ctx *>(c)->fire_called = true;
            return true;  // 完全接管发射，默认弹道不执行
        };
        w.set_hooks(h);
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 10.0f));
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        const u32 target = w.add_actor(make_actor({10, 0, 0}));
        w.fire(shooter, gun, {1, 0, 0});
        CHECK(ctx.fire_called && w.actor(target)->health == 100.0f && w.projectile_count() == 0);

        GameplayWorld w2;
        GameplayHooks h2;
        h2.ctx = &ctx;
        h2.on_damage = [](void *, GameplayWorld &, u32, u32, f32, const vec3 &) {
            return 999.0f;
        };
        h2.on_kill = [](void *c, GameplayWorld &, u32, u32, u32) {
            static_cast<Ctx *>(c)->kill_called = true;
        };
        h2.on_respawn = [](void *c, GameplayWorld &, u32) {
            static_cast<Ctx *>(c)->respawn_called = true;
        };
        w2.set_hooks(h2);
        const u32 gun2 = w2.add_weapon(make_spec(FireMode::Hitscan, 10.0f));
        const u32 s2 = w2.add_actor(make_actor({0, 0, 0}));
        const u32 t2 = w2.add_actor(make_actor({10, 0, 0}));
        w2.fire(s2, gun2, {1, 0, 0});
        CHECK(ctx.kill_called && !w2.actor(t2)->alive);
        CHECK(w2.respawn(t2) && ctx.respawn_called);
    }

    // 5. 投射物扫掠 / 爆炸衰减与自伤 / 弹跳 / 重生防误伤
    {
        GameplayWorld w;
        const u32 gun = w.add_weapon(make_spec(FireMode::Projectile, 25.0f, 40.0f));
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        const u32 target = w.add_actor(make_actor({10, 0, 0}));
        w.fire(shooter, gun, {1, 0, 0});
        CHECK(w.projectile_count() == 1);
        w.update(0.5f);
        CHECK(w.projectile_count() == 0);
        CHECK(std::fabs(w.actor(target)->health - 75.0f) < 1e-4f);
    }
    {
        GameplayWorld w;
        WeaponSpec s = make_spec(FireMode::Hitscan, 60.0f);
        s.blast_radius = 6.0f;
        const u32 gun = w.add_weapon(s);
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        const u32 near_t = w.add_actor(make_actor({4, 0, 0}));
        const u32 far_t = w.add_actor(make_actor({8, 0, 0}));
        WallCtx wc; wc.wall_x = 3.0f;
        CollisionProvider col; col.ray_world = ray_wall; col.ctx = &wc;
        w.set_collision(col);
        w.fire(shooter, gun, {1, 0, 0});
        const f32 d_self = 100.0f - w.actor(shooter)->health;
        const f32 d_near = 100.0f - w.actor(near_t)->health;
        const f32 d_far = 100.0f - w.actor(far_t)->health;
        CHECK(d_near > 0.0f && d_far > 0.0f && d_self > 0.0f);
        CHECK(d_near > d_far && d_near > d_self);
        CHECK(has_event(w, GameEvent::Type::Explode));
    }
    {
        GameplayWorld w;
        WeaponSpec s = make_spec(FireMode::Bouncer, 10.0f, 40.0f);
        const u32 gun = w.add_weapon(s);
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}));
        WallCtx wc; wc.wall_x = 10.0f;
        CollisionProvider col; col.ray_world = ray_wall; col.ctx = &wc;
        w.set_collision(col);
        w.fire(shooter, gun, {1, 0, 0});
        w.update(0.3f);
        CHECK(w.projectile_count() == 1);
        CHECK(w.projectiles()[0].vel.x < 0.0f);  // 撞墙后沿法线反射
        CHECK(w.projectiles()[0].pos.x <= 10.0f);
    }

    // 6. 击杀 / 计分 / 重生 / life_sequence 防重生误伤
    {
        GameplayWorld w;
        w.rules().respawn_delay = 0.2f;
        w.rules().team_mode = true;
        w.rules().score_limit = 1;
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 10.0f));
        const u32 a = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 b = w.add_actor(make_actor({10, 0, 0}, Team::B));
        w.actor(a)->weapon = gun;
        CHECK(w.apply_damage(b, a, 200.0f, w.actor(b)->pos) > 0.0f);
        CHECK(!w.actor(b)->alive && w.rules().deaths == 1 && w.rules().kills == 1);
        CHECK(w.rules().score[0] == 1 && w.rules().intermission);
        CHECK(w.apply_damage(b, a, 10.0f, w.actor(b)->pos) == 0.0f);
        w.update(0.25f);
        CHECK(w.actor(b)->alive && w.actor(b)->life_sequence == 1);
        CHECK(std::fabs(w.actor(b)->health - 100.0f) < 1e-4f);

        const u32 proj_gun = w.add_weapon(make_spec(FireMode::Projectile, 30.0f, 40.0f));
        w.fire(a, proj_gun, {1, 0, 0});
        CHECK(w.projectile_count() == 1);
        w.apply_damage(a, b, 200.0f, w.actor(a)->pos);  // 发射者阵亡并重生
        w.update(0.25f);
        CHECK(w.actor(a)->alive && w.actor(a)->life_sequence == 1);
        w.update(0.5f);
        CHECK(w.projectile_count() == 0 && w.actor(b)->health == 100.0f);
    }
    {
        GameplayWorld w;
        struct Ctx { f32 value = 0.0f; bool denied = false; } ctx;
        w.rules().ctx = &ctx;
        w.rules().frag_value = [](void *c, u32, u32) {
            return static_cast<Ctx *>(c)->value;
        };
        w.rules().can_spawn = [](void *c, u32) {
            static_cast<Ctx *>(c)->denied = true;
            return false;
        };
        const u32 a = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 b = w.add_actor(make_actor({10, 0, 0}, Team::B));
        w.rules().team_mode = true;
        ctx.value = 5.0f;
        w.apply_damage(b, a, 200.0f, w.actor(b)->pos);
        CHECK(w.rules().score[0] == 5);  // frag_value 覆盖计分
        CHECK(!w.respawn(b) && ctx.denied);
    }

    // 7. 移动原语：加速/摩擦/跳跃/重力/滑动/台阶/数值稳健
    {
        GameplayWorld w;
        const u32 a = w.add_actor(make_actor({0, 0, 0}));
        Combatant *c = w.actor(a);
        c->intent.forward = 1.0f;
        for (int i = 0; i < 10; ++i) step_movement(*c, c->intent, 0.05f, w.collision());
        CHECK(c->vel.x > 7.0f && c->pos.x > 2.0f);
        c->intent.forward = 0.0f;
        for (int i = 0; i < 10; ++i) step_movement(*c, c->intent, 0.05f, w.collision());
        CHECK(c->vel.x < 0.5f);
    }
    {
        Combatant c = make_actor({0, 0, 0});
        CollisionProvider col{};
        MoveIntent jump{}; jump.jump = true;
        step_movement(c, jump, 0.016f, col);
        CHECK(c.vel.z > 0.0f && !c.grounded);
        for (int i = 0; i < 20; ++i) step_movement(c, MoveIntent{}, 0.05f, col);
        CHECK(std::fabs(c.pos.z) < 1e-5f && c.grounded);
    }
    {
        WallCtx wc; wc.block_move = true;
        CollisionProvider col; col.resolve_move = resolve_wall; col.ctx = &wc;
        Combatant c = make_actor({0, 0, 0});
        MoveIntent im{}; im.forward = 1.0f; im.strafe = 1.0f;
        for (int i = 0; i < 6; ++i) step_movement(c, im, 0.05f, col);
        CHECK(std::fabs(c.vel.x) < 1e-4f && c.vel.y > 1.0f);
        CHECK(std::fabs(c.pos.x) < 1e-4f && c.pos.y > 0.0f);
    }
    {
        WallCtx wc; wc.block_move = true; wc.allow_step = true;
        CollisionProvider col;
        col.resolve_move = resolve_wall;
        col.can_occupy = can_occupy_step;
        col.ctx = &wc;
        Combatant c = make_actor({0, 0, 0});
        MoveIntent im{}; im.forward = 1.0f;
        step_movement(c, im, 0.02f, col);
        CHECK(c.pos.z > 0.3f);
    }
    {
        Combatant c = make_actor({1, 2, 0});
        MovementParams p;
        step_movement(c, MoveIntent{}, std::numeric_limits<f32>::quiet_NaN(), CollisionProvider{}, p);
        CHECK(c.pos.x == 1.0f && c.pos.y == 2.0f);
        step_movement(c, MoveIntent{}, 100.0f, CollisionProvider{}, p);
        CHECK(c.pos.x == 1.0f);  // dt 上限保护
        c.pos.x = std::numeric_limits<f32>::quiet_NaN();
        step_movement(c, MoveIntent{}, 0.05f, CollisionProvider{}, p);
        CHECK(std::isfinite(c.pos.x));
    }

    // 8. 导航原语：A* / 权重 / 软障碍 / 代际戳 / 负例
    {
        WaypointGraph g;
        const u32 n0 = g.add({0, 0, 0});
        const u32 n1 = g.add({10, 0, 0});
        const u32 n2 = g.add({20, 0, 0});
        const u32 n3 = g.add({30, 0, 0});
        const u32 n4 = g.add({10, 10, 0});
        const u32 n5 = g.add({20, 10, 0});
        CHECK(g.link(n0, n1) && g.link(n1, n2) && g.link(n2, n3));
        CHECK(g.link(n0, n4) && g.link(n4, n5) && g.link(n5, n3));
        auto direct = g.find_route(n0, n3);
        CHECK(direct.size() == 4 && direct[0] == n0 && direct[1] == n1 && direct[3] == n3);
        const u32 before = g.search_count();
        CHECK(g.find_route(n0, n3).size() == 4);
        CHECK(g.search_count() == before + 1);
        CHECK(g.find_route(n0, n0).size() == 1);
        CHECK(g.find_route(999, n3).empty());
        CHECK(g.closest({10.2f, 0.1f, 0}) == n1);
        AvoidSet avoid;
        avoid.add(n1);
        auto detour = g.find_route(n0, n3, &avoid);
        CHECK(detour.size() == 4 && detour[1] == n4 && detour[2] == n5);
        CHECK(g.find_route(n0, n3).size() == 4); // 软障碍未修改图
        CHECK(g.unlink(n1, n2));
        CHECK(g.find_route(n0, n3).size() == 4);
    }
    {
        WaypointGraph g;
        const u32 n0 = g.add({0, 0, 0});
        const u32 n1 = g.add({10, 0, 0}, 10.0f);
        const u32 n2 = g.add({20, 0, 0}, 10.0f);
        const u32 n3 = g.add({30, 0, 0});
        const u32 n4 = g.add({10, 10, 0});
        const u32 n5 = g.add({20, 10, 0});
        g.link(n0, n1); g.link(n1, n2); g.link(n2, n3);
        g.link(n0, n4); g.link(n4, n5); g.link(n5, n3);
        auto r = g.find_route(n0, n3);
        CHECK(r.size() == 4 && r[1] == n4 && r[2] == n5); // 高权重主路被避开
    }
    {
        WaypointGraph g;
        const u32 a = g.add({0, 0, 0});
        const u32 b = g.add({10, 0, 0});
        CHECK(g.find_route(a, b).empty()); // 不连通
        g.clear();
        CHECK(g.size() == 0);
    }

    // 9. AI 原语：状态栈 / 感知 / 瞄准 / 意图 / 记忆 / 覆盖
    {
        AiAgent ag;
        CHECK(ag.state() == AiState::Wait);
        ag.push({AiState::Pursue, 42, kInvalidHandle, 0.0f});
        CHECK(ag.state() == AiState::Pursue && ag.stack.size() == 2);
        ag.pop();
        CHECK(ag.state() == AiState::Wait && !ag.stack.empty());
    }
    {
        GameplayWorld w;
        AiBrain brain;
        AiSkill skill;
        const u32 self = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 front = w.add_actor(make_actor({20, 0, 0}, Team::B));
        const u32 side = w.add_actor(make_actor({0, 20, 0}, Team::B));
        const u32 far = w.add_actor(make_actor({100, 0, 0}, Team::B));
        const u32 ally = w.add_actor(make_actor({12, 0, 0}, Team::A));
        w.actor(self)->yaw = 0.0f;
        CHECK(brain.add_agent(self, skill) == self);
        CHECK(brain.add_agent(self) == kInvalidHandle);
        CHECK(brain.can_see(w, self, front));
        CHECK(!brain.can_see(w, self, side));   // FOV 外
        CHECK(!brain.can_see(w, self, far));    // 视距外
        CHECK(!brain.can_see(w, self, ally));   // 同队
        WallCtx wc; wc.wall_x = 10.0f;
        CollisionProvider col; col.ray_world = ray_wall; col.ctx = &wc;
        w.set_collision(col);
        CHECK(!brain.can_see(w, self, front));  // 遮挡
        w.set_collision(CollisionProvider{});
        CHECK(brain.remove_agent(self) && brain.agent_count() == 0);
    }
    {
        GameplayWorld w;
        GameplayHooks h; h.rand01 = half_rand; w.set_hooks(h);
        const u32 gun = w.add_weapon(make_spec(FireMode::Hitscan, 5.0f));
        const u32 self = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 enemy = w.add_actor(make_actor({20, 0, 0}, Team::B));
        w.actor(self)->weapon = gun;
        AiBrain brain;
        AiSkill skill;
        skill.aim_error = 0.12f;
        brain.add_agent(self, skill);
        brain.update(w, 0.016f, nullptr);
        CHECK(brain.agent(self)->state() == AiState::Pursue);
        CHECK(w.actor(self)->intent.firing);
        CHECK(w.actor(self)->intent.forward > 0.0f);
        for (int i = 0; i < 20; ++i) {
            brain.update(w, 0.016f, nullptr);
            step_movement(*w.actor(self), w.actor(self)->intent, 0.016f, w.collision());
            w.update(0.016f);
        }
        CHECK(w.actor(enemy)->health < 100.0f);  // AI 意图驱动真实命中
        w.remove_actor(enemy);
        for (int i = 0; i < 30; ++i) brain.update(w, 0.2f, nullptr);
        CHECK(brain.agent(self)->state() != AiState::Pursue); // 记忆过期回退
    }
    {
        GameplayWorld w;
        AiBrain brain;
        w.add_weapon(make_spec(FireMode::Hitscan, 1.0f));
        w.add_weapon(make_spec(FireMode::Hitscan, 2.0f));
        const u32 self = w.add_actor(make_actor({0, 0, 0}));
        u32 preferred = w.add_actor(make_actor({20, 0, 0}));
        brain.add_agent(self);

        int decide_calls = 0;
        AiHooks h;
        h.ctx = &decide_calls;
        h.decide = [](void *c, AiAgent &ag, GameplayWorld &w, f32) {
            ++*static_cast<int *>(c);
            if (Combatant *b = w.actor(ag.actor_id)) b->intent.forward = 0.42f;
            return true;
        };
        brain.set_hooks(h);
        brain.update(w, 0.016f, nullptr);
        CHECK(decide_calls == 1 && w.actor(self)->intent.forward == 0.42f);

        AiHooks h2;
        h2.ctx = &preferred;
        h2.score_target = [](void *c, const GameplayWorld &, u32, u32 other) {
            return other == *static_cast<u32 *>(c) ? 500.0f : 1.0f;
        };
        h2.pick_weapon = [](void *, const AiAgent &, const GameplayWorld &w) {
            return w.weapon_count();
        };
        brain.set_hooks(h2);
        brain.update(w, 0.016f, nullptr);
        CHECK(brain.agent(self)->target_id == preferred &&
              brain.agent(self)->state() == AiState::Pursue);
        CHECK(w.actor(self)->weapon == 2);  // pick_weapon 覆盖生效
    }
    {
        GameplayWorld w;
        GameplayHooks gh; gh.rand01 = half_rand; w.set_hooks(gh);
        WaypointGraph nav;
        nav.add({0, 0, 0});
        nav.add({10, 0, 0});
        nav.add({0, 10, 0});
        const u32 self = w.add_actor(make_actor({0, 0, 0}));
        AiBrain brain;
        brain.add_agent(self);
        for (int i = 0; i < 5; ++i) brain.update(w, 0.05f, &nav);
        CHECK(brain.agent(self)->state() == AiState::Patrol);
        CHECK(!brain.agent(self)->route.empty() || w.actor(self)->intent.yaw_rate != 0.0f);
    }

    // 10. 收口：导航均匀网格空间索引与线性结果一致性
    {
        WaypointGraph g;
        UniformGridIndex idx(4.0f);
        CHECK(idx.closest(g, {0, 0, 0}, 1e30f) == kInvalidHandle);
        for (u32 i = 0; i < 200; ++i) {
            const f32 x = static_cast<f32>((i * 37) % 97) - 48.0f;
            const f32 y = static_cast<f32>((i * 53) % 89) - 44.0f;
            const f32 z = static_cast<f32>((i * 17) % 11) * 0.5f;
            CHECK(g.add({x, y, z}) != kInvalidHandle);
        }
        idx.rebuild(g);
        CHECK(idx.cell_count() > 1);
        g.set_spatial_index(idx.spatial_index());
        bool all_match = true;
        for (u32 q = 0; q < 40; ++q) {
            const vec3 p{static_cast<f32>((q * 29) % 101) - 50.0f,
                         static_cast<f32>((q * 41) % 83) - 40.0f,
                         static_cast<f32>((q * 13) % 9) * 0.5f};
            const u32 fast = g.closest(p);
            g.clear_spatial_index();
            const u32 linear = g.closest(p);
            g.set_spatial_index(idx.spatial_index());
            if (fast == 0 || linear == 0) { all_match = false; continue; }
            const f32 df = (g.node(fast)->pos - p).length();
            const f32 dl = (g.node(linear)->pos - p).length();
            if (std::fabs(df - dl) > 1e-4f) all_match = false;
        }
        CHECK(all_match);
        CHECK(g.closest({5000, 5000, 5000}, 1.0f) == kInvalidHandle);
        const u32 id0 = g.add({1000, 1000, 0});
        idx.rebuild(g);
        g.set_spatial_index(idx.spatial_index());
        CHECK(g.closest({1000, 1000, 0}, 0.5f) == id0);
        idx.clear();
        CHECK(idx.cell_count() == 0);
    }

    // 11. 收口：内置 CollisionWorld 与战斗/移动/AI 视线集成
    {
        CollisionWorld cw(4.0f);
        CHECK(cw.add_box(Aabb{}) == kInvalidHandle);  // 无效包围盒
        const u32 wall = cw.add_box({{9.0f, -2.0f, 0.0f}, {11.0f, 2.0f, 3.0f}});
        CHECK(wall != kInvalidHandle && cw.box_count() == 1);
        CHECK(std::fabs(cw.ray({0, 0, 1}, {1, 0, 0}, 100.0f) - 9.0f) < 1e-4f);
        CHECK(cw.ray({0, 0, 10}, {1, 0, 0}, 100.0f) == 100.0f);  // 射线从盒上方掠过
        CHECK(!cw.can_occupy({10, 0, 0}, 0.6f, 1.8f));
        CHECK(cw.can_occupy({5, 0, 0}, 0.6f, 1.8f));
        vec3 delta{1.0f, 0, 0};
        vec3 normal{};
        CHECK(cw.resolve({8.0f, 0, 0}, delta, normal));
        CHECK(delta.x < 1.0f && normal.x < -0.5f);
        CHECK(cw.remove_box(wall));
        CHECK(cw.box_count() == 0 && !cw.remove_box(wall));  // 代际失效
        CHECK(cw.ray({0, 0, 1}, {1, 0, 0}, 100.0f) == 100.0f);

        // 大跨度 box 退化为全表扫描路径
        const u32 big = cw.add_box({{-50, -50, -1}, {50, 50, 0}});
        CHECK(big != kInvalidHandle);
        CHECK(std::fabs(cw.ray({0, 0, 5}, {0, 0, -1}, 20.0f) - 5.0f) < 1e-4f);
        cw.clear();
        CHECK(cw.box_count() == 0);
    }
    {
        CollisionWorld cw(4.0f);
        cw.add_box({{9.0f, -3.0f, 0.0f}, {11.0f, 3.0f, 4.0f}});  // 实心墙
        GameplayWorld w;
        w.set_collision(cw.provider());
        WeaponSpec hitscan = make_spec(FireMode::Hitscan, 30.0f);
        const u32 gun = w.add_weapon(hitscan);
        const u32 shooter = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 behind = w.add_actor(make_actor({15, 0, 0}, Team::B));
        w.fire(shooter, gun, {1, 0, 0});
        CHECK(w.actor(behind)->health == 100.0f);  // 墙截断射线

        AiBrain brain;
        AiSkill skill;
        brain.add_agent(shooter, skill);
        CHECK(!brain.can_see(w, shooter, behind));  // 墙遮挡 AI 视线

        WeaponSpec proj = make_spec(FireMode::Projectile, 30.0f, 40.0f);
        const u32 pgun = w.add_weapon(proj);
        w.fire(shooter, pgun, {1, 0, 0});
        w.update(0.5f);
        CHECK(w.projectile_count() == 0 && w.actor(behind)->health == 100.0f);
    }
    {
        CollisionWorld cw(4.0f);
        cw.add_box({{9.0f, -30.0f, 0.0f}, {11.0f, 30.0f, 4.0f}});  // 墙
        GameplayWorld w;
        w.set_collision(cw.provider());
        Combatant c = make_actor({7.0f, 0.0f, 0.0f});
        MoveIntent im{}; im.forward = 1.0f; im.strafe = 1.0f;
        for (int i = 0; i < 20; ++i) step_movement(c, im, 0.05f, w.collision());
        CHECK(c.pos.x <= 8.5f && c.pos.y > 0.5f);  // 被墙挡住并沿 y 滑动
        CHECK(std::fabs(c.vel.x) < 0.5f);
    }
    {
        CollisionWorld cw(4.0f);
        cw.add_box({{-10, -10, -1}, {60, 10, 0}});            // 地面
        cw.add_box({{2.0f, -2.0f, 0.0f}, {40.0f, 2.0f, 0.4f}}); // 一级台阶
        GameplayWorld w;
        w.set_collision(cw.provider());
        Combatant c = make_actor({0.0f, 0.0f, 0.0f});
        MoveIntent im{}; im.forward = 1.0f;
        for (int i = 0; i < 30; ++i) step_movement(c, im, 0.05f, w.collision());
        CHECK(c.pos.x > 2.0f && c.pos.z > 0.3f && c.grounded);  // 真实踏上台阶并稳定站立
    }

    // 12. 收口：AI 群体编队与分离原语
    {
        CHECK(formation_slots(Formation::Ring, 0, 3.0f).empty());
        const auto single = formation_slots(Formation::Wedge, 1, 3.0f);
        CHECK(single.size() == 1 && single[0].x == 0.0f && single[0].y == 0.0f);
        const auto ring = formation_slots(Formation::Ring, 4, 3.0f);
        CHECK(ring.size() == 4 && std::fabs(ring[0].x - 3.0f) < 1e-4f);
        const auto wedge = formation_slots(Formation::Wedge, 5, 3.0f);
        CHECK(wedge.size() == 5 && wedge[1].x < 0.0f && wedge[1].y > 0.0f);
        const auto line = formation_slots(Formation::Line, 3, 2.0f);
        CHECK(line.size() == 3 && line[0].y < 0.0f && line[2].y > 0.0f);
    }
    {
        GameplayWorld w;
        const u32 a = w.add_actor(make_actor({0, 0, 0}, Team::A));
        const u32 b = w.add_actor(make_actor({1, 0, 0}, Team::A));
        const u32 c = w.add_actor(make_actor({20, 0, 0}, Team::A));
        AiSquad squad;
        squad.set_anchor({10, 0, 0});
        CHECK(squad.add_member(a) && squad.add_member(b) && !squad.add_member(a));
        CHECK(squad.member_count() == 2);
        const vec3 unknown_slot = squad.slot_target(999);
        CHECK(unknown_slot.x == squad.anchor().x && unknown_slot.y == squad.anchor().y &&
              unknown_slot.z == squad.anchor().z);
        squad.set_formation(Formation::Line, 2.0f);
        CHECK(std::fabs(squad.slot_target(a).y + 1.0f) < 1e-4f);
        CHECK(std::fabs(squad.slot_target(b).y - 1.0f) < 1e-4f);
        CHECK(squad.separation(w, a, 2.0f).x < -0.1f);  // b 在近处：向 -x 排斥
        CHECK(squad.separation(w, c, 2.0f).length() == 0.0f);
        const MoveIntent im = squad.steer_to(w, a, {30, 0, 0});
        CHECK(im.forward > 0.0f && std::fabs(im.yaw_rate) < 0.3f);

        // 通过 AiHooks::decide 零源码改动接入群体编队
        AiBrain brain;
        AiHooks h;
        h.ctx = &squad;
        h.decide = [](void *ctx, AiAgent &ag, GameplayWorld &w, f32) {
            Combatant *self = w.actor(ag.actor_id);
            if (self) self->intent = static_cast<AiSquad *>(ctx)->steer_to(w, ag.actor_id, {30, 0, 0});
            return true;
        };
        brain.set_hooks(h);
        brain.add_agent(a);
        brain.update(w, 0.016f, nullptr);
        CHECK(w.actor(a)->intent.forward > 0.0f);
        CHECK(squad.remove_member(b) && squad.member_count() == 1);
    }

    std::printf("[gameplay-test] RESULT: %d passed, %d failed\n",
                g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
