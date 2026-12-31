#include "gameplay/ai.h"

#include <algorithm>
#include <cmath>

namespace octa::gameplay {

namespace {

f32 wrap_angle(f32 a)
{
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

bool same_team(const Combatant &a, const Combatant &b)
{
    return a.team != Team::None && a.team == b.team;
}

}  // namespace

void AiAgent::push(const AiStateFrame &f)
{
    if (stack.size() >= 8) stack.back() = f;
    else stack.push_back(f);
}

void AiAgent::pop()
{
    if (!stack.empty()) stack.pop_back();
    if (stack.empty()) stack.push_back(AiStateFrame{AiState::Wait, 0, kInvalidHandle, 0.0f});
}

u32 AiBrain::add_agent(u32 actor_id, const AiSkill &skill)
{
    if (actor_id == 0) return kInvalidHandle;
    for (const AiAgent &a : agents_) if (a.actor_id == actor_id) return kInvalidHandle;
    AiAgent a;
    a.actor_id = actor_id;
    a.skill = skill;
    a.push(AiStateFrame{AiState::Wait, 0, kInvalidHandle, 0.0f});
    agents_.push_back(a);
    return actor_id;
}

void AiBrain::set_agents(std::vector<AiAgent> list)
{
    agents_ = std::move(list);
}

bool AiBrain::remove_agent(u32 actor_id)
{
    for (auto it = agents_.begin(); it != agents_.end(); ++it) {
        if (it->actor_id == actor_id) {
            agents_.erase(it);
            return true;
        }
    }
    return false;
}

AiAgent *AiBrain::agent(u32 actor_id)
{
    for (AiAgent &a : agents_) if (a.actor_id == actor_id) return &a;
    return nullptr;
}

const AiAgent *AiBrain::agent(u32 actor_id) const
{
    for (const AiAgent &a : agents_) if (a.actor_id == actor_id) return &a;
    return nullptr;
}

bool AiBrain::can_see(const GameplayWorld &w, u32 self, u32 other) const
{
    const Combatant *s = w.actor(self);
    const Combatant *o = w.actor(other);
    if (!s || !o || !s->alive || !o->alive || self == other || same_team(*s, *o)) return false;
    const AiAgent *ag = agent(self);
    const f32 sight_max = ag ? ag->skill.sight_max : 64.0f;
    const f32 sight_min = ag ? ag->skill.sight_min : 8.0f;
    const f32 fov_x = ag ? ag->skill.fov_x : 120.0f;
    const f32 fov_y = ag ? ag->skill.fov_y : 90.0f;

    const vec3 eye = s->pos + vec3{0.0f, 0.0f, s->eye_height};
    const vec3 center = o->pos + vec3{0.0f, 0.0f, o->height * 0.5f};
    const vec3 d = center - eye;
    const f32 dist = d.length();
    if (dist < 1e-6f) return true;
    if (dist > sight_max) return false;
    if (dist >= sight_min) {
        const f32 yaw = std::atan2(d.y, d.x);
        const f32 pitch = std::atan2(d.z, std::hypot(d.x, d.y));
        if (std::fabs(wrap_angle(yaw - s->yaw)) > radians(fov_x) * 0.5f) return false;
        if (std::fabs(pitch - s->pitch) > radians(fov_y) * 0.5f) return false;
    }
    const CollisionProvider &col = w.collision();
    if (col.ray_world) {
        const f32 t = col.ray_world(col.ctx, eye, d / dist, dist);
        if (t >= 0.0f && t < dist - 0.15f) return false;
    }
    return true;
}

u32 AiBrain::best_target(const GameplayWorld &w, const AiAgent &agent) const
{
    u32 best = 0;
    f32 best_score = 0.0f;
    w.each_actor([&](const Combatant &o) {
        if (!o.alive || o.id == agent.actor_id) return;
        if (hooks_.score_target) {
            const f32 sc = hooks_.score_target(hooks_.ctx, w, agent.actor_id, o.id);
            if (sc > best_score) {
                best_score = sc;
                best = o.id;
            }
            return;
        }
        const Combatant *s = w.actor(agent.actor_id);
        if (!s || same_team(*s, o)) return;
        const f32 dist = (o.pos - s->pos).length();
        if (dist > agent.skill.interest_range) return;
        const bool vis = can_see(w, agent.actor_id, o.id);
        const f32 sc = (vis ? 1000.0f : 0.0f) +
                       (1.0f - dist / agent.skill.interest_range) * 100.0f;
        if (sc > best_score) {
            best_score = sc;
            best = o.id;
        }
    });
    return best;
}

void AiBrain::aim_at(GameplayWorld &w, AiAgent &agent, const Combatant &self,
                     const vec3 &target, f32 dt, MoveIntent &intent)
{
    const vec3 eye = self.pos + vec3{0.0f, 0.0f, self.eye_height};
    const vec3 d = target - eye;
    const f32 flat = std::hypot(d.x, d.y);
    const f32 des_yaw = flat > 1e-6f ? std::atan2(d.y, d.x) : self.yaw;
    const f32 des_pitch = std::atan2(d.z, flat);

    agent.skew_timer -= dt;
    if (agent.skew_timer <= 0.0f) {
        agent.skew_timer = 0.35f;
        agent.aim_skew = agent.skill.aim_error * 0.5f * (w.rand01() * 2.0f - 1.0f);
    }
    agent.aim_yaw = des_yaw + agent.aim_skew;
    agent.aim_pitch = des_pitch;

    intent.yaw_rate = clampf(wrap_angle(agent.aim_yaw - self.yaw) * 6.0f,
                             -agent.skill.turn_rate, agent.skill.turn_rate);
    intent.pitch_rate = clampf((agent.aim_pitch - self.pitch) * 6.0f,
                               -agent.skill.turn_rate, agent.skill.turn_rate);
}

void AiBrain::decide_agent(GameplayWorld &w, AiAgent &agent, f32 dt, const WaypointGraph *nav)
{
    Combatant *self = w.actor(agent.actor_id);
    if (!self) return;
    MoveIntent intent{};

    agent.think_timer -= dt;
    if (agent.think_timer <= 0.0f) {
        agent.think_timer = 0.2f;
        const u32 t = best_target(w, agent);
        if (t != 0) {
            const bool vis = can_see(w, agent.actor_id, t);
            agent.target_id = t;
            if (vis) agent.memory_timer = agent.skill.memory;
            else agent.memory_timer = std::max(0.0f, agent.memory_timer - 0.2f);
            if (agent.state() != AiState::Pursue) {
                agent.push(AiStateFrame{AiState::Pursue, t, kInvalidHandle, 0.0f});
            } else {
                agent.stack.back().target_id = t;
            }
        } else {
            agent.memory_timer = std::max(0.0f, agent.memory_timer - 0.2f);
            if (agent.memory_timer <= 0.0f && agent.state() == AiState::Pursue) {
                agent.pop();
                agent.target_id = 0;
            }
            if (agent.memory_timer <= 0.0f && agent.state() == AiState::Wait) {
                agent.push(AiStateFrame{AiState::Patrol, 0, kInvalidHandle, 0.0f});
            }
        }
    }

    const AiState st = agent.state();
    if (st == AiState::Pursue) {
        const Combatant *target = w.actor(agent.target_id);
        if (!target || !target->alive) {
            agent.pop();
            agent.target_id = 0;
        } else {
            aim_at(w, agent, *self, target->pos + vec3{0.0f, 0.0f, target->height * 0.5f}, dt, intent);
            const f32 dist = (target->pos - self->pos).length();
            const bool vis = can_see(w, agent.actor_id, agent.target_id);
            const f32 dyaw = std::fabs(wrap_angle(agent.aim_yaw - self->yaw));
            const f32 dpitch = std::fabs(agent.aim_pitch - self->pitch);
            intent.firing = vis && dist <= agent.skill.attack_range &&
                            dyaw <= agent.skill.aim_error && dpitch <= agent.skill.aim_error;

            if (agent.route.empty() && nav && nav->size() > 0) {
                const u32 start = nav->closest(self->pos);
                const u32 goal = nav->closest(target->pos);
                if (start != kInvalidHandle && goal != kInvalidHandle) {
                    agent.route = nav->find_route(start, goal, &agent.avoid);
                }
            }
            if (!agent.route.empty() && nav) {
                const Waypoint *wp = nav->node(agent.route.front());
                if (wp && (wp->pos - self->pos).length() < 1.5f) {
                    agent.route.erase(agent.route.begin());
                    intent.forward = 1.0f;
                } else {
                    intent.forward = 1.0f;
                }
            } else {
                intent.forward = dist > 6.0f ? 1.0f : 0.0f;
                intent.strafe = dist <= 6.0f ? 0.8f : 0.0f;
            }
            intent.jump = target->pos.z > self->pos.z + 1.0f && self->grounded;
        }
    } else if (st == AiState::Patrol) {
        agent.patrol_timer -= dt;
        if (agent.patrol_timer <= 0.0f || agent.route.empty()) {
            agent.patrol_timer = 3.0f;
            agent.route.clear();
            if (nav && nav->size() > 0) {
                const u32 start = nav->closest(self->pos);
                const u32 goal = 1u + static_cast<u32>(w.rand01() * static_cast<f32>(nav->size()));
                if (start != kInvalidHandle && goal < nav->size()) {
                    agent.route = nav->find_route(start, goal, &agent.avoid);
                }
            }
        }
        if (!agent.route.empty() && nav) {
            const Waypoint *wp = nav->node(agent.route.front());
            if (wp) {
                aim_at(w, agent, *self, wp->pos, dt, intent);
                if ((wp->pos - self->pos).length() < 1.5f) agent.route.erase(agent.route.begin());
                else intent.forward = 1.0f;
            }
        } else {
            intent.yaw_rate = 0.35f;
        }
    } else if (st == AiState::Interest || st == AiState::Defend) {
        const Waypoint *wp = nav ? nav->node(agent.stack.back().target_node) : nullptr;
        if (wp) {
            aim_at(w, agent, *self, wp->pos, dt, intent);
            if ((wp->pos - self->pos).length() > 1.5f) intent.forward = 1.0f;
        }
    } else {
        intent.yaw_rate = 0.2f;
    }

    if (hooks_.pick_weapon) {
        const u32 picked = hooks_.pick_weapon(hooks_.ctx, agent, w);
        if (picked <= w.weapon_count()) self->weapon = picked;
    }
    self->intent = intent;
}

void AiBrain::update(GameplayWorld &w, f32 dt, const WaypointGraph *nav)
{
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    dt = std::min(dt, 0.25f);
    for (AiAgent &ag : agents_) {
        Combatant *c = w.actor(ag.actor_id);
        if (!c || !c->alive) {
            if (c) c->intent = MoveIntent{};
            continue;
        }
        if (hooks_.decide && hooks_.decide(hooks_.ctx, ag, w, dt)) continue;
        decide_agent(w, ag, dt, nav);
    }
}

std::vector<vec3> formation_slots(Formation f, u32 count, f32 spacing)
{
    std::vector<vec3> out;
    if (count == 0) return out;
    const f32 s = std::max(0.1f, spacing);
    out.reserve(count);
    if (f == Formation::Line) {
        for (u32 i = 0; i < count; ++i) {
            out.push_back({0.0f, (static_cast<f32>(i) -
                                  static_cast<f32>(count - 1) * 0.5f) * s, 0.0f});
        }
    } else if (f == Formation::Wedge) {
        out.push_back({});
        for (u32 i = 1; i < count; ++i) {
            const f32 row = static_cast<f32>((i + 1) / 2);
            const f32 side = (i % 2 == 1) ? 1.0f : -1.0f;
            out.push_back({-s * row, side * s * row * 0.6f, 0.0f});
        }
    } else {
        for (u32 i = 0; i < count; ++i) {
            const f32 a = count == 1 ? 0.0f : 2.0f * kPi * static_cast<f32>(i) / static_cast<f32>(count);
            out.push_back({std::cos(a) * s, std::sin(a) * s, 0.0f});
        }
    }
    return out;
}

bool AiSquad::add_member(u32 actor_id)
{
    if (actor_id == 0) return false;
    if (std::find(members_.begin(), members_.end(), actor_id) != members_.end()) return false;
    members_.push_back(actor_id);
    return true;
}

bool AiSquad::remove_member(u32 actor_id)
{
    auto it = std::find(members_.begin(), members_.end(), actor_id);
    if (it == members_.end()) return false;
    members_.erase(it);
    return true;
}

void AiSquad::set_formation(Formation f, f32 spacing)
{
    formation_ = f;
    spacing_ = std::max(0.1f, spacing);
}

vec3 AiSquad::slot_target(u32 actor_id) const
{
    const auto it = std::find(members_.begin(), members_.end(), actor_id);
    if (it == members_.end()) return anchor_;
    const u32 index = static_cast<u32>(it - members_.begin());
    const auto slots = formation_slots(formation_, static_cast<u32>(members_.size()), spacing_);
    return anchor_ + slots[index];
}

vec3 AiSquad::separation(const GameplayWorld &w, u32 self, f32 radius) const
{
    const Combatant *s = w.actor(self);
    if (!s || radius <= 0.0f) return {};
    vec3 acc{};
    for (u32 id : members_) {
        if (id == self) continue;
        const Combatant *o = w.actor(id);
        if (!o || !o->alive) continue;
        vec3 d = s->pos - o->pos;
        d.z = 0.0f;
        const f32 dist = d.length();
        if (dist > 1e-6f && dist < radius) {
            acc += (d / dist) * (1.0f - dist / radius);
        }
    }
    return acc;
}

MoveIntent AiSquad::steer_to(const GameplayWorld &w, u32 actor_id, const vec3 &goal) const
{
    const Combatant *c = w.actor(actor_id);
    MoveIntent intent{};
    if (!c || !c->alive) return intent;
    vec3 d = goal + (slot_target(actor_id) - anchor_) - c->pos;
    d += separation(w, actor_id, spacing_) * spacing_;
    d.z = 0.0f;
    const f32 dist = d.length();
    if (dist > 0.5f) {
        const f32 desired = std::atan2(d.y, d.x);
        intent.yaw_rate = clampf(wrap_angle(desired - c->yaw) * 4.0f, -6.0f, 6.0f);
        intent.forward = clampf(dist / std::max(0.1f, spacing_), 0.0f, 1.0f);
    }
    return intent;
}

}  // namespace octa::gameplay
