#include "particle/particle.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace octa::particle {

namespace {

constexpr f32 kPi2 = 2.0f * kPi;

bool finite_vec(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite_color(const Color4 &c)
{
    return std::isfinite(c.r) && std::isfinite(c.g) && std::isfinite(c.b) &&
           std::isfinite(c.a);
}

f32 lerp_f32(f32 a, f32 b, f32 t)
{
    return a + (b - a) * t;
}

vec3 normalize_or(const vec3 &v, const vec3 &fallback)
{
    const f32 len = v.length();
    if (!std::isfinite(len) || len < 1e-8f) return fallback;
    return v * (1.0f / len);
}

void make_basis(const vec3 &axis, vec3 &b1, vec3 &b2)
{
    const vec3 ref = std::fabs(axis.y) < 0.99f ? vec3{0.0f, 1.0f, 0.0f} : vec3{1.0f, 0.0f, 0.0f};
    b1 = normalize_or(ref.cross(axis), vec3{1.0f, 0.0f, 0.0f});
    b2 = normalize_or(axis.cross(b1), vec3{0.0f, 0.0f, 1.0f});
}

u32 next_u32(u32 &state)
{
    if (state == 0) state = 0x9E3779B9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

u32 next_generation(u32 g)
{
    ++g;
    return g == 0 ? 1u : g;
}

// 球冠/球面均匀采样的轴向余弦与垂直偏移。
vec3 sample_direction(const vec3 &axis, const vec3 &b1, const vec3 &b2, f32 cos_min, f32 r1,
                      f32 r2)
{
    const f32 cos_theta = lerp_f32(cos_min, 1.0f, r1);
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const f32 phi = kPi2 * r2;
    return axis * cos_theta + (b1 * std::cos(phi) + b2 * std::sin(phi)) * sin_theta;
}

template <typename Rng>
Particle sample_particle(const EmitterParams &ep, Rng &rng)
{
    Particle p{};
    const vec3 axis = normalize_or(ep.direction, {0.0f, 1.0f, 0.0f});
    vec3 b1{};
    vec3 b2{};
    make_basis(axis, b1, b2);
    vec3 pos = ep.position;

    switch (ep.shape) {
    case EmitterShape::Point:
        break;
    case EmitterShape::Sphere: {
        const f32 r = ep.radius * std::cbrt(rng());
        const vec3 d = sample_direction(axis, b1, b2, -1.0f, rng(), rng());
        pos += d * r;
        break;
    }
    case EmitterShape::SphereShell: {
        const vec3 d = sample_direction(axis, b1, b2, -1.0f, rng(), rng());
        pos += d * ep.radius;
        break;
    }
    case EmitterShape::Hemisphere: {
        // 以 direction 为轴的上半球面：局部 z 分量在 [0,1]。
        const f32 z = rng();
        const f32 s = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const f32 phi = kPi2 * rng();
        const vec3 d = axis * z + (b1 * std::cos(phi) + b2 * std::sin(phi)) * s;
        pos += d * ep.radius;
        break;
    }
    case EmitterShape::Box:
        pos += {(rng() * 2.0f - 1.0f) * ep.box_extent.x,
                (rng() * 2.0f - 1.0f) * ep.box_extent.y,
                (rng() * 2.0f - 1.0f) * ep.box_extent.z};
        break;
    case EmitterShape::Cone: {
        const f32 t = rng() * ep.height;
        const f32 max_r = std::tan(ep.cone_angle) * t;
        const f32 rr = std::sqrt(rng()) * max_r;
        const f32 phi = kPi2 * rng();
        pos += axis * t + (b1 * std::cos(phi) + b2 * std::sin(phi)) * rr;
        break;
    }
    case EmitterShape::Disc:
    case EmitterShape::Ring: {
        const f32 r_lo = ep.inner_radius * ep.inner_radius;
        const f32 r_hi = ep.radius * ep.radius;
        const f32 r = std::sqrt(lerp_f32(r_lo, r_hi, rng()));
        const f32 phi = kPi2 * rng();
        pos += (b1 * std::cos(phi) + b2 * std::sin(phi)) * r;
        break;
    }
    case EmitterShape::Line:
        pos += axis * (rng() * ep.height);
        break;
    }

    const f32 speed = lerp_f32(ep.speed_min, ep.speed_max, rng());
    const f32 spread = clampf(ep.spread, 0.0f, kPi);
    const f32 cos_min = std::cos(spread);
    const vec3 vdir = sample_direction(axis, b1, b2, cos_min, rng(), rng());

    p.pos = pos;
    p.vel = vdir * speed;
    p.life = lerp_f32(ep.life_min, ep.life_max, rng());
    p.size_start = ep.size_start;
    p.size_end = ep.size_end;
    p.color_start = ep.color_start;
    p.color_end = ep.color_end;
    p.rotation = lerp_f32(ep.rotation_min, ep.rotation_max, rng());
    p.spin = lerp_f32(ep.spin_min, ep.spin_max, rng());
    p.drag = ep.drag;
    p.gravity_scale = ep.gravity_scale;
    return p;
}

struct PlaneEq {
    f32 a, b, c, d;
};

bool extract_frustum_planes(const mat4 &m, PlaneEq planes[6])
{
    const f32 rows[4][4] = {
        {m.m[0], m.m[4], m.m[8], m.m[12]},
        {m.m[1], m.m[5], m.m[9], m.m[13]},
        {m.m[2], m.m[6], m.m[10], m.m[14]},
        {m.m[3], m.m[7], m.m[11], m.m[15]},
    };
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m.m[i])) return false;
    }
    struct RowMix {
        int r;
        f32 s;
    };
    const RowMix mixes[6] = {{0, 1.0f}, {0, -1.0f}, {1, 1.0f}, {1, -1.0f}, {2, 1.0f}, {2, -1.0f}};
    for (int i = 0; i < 6; ++i) {
        PlaneEq &pl = planes[i];
        pl.a = rows[3][0] + mixes[i].s * rows[mixes[i].r][0];
        pl.b = rows[3][1] + mixes[i].s * rows[mixes[i].r][1];
        pl.c = rows[3][2] + mixes[i].s * rows[mixes[i].r][2];
        pl.d = rows[3][3] + mixes[i].s * rows[mixes[i].r][3];
        const f32 len = std::sqrt(pl.a * pl.a + pl.b * pl.b + pl.c * pl.c);
        if (!(len > 1e-12f) || !std::isfinite(len)) return false;
        const f32 inv = 1.0f / len;
        pl.a *= inv;
        pl.b *= inv;
        pl.c *= inv;
        pl.d *= inv;
    }
    return true;
}

}  // namespace

