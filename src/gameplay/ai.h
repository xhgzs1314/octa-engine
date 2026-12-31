#pragma once

#include "core/types.h"
#include "gameplay/gameplay.h"
#include "gameplay/nav.h"

#include <vector>

namespace octa::gameplay {

enum class AiState : u8 { Wait, Patrol, Pursue, Interest, Defend };

struct AiSkill {
    f32 sight_min = 8.0f;
    f32 sight_max = 64.0f;
    f32 fov_x = 120.0f;   // 度
    f32 fov_y = 90.0f;    // 度
    f32 aim_error = 0.12f; // 弧度容差
    f32 turn_rate = 6.0f;  // rad/s
    f32 memory = 3.0f;     // 失去视线后的追击记忆时长
    f32 attack_range = 48.0f;
    f32 interest_range = 80.0f;
};

struct AiStateFrame {
    AiState state = AiState::Wait;
    u32 target_id = 0;
    u32 target_node = kInvalidHandle;
    f32 timer = 0.0f;
};

struct AiAgent;
struct AiBrain;

// 模式规则注入点：目标评分/选枪/整体决策均可被开发者覆盖。
struct AiHooks {
    f32 (*score_target)(void *ctx, const GameplayWorld &w, u32 self, u32 other) = nullptr;
    u32 (*pick_weapon)(void *ctx, const AiAgent &agent, const GameplayWorld &w) = nullptr;
    bool (*decide)(void *ctx, AiAgent &agent, GameplayWorld &w, f32 dt) = nullptr;
    void *ctx = nullptr;
};

struct AiAgent {
    u32 actor_id = 0;
    AiSkill skill{};
    std::vector<AiStateFrame> stack{AiStateFrame{}};
    u32 target_id = 0;
    f32 memory_timer = 0.0f;
    f32 aim_yaw = 0.0f;
    f32 aim_pitch = 0.0f;
    f32 aim_skew = 0.0f;
    f32 skew_timer = 0.0f;
    f32 think_timer = 0.0f;
    f32 patrol_timer = 0.0f;
    std::vector<u32> route;
    AvoidSet avoid;

    AiState state() const { return stack.empty() ? AiState::Wait : stack.back().state; }
    void push(const AiStateFrame &f);
    void pop();
};

class AiBrain {
public:
    void set_hooks(const AiHooks &h) { hooks_ = h; }
    const AiHooks &hooks() const { return hooks_; }
    u32 add_agent(u32 actor_id, const AiSkill &skill = {});
    bool remove_agent(u32 actor_id);
    AiAgent *agent(u32 actor_id);
    const AiAgent *agent(u32 actor_id) const;
    u32 agent_count() const { return static_cast<u32>(agents_.size()); }
    const std::vector<AiAgent> &agents() const { return agents_; }
    void set_agents(std::vector<AiAgent> list);

    bool can_see(const GameplayWorld &w, u32 self, u32 other) const;
    // 只输出意图到 Combatant::intent；不隐式驱动物理或 World::update。
    void update(GameplayWorld &w, f32 dt, const WaypointGraph *nav = nullptr);

private:
    void decide_agent(GameplayWorld &w, AiAgent &agent, f32 dt, const WaypointGraph *nav);
    u32 best_target(const GameplayWorld &w, const AiAgent &agent) const;
    void aim_at(GameplayWorld &w, AiAgent &agent, const Combatant &self,
                const vec3 &target, f32 dt, MoveIntent &intent);

    std::vector<AiAgent> agents_;
    AiHooks hooks_{};
};

enum class Formation : u8 { Ring, Wedge, Line };

// 生成相对编队锚点的槽位偏移（原语，可直接用于自定义战术层）。
std::vector<vec3> formation_slots(Formation f, u32 count, f32 spacing);

// 群体编队与分离原语：不隐式驱动物理，开发者可在 AiHooks::decide 中覆盖接入。
class AiSquad {
public:
    void set_anchor(const vec3 &anchor) { anchor_ = anchor; }
    const vec3 &anchor() const { return anchor_; }
    bool add_member(u32 actor_id);
    bool remove_member(u32 actor_id);
    u32 member_count() const { return static_cast<u32>(members_.size()); }
    void set_formation(Formation f, f32 spacing);
    Formation formation() const { return formation_; }
    f32 spacing() const { return spacing_; }

    vec3 slot_target(u32 actor_id) const;
    vec3 separation(const GameplayWorld &w, u32 self, f32 radius = 2.0f) const;
    MoveIntent steer_to(const GameplayWorld &w, u32 actor_id, const vec3 &goal) const;

private:
    std::vector<u32> members_;
    vec3 anchor_{};
    Formation formation_ = Formation::Ring;
    f32 spacing_ = 3.0f;
};

}  // namespace octa::gameplay
