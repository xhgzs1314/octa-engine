#include "gameplay/gameplay.h"

#include <algorithm>
#include <cmath>

namespace octa::gameplay {

namespace {

bool finite_vec(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

vec3 yaw_dir(f32 yaw, f32 pitch)
{
    const f32 cp = std::cos(pitch);
    return {cp * std::cos(yaw), cp * std::sin(yaw), std::sin(pitch)};
}

}  // namespace

CollisionWorld::CollisionWorld(f32 cell_size)
    : visit_mark_(kMaxSolidBoxes, 0), cell_size_(std::max(0.25f, cell_size))
{
    for (u32 i = 0; i < kMaxSolidBoxes; ++i) boxes_[i].gen = 1;
}

CollisionWorld::GridKey CollisionWorld::cell_of(const vec3 &p, f32 s)
{
    auto quant = [s](f32 v) -> i32 {
        const f64 q = std::floor(static_cast<f64>(v) / static_cast<f64>(s));
        return static_cast<i32>(std::max(-1000000.0, std::min(1000000.0, q)));
    };
    return GridKey{quant(p.x), quant(p.y), quant(p.z)};
}

void CollisionWorld::set_body(f32 radius, f32 height)
{
    body_radius_ = std::max(0.05f, radius);
    body_height_ = std::max(0.05f, height);
}

void CollisionWorld::index_box(u32 id, const Aabb &b)
{
    const auto lo = cell_of(b.lo, cell_size_);
    const auto hi = cell_of(b.hi, cell_size_);
    const i64 nx = static_cast<i64>(std::get<0>(hi)) - std::get<0>(lo) + 1;
    const i64 ny = static_cast<i64>(std::get<1>(hi)) - std::get<1>(lo) + 1;
    const i64 nz = static_cast<i64>(std::get<2>(hi)) - std::get<2>(lo) + 1;
    if (nx * ny * nz > 512) {
        oversized_.push_back(id);
        return;
    }
    for (i32 x = std::get<0>(lo); x <= std::get<0>(hi); ++x) {
        for (i32 y = std::get<1>(lo); y <= std::get<1>(hi); ++y) {
            for (i32 z = std::get<2>(lo); z <= std::get<2>(hi); ++z) {
                cells_[GridKey{x, y, z}].push_back(id);
            }
        }
    }
}

void CollisionWorld::unindex_box(u32 id, const Aabb &b)
{
    auto it = std::find(oversized_.begin(), oversized_.end(), id);
    if (it != oversized_.end()) {
        oversized_.erase(it);
        return;
    }
    const auto lo = cell_of(b.lo, cell_size_);
    const auto hi = cell_of(b.hi, cell_size_);
    for (i32 x = std::get<0>(lo); x <= std::get<0>(hi); ++x) {
        for (i32 y = std::get<1>(lo); y <= std::get<1>(hi); ++y) {
            for (i32 z = std::get<2>(lo); z <= std::get<2>(hi); ++z) {
                const GridKey key{x, y, z};
                auto cit = cells_.find(key);
                if (cit == cells_.end()) continue;
                auto &vec = cit->second;
                auto bit = std::find(vec.begin(), vec.end(), id);
                if (bit != vec.end()) vec.erase(bit);
                if (vec.empty()) cells_.erase(cit);
            }
        }
    }
}

u32 CollisionWorld::add_box(const Aabb &bounds)
{
    if (!bounds.valid()) return kInvalidHandle;
    for (u32 slot = 0; slot < kMaxSolidBoxes; ++slot) {
        Box &b = boxes_[slot];
        if (b.used) continue;
        const u32 id = (b.gen << 12) | slot;
        b.bounds = bounds;
        b.used = true;
        ++active_;
        index_box(id, bounds);
        return id;
    }
    return kInvalidHandle;
}

bool CollisionWorld::remove_box(u32 id)
{
    const u32 slot = id & 0xFFFu;
    if (slot >= kMaxSolidBoxes) return false;
    Box &b = boxes_[slot];
    if (!b.used || ((b.gen << 12) | slot) != id) return false;
    unindex_box(id, b.bounds);
    b.used = false;
    ++b.gen;
    --active_;
    return true;
}

void CollisionWorld::clear()
{
    boxes_.fill(Box{});
    for (u32 i = 0; i < kMaxSolidBoxes; ++i) boxes_[i].gen = 1;
    cells_.clear();
    oversized_.clear();
    active_ = 0;
}

Aabb CollisionWorld::body_aabb(const vec3 &foot, f32 radius, f32 height) const
{
    return Aabb{{foot.x - radius, foot.y - radius, foot.z},
                {foot.x + radius, foot.y + radius, foot.z + height}};
}

void CollisionWorld::query(const Aabb &region, std::vector<u32> &out) const
{
    out.clear();
    if (visit_stamp_ == 0xFFFFFFFFu) {
        std::fill(visit_mark_.begin(), visit_mark_.end(), 0u);
        visit_stamp_ = 0;
    }
    ++visit_stamp_;
    const auto add = [&](u32 id) {
        const u32 slot = id & 0xFFFu;
        if (visit_mark_[slot] != visit_stamp_) {
            visit_mark_[slot] = visit_stamp_;
            out.push_back(id);
        }
    };
    const auto lo = cell_of(region.lo, cell_size_);
    const auto hi = cell_of(region.hi, cell_size_);
    const i64 nx = static_cast<i64>(std::get<0>(hi)) - std::get<0>(lo) + 1;
    const i64 ny = static_cast<i64>(std::get<1>(hi)) - std::get<1>(lo) + 1;
    const i64 nz = static_cast<i64>(std::get<2>(hi)) - std::get<2>(lo) + 1;
    if (nx * ny * nz > 512) {
        for (u32 i = 0; i < kMaxSolidBoxes; ++i) {
            if (boxes_[i].used) add((boxes_[i].gen << 12) | i);
        }
        return;
    }
    for (i32 x = std::get<0>(lo); x <= std::get<0>(hi); ++x) {
        for (i32 y = std::get<1>(lo); y <= std::get<1>(hi); ++y) {
            for (i32 z = std::get<2>(lo); z <= std::get<2>(hi); ++z) {
                const auto cit = cells_.find(GridKey{x, y, z});
                if (cit == cells_.end()) continue;
                for (u32 id : cit->second) add(id);
            }
        }
    }
    for (u32 id : oversized_) add(id);
}

f32 CollisionWorld::ray(const vec3 &origin, const vec3 &dir, f32 t_max) const
{
    if (t_max <= 0.0f || dir.length() < 1e-8f) return t_max;
    const vec3 end = origin + dir.normalized() * t_max;
    const Aabb region{{std::min(origin.x, end.x), std::min(origin.y, end.y), std::min(origin.z, end.z)},
                      {std::max(origin.x, end.x), std::max(origin.y, end.y), std::max(origin.z, end.z)}};
    std::vector<u32> candidates;
    query(region, candidates);
    f32 best = t_max;
    for (u32 id : candidates) {
        f32 t = 0.0f;
        if (ray_box_intersect(Ray{origin, dir.normalized()}, boxes_[id & 0xFFFu].bounds, 0.0f, best, t) &&
            t < best) best = t;
    }
    return best;
}

bool CollisionWorld::resolve(const vec3 &from, vec3 &delta, vec3 &out_normal) const
{
    constexpr f32 eps = 1e-4f;
    const Aabb start = body_aabb(from, body_radius_, body_height_);
    const Aabb end = body_aabb(from + delta, body_radius_, body_height_);
    const Aabb sweep{{std::min(start.lo.x, end.lo.x), std::min(start.lo.y, end.lo.y), std::min(start.lo.z, end.lo.z)},
                     {std::max(start.hi.x, end.hi.x), std::max(start.hi.y, end.hi.y), std::max(start.hi.z, end.hi.z)}};
    std::vector<u32> candidates;
    query(sweep, candidates);
    bool collided = false;
    for (int iter = 0; iter < 3; ++iter) {
        const Aabb cyl = body_aabb(from + delta, body_radius_, body_height_);
        bool pushed = false;
        for (u32 id : candidates) {
            const Aabb &b = boxes_[id & 0xFFFu].bounds;
            if (cyl.lo.x >= b.hi.x - eps || cyl.hi.x <= b.lo.x + eps ||
                cyl.lo.y >= b.hi.y - eps || cyl.hi.y <= b.lo.y + eps ||
                cyl.lo.z >= b.hi.z - eps || cyl.hi.z <= b.lo.z + eps) continue;
            const f32 push[3][2] = {
                {b.hi.x - cyl.lo.x, cyl.hi.x - b.lo.x},
                {b.hi.y - cyl.lo.y, cyl.hi.y - b.lo.y},
                {b.hi.z - cyl.lo.z, cyl.hi.z - b.lo.z}
            };
            int axis = 0;
            int dir = 0;
            f32 best = push[0][0];
            for (int a = 0; a < 3; ++a) {
                if (push[a][0] < best) { best = push[a][0]; axis = a; dir = 1; }
                if (push[a][1] < best) { best = push[a][1]; axis = a; dir = -1; }
            }
            if (axis == 0) {
                delta.x += dir * best;
                out_normal = {static_cast<f32>(dir), 0.0f, 0.0f};
            } else if (axis == 1) {
                delta.y += dir * best;
                out_normal = {0.0f, static_cast<f32>(dir), 0.0f};
            } else {
                delta.z += dir * best;
                out_normal = {0.0f, 0.0f, static_cast<f32>(dir)};
            }
            collided = true;
            pushed = true;
        }
        if (!pushed) break;
    }
    return collided;
}

bool CollisionWorld::can_occupy(const vec3 &foot, f32 radius, f32 height) const
{
    constexpr f32 eps = 1e-3f;
    const Aabb cyl = body_aabb(foot, radius, height);
    std::vector<u32> candidates;
    query(cyl, candidates);
    for (u32 id : candidates) {
        const Aabb &b = boxes_[id & 0xFFFu].bounds;
        if (cyl.lo.x < b.hi.x - eps && cyl.hi.x > b.lo.x + eps &&
            cyl.lo.y < b.hi.y - eps && cyl.hi.y > b.lo.y + eps &&
            cyl.lo.z < b.hi.z - eps && cyl.hi.z > b.lo.z + eps) return false;
    }
    return true;
}

CollisionProvider CollisionWorld::provider()
{
    CollisionProvider p;
    p.ctx = this;
    p.ray_world = &CollisionWorld::ray_thunk;
    p.resolve_move = &CollisionWorld::resolve_thunk;
    p.can_occupy = &CollisionWorld::occupy_thunk;
    return p;
}

f32 CollisionWorld::ray_thunk(void *ctx, const vec3 &o, const vec3 &d, f32 t_max)
{
    return static_cast<CollisionWorld *>(ctx)->ray(o, d, t_max);
}

bool CollisionWorld::resolve_thunk(void *ctx, const vec3 &from, vec3 &delta, vec3 &out_normal)
{
    return static_cast<CollisionWorld *>(ctx)->resolve(from, delta, out_normal);
}

bool CollisionWorld::occupy_thunk(void *ctx, const vec3 &foot, f32 radius, f32 height)
{
    return static_cast<CollisionWorld *>(ctx)->can_occupy(foot, radius, height);
}

void step_movement(Combatant &c, const MoveIntent &intent, f32 dt,
                   const CollisionProvider &col, const MovementParams &p)
{
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    dt = std::min(dt, 0.25f);
    if (!finite_vec(c.pos)) c.pos = {};
    if (!finite_vec(c.vel)) c.vel = {};
    if (!std::isfinite(c.yaw)) c.yaw = 0.0f;
    if (!std::isfinite(c.pitch)) c.pitch = 0.0f;
    const vec3 start_pos = c.pos;
    const vec3 start_vel = c.vel;
    const f32 start_yaw = c.yaw;
    const f32 start_pitch = c.pitch;
    const bool start_grounded = c.grounded;

    const i32 steps = std::max(1, std::min(p.max_substeps,
                                           static_cast<i32>(std::ceil(dt / std::max(0.0005f, p.fixed_step)))));
    const f32 h = dt / static_cast<f32>(steps);

    for (i32 i = 0; i < steps; ++i) {
        c.yaw += intent.yaw_rate * h;
        c.pitch = clampf(c.pitch + intent.pitch_rate * h, -1.5f, 1.5f);

        const vec3 fwd{std::cos(c.yaw), std::sin(c.yaw), 0.0f};
        const vec3 right{-std::sin(c.yaw), std::cos(c.yaw), 0.0f};
        vec3 wish = fwd * intent.forward + right * intent.strafe;
        const f32 wl = wish.length();
        if (wl > 1.0f) wish = wish / wl;

        const f32 speed = p.max_speed * (c.grounded ? 1.0f : p.air_speed);
        const f32 fric = c.grounded ? p.ground_friction : p.air_friction;
        const f32 alpha = 1.0f - std::exp(-fric * h);
        c.vel.x += (wish.x * speed - c.vel.x) * alpha;
        c.vel.y += (wish.y * speed - c.vel.y) * alpha;

        if (c.grounded) {
            if (c.vel.z < 0.0f) c.vel.z = 0.0f;
            if (intent.jump) {
                c.vel.z = p.jump_speed;
                c.grounded = false;
            }
        } else {
            c.vel.z -= p.gravity * h;
        }

        const vec3 wish_delta = c.vel * h;
        vec3 delta = wish_delta;
        vec3 normal{};
        bool hit = false;
        if (col.resolve_move) {
            hit = col.resolve_move(col.ctx, c.pos, delta, normal);
        }

        // 台阶探测：被阻挡时用原始水平意图尝试抬升 step_height，并校验抬升与落脚占用
        if (hit && col.can_occupy && c.grounded && p.step_height > 0.0f) {
            const vec3 lift = c.pos + vec3{0.0f, 0.0f, p.step_height};
            const vec3 stepped = c.pos + vec3{wish_delta.x, wish_delta.y, p.step_height};
            if (col.can_occupy(col.ctx, lift, c.radius, c.height) &&
                col.can_occupy(col.ctx, stepped, c.radius, c.height)) {
                delta = vec3{wish_delta.x, wish_delta.y, p.step_height};
                hit = false;
            }
        }

        if (hit) {
            const f32 nl = normal.length();
            if (nl > 1e-6f) {
                const vec3 n = normal / nl;
                const f32 vn = c.vel.dot(n);
                if (vn < 0.0f) c.vel = c.vel - n * vn;
                if (n.z > p.slope_limit) c.grounded = true;
            } else {
                c.vel.x = 0.0f;
                c.vel.y = 0.0f;
            }
        }

        c.pos += delta;
        if (c.pos.z < 0.0f) {
            c.pos.z = 0.0f;
            if (c.vel.z < 0.0f) c.vel.z = 0.0f;
            c.grounded = true;
        } else if (!hit && c.grounded && c.pos.z > 0.0f) {
            // 脚下短距支撑探测，避免平台顶面 grounded 在 true/false 间抖动
            const vec3 probe = c.pos + vec3{0.0f, 0.0f, -0.05f};
            const bool supported = col.can_occupy
                ? !col.can_occupy(col.ctx, probe, c.radius, c.height)
                : false;
            if (!supported) c.grounded = false;
        }
    }

    if (!finite_vec(c.pos) || !finite_vec(c.vel) || !std::isfinite(c.yaw) ||
        !std::isfinite(c.pitch)) {
        c.pos = start_pos;
        c.vel = start_vel;
        c.yaw = start_yaw;
        c.pitch = start_pitch;
        c.grounded = start_grounded;
    }
}

GameplayWorld::GameplayWorld()
{
    for (u32 i = 0; i < kMaxActors; ++i) slots_[i].gen = 1;
}

GameplayWorld::GameplayWorld(const GameplayWorld &o)
    : slots_(o.slots_), weapons_(o.weapons_), weapon_names_(o.weapon_names_),
      projectiles_(o.projectiles_), events_(o.events_), hooks_(o.hooks_),
      collision_(o.collision_), rules_(o.rules_), active_actors_(o.active_actors_),
      rng_state_(o.rng_state_), time_(o.time_)
{
    for (std::size_t i = 0; i < weapons_.size() && i < weapon_names_.size(); ++i) {
        if (!weapon_names_[i].empty()) weapons_[i].name = weapon_names_[i].c_str();
    }
}

GameplayWorld &GameplayWorld::operator=(const GameplayWorld &o)
{
    if (this == &o) return *this;
    slots_ = o.slots_;
    weapons_ = o.weapons_;
    weapon_names_ = o.weapon_names_;
    projectiles_ = o.projectiles_;
    events_ = o.events_;
    hooks_ = o.hooks_;
    collision_ = o.collision_;
    rules_ = o.rules_;
    active_actors_ = o.active_actors_;
    rng_state_ = o.rng_state_;
    time_ = o.time_;
    for (std::size_t i = 0; i < weapons_.size() && i < weapon_names_.size(); ++i) {
        if (!weapon_names_[i].empty()) weapons_[i].name = weapon_names_[i].c_str();
    }
    return *this;
}

u32 GameplayWorld::add_weapon(const WeaponSpec &spec)
{
    if (weapons_.size() >= kMaxWeapons) return kInvalidHandle;
    weapons_.push_back(spec);
    weapon_names_.emplace_back();
    return static_cast<u32>(weapons_.size());
}

const WeaponSpec *GameplayWorld::weapon(u32 id) const
{
    return (id != 0 && id <= weapons_.size()) ? &weapons_[id - 1] : nullptr;
}

const char *GameplayWorld::set_weapon_name(u32 id, std::string name)
{
    if (id == 0 || id > weapons_.size()) return nullptr;
    if (weapon_names_.size() < weapons_.size()) weapon_names_.resize(weapons_.size());
    weapon_names_[id - 1] = std::move(name);
    weapons_[id - 1].name = weapon_names_[id - 1].c_str();
    return weapons_[id - 1].name;
}

u32 GameplayWorld::add_actor(const Combatant &c)
{
    for (u32 slot = 0; slot < kMaxActors; ++slot) {
        Slot &s = slots_[slot];
        if (s.used) continue;
        s.actor = c;
        s.actor.id = (s.gen << 8) | slot;
        if (s.actor.weapon > weapons_.size()) s.actor.weapon = 0;
        if (s.actor.ammo < 0) s.actor.ammo = 0;
        s.used = true;
        ++active_actors_;
        return s.actor.id;
    }
    return kInvalidHandle;
}

bool GameplayWorld::restore_actor(const Combatant &c, u32 id)
{
    const u32 slot = id & 0xFFu;
    if (id == kInvalidHandle || slot >= kMaxActors || c.weapon > weapons_.size() ||
        c.ammo < 0) return false;
    Slot &s = slots_[slot];
    if (s.used) return false;
    s.gen = id >> 8;
    s.actor = c;
    s.actor.id = id;
    s.used = true;
    ++active_actors_;
    return true;
}

bool GameplayWorld::remove_actor(u32 id)
{
    const u32 slot = id & 0xFFu;
    if (slot >= kMaxActors) return false;
    Slot &s = slots_[slot];
    if (!s.used || s.actor.id != id) return false;
    s.used = false;
    ++s.gen;
    --active_actors_;
    return true;
}

Combatant *GameplayWorld::actor(u32 id)
{
    const u32 slot = id & 0xFFu;
    if (slot >= kMaxActors) return nullptr;
    Slot &s = slots_[slot];
    return (s.used && s.actor.id == id) ? &s.actor : nullptr;
}

const Combatant *GameplayWorld::actor(u32 id) const
{
    const u32 slot = id & 0xFFu;
    if (slot >= kMaxActors) return nullptr;
    const Slot &s = slots_[slot];
    return (s.used && s.actor.id == id) ? &s.actor : nullptr;
}

u32 GameplayWorld::projectile_count() const
{
    u32 n = 0;
    for (const Projectile &p : projectiles_) if (p.active) ++n;
    return n;
}

void GameplayWorld::set_projectiles(std::vector<Projectile> list)
{
    projectiles_ = std::move(list);
}

f32 GameplayWorld::rand01()
{
    if (hooks_.rand01) return clampf(hooks_.rand01(hooks_.ctx), 0.0f, 1.0f);
    rng_state_ = rng_state_ * 1664525u + 1013904223u;
    return static_cast<f32>(rng_state_ >> 8) / static_cast<f32>(0x1000000u);
}

void GameplayWorld::emit(const GameEvent &e)
{
    if (events_.size() >= kMaxEvents) events_.erase(events_.begin());
    events_.push_back(e);
}

u32 GameplayWorld::trace_actor(u32 shooter, const Ray &ray, f32 max_dist, f32 &t_out) const
{
    if (hooks_.trace_actor) return hooks_.trace_actor(hooks_.ctx, *this, shooter, ray, max_dist, t_out);
    u32 best = 0;
    f32 best_t = max_dist;
    for (u32 slot = 0; slot < kMaxActors; ++slot) {
        const Slot &s = slots_[slot];
        if (!s.used || !s.actor.alive || s.actor.id == shooter) continue;
        if (s.actor.team != Team::None && shooter != 0) {
            const Combatant *sh = this->actor(shooter);
            if (sh && sh->team == s.actor.team) continue;
        }
        f32 t = 0.0f;
        if (ray_cylinder_intersect(ray, s.actor.pos, s.actor.radius, s.actor.height,
                                   0.0f, best_t, t) && t < best_t) {
            best_t = t;
            best = s.actor.id;
        }
    }
    t_out = best_t;
    return best;
}

bool GameplayWorld::fire(u32 shooter, u32 weapon_id, const vec3 &dir)
{
    Combatant *a = actor(shooter);
    const WeaponSpec *spec = weapon(weapon_id);
    if (!a || !spec || !a->alive || a->cooldown > 0.0f || a->reload > 0.0f) return false;
    if (spec->magazine > 0 && a->ammo <= 0) return false;
    const f32 dl = dir.length();
    if (dl < 1e-6f) return false;

    a->weapon = weapon_id;
    if (spec->magazine > 0) --a->ammo;
    a->cooldown = std::max(0.0f, spec->cooldown);
    const vec3 d = dir / dl;
    const vec3 origin = a->pos + vec3{0.0f, 0.0f, a->eye_height};
    emit({GameEvent::Type::Fire, shooter, 0, weapon_id, 0.0f, origin});

    if (hooks_.on_fire && hooks_.on_fire(hooks_.ctx, *this, shooter, weapon_id, origin, d)) {
        return true;
    }
    if (spec->mode == FireMode::Hitscan) {
        fire_hitscan(shooter, weapon_id, *spec, origin, d);
    } else {
        spawn_projectile(shooter, weapon_id, *spec, origin, d);
    }
    return true;
}

void GameplayWorld::fire_hitscan(u32 shooter, u32 weapon_id, const WeaponSpec &spec,
                                 const vec3 &origin, const vec3 &dir)
{
    const i32 rays = std::max(1, std::min(64, spec.rays));
    const f32 spread = spec.spread * clampf(spec.range / 1024.0f, 0.25f, 2.0f);
    std::vector<std::pair<u32, vec3>> hits;

    for (i32 i = 0; i < rays; ++i) {
        const vec3 jitter{(rand01() * 2.0f - 1.0f) * spread,
                          (rand01() * 2.0f - 1.0f) * spread,
                          (rand01() * 2.0f - 1.0f) * spread * 0.5f};
        const Ray ray{origin, (dir + jitter).normalized()};
        f32 wall_t = spec.range;
        if (collision_.ray_world) {
            wall_t = std::min(wall_t, std::max(0.0f,
                collision_.ray_world(collision_.ctx, origin, ray.dir, spec.range)));
        }
        f32 actor_t = wall_t;
        const u32 target = trace_actor(shooter, ray, wall_t, actor_t);
        if (target != 0) {
            hits.push_back({target, origin + ray.dir * actor_t});
            emit({GameEvent::Type::Hit, shooter, target, weapon_id, 0.0f,
                  origin + ray.dir * actor_t});
        } else if (wall_t < spec.range && spec.blast_radius > 0.0f) {
            explode(origin + ray.dir * wall_t, shooter, weapon_id, spec);
        }
    }

    if (hits.empty()) return;
    std::sort(hits.begin(), hits.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (std::size_t i = 0; i < hits.size();) {
        const u32 target = hits[i].first;
        std::size_t j = i + 1;
        while (j < hits.size() && hits[j].first == target) ++j;
        const f32 count = static_cast<f32>(j - i);
        apply_damage(target, shooter, spec.damage * count, hits[i].second, dir, spec.knockback);
        i = j;
    }
}

void GameplayWorld::spawn_projectile(u32 shooter, u32 weapon_id, const WeaponSpec &spec,
                                     const vec3 &origin, const vec3 &dir)
{
    const Combatant *a = actor(shooter);
    if (projectiles_.size() >= kMaxProjectiles) {
        for (Projectile &p : projectiles_) {
            if (!p.active) {
                p = Projectile{};
                p.active = true;
                p.owner = shooter;
                p.owner_seq = a ? a->life_sequence : 0;
                p.weapon = weapon_id;
                p.pos = origin + dir * 0.3f;
                p.vel = dir * std::max(0.0f, spec.speed);
                p.damage = spec.damage;
                p.blast_radius = spec.blast_radius;
                p.knockback = spec.knockback;
                p.ttl = std::max(0.0f, spec.projectile_ttl);
                p.bounces = spec.mode == FireMode::Bouncer ? 2 : 0;
                return;
            }
        }
        return;
    }
    Projectile p{};
    p.active = true;
    p.owner = shooter;
    p.owner_seq = a ? a->life_sequence : 0;
    p.weapon = weapon_id;
    p.pos = origin + dir * 0.3f;
    p.vel = dir * std::max(0.0f, spec.speed);
    p.damage = spec.damage;
    p.blast_radius = spec.blast_radius;
    p.knockback = spec.knockback;
    p.ttl = std::max(0.0f, spec.projectile_ttl);
    p.bounces = spec.mode == FireMode::Bouncer ? 2 : 0;
    projectiles_.push_back(p);
}

void GameplayWorld::explode(const vec3 &point, u32 owner, u32 weapon_id, const WeaponSpec &spec)
{
    explode_params(point, owner, weapon_id, spec.damage, spec.blast_radius,
                   spec.knockback, spec.self_damage_scale);
}

void GameplayWorld::explode_params(const vec3 &point, u32 owner, u32 weapon_id, f32 damage,
                                   f32 radius, f32 knockback, f32 self_scale)
{
    emit({GameEvent::Type::Explode, owner, 0, weapon_id, radius, point});
    if (radius <= 0.0f) return;
    for (u32 slot = 0; slot < kMaxActors; ++slot) {
        const Slot &s = slots_[slot];
        if (!s.used || !s.actor.alive) continue;
        const vec3 center = s.actor.pos + vec3{0.0f, 0.0f, s.actor.height * 0.5f};
        const vec3 diff = center - point;
        const f32 dist = diff.length();
        if (dist > radius) continue;
        const f32 falloff = 1.0f - dist / radius;
        const f32 scale = (owner == s.actor.id) ? self_scale : 1.0f;
        apply_damage(s.actor.id, owner, damage * falloff * scale, point,
                     dist > 1e-6f ? diff / dist : vec3{0, 0, 1}, knockback * falloff);
    }
}

f32 GameplayWorld::apply_damage(u32 target, u32 attacker, f32 amount, const vec3 &point,
                                const vec3 &push_dir, f32 knockback)
{
    Combatant *t = actor(target);
    if (!t || !t->alive || !std::isfinite(amount) || amount <= 0.0f) return 0.0f;

    f32 actual = amount;
    if (hooks_.on_damage) {
        actual = hooks_.on_damage(hooks_.ctx, *this, target, attacker, amount, point);
    } else {
        const f32 absorb = std::min(t->armor, amount * clampf(t->armor_ratio, 0.0f, 1.0f));
        t->armor -= absorb;
        actual = amount - absorb;
    }
    if (!std::isfinite(actual) || actual < 0.0f) actual = 0.0f;
    t->health -= actual;
    if (knockback > 0.0f && push_dir.length() > 1e-6f) {
        t->vel += push_dir.normalized() * knockback;
        t->grounded = false;
    }
    emit({GameEvent::Type::Damage, target, attacker, 0, actual, point});

    if (t->health > 0.0f) return actual;
    t->health = 0.0f;
    t->alive = false;
    t->respawn_timer = std::max(0.0f, rules_.respawn_delay);
    t->intent = MoveIntent{};
    ++rules_.deaths;
    emit({GameEvent::Type::Kill, target, attacker, 0, 0.0f, t->pos});
    const Combatant *at = attacker ? actor(attacker) : nullptr;
    const u32 weapon_id = at ? at->weapon : 0;
    if (hooks_.on_kill) hooks_.on_kill(hooks_.ctx, *this, target, attacker, weapon_id);

    const f32 fv = rules_.frag_value
        ? rules_.frag_value(rules_.ctx, target, attacker)
        : ((attacker == 0 || attacker == target) ? -1.0f : 1.0f);
    if (rules_.team_mode && at && (at->team == Team::A || at->team == Team::B)) {
        rules_.score[static_cast<int>(at->team) - 1] += static_cast<i32>(fv);
    }
    if (attacker != 0 && attacker != target) ++rules_.kills;
    if (rules_.score_limit > 0 &&
        (rules_.score[0] >= rules_.score_limit || rules_.score[1] >= rules_.score_limit)) {
        rules_.intermission = true;
    }
    return actual;
}

bool GameplayWorld::respawn(u32 id)
{
    Combatant *a = actor(id);
    if (!a || a->alive) return false;
    if (rules_.can_spawn && !rules_.can_spawn(rules_.ctx, id)) return false;
    a->health = a->max_health;
    a->armor = a->max_armor;
    a->alive = true;
    a->grounded = true;
    a->vel = {};
    a->cooldown = 0.0f;
    a->reload = 0.0f;
    a->respawn_timer = 0.0f;
    a->intent = MoveIntent{};
    ++a->life_sequence;
    const WeaponSpec *spec = weapon(a->weapon);
    a->ammo = (spec && spec->magazine > 0) ? spec->magazine : 0;
    emit({GameEvent::Type::Respawn, id, 0, 0, 0.0f, a->pos});
    if (hooks_.on_respawn) hooks_.on_respawn(hooks_.ctx, *this, id);
    return true;
}

void GameplayWorld::update_projectiles(f32 dt)
{
    for (Projectile &p : projectiles_) {
        if (!p.active) continue;
        p.ttl -= dt;
        if (p.ttl <= 0.0f) {
            p.active = false;
            continue;
        }
        const Combatant *owner = actor(p.owner);
        if (!owner || owner->life_sequence != p.owner_seq) {
            p.active = false;  // 原主人已重生：放弃旧弹，防重生误伤
            continue;
        }
        const f32 dist = p.vel.length() * dt;
        const i32 steps = std::max(1, std::min(64, static_cast<i32>(std::ceil(dist / 0.25f))));
        const f32 seg = (dist > 1e-8f) ? (dist / static_cast<f32>(steps)) : 0.0f;
        const f32 seg_dt = dt / static_cast<f32>(steps);

        for (i32 s = 0; s < steps && p.active; ++s) {
            const f32 speed = p.vel.length();
            if (speed < 1e-6f) break;
            const vec3 dir = p.vel / speed;
            const Ray ray{p.pos, dir};
            f32 wall_t = seg;
            bool wall_hit = false;
            if (collision_.ray_world) {
                const f32 wt = collision_.ray_world(collision_.ctx, p.pos, dir, seg);
                if (wt >= 0.0f && wt <= seg) {
                    wall_t = std::max(0.0f, wt);
                    wall_hit = true;
                }
            }
            f32 actor_t = wall_t;
            const u32 target = trace_actor(p.owner, ray, wall_t, actor_t);
            if (target != 0) {
                const vec3 point = p.pos + dir * actor_t;
                p.active = false;
                if (p.blast_radius > 0.0f) {
                    explode_params(point, p.owner, p.weapon, p.damage, p.blast_radius,
                                   p.knockback, 0.5f);
                } else {
                    apply_damage(target, p.owner, p.damage, point, dir, p.knockback);
                }
                break;
            }
            if (wall_hit) {
                const vec3 point = p.pos + dir * wall_t;
                if (p.bounces > 0) {
                    p.bounces--;
                    p.pos = point + dir * 0.02f;
                    p.vel = p.vel - dir * (2.0f * p.vel.dot(dir));
                    p.ttl = std::max(0.0f, p.ttl - seg_dt);
                } else if (p.blast_radius > 0.0f) {
                    p.active = false;
                    explode_params(point, p.owner, p.weapon, p.damage, p.blast_radius,
                                   p.knockback, 0.5f);
                } else {
                    p.active = false;
                }
                break;
            }
            p.pos += dir * seg;
            p.ttl = std::max(0.0f, p.ttl - seg_dt);
        }
    }
}

void GameplayWorld::update_actors(f32 dt)
{
    for (u32 slot = 0; slot < kMaxActors; ++slot) {
        Slot &s = slots_[slot];
        if (!s.used) continue;
        Combatant &a = s.actor;
        if (!a.alive) {
            if (a.respawn_timer > 0.0f) {
                a.respawn_timer -= dt;
                if (a.respawn_timer <= 0.0f) respawn(a.id);
            }
            continue;
        }
        a.cooldown = std::max(0.0f, a.cooldown - dt);
        if (a.reload > 0.0f) {
            a.reload -= dt;
            if (a.reload <= 0.0f) {
                a.reload = 0.0f;
                const WeaponSpec *spec = weapon(a.weapon);
                if (spec && spec->magazine > 0) a.ammo = spec->magazine;
            }
        }
        if (a.intent.firing) {
            fire(a.id, a.weapon, yaw_dir(a.yaw, a.pitch));
        }
    }
}

void GameplayWorld::update(f32 dt)
{
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    time_ += std::min(dt, 0.25f);
    update_actors(std::min(dt, 0.25f));
    update_projectiles(std::min(dt, 0.25f));
}

}  // namespace octa::gameplay