bool particle_params_valid(const Particle &p)
{
    if (!finite_vec(p.pos) || !finite_vec(p.vel)) return false;
    if (!std::isfinite(p.age) || p.age < 0.0f) return false;
    if (!std::isfinite(p.life) || p.life <= 0.0f) return false;
    if (!std::isfinite(p.size_start) || !std::isfinite(p.size_end)) return false;
    if (p.size_start < 0.0f || p.size_end < 0.0f) return false;
    if (!std::isfinite(p.rotation) || !std::isfinite(p.spin)) return false;
    if (!std::isfinite(p.drag) || p.drag < 0.0f) return false;
    if (!std::isfinite(p.gravity_scale)) return false;
    if (!finite_color(p.color_start) || !finite_color(p.color_end)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// ParticlePool
// ---------------------------------------------------------------------------

ParticlePool::ParticlePool(u32 capacity)
{
    slots_.resize(capacity);
    free_.reserve(capacity);
}

ParticleHandle ParticlePool::spawn(const Particle &p)
{
    if (!particle_params_valid(p)) {
        ++rejected_total_;
        return {};
    }
    u32 idx = 0;
    if (!free_.empty()) {
        idx = free_.back();
        free_.pop_back();
    } else if (reserved_ < static_cast<u32>(slots_.size())) {
        idx = reserved_++;
    } else {
        ++dropped_total_;
        return {};
    }
    Slot &s = slots_[idx];
    s.p = p;
    s.alive = true;
    ++alive_count_;
    return {idx, s.generation};
}

bool ParticlePool::destroy(ParticleHandle h)
{
    if (!alive(h)) return false;
    Slot &s = slots_[h.index];
    s.alive = false;
    s.generation = next_generation(s.generation);
    --alive_count_;
    free_.push_back(h.index);
    return true;
}

Particle *ParticlePool::get(ParticleHandle h)
{
    return alive(h) ? &slots_[h.index].p : nullptr;
}

const Particle *ParticlePool::get(ParticleHandle h) const
{
    return alive(h) ? &slots_[h.index].p : nullptr;
}

bool ParticlePool::alive(ParticleHandle h) const
{
    if (h.index >= slots_.size()) return false;
    const Slot &s = slots_[h.index];
    return s.alive && s.generation == h.generation;
}

void ParticlePool::clear()
{
    for (Slot &s : slots_) {
        if (s.alive) {
            s.alive = false;
            s.generation = next_generation(s.generation);
        }
    }
    free_.clear();
    reserved_ = 0;
    alive_count_ = 0;
}

// ---------------------------------------------------------------------------
// Emitter
// ---------------------------------------------------------------------------

bool emitter_params_valid(const EmitterParams &p)
{
    if (!finite_vec(p.position) || !finite_vec(p.direction) || !finite_vec(p.box_extent))
        return false;
    if (!finite_color(p.color_start) || !finite_color(p.color_end)) return false;
    const f32 values[] = {p.radius, p.inner_radius, p.height, p.cone_angle, p.rate,
                          p.burst_interval, p.speed_min, p.speed_max, p.spread, p.life_min,
                          p.life_max, p.size_start, p.size_end, p.rotation_min, p.rotation_max,
                          p.spin_min, p.spin_max, p.drag, p.gravity_scale};
    for (f32 v : values) {
        if (!std::isfinite(v)) return false;
    }
    if (p.radius < 0.0f || p.inner_radius < 0.0f || p.inner_radius > p.radius) return false;
    if (p.height < 0.0f || p.box_extent.x < 0.0f || p.box_extent.y < 0.0f ||
        p.box_extent.z < 0.0f)
        return false;
    if (p.cone_angle < 0.0f || p.cone_angle > kPi * 0.5f + 1e-6f) return false;
    if (p.rate < 0.0f || p.burst_interval < 0.0f) return false;
    if (p.speed_min < 0.0f || p.speed_max < p.speed_min) return false;
    if (p.life_min <= 0.0f || p.life_max < p.life_min) return false;
    if (p.size_start < 0.0f || p.size_end < 0.0f) return false;
    if (p.spread < 0.0f || p.spread > kPi + 1e-6f) return false;
    if (p.drag < 0.0f) return false;
    return true;
}

void reset_emitter(Emitter &e)
{
    e.accumulator = 0.0f;
    e.burst_timer = 0.0f;
    e.burst_initialized = false;
    e.emitted_total = 0;
    e.spawn_rejected_total = 0;
    e.burst_pending = 0;
    e.rng_state = e.params.seed != 0 ? e.params.seed : 0x9E3779B9u;
}

void init_emitter(Emitter &e, const EmitterParams &p)
{
    e.params = p;
    reset_emitter(e);
}

u32 emit_step(Emitter &e, ParticlePool &pool, f32 dt, const ParticleHooks *hooks)
{
    if (!(dt > 0.0f) || !std::isfinite(dt)) return 0;
    const EmitterParams &ep = e.params;
    if (!emitter_params_valid(ep)) return 0;
    if (!std::isfinite(e.accumulator) || e.accumulator < 0.0f) e.accumulator = 0.0f;
    if (!std::isfinite(e.burst_timer) || e.burst_timer < 0.0f) e.burst_timer = 0.0f;

    if (hooks && hooks->emit) {
        u32 out = 0;
        if (hooks->emit(hooks->ctx, e, pool, dt, out)) {
            e.emitted_total += out;
            return out;
        }
    }

    auto rand01 = [&]() -> f32 {
        f32 r;
        if (hooks && hooks->rand01) {
            r = hooks->rand01(hooks->ctx);
            if (!std::isfinite(r)) r = 0.0f;
        } else {
            r = static_cast<f32>(next_u32(e.rng_state) >> 8) * (1.0f / 16777216.0f);
        }
        return clampf(r, 0.0f, 0.9999999f);
    };

    u32 emitted = 0;
    auto fire_one = [&]() {
        Particle p = sample_particle(ep, rand01);
        if (hooks && hooks->on_spawn) {
            if (!hooks->on_spawn(hooks->ctx, p, ep)) {
                ++e.spawn_rejected_total;
                return;
            }
        }
        if (!particle_params_valid(p)) {
            ++e.spawn_rejected_total;
            return;
        }
        if (pool.spawn(p).valid()) ++emitted;
    };

    // 本步产生的周期爆发与速率先计入挂起量（池满也保留，带上限保护）
    if (ep.burst_count > 0) {
        if (!e.burst_initialized) {
            e.burst_initialized = true;
            e.burst_pending = std::min<u32>(kMaxBurstBacklog, e.burst_pending + ep.burst_count);
        } else if (ep.burst_interval > 0.0f) {
            e.burst_timer += dt;
            u32 guard = 0;
            while (e.burst_timer >= ep.burst_interval && guard < 1024) {
                e.burst_timer -= ep.burst_interval;
                e.burst_pending = std::min<u32>(kMaxBurstBacklog, e.burst_pending + ep.burst_count);
                ++guard;
            }
        }
    }
    if (ep.rate > 0.0f) {
        e.accumulator += ep.rate * dt;
        if (!std::isfinite(e.accumulator)) e.accumulator = kMaxEmitBacklog;
        if (e.accumulator > kMaxEmitBacklog) e.accumulator = kMaxEmitBacklog;
    }

    // 池有空位时优先补发 burst 挂起量，再按整数个补发速率挂起量；池满则保留剩余量
    while (e.burst_pending > 0 && pool.count() < pool.capacity()) {
        --e.burst_pending;
        fire_one();
    }
    while (e.accumulator >= 1.0f && pool.count() < pool.capacity()) {
        e.accumulator -= 1.0f;
        fire_one();
    }
    if (e.accumulator < 1e-6f) e.accumulator = 0.0f;

    e.emitted_total += emitted;
    return emitted;
}

// ---------------------------------------------------------------------------
// Simulation
// ---------------------------------------------------------------------------

vec3 evaluate_force_field(const ForceField &f, const vec3 &pos)
{
    if (!finite_vec(pos)) return {};
    if (!std::isfinite(f.radius) || !std::isfinite(f.strength) || !std::isfinite(f.falloff) ||
        !finite_vec(f.origin) || !finite_vec(f.vector))
        return {};

    f32 weight = 1.0f;
    f32 dist = 0.0f;
    vec3 delta{};
    const bool limited = f.radius > 0.0f;
    if (limited || f.type != ForceFieldType::Directional) {
        delta = pos - f.origin;
        dist = delta.length();
        if (limited) {
            if (!(dist < f.radius)) return {};
            if (f.falloff > 0.0f) {
                const f32 ratio = std::max(0.0f, 1.0f - dist / f.radius);
                weight = f.falloff == 1.0f ? ratio : std::pow(ratio, f.falloff);
            }
        }
    }

    switch (f.type) {
    case ForceFieldType::Directional:
        return f.vector * weight;
    case ForceFieldType::Radial: {
        if (dist < 1e-8f) return {};
        const vec3 dir = delta * (1.0f / dist);
        return dir * (f.strength * weight);
    }
    case ForceFieldType::Vortex: {
        const vec3 axis = normalize_or(f.axis, {0.0f, 1.0f, 0.0f});
        const vec3 tangent = axis.cross(delta);
        return tangent * (f.strength * weight);
    }
    }
    return {};
}

namespace {

void step_substep(ParticlePool &pool, const SimulationParams &params, const ForceField *fields,
                  u32 field_count, f32 h, const ParticleHooks *hooks)
{
    pool.for_each([&](Particle &p, ParticleHandle handle) {
        vec3 accel = params.gravity * p.gravity_scale;
        for (u32 i = 0; i < field_count; ++i) {
            accel += evaluate_force_field(fields[i], p.pos);
        }
        if (hooks && hooks->on_force) {
            vec3 override_accel = accel;
            if (hooks->on_force(hooks->ctx, p, override_accel, h, params)) {
                accel = override_accel;
                if (!finite_vec(accel)) accel = {};
            }
        }
        p.vel += accel * h;
        const f32 drag = p.drag + params.global_drag;
        if (std::isfinite(drag) && drag > 0.0f) {
            p.vel *= std::exp(-drag * h);
        }
        if (params.max_speed > 0.0f && std::isfinite(params.max_speed)) {
            const f32 speed2 = p.vel.dot(p.vel);
            if (speed2 > params.max_speed * params.max_speed) {
                p.vel *= params.max_speed / std::sqrt(speed2);
            }
        }
        if (!finite_vec(p.vel)) p.vel = {};

        vec3 next_pos = p.pos + p.vel * h;
        if (hooks && hooks->collide) {
            vec3 normal{0.0f, 1.0f, 0.0f};
            hooks->collide(hooks->ctx, p, next_pos, normal, h);
        }
        if (!finite_vec(next_pos)) next_pos = p.pos;
        p.pos = next_pos;

        p.rotation += p.spin * h;
        if (!std::isfinite(p.rotation)) p.rotation = 0.0f;
        p.age += h;

        if (params.kill_expired && p.age >= p.life) {
            bool remove = true;
            if (hooks && hooks->on_death) remove = hooks->on_death(hooks->ctx, p);
            if (remove) pool.destroy(handle);
        }
    });
}

}  // namespace

u32 step_simulation(ParticlePool &pool, const SimulationParams &params,
                    const ForceField *fields, u32 field_count, f32 dt,
                    const ParticleHooks *hooks)
{
    if (!(dt > 0.0f) || !std::isfinite(dt)) return 0;
    const f32 fixed = params.fixed_dt;
    if (!(fixed > 0.0f) || !std::isfinite(fixed)) return 0;
    if (!finite_vec(params.gravity)) return 0;
    if (!std::isfinite(params.global_drag) || params.global_drag < 0.0f) return 0;
    if (!std::isfinite(params.max_speed)) return 0;
    if (field_count > 0 && fields == nullptr) return 0;
    const u32 max_sub = params.max_substeps > 0 ? params.max_substeps : 1u;

    u32 steps = 0;
    f32 remaining = dt;
    while (remaining > 1e-6f && steps < max_sub) {
        const f32 h = remaining < fixed ? remaining : fixed;
        if (!(h > 0.0f)) break;
        step_substep(pool, params, fields, field_count, h, hooks);
        remaining -= h;
        ++steps;
    }
    return steps;
}

namespace {

bool resolve_plane_y(const PlaneCollision &pc, Particle &p, vec3 &next_pos, vec3 &out_normal)
{
    if (!std::isfinite(pc.height) || !std::isfinite(pc.restitution) ||
        !std::isfinite(pc.friction) || !std::isfinite(pc.radius))
        return false;
    const f32 ground = pc.height + pc.radius;
    if (!(next_pos.y < ground)) return false;
    next_pos.y = ground;
    out_normal = {0.0f, 1.0f, 0.0f};
    if (p.vel.y < 0.0f) {
        p.vel.y = -p.vel.y * clampf(pc.restitution, 0.0f, 1.0f);
        if (std::fabs(p.vel.y) < 1e-4f) p.vel.y = 0.0f;
    }
    const f32 keep = 1.0f - clampf(pc.friction, 0.0f, 1.0f);
    p.vel.x *= keep;
    p.vel.z *= keep;
    return true;
}

void bounce_velocity(Particle &p, const vec3 &n, f32 restitution, f32 friction)
{
    const f32 vn = p.vel.dot(n);
    if (vn < 0.0f) p.vel -= n * ((1.0f + clampf(restitution, 0.0f, 1.0f)) * vn);
    const f32 vn2 = p.vel.dot(n);
    const vec3 tangent = p.vel - n * vn2;
    p.vel = n * vn2 + tangent * (1.0f - clampf(friction, 0.0f, 1.0f));
}

f32 axis_get(const vec3 &v, int axis)
{
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

void axis_set(vec3 &v, int axis, f32 value)
{
    if (axis == 0) {
        v.x = value;
    } else if (axis == 1) {
        v.y = value;
    } else {
        v.z = value;
    }
}

bool sphere_params_valid(const SphereCollision &sc)
{
    return finite_vec(sc.center) && std::isfinite(sc.radius) && sc.radius > 0.0f &&
           std::isfinite(sc.restitution) && std::isfinite(sc.friction) &&
           std::isfinite(sc.particle_radius) && sc.particle_radius >= 0.0f;
}

bool box_params_valid(const BoxCollision &bc)
{
    return finite_vec(bc.bounds.lo) && finite_vec(bc.bounds.hi) && bc.bounds.valid() &&
           std::isfinite(bc.restitution) && std::isfinite(bc.friction) &&
           std::isfinite(bc.particle_radius) && bc.particle_radius >= 0.0f;
}

}  // namespace

bool collide_plane_y(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt)
{
    (void)dt;
    const PlaneCollision *pc = static_cast<const PlaneCollision *>(ctx);
    if (!pc) return false;
    return resolve_plane_y(*pc, p, next_pos, out_normal);
}

bool collide_sphere(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt)
{
    (void)dt;
    const SphereCollision *sc = static_cast<const SphereCollision *>(ctx);
    if (!sc || !sphere_params_valid(*sc) || !finite_vec(next_pos)) return false;
    const vec3 delta = next_pos - sc->center;
    const f32 dist = delta.length();
    if (!sc->inward) {
        const f32 limit = sc->radius + sc->particle_radius;
        if (!(dist < limit)) return false;
        vec3 n{0.0f, 1.0f, 0.0f};
        if (dist > 1e-6f) n = delta * (1.0f / dist);
        next_pos = sc->center + n * limit;
        out_normal = n;
        bounce_velocity(p, n, sc->restitution, sc->friction);
        return true;
    }
    const f32 limit = sc->radius - sc->particle_radius;
    if (!(limit > 0.0f)) return false;
    if (!(dist > limit)) return false;
    const vec3 dir = dist > 1e-6f ? delta * (1.0f / dist) : vec3{0.0f, 0.0f, 1.0f};
    next_pos = sc->center + dir * limit;
    const vec3 n = -dir;
    out_normal = n;
    bounce_velocity(p, n, sc->restitution, sc->friction);
    return true;
}

bool collide_box(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt)
{
    (void)dt;
    const BoxCollision *bc = static_cast<const BoxCollision *>(ctx);
    if (!bc || !box_params_valid(*bc) || !finite_vec(next_pos)) return false;
    const Aabb &b = bc->bounds;
    const f32 r = bc->particle_radius;
    if (!bc->inside) {
        const vec3 lo{b.lo.x - r, b.lo.y - r, b.lo.z - r};
        const vec3 hi{b.hi.x + r, b.hi.y + r, b.hi.z + r};
        const bool within = next_pos.x > lo.x && next_pos.x < hi.x && next_pos.y > lo.y &&
                            next_pos.y < hi.y && next_pos.z > lo.z && next_pos.z < hi.z;
        if (!within) return false;
        f32 best = 1e30f;
        int best_axis = 0;
        f32 best_sign = 1.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const f32 v = axis_get(next_pos, axis);
            const f32 dlo = v - axis_get(lo, axis);
            const f32 dhi = axis_get(hi, axis) - v;
            if (dlo < best) {
                best = dlo;
                best_axis = axis;
                best_sign = -1.0f;
            }
            if (dhi < best) {
                best = dhi;
                best_axis = axis;
                best_sign = 1.0f;
            }
        }
        vec3 n{};
        axis_set(n, best_axis, best_sign);
        axis_set(next_pos, best_axis,
                 best_sign < 0.0f ? axis_get(lo, best_axis) : axis_get(hi, best_axis));
        out_normal = n;
        bounce_velocity(p, n, bc->restitution, bc->friction);
        return true;
    }

    vec3 nsum{};
    bool hit = false;
    for (int axis = 0; axis < 3; ++axis) {
        const f32 lo = axis_get(b.lo, axis) + r;
        const f32 hi = axis_get(b.hi, axis) - r;
        if (lo > hi) continue;
        const f32 v = axis_get(next_pos, axis);
        vec3 n{};
        if (v < lo) {
            axis_set(next_pos, axis, lo);
            axis_set(n, axis, 1.0f);
        } else if (v > hi) {
            axis_set(next_pos, axis, hi);
            axis_set(n, axis, -1.0f);
        } else {
            continue;
        }
        bounce_velocity(p, n, bc->restitution, bc->friction);
        nsum += n;
        hit = true;
    }
    if (!hit) return false;
    const f32 len = nsum.length();
    out_normal = len > 1e-6f ? nsum * (1.0f / len) : vec3{0.0f, 1.0f, 0.0f};
    return true;
}

bool collide_colliders(void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt)
{
    ParticleCollisionSet *set = static_cast<ParticleCollisionSet *>(ctx);
    if (!set) return false;
    bool any = false;
    vec3 nsum{};
    const u32 plane_count = std::min(set->plane_count, ParticleCollisionSet::kMaxPlanes);
    for (u32 i = 0; i < plane_count; ++i) {
        vec3 ln{};
        if (resolve_plane_y(set->planes[i], p, next_pos, ln)) {
            nsum += ln;
            any = true;
        }
    }
    const u32 sphere_count = std::min(set->sphere_count, ParticleCollisionSet::kMaxSpheres);
    for (u32 i = 0; i < sphere_count; ++i) {
        vec3 ln{};
        if (collide_sphere(&set->spheres[i], p, next_pos, ln, dt)) {
            nsum += ln;
            any = true;
        }
    }
    const u32 box_count = std::min(set->box_count, ParticleCollisionSet::kMaxBoxes);
    for (u32 i = 0; i < box_count; ++i) {
        vec3 ln{};
        if (collide_box(&set->boxes[i], p, next_pos, ln, dt)) {
            nsum += ln;
            any = true;
        }
    }
    if (!any) return false;
    const f32 len = nsum.length();
    out_normal = len > 1e-6f ? nsum * (1.0f / len) : vec3{0.0f, 1.0f, 0.0f};
    return true;
}

// ---------------------------------------------------------------------------
// Render instance build
// ---------------------------------------------------------------------------

u32 build_particle_instances(const ParticlePool &pool, const ParticleRenderOptions &opt,
                             std::vector<ParticleInstance> &out, ParticleBuildStats *stats,
                             const ParticleHooks *hooks)
{
    out.clear();
    ParticleBuildStats st{};
    st.alive = pool.count();
    if (stats) *stats = st;
    if (!std::isfinite(opt.size_scale) || opt.size_scale <= 0.0f) return 0;
    if (!std::isfinite(opt.max_distance) || !finite_vec(opt.eye)) return 0;

    PlaneEq planes[6];
    bool use_frustum = opt.view_proj != nullptr && extract_frustum_planes(*opt.view_proj, planes);

    struct Candidate {
        ParticleInstance inst;
        f32 dist2;
        f32 age;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(pool.count());

    const f32 max_dist2 = opt.max_distance > 0.0f ? opt.max_distance * opt.max_distance : 0.0f;
    pool.for_each([&](const Particle &p, ParticleHandle) {
        if (hooks && hooks->render_visible && !hooks->render_visible(hooks->ctx, p)) {
            ++st.culled_hook;
            return;
        }
        const f32 t = p.life > 0.0f ? clampf(p.age / p.life, 0.0f, 1.0f) : 1.0f;
        const f32 size = lerp_f32(p.size_start, p.size_end, t) * opt.size_scale;
        const Color4 c = Color4::lerp(p.color_start, p.color_end, t);
        if (!std::isfinite(size) || size <= 0.0f || !finite_color(c) || c.a <= 0.0f ||
            !finite_vec(p.pos) || !std::isfinite(p.rotation)) {
            ++st.culled_invisible;
            return;
        }
        const vec3 d = p.pos - opt.eye;
        const f32 dist2 = d.dot(d);
        if (opt.max_distance > 0.0f && dist2 > max_dist2) {
            ++st.culled_distance;
            return;
        }
        if (use_frustum) {
            const f32 radius = size * 0.5f;
            for (int i = 0; i < 6; ++i) {
                const PlaneEq &pl = planes[i];
                if (pl.a * p.pos.x + pl.b * p.pos.y + pl.c * p.pos.z + pl.d < -radius) {
                    ++st.culled_frustum;
                    return;
                }
            }
        }
        Candidate cand{};
        cand.inst.x = p.pos.x;
        cand.inst.y = p.pos.y;
        cand.inst.z = p.pos.z;
        cand.inst.size = size;
        cand.inst.rotation = p.rotation;
        cand.inst.r = c.r;
        cand.inst.g = c.g;
        cand.inst.b = c.b;
        cand.inst.a = c.a;
        cand.dist2 = dist2;
        cand.age = p.age;
        candidates.push_back(cand);
    });

    switch (opt.sort) {
    case ParticleSortMode::None:
        break;
    case ParticleSortMode::BackToFront:
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate &a, const Candidate &b) { return a.dist2 > b.dist2; });
        break;
    case ParticleSortMode::FrontToBack:
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate &a, const Candidate &b) { return a.dist2 < b.dist2; });
        break;
    case ParticleSortMode::ByAge:
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate &a, const Candidate &b) { return a.age < b.age; });
        break;
    }

    if (opt.max_instances > 0 && candidates.size() > opt.max_instances) {
        st.truncated = static_cast<u32>(candidates.size() - opt.max_instances);
        candidates.resize(opt.max_instances);
    }
    out.reserve(candidates.size());
    for (const Candidate &c : candidates) out.push_back(c.inst);
    st.emitted = static_cast<u32>(out.size());
    if (stats) *stats = st;
    return st.emitted;
}

}  // namespace octa::particle
