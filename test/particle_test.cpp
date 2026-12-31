#include "core/log.h"
#include "core/math.h"
#include "particle/particle.h"
#include "particle/particle_gpu.h"
#include "particle/particle_io.h"
#include "particle/particle_renderer.h"
#include "platform/window.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

using namespace octa;
using namespace octa::particle;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

static const f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
static const f32 kInf = std::numeric_limits<f32>::infinity();

static std::string g_out_dir = "build/particle_test";

static std::string out_file(const char *name)
{
    return g_out_dir + "/" + name;
}

static void ensure_out_dir()
{
    std::error_code ec;
    std::filesystem::create_directories(g_out_dir, ec);
    if (ec) {
        std::error_code ec2;
        const std::filesystem::path fallback =
            std::filesystem::temp_directory_path(ec2) / "octa_particle_test";
        std::filesystem::create_directories(fallback, ec2);
        if (!ec2) g_out_dir = fallback.string();
    }
}

static bool near_f(f32 a, f32 b, f32 eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

static bool near_v(const vec3 &a, const vec3 &b, f32 eps = 1e-3f)
{
    return near_f(a.x, b.x, eps) && near_f(a.y, b.y, eps) && near_f(a.z, b.z, eps);
}

static f32 angle_between(const vec3 &a, const vec3 &b)
{
    const f32 la = a.length();
    const f32 lb = b.length();
    if (la < 1e-9f || lb < 1e-9f) return 0.0f;
    const f32 c = clampf(a.dot(b) / (la * lb), -1.0f, 1.0f);
    return std::acos(c);
}

static Particle make_basic_particle(const vec3 &pos = {}, const vec3 &vel = {},
                                    f32 life = 100.0f)
{
    Particle p{};
    p.pos = pos;
    p.vel = vel;
    p.life = life;
    p.size_start = 1.0f;
    p.size_end = 1.0f;
    return p;
}

static std::vector<Particle> burst_sample(const EmitterParams &ep, u32 count,
                                          u32 pool_cap = 2048)
{
    ParticlePool pool(pool_cap);
    EmitterParams p = ep;
    p.rate = 0.0f;
    p.burst_count = count;
    p.burst_interval = 0.0f;
    Emitter em{};
    init_emitter(em, p);
    emit_step(em, pool, 0.01f);
    std::vector<Particle> out;
    pool.for_each([&](const Particle &pt, ParticleHandle) { out.push_back(pt); });
    return out;
}

static void test_pool()
{
    ParticlePool pool(4);
    CHECK(pool.capacity() == 4);
    CHECK(pool.count() == 0);
    CHECK(pool.dropped_total() == 0);
    CHECK(pool.rejected_total() == 0);

    Particle p = make_basic_particle({1.0f, 2.0f, 3.0f});
    ParticleHandle h[4];
    for (int i = 0; i < 4; ++i) {
        h[i] = pool.spawn(p);
        CHECK(h[i].valid());
        CHECK(pool.alive(h[i]));
    }
    CHECK(pool.count() == 4);
    CHECK(pool.reserved_slots() == 4);

    const ParticleHandle over = pool.spawn(p);
    CHECK(!over.valid());
    CHECK(pool.dropped_total() == 1);
    CHECK(pool.count() == 4);

    CHECK(pool.get(h[2]) != nullptr);
    CHECK(pool.get(h[2])->pos.x == 1.0f);
    CHECK(pool.destroy(h[2]));
    CHECK(pool.count() == 3);
    CHECK(!pool.alive(h[2]));
    CHECK(pool.get(h[2]) == nullptr);
    CHECK(!pool.destroy(h[2]));
    CHECK(pool.count() == 3);

    const ParticleHandle reused = pool.spawn(p);
    CHECK(reused.valid());
    CHECK(reused.index == h[2].index);
    CHECK(reused.generation != h[2].generation);
    CHECK(!pool.alive(h[2]));
    CHECK(pool.alive(reused));
    CHECK(pool.count() == 4);
    CHECK(pool.reserved_slots() == 4);

    const ParticleHandle oob{1000u, 1u};
    CHECK(!pool.alive(oob));
    CHECK(pool.get(oob) == nullptr);
    CHECK(!pool.destroy(oob));
    const ParticleHandle zero{};
    CHECK(!zero.valid());
    CHECK(!pool.alive(zero));

    Particle bad = p;
    bad.life = 0.0f;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    CHECK(pool.rejected_total() == 1);
    bad = p;
    bad.life = kNaN;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    CHECK(pool.rejected_total() == 2);
    bad = p;
    bad.pos.x = kInf;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    bad = p;
    bad.size_start = -1.0f;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    bad = p;
    bad.drag = -0.1f;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    bad = p;
    bad.color_start.a = kNaN;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    bad = p;
    bad.age = -1.0f;
    CHECK(!particle_params_valid(bad));
    CHECK(!pool.spawn(bad).valid());
    CHECK(pool.rejected_total() == 7);
    CHECK(particle_params_valid(p));

    u32 visited = 0;
    pool.for_each([&](Particle &pt, ParticleHandle) {
        pt.age += 0.5f;
        ++visited;
    });
    CHECK(visited == 4);
    f32 age_sum = 0.0f;
    pool.for_each([&](const Particle &pt, ParticleHandle) { age_sum += pt.age; });
    CHECK(near_f(age_sum, 2.0f));

    pool.clear();
    CHECK(pool.count() == 0);
    CHECK(pool.reserved_slots() == 0);
    CHECK(!pool.alive(h[0]));
    CHECK(!pool.alive(reused));
    const ParticleHandle after = pool.spawn(p);
    CHECK(after.valid());
    CHECK(after.index == 0);
    CHECK(after.generation != h[0].generation);
    CHECK(pool.count() == 1);

    ParticlePool empty(0);
    CHECK(empty.capacity() == 0);
    CHECK(empty.count() == 0);
    CHECK(!empty.spawn(p).valid());
    CHECK(empty.dropped_total() == 1);
}

static void test_emitter()
{
    // rate accumulation
    {
        ParticlePool pool(1024);
        EmitterParams ep;
        ep.rate = 10.0f;
        ep.speed_min = ep.speed_max = 1.0f;
        ep.life_min = ep.life_max = 2.0f;
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 0.5f) == 5);
        CHECK(pool.count() == 5);
        CHECK(emit_step(em, pool, 0.05f) == 0);
        CHECK(emit_step(em, pool, 0.05f) == 1);
        CHECK(pool.count() == 6);
        CHECK(em.emitted_total == 6);
        for (int i = 0; i < 10; ++i) emit_step(em, pool, 0.1f);
        CHECK(pool.count() == 16);
        CHECK(em.emitted_total == 16);
    }
    // burst single + periodic
    {
        ParticlePool pool(1024);
        EmitterParams bp;
        bp.rate = 0.0f;
        bp.burst_count = 7;
        bp.burst_interval = 0.0f;
        Emitter be{};
        init_emitter(be, bp);
        CHECK(emit_step(be, pool, 0.1f) == 7);
        CHECK(pool.count() == 7);
        CHECK(emit_step(be, pool, 1.0f) == 0);
        CHECK(pool.count() == 7);

        ParticlePool p2(1024);
        EmitterParams ip;
        ip.rate = 0.0f;
        ip.burst_count = 4;
        ip.burst_interval = 0.25f;
        Emitter ie{};
        init_emitter(ie, ip);
        CHECK(emit_step(ie, p2, 0.1f) == 4);
        CHECK(emit_step(ie, p2, 0.1f) == 0);
        CHECK(emit_step(ie, p2, 0.1f) == 0);
        CHECK(emit_step(ie, p2, 0.1f) == 4);
        CHECK(p2.count() == 8);
        CHECK(emit_step(ie, p2, 0.5f) >= 8);
        CHECK(p2.count() >= 16);
    }
    // shape: Point
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Point;
        ep.position = {1.0f, 2.0f, 3.0f};
        ep.speed_min = ep.speed_max = 0.0f;
        auto pts = burst_sample(ep, 32);
        CHECK(pts.size() == 32);
        bool all_point = true;
        for (const Particle &p : pts) {
            if (!near_v(p.pos, ep.position, 1e-6f)) all_point = false;
            if (!near_v(p.vel, {}, 1e-6f)) all_point = false;
        }
        CHECK(all_point);
    }
    // shape: Sphere / SphereShell / Hemisphere
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Sphere;
        ep.position = {1.0f, 2.0f, 3.0f};
        ep.radius = 2.0f;
        ep.speed_min = ep.speed_max = 0.0f;
        auto pts = burst_sample(ep, 600);
        CHECK(pts.size() == 600);
        bool inside = true;
        bool near_center = false;
        bool near_shell = false;
        vec3 mean{};
        for (const Particle &p : pts) {
            const f32 r = (p.pos - ep.position).length();
            if (r > 2.0f + 1e-4f) inside = false;
            if (r < 0.9f) near_center = true;
            if (r > 1.9f) near_shell = true;
            mean += p.pos;
        }
        mean = mean / static_cast<f32>(pts.size());
        CHECK(inside);
        CHECK(near_center);
        CHECK(near_shell);
        CHECK(near_v(mean, ep.position, 0.15f));

        ep.shape = EmitterShape::SphereShell;
        pts = burst_sample(ep, 400);
        bool shell_ok = true;
        for (const Particle &p : pts) {
            if (!near_f((p.pos - ep.position).length(), 2.0f, 1e-3f)) shell_ok = false;
        }
        CHECK(shell_ok);

        ep.shape = EmitterShape::Hemisphere;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        pts = burst_sample(ep, 500);
        bool hemi_ok = true;
        bool hemi_top = false;
        bool hemi_low = false;
        for (const Particle &p : pts) {
            if (p.pos.y < -1e-4f) hemi_ok = false;
            if (!near_f(p.pos.length(), 2.0f, 1e-3f)) hemi_ok = false;
            if (p.pos.y > 1.5f) hemi_top = true;
            if (p.pos.y < 0.5f) hemi_low = true;
        }
        CHECK(hemi_ok);
        CHECK(hemi_top);
        CHECK(hemi_low);
    }
    // shape: Box
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Box;
        ep.position = {0.0f, 0.0f, 0.0f};
        ep.box_extent = {1.0f, 2.0f, 3.0f};
        ep.speed_min = ep.speed_max = 0.0f;
        auto pts = burst_sample(ep, 600);
        bool inside = true;
        bool big_x = false, big_y = false, big_z = false;
        vec3 mean{};
        for (const Particle &p : pts) {
            if (std::fabs(p.pos.x) > 1.0f + 1e-4f || std::fabs(p.pos.y) > 2.0f + 1e-4f ||
                std::fabs(p.pos.z) > 3.0f + 1e-4f)
                inside = false;
            if (std::fabs(p.pos.x) > 0.8f) big_x = true;
            if (std::fabs(p.pos.y) > 1.6f) big_y = true;
            if (std::fabs(p.pos.z) > 2.4f) big_z = true;
            mean += p.pos;
        }
        mean = mean / static_cast<f32>(pts.size());
        CHECK(inside);
        CHECK(big_x);
        CHECK(big_y);
        CHECK(big_z);
        CHECK(near_v(mean, {}, 0.25f));
    }
    // shape: Cone
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Cone;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.height = 2.0f;
        ep.cone_angle = 0.5f;
        ep.speed_min = ep.speed_max = 0.0f;
        auto pts = burst_sample(ep, 600);
        bool ok = true;
        bool high = false;
        bool wide = false;
        for (const Particle &p : pts) {
            const f32 dy = p.pos.y;
            const f32 hr = std::sqrt(p.pos.x * p.pos.x + p.pos.z * p.pos.z);
            if (dy < -1e-4f || dy > 2.0f + 1e-4f) ok = false;
            if (hr > std::tan(0.5f) * dy + 1e-3f) ok = false;
            if (dy > 1.5f) high = true;
            if (hr > 0.3f) wide = true;
        }
        CHECK(ok);
        CHECK(high);
        CHECK(wide);
    }
    // shape: Disc / Ring / Line
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Disc;
        ep.position = {0.0f, 5.0f, 0.0f};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.radius = 2.0f;
        ep.inner_radius = 0.0f;
        ep.speed_min = ep.speed_max = 0.0f;
        auto pts = burst_sample(ep, 600);
        bool ok = true;
        bool outer = false;
        bool inner = false;
        f32 rsum = 0.0f;
        for (const Particle &p : pts) {
            if (!near_f(p.pos.y, 5.0f, 1e-4f)) ok = false;
            const f32 r = std::sqrt(p.pos.x * p.pos.x + p.pos.z * p.pos.z);
            if (r > 2.0f + 1e-3f) ok = false;
            if (r > 1.8f) outer = true;
            if (r < 0.5f) inner = true;
            rsum += r;
        }
        CHECK(ok);
        CHECK(outer);
        CHECK(inner);
        CHECK(near_f(rsum / static_cast<f32>(pts.size()), 4.0f / 3.0f, 0.15f));

        ep.shape = EmitterShape::Ring;
        ep.inner_radius = 1.5f;
        pts = burst_sample(ep, 400);
        bool ring_ok = true;
        bool rlow = false;
        bool rhigh = false;
        for (const Particle &p : pts) {
            const f32 r = std::sqrt(p.pos.x * p.pos.x + p.pos.z * p.pos.z);
            if (r < 1.5f - 1e-3f || r > 2.0f + 1e-3f) ring_ok = false;
            if (r < 1.6f) rlow = true;
            if (r > 1.9f) rhigh = true;
        }
        CHECK(ring_ok);
        CHECK(rlow);
        CHECK(rhigh);

        EmitterParams lp;
        lp.shape = EmitterShape::Line;
        lp.position = {3.0f, 0.0f, 0.0f};
        lp.direction = {0.0f, 1.0f, 0.0f};
        lp.height = 2.0f;
        lp.speed_min = lp.speed_max = 0.0f;
        auto lpts = burst_sample(lp, 400);
        bool line_ok = true;
        bool ylow = false;
        bool yhigh = false;
        for (const Particle &p : lpts) {
            if (!near_f(p.pos.x, 3.0f, 1e-4f) || !near_f(p.pos.z, 0.0f, 1e-4f)) line_ok = false;
            if (p.pos.y < -1e-4f || p.pos.y > 2.0f + 1e-4f) line_ok = false;
            if (p.pos.y < 0.3f) ylow = true;
            if (p.pos.y > 1.7f) yhigh = true;
        }
        CHECK(line_ok);
        CHECK(ylow);
        CHECK(yhigh);
    }
    // velocity distribution
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Point;
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.speed_min = 3.0f;
        ep.speed_max = 5.0f;
        ep.spread = 0.4f;
        auto pts = burst_sample(ep, 500);
        bool ok = true;
        bool slow = false;
        bool fast = false;
        bool angled = false;
        f32 max_ang = 0.0f;
        for (const Particle &p : pts) {
            const f32 sp = p.vel.length();
            if (sp < 3.0f - 1e-3f || sp > 5.0f + 1e-3f) ok = false;
            if (sp < 3.3f) slow = true;
            if (sp > 4.7f) fast = true;
            const f32 ang = angle_between(p.vel, ep.direction);
            if (ang > 0.4f + 1e-3f) ok = false;
            if (ang > 0.15f) angled = true;
            if (ang > max_ang) max_ang = ang;
        }
        CHECK(ok);
        CHECK(slow);
        CHECK(fast);
        CHECK(angled);
        CHECK(max_ang > 0.3f);

        ep.spread = 0.0f;
        pts = burst_sample(ep, 100);
        bool collinear = true;
        for (const Particle &p : pts) {
            if (!near_f(p.vel.x, 0.0f, 1e-4f) || !near_f(p.vel.z, 0.0f, 1e-4f) || p.vel.y <= 0.0f)
                collinear = false;
        }
        CHECK(collinear);

        ep.speed_min = ep.speed_max = 0.0f;
        pts = burst_sample(ep, 32);
        bool still = true;
        for (const Particle &p : pts) {
            if (!near_v(p.vel, {}, 1e-6f)) still = false;
        }
        CHECK(still);
    }
    // random attribute ranges
    {
        EmitterParams ep;
        ep.life_min = 1.0f;
        ep.life_max = 2.0f;
        ep.rotation_min = 0.0f;
        ep.rotation_max = 1.0f;
        ep.spin_min = -2.0f;
        ep.spin_max = 2.0f;
        ep.size_start = 0.3f;
        ep.size_end = 0.1f;
        ep.color_start = {1.0f, 0.5f, 0.25f, 1.0f};
        ep.color_end = {0.0f, 0.0f, 0.0f, 0.0f};
        ep.drag = 0.4f;
        ep.gravity_scale = 0.25f;
        auto pts = burst_sample(ep, 400);
        bool ok = true;
        bool low_life = false;
        bool high_life = false;
        for (const Particle &p : pts) {
            if (p.life < 1.0f - 1e-4f || p.life > 2.0f + 1e-4f) ok = false;
            if (p.rotation < -1e-4f || p.rotation > 1.0f + 1e-4f) ok = false;
            if (p.spin < -2.0f - 1e-4f || p.spin > 2.0f + 1e-4f) ok = false;
            if (!near_f(p.size_start, 0.3f) || !near_f(p.size_end, 0.1f)) ok = false;
            if (!near_f(p.color_start.g, 0.5f) || !near_f(p.color_end.a, 0.0f)) ok = false;
            if (!near_f(p.drag, 0.4f) || !near_f(p.gravity_scale, 0.25f)) ok = false;
            if (p.life < 1.4f) low_life = true;
            if (p.life > 1.6f) high_life = true;
        }
        CHECK(ok);
        CHECK(low_life);
        CHECK(high_life);
    }
    // determinism / seed differences
    {
        EmitterParams ep;
        ep.shape = EmitterShape::Sphere;
        ep.radius = 1.0f;
        ep.rate = 0.0f;
        ep.burst_count = 20;
        ep.seed = 12345u;
        auto a = burst_sample(ep, 20);
        auto b = burst_sample(ep, 20);
        CHECK(a.size() == b.size());
        bool same = true;
        for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
            if (!near_v(a[i].pos, b[i].pos, 1e-6f) || !near_v(a[i].vel, b[i].vel, 1e-6f) ||
                !near_f(a[i].life, b[i].life, 1e-6f) || !near_f(a[i].rotation, b[i].rotation, 1e-6f))
                same = false;
        }
        CHECK(same);
        ep.seed = 999u;
        auto c = burst_sample(ep, 20);
        bool diff = false;
        for (std::size_t i = 0; i < a.size() && i < c.size(); ++i) {
            if (!near_v(a[i].pos, c[i].pos, 1e-5f)) diff = true;
        }
        CHECK(diff);
    }
    // rand01 hook overrides randomness
    {
        struct RandCtx {
            int calls = 0;
        } rc;
        ParticleHooks hooks{};
        hooks.ctx = &rc;
        hooks.rand01 = [](void *ctx) -> f32 {
            auto *c = static_cast<RandCtx *>(ctx);
            ++c->calls;
            return 0.5f;
        };
        EmitterParams ep;
        ep.shape = EmitterShape::Point;
        ep.speed_min = 2.0f;
        ep.speed_max = 6.0f;
        ep.spread = 0.0f;
        ep.life_min = 1.0f;
        ep.life_max = 3.0f;
        ep.rotation_min = 0.0f;
        ep.rotation_max = 2.0f;
        ep.rate = 4.0f;
        ParticlePool pool(64);
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 1.0f, &hooks) == 4);
        CHECK(rc.calls > 0);
        bool ok = true;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            if (!near_f(p.life, 2.0f, 1e-4f)) ok = false;
            if (!near_f(p.vel.y, 4.0f, 1e-4f) || !near_f(p.vel.x, 0.0f, 1e-4f) ||
                !near_f(p.vel.z, 0.0f, 1e-4f))
                ok = false;
            if (!near_f(p.rotation, 1.0f, 1e-4f)) ok = false;
        });
        CHECK(ok);
    }
    // emit hook takeover
    {
        struct EmitCtx {
            int calls = 0;
        } ec;
        ParticleHooks hooks{};
        hooks.ctx = &ec;
        hooks.emit = [](void *ctx, Emitter &em, ParticlePool &pool, f32 dt, u32 &out_count) -> bool {
            auto *c = static_cast<EmitCtx *>(ctx);
            ++c->calls;
            (void)dt;
            (void)em;
            out_count = 0;
            Particle custom = make_basic_particle({9.0f, 9.0f, 9.0f}, {}, 42.0f);
            if (pool.spawn(custom).valid()) out_count = 1;
            return true;
        };
        EmitterParams ep;
        ep.rate = 50.0f;
        ep.burst_count = 10;
        ParticlePool pool(256);
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 1.0f, &hooks) == 1);
        CHECK(ec.calls == 1);
        CHECK(pool.count() == 1);
        CHECK(em.emitted_total == 1);
        const Particle *p = nullptr;
        pool.for_each([&](const Particle &pt, ParticleHandle) { p = &pt; });
        CHECK(p != nullptr && near_f(p->life, 42.0f));
    }
    // on_spawn reject / modify
    {
        struct SpawnCtx {
            bool reject = true;
            int calls = 0;
        } sc;
        ParticleHooks hooks{};
        hooks.ctx = &sc;
        hooks.on_spawn = [](void *ctx, Particle &p, const EmitterParams &) -> bool {
            auto *c = static_cast<SpawnCtx *>(ctx);
            ++c->calls;
            if (c->reject) return false;
            p.life = 9.0f;
            return true;
        };
        EmitterParams ep;
        ep.rate = 10.0f;
        ParticlePool pool(64);
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 0.5f, &hooks) == 0);
        CHECK(pool.count() == 0);
        CHECK(sc.calls == 5);
        CHECK(em.spawn_rejected_total == 5);
        sc.reject = false;
        CHECK(emit_step(em, pool, 0.5f, &hooks) == 5);
        CHECK(pool.count() == 5);
        bool modified = true;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            if (!near_f(p.life, 9.0f)) modified = false;
        });
        CHECK(modified);
    }
    // pool full handling / huge rate guard
    {
        ParticlePool small(3);
        EmitterParams ep;
        ep.rate = 100.0f;
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, small, 1.0f) == 3);
        CHECK(small.count() == 3);
        CHECK(emit_step(em, small, 1.0f) == 0);
        CHECK(small.count() == 3);

        ParticlePool tiny(5);
        EmitterParams hp;
        hp.rate = 1.0e9f;
        Emitter he{};
        init_emitter(he, hp);
        CHECK(emit_step(he, tiny, 1.0f) == 5);
        CHECK(tiny.count() == 5);
    }
    // bad parameters rejected
    {
        ParticlePool pool(64);
        EmitterParams ep;
        ep.rate = 10.0f;
        CHECK(emitter_params_valid(ep));
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 0.0f) == 0);
        CHECK(emit_step(em, pool, -1.0f) == 0);
        CHECK(emit_step(em, pool, kNaN) == 0);
        CHECK(pool.count() == 0);

        auto expect_reject = [&](auto mutate) {
            EmitterParams bad = ep;
            mutate(bad);
            CHECK(!emitter_params_valid(bad));
            ParticlePool p(16);
            Emitter e2{};
            init_emitter(e2, bad);
            CHECK(emit_step(e2, p, 1.0f) == 0);
            CHECK(p.count() == 0);
        };
        expect_reject([](EmitterParams &p) { p.rate = -1.0f; });
        expect_reject([](EmitterParams &p) { p.rate = kNaN; });
        expect_reject([](EmitterParams &p) { p.life_min = 0.0f; });
        expect_reject([](EmitterParams &p) { p.life_max = 0.5f; });
        expect_reject([](EmitterParams &p) { p.speed_min = -1.0f; });
        expect_reject([](EmitterParams &p) { p.speed_max = 0.5f; });
        expect_reject([](EmitterParams &p) { p.spread = 4.0f; });
        expect_reject([](EmitterParams &p) { p.cone_angle = 2.0f; });
        expect_reject([](EmitterParams &p) { p.radius = 1.0f; p.inner_radius = 2.0f; });
        expect_reject([](EmitterParams &p) { p.burst_interval = -0.5f; });
        expect_reject([](EmitterParams &p) { p.drag = -0.1f; });
        expect_reject([](EmitterParams &p) { p.size_start = -0.1f; });
        expect_reject([](EmitterParams &p) { p.position.x = kNaN; });
    }
}

static void test_simulation()
{
    // gravity + fixed substeps
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 200;
        const u32 steps = step_simulation(pool, sp, nullptr, 0, 1.0f);
        CHECK(steps >= 100 && steps <= 101);
        const Particle *p = pool.get(h);
        CHECK(p != nullptr);
        CHECK(near_f(p->age, 1.0f, 2e-3f));
        CHECK(near_f(p->vel.y, -10.0f, 0.02f));
        // semi-implicit Euler: sum_{i=1..100} (-10 * i * 0.01) * 0.01 = -5.05
        CHECK(near_f(p->pos.y, -5.05f, 0.05f));
    }
    // gravity_scale zero keeps particle still
    {
        ParticlePool pool(8);
        Particle p = make_basic_particle({1.0f, 2.0f, 3.0f}, {}, 10.0f);
        p.gravity_scale = 0.0f;
        const ParticleHandle h = pool.spawn(p);
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 200;
        step_simulation(pool, sp, nullptr, 0, 1.0f);
        CHECK(near_v(pool.get(h)->pos, {1.0f, 2.0f, 3.0f}, 1e-5f));
        CHECK(near_v(pool.get(h)->vel, {}, 1e-5f));
    }
    // drag exponential decay
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {10.0f, 0.0f, 0.0f}, 10.0f));
        SimulationParams sp;
        sp.gravity = {};
        sp.global_drag = 2.0f;
        sp.fixed_dt = 0.001f;
        sp.max_substeps = 2000;
        step_simulation(pool, sp, nullptr, 0, 1.0f);
        const Particle *p = pool.get(h);
        CHECK(near_f(p->vel.x, 10.0f * std::exp(-2.0f), 0.01f));
        CHECK(near_f(p->pos.x, 5.0f * (1.0f - std::exp(-2.0f)), 0.05f));
    }
    // max_speed clamp
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -1000.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 50;
        sp.max_speed = 3.0f;
        step_simulation(pool, sp, nullptr, 0, 0.5f);
        CHECK(near_f(pool.get(h)->vel.length(), 3.0f, 1e-3f));
    }
    // fixed step equivalence
    {
        ParticlePool pa(8);
        ParticlePool pb(8);
        const ParticleHandle ha = pa.spawn(make_basic_particle({1.0f, 0.0f, 0.0f}, {2.0f, 3.0f, 0.0f}, 10.0f));
        const ParticleHandle hb = pb.spawn(make_basic_particle({1.0f, 0.0f, 0.0f}, {2.0f, 3.0f, 0.0f}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -9.81f, 0.0f};
        sp.fixed_dt = 0.02f;
        sp.max_substeps = 16;
        CHECK(step_simulation(pa, sp, nullptr, 0, 0.1f) == 5);
        u32 total_steps = 0;
        for (int i = 0; i < 5; ++i) total_steps += step_simulation(pb, sp, nullptr, 0, 0.02f);
        CHECK(total_steps == 5);
        const Particle *pa_p = pa.get(ha);
        const Particle *pb_p = pb.get(hb);
        CHECK(near_v(pa_p->pos, pb_p->pos, 1e-4f));
        CHECK(near_v(pa_p->vel, pb_p->vel, 1e-4f));
        CHECK(near_f(pa_p->age, pb_p->age, 1e-4f));
    }
    // substep cap drops excess time
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 5;
        CHECK(step_simulation(pool, sp, nullptr, 0, 1.0f) == 5);
        const Particle *p = pool.get(h);
        CHECK(near_f(p->age, 0.05f, 1e-4f));
        CHECK(near_f(p->vel.y, -0.5f, 1e-3f));
    }
    // dt smaller than fixed step takes one step
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.1f;
        sp.max_substeps = 8;
        CHECK(step_simulation(pool, sp, nullptr, 0, 0.02f) == 1);
        CHECK(near_f(pool.get(h)->age, 0.02f, 1e-5f));
    }
    // rotation / spin
    {
        ParticlePool pool(8);
        Particle p = make_basic_particle({}, {}, 10.0f);
        p.spin = kPi * 0.5f;
        const ParticleHandle h = pool.spawn(p);
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 100;
        step_simulation(pool, sp, nullptr, 0, 1.0f);
        CHECK(near_f(pool.get(h)->rotation, kPi * 0.5f, 0.01f));
    }
    // bad sim params
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 8;
        CHECK(step_simulation(pool, sp, nullptr, 0, 0.0f) == 0);
        CHECK(step_simulation(pool, sp, nullptr, 0, -1.0f) == 0);
        CHECK(step_simulation(pool, sp, nullptr, 0, kNaN) == 0);
        SimulationParams bad = sp;
        bad.fixed_dt = 0.0f;
        CHECK(step_simulation(pool, bad, nullptr, 0, 0.1f) == 0);
        bad = sp;
        bad.fixed_dt = kNaN;
        CHECK(step_simulation(pool, bad, nullptr, 0, 0.1f) == 0);
        bad = sp;
        bad.gravity.x = kNaN;
        CHECK(step_simulation(pool, bad, nullptr, 0, 0.1f) == 0);
        bad = sp;
        bad.global_drag = -1.0f;
        CHECK(step_simulation(pool, bad, nullptr, 0, 0.1f) == 0);
        bad = sp;
        bad.max_speed = kNaN;
        CHECK(step_simulation(pool, bad, nullptr, 0, 0.1f) == 0);
        ForceField dummy{};
        CHECK(step_simulation(pool, sp, nullptr, 1, 0.01f) == 0);
        CHECK(step_simulation(pool, sp, &dummy, 1, 0.01f) == 1);
        const Particle *p = pool.get(h);
        CHECK(p != nullptr && near_f(p->age, 0.01f, 1e-5f));
    }
    // expiry / kill_expired=false
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 0.2f));
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.05f;
        sp.max_substeps = 32;
        step_simulation(pool, sp, nullptr, 0, 0.5f);
        CHECK(pool.count() == 0);
        CHECK(!pool.alive(h));

        ParticlePool keep(8);
        const ParticleHandle hk = keep.spawn(make_basic_particle({}, {}, 0.2f));
        sp.kill_expired = false;
        step_simulation(keep, sp, nullptr, 0, 0.5f);
        CHECK(keep.count() == 1);
        CHECK(keep.alive(hk));
        CHECK(keep.get(hk)->age > 0.45f);
    }
}

static void test_force_fields()
{
    // Directional global
    {
        ForceField f;
        f.type = ForceFieldType::Directional;
        f.vector = {0.0f, 5.0f, 0.0f};
        CHECK(near_v(evaluate_force_field(f, {100.0f, -50.0f, 3.0f}), {0.0f, 5.0f, 0.0f}, 1e-5f));
        f.radius = 2.0f;
        f.origin = {};
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {0.0f, 5.0f, 0.0f}, 1e-5f));
        CHECK(near_v(evaluate_force_field(f, {3.0f, 0.0f, 0.0f}), {}, 1e-6f));
        CHECK(near_v(evaluate_force_field(f, {2.0f, 0.0f, 0.0f}), {}, 1e-6f));
        f.falloff = 1.0f;
        f.vector = {4.0f, 0.0f, 0.0f};
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {2.0f, 0.0f, 0.0f}, 1e-5f));
        f.falloff = 2.0f;
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {1.0f, 0.0f, 0.0f}, 1e-5f));
    }
    // Radial
    {
        ForceField f;
        f.type = ForceFieldType::Radial;
        f.origin = {};
        f.strength = 10.0f;
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {10.0f, 0.0f, 0.0f}, 1e-4f));
        CHECK(near_v(evaluate_force_field(f, {0.0f, 2.0f, 0.0f}), {0.0f, 10.0f, 0.0f}, 1e-4f));
        f.strength = -10.0f;
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {-10.0f, 0.0f, 0.0f}, 1e-4f));
        CHECK(near_v(evaluate_force_field(f, {0.0f, 0.0f, 0.0f}), {}, 1e-6f));
        f.strength = 10.0f;
        f.radius = 5.0f;
        f.falloff = 1.0f;
        CHECK(near_v(evaluate_force_field(f, {4.0f, 0.0f, 0.0f}), {2.0f, 0.0f, 0.0f}, 1e-4f));
        CHECK(near_v(evaluate_force_field(f, {6.0f, 0.0f, 0.0f}), {}, 1e-6f));
    }
    // Vortex
    {
        ForceField f;
        f.type = ForceFieldType::Vortex;
        f.origin = {};
        f.axis = {0.0f, 1.0f, 0.0f};
        f.strength = 2.0f;
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {0.0f, 0.0f, -2.0f}, 1e-4f));
        CHECK(near_v(evaluate_force_field(f, {0.0f, 1.0f, 0.0f}), {}, 1e-6f));
        CHECK(near_v(evaluate_force_field(f, {0.0f, 0.0f, 1.0f}), {2.0f, 0.0f, 0.0f}, 1e-4f));
        f.radius = 3.0f;
        f.falloff = 1.0f;
        CHECK(near_v(evaluate_force_field(f, {2.0f, 0.0f, 0.0f}), {0.0f, 0.0f, -4.0f / 3.0f}, 1e-3f));
        CHECK(near_v(evaluate_force_field(f, {4.0f, 0.0f, 0.0f}), {}, 1e-6f));
    }
    // NaN fields return zero
    {
        ForceField f;
        f.type = ForceFieldType::Radial;
        f.strength = kNaN;
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {}, 1e-6f));
        f.type = ForceFieldType::Directional;
        f.strength = 1.0f;
        f.vector = {kNaN, 0.0f, 0.0f};
        CHECK(near_v(evaluate_force_field(f, {1.0f, 0.0f, 0.0f}), {}, 1e-6f));
    }
    // integration with directional field
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 10.0f));
        ForceField f;
        f.type = ForceFieldType::Directional;
        f.vector = {0.0f, 5.0f, 0.0f};
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 200;
        step_simulation(pool, sp, &f, 1, 1.0f);
        const Particle *p = pool.get(h);
        CHECK(near_f(p->vel.y, 5.0f, 0.02f));
        CHECK(near_f(p->pos.y, 2.525f, 0.05f));
        CHECK(near_f(p->vel.x, 0.0f, 1e-5f));
    }
    // stacking fields
    {
        ParticlePool pool(8);
        const ParticleHandle h = pool.spawn(make_basic_particle({1.0f, 0.0f, 0.0f}, {}, 10.0f));
        ForceField fs[2];
        fs[0].type = ForceFieldType::Directional;
        fs[0].vector = {5.0f, 0.0f, 0.0f};
        fs[1].type = ForceFieldType::Radial;
        fs[1].strength = -10.0f;
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.005f;
        sp.max_substeps = 100;
        step_simulation(pool, sp, fs, 2, 0.5f);
        const Particle *p = pool.get(h);
        CHECK(p->vel.x < -1.0f);
        CHECK(std::fabs(p->vel.y) < 1e-4f && std::fabs(p->vel.z) < 1e-4f);
    }
}

static void test_collision()
{
    // plane bounce (binary-exact steps)
    {
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({0.0f, 1.0f, 0.0f}, {2.0f, -4.0f, 0.0f}, 10.0f));
        PlaneCollision pc;
        pc.height = 0.0f;
        pc.restitution = 0.5f;
        pc.friction = 0.5f;
        ParticleHooks hooks{};
        hooks.ctx = &pc;
        hooks.collide = collide_plane_y;
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.0625f;
        sp.max_substeps = 64;
        CHECK(step_simulation(pool, sp, nullptr, 0, 0.375f, &hooks) == 6);
        const Particle *p = pool.get(h);
        CHECK(p != nullptr);
        CHECK(near_f(p->pos.y, 0.125f, 1e-3f));
        CHECK(near_f(p->vel.y, 2.0f, 1e-3f));
        CHECK(near_f(p->vel.x, 1.0f, 1e-3f));
        CHECK(near_f(p->pos.x, 0.6875f, 1e-3f));
    }
    // no collision without hook
    {
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({0.0f, 1.0f, 0.0f}, {0.0f, -10.0f, 0.0f}, 10.0f));
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 64;
        step_simulation(pool, sp, nullptr, 0, 0.2f);
        CHECK(pool.get(h)->pos.y < 0.0f);
    }
    // plane radius stops particle above ground
    {
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({0.0f, 0.5f, 0.0f}, {0.0f, -5.0f, 0.0f}, 10.0f));
        PlaneCollision pc;
        pc.height = 0.0f;
        pc.restitution = 0.0f;
        pc.radius = 0.25f;
        ParticleHooks hooks{};
        hooks.ctx = &pc;
        hooks.collide = collide_plane_y;
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 64;
        step_simulation(pool, sp, nullptr, 0, 0.2f, &hooks);
        CHECK(near_f(pool.get(h)->pos.y, 0.25f, 1e-4f));
    }
    // custom collide hook (wall at x = -1)
    {
        struct WallCtx {
            int hits = 0;
        } wc;
        ParticleHooks hooks{};
        hooks.ctx = &wc;
        hooks.collide = [](void *ctx, Particle &p, vec3 &next_pos, vec3 &out_normal, f32 dt) -> bool {
            (void)dt;
            auto *c = static_cast<WallCtx *>(ctx);
            if (next_pos.x >= -1.0f) return false;
            next_pos.x = -1.0f;
            out_normal = {1.0f, 0.0f, 0.0f};
            p.vel.x = std::fabs(p.vel.x) * 0.8f;
            ++c->hits;
            return true;
        };
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({0.0f, 0.0f, 0.0f}, {-4.0f, 0.0f, 0.0f}, 10.0f));
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.0625f;
        sp.max_substeps = 64;
        CHECK(step_simulation(pool, sp, nullptr, 0, 0.5f, &hooks) == 8);
        const Particle *p = pool.get(h);
        CHECK(wc.hits == 1);
        CHECK(p->pos.x >= -1.0f - 1e-5f);
        CHECK(near_f(p->vel.x, 3.2f, 1e-3f));
        CHECK(near_f(p->pos.x, -0.4f, 0.03f));
    }
}

static void test_hooks()
{
    // on_force override / default retention
    {
        struct ForceCtx {
            int mode = 1;
            int calls = 0;
        } fc;
        ParticleHooks hooks{};
        hooks.ctx = &fc;
        hooks.on_force = [](void *ctx, Particle &p, vec3 &io_accel, f32 dt,
                            const SimulationParams &) -> bool {
            auto *c = static_cast<ForceCtx *>(ctx);
            ++c->calls;
            (void)p;
            (void)dt;
            if (c->mode == 1) {
                io_accel = {0.0f, 20.0f, 0.0f};
                return true;
            }
            io_accel = {100.0f, 100.0f, 100.0f};
            return false;
        };
        SimulationParams sp;
        sp.gravity = {0.0f, -10.0f, 0.0f};
        sp.fixed_dt = 0.01f;
        sp.max_substeps = 100;

        ParticlePool pa(8);
        ParticleHandle ha = pa.spawn(make_basic_particle({}, {}, 10.0f));
        step_simulation(pa, sp, nullptr, 0, 0.5f, &hooks);
        CHECK(fc.calls == 50);
        CHECK(pa.get(ha)->vel.y > 0.0f);
        CHECK(pa.get(ha)->pos.y > 0.0f);

        fc.mode = 0;
        fc.calls = 0;
        ParticlePool pb(8);
        ParticleHandle hb = pb.spawn(make_basic_particle({}, {}, 10.0f));
        step_simulation(pb, sp, nullptr, 0, 0.5f, &hooks);
        CHECK(fc.calls == 50);
        CHECK(pb.get(hb)->vel.y < 0.0f);
        CHECK(pb.get(hb)->pos.y < 0.0f);
        CHECK(near_f(pb.get(hb)->vel.x, 0.0f, 1e-5f));
    }
    // on_death revive / remove
    {
        struct DeathCtx {
            int calls = 0;
            bool revive_always = true;
        } dc;
        ParticleHooks hooks{};
        hooks.ctx = &dc;
        hooks.on_death = [](void *ctx, Particle &p) -> bool {
            auto *c = static_cast<DeathCtx *>(ctx);
            ++c->calls;
            if (!c->revive_always) return true;
            p.age = 0.0f;
            return false;
        };
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({}, {}, 0.5f));
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.125f;
        sp.max_substeps = 64;
        step_simulation(pool, sp, nullptr, 0, 2.0f, &hooks);
        CHECK(pool.count() == 1);
        CHECK(pool.alive(h));
        CHECK(dc.calls == 4);

        dc.revive_always = false;
        dc.calls = 0;
        step_simulation(pool, sp, nullptr, 0, 0.5f, &hooks);
        CHECK(dc.calls == 1);
        CHECK(pool.count() == 0);
        CHECK(!pool.alive(h));
    }
    // render_visible filter in instance build
    {
        struct VisCtx {
            int calls = 0;
        } vc;
        ParticleHooks hooks{};
        hooks.ctx = &vc;
        hooks.render_visible = [](void *ctx, const Particle &p) -> bool {
            auto *c = static_cast<VisCtx *>(ctx);
            ++c->calls;
            return p.pos.x >= 0.0f;
        };
        ParticlePool pool(8);
        pool.spawn(make_basic_particle({1.0f, 0.0f, 0.0f}));
        pool.spawn(make_basic_particle({-1.0f, 0.0f, 0.0f}));
        pool.spawn(make_basic_particle({2.0f, 0.0f, 0.0f}));
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats, &hooks) == 2);
        CHECK(vc.calls == 3);
        CHECK(stats.culled_hook == 1);
        CHECK(stats.emitted == 2);
        bool only_pos = true;
        for (const ParticleInstance &i : insts) {
            if (i.x < 0.0f) only_pos = false;
        }
        CHECK(only_pos);
    }
}

static void test_instances()
{
    // interpolation at half life
    {
        ParticlePool pool(8);
        Particle p;
        p.pos = {1.0f, 2.0f, 3.0f};
        p.age = 0.5f;
        p.life = 1.0f;
        p.size_start = 2.0f;
        p.size_end = 4.0f;
        p.color_start = {0.0f, 0.0f, 0.0f, 0.0f};
        p.color_end = {1.0f, 2.0f, 3.0f, 4.0f};
        p.rotation = 0.7f;
        pool.spawn(p);
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 1);
        CHECK(insts.size() == 1);
        const ParticleInstance &i = insts[0];
        CHECK(near_f(i.x, 1.0f) && near_f(i.y, 2.0f) && near_f(i.z, 3.0f));
        CHECK(near_f(i.size, 3.0f, 1e-4f));
        CHECK(near_f(i.rotation, 0.7f, 1e-4f));
        CHECK(near_f(i.r, 0.5f, 1e-4f));
        CHECK(near_f(i.g, 1.0f, 1e-4f));
        CHECK(near_f(i.b, 1.5f, 1e-4f));
        CHECK(near_f(i.a, 2.0f, 1e-4f));
        CHECK(stats.alive == 1 && stats.emitted == 1);
    }
    // clamp at end of life with kill_expired=false, invisible cases
    {
        ParticlePool pool(8);
        Particle p;
        p.pos = {0.0f, 0.0f, 0.0f};
        p.age = 5.0f;
        p.life = 1.0f;
        p.size_start = 2.0f;
        p.size_end = 4.0f;
        p.color_start = {0.0f, 0.0f, 0.0f, 0.0f};
        p.color_end = {1.0f, 0.0f, 0.0f, 1.0f};
        pool.spawn(p);
        Particle zero_size;
        zero_size.size_start = 0.0f;
        zero_size.size_end = 0.0f;
        pool.spawn(zero_size);
        Particle zero_alpha;
        zero_alpha.color_start.a = 0.0f;
        zero_alpha.color_end.a = 0.0f;
        pool.spawn(zero_alpha);
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 1);
        CHECK(near_f(insts[0].size, 4.0f, 1e-4f));
        CHECK(near_f(insts[0].r, 1.0f, 1e-4f));
        CHECK(stats.culled_invisible == 2);
    }
    // distance cull and size_scale
    {
        ParticlePool pool(8);
        pool.spawn(make_basic_particle({0.0f, 0.0f, -4.0f}));
        pool.spawn(make_basic_particle({0.0f, 0.0f, -6.0f}));
        pool.spawn(make_basic_particle({0.0f, 0.0f, -1.0f}));
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        opt.eye = {};
        opt.max_distance = 5.0f;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 2);
        CHECK(stats.culled_distance == 1);
        opt.max_distance = 0.0f;
        opt.size_scale = 2.0f;
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 3);
        bool scaled = true;
        for (const ParticleInstance &i : insts) {
            if (!near_f(i.size, 2.0f, 1e-4f)) scaled = false;
        }
        CHECK(scaled);
    }
    // frustum culling with radius consideration
    {
        const mat4 view = mat4::look_at({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
        const mat4 proj = mat4::perspective(radians(60.0f), 1.0f, 0.1f, 100.0f);
        const mat4 vp = proj * view;
        ParticlePool pool(16);
        // inside view (z=-5)
        pool.spawn(make_basic_particle({0.0f, 0.0f, -5.0f}));
        // behind camera
        pool.spawn(make_basic_particle({0.0f, 0.0f, 5.0f}));
        // far side
        pool.spawn(make_basic_particle({100.0f, 0.0f, -5.0f}));
        // boundary: half-extent at z=-5 is 5*tan(30)=2.8868; center 3.0 with radius .25 overlaps
        Particle edge_on = make_basic_particle({3.0f, 0.0f, -5.0f});
        edge_on.size_start = edge_on.size_end = 0.5f;
        pool.spawn(edge_on);
        // center 3.3 with radius .25 fully outside
        Particle edge_off = make_basic_particle({3.3f, 0.0f, -5.0f});
        edge_off.size_start = edge_off.size_end = 0.5f;
        pool.spawn(edge_off);
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        opt.eye = {};
        opt.view_proj = &vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 2);
        CHECK(stats.culled_frustum == 3);
        CHECK(stats.alive == 5);
    }
    // sorting modes
    {
        ParticlePool pool(8);
        Particle a = make_basic_particle({0.0f, 0.0f, -1.0f});
        a.age = 0.3f;
        pool.spawn(a);
        Particle b = make_basic_particle({0.0f, 0.0f, -2.0f});
        b.age = 0.1f;
        pool.spawn(b);
        Particle c = make_basic_particle({0.0f, 0.0f, -3.0f});
        c.age = 0.2f;
        pool.spawn(c);
        std::vector<ParticleInstance> insts;
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        CHECK(build_particle_instances(pool, opt, insts) == 3);
        CHECK(near_f(insts[0].z, -1.0f) && near_f(insts[1].z, -2.0f) && near_f(insts[2].z, -3.0f));
        opt.sort = ParticleSortMode::BackToFront;
        CHECK(build_particle_instances(pool, opt, insts) == 3);
        CHECK(near_f(insts[0].z, -3.0f) && near_f(insts[1].z, -2.0f) && near_f(insts[2].z, -1.0f));
        opt.sort = ParticleSortMode::FrontToBack;
        CHECK(build_particle_instances(pool, opt, insts) == 3);
        CHECK(near_f(insts[0].z, -1.0f) && near_f(insts[1].z, -2.0f) && near_f(insts[2].z, -3.0f));
        opt.sort = ParticleSortMode::ByAge;
        CHECK(build_particle_instances(pool, opt, insts) == 3);
        CHECK(near_f(insts[0].z, -2.0f) && near_f(insts[1].z, -3.0f) && near_f(insts[2].z, -1.0f));

        opt.sort = ParticleSortMode::BackToFront;
        opt.max_instances = 2;
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 2);
        CHECK(stats.truncated == 1);
        CHECK(near_f(insts[0].z, -3.0f) && near_f(insts[1].z, -2.0f));
    }
    // stable sort keeps pool order for equal distances
    {
        ParticlePool pool(8);
        pool.spawn(make_basic_particle({-1.0f, 0.0f, 0.0f}));
        pool.spawn(make_basic_particle({1.0f, 0.0f, 0.0f}));
        pool.spawn(make_basic_particle({0.0f, 1.0f, 0.0f}));
        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::BackToFront;
        std::vector<ParticleInstance> insts;
        CHECK(build_particle_instances(pool, opt, insts) == 3);
        CHECK(near_f(insts[0].x, -1.0f) && near_f(insts[1].x, 1.0f) && near_f(insts[2].y, 1.0f));
    }
    // invalid options rejected
    {
        ParticlePool pool(8);
        pool.spawn(make_basic_particle());
        std::vector<ParticleInstance> insts;
        ParticleRenderOptions opt;
        opt.size_scale = 0.0f;
        CHECK(build_particle_instances(pool, opt, insts) == 0);
        CHECK(insts.empty());
        opt.size_scale = -1.0f;
        CHECK(build_particle_instances(pool, opt, insts) == 0);
        opt.size_scale = kNaN;
        CHECK(build_particle_instances(pool, opt, insts) == 0);
        opt.size_scale = 1.0f;
        opt.max_distance = kNaN;
        CHECK(build_particle_instances(pool, opt, insts) == 0);
        opt.max_distance = 0.0f;
        opt.eye.x = kNaN;
        CHECK(build_particle_instances(pool, opt, insts) == 0);
        opt.eye = {};
        ParticleBuildStats stats{};
        CHECK(build_particle_instances(pool, opt, insts, &stats) == 1);
        CHECK(stats.alive == 1);
    }
}

static void test_effects_cpu()
{
    // fountain: gravity + plane bounce
    {
        ParticlePool pool(4096);
        EmitterParams ep;
        ep.shape = EmitterShape::Point;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.rate = 120.0f;
        ep.speed_min = 5.0f;
        ep.speed_max = 7.0f;
        ep.spread = 0.35f;
        ep.life_min = 1.5f;
        ep.life_max = 2.2f;
        ep.size_start = 0.12f;
        ep.size_end = 0.04f;
        ep.color_start = {0.6f, 0.8f, 1.0f, 1.0f};
        ep.color_end = {0.2f, 0.4f, 1.0f, 0.0f};
        ep.drag = 0.1f;
        ep.seed = 7u;
        Emitter em{};
        init_emitter(em, ep);

        PlaneCollision pc;
        pc.height = 0.0f;
        pc.restitution = 0.35f;
        pc.friction = 0.2f;
        ParticleHooks hooks{};
        hooks.ctx = &pc;
        hooks.collide = collide_plane_y;

        SimulationParams sp;
        sp.gravity = {0.0f, -9.81f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;

        const f32 frame = 1.0f / 60.0f;
        for (int i = 0; i < 72; ++i) {
            emit_step(em, pool, frame, nullptr);
            step_simulation(pool, sp, nullptr, 0, frame, &hooks);
        }
        CHECK(pool.count() > 30);
        CHECK(em.emitted_total > 100);
        bool raised = false;
        bool spread = false;
        bool above_ground = true;
        f32 max_y = 0.0f;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            if (p.pos.y < -0.01f) above_ground = false;
            if (p.pos.y > 0.5f) raised = true;
            if (p.pos.x * p.pos.x + p.pos.z * p.pos.z > 0.05f) spread = true;
            if (p.pos.y > max_y) max_y = p.pos.y;
        });
        CHECK(raised);
        CHECK(spread);
        CHECK(above_ground);
        CHECK(max_y > 0.8f);

        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::BackToFront;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        const u32 n = build_particle_instances(pool, opt, insts, &stats);
        CHECK(n > 20);
        CHECK(stats.emitted == n);
        bool blue = true;
        for (const ParticleInstance &i : insts) {
            if (!(i.b >= i.r - 1e-3f)) blue = false;
        }
        CHECK(blue);
    }
    // fire: disc emitter + upward buoyancy + wind + color/size over life
    {
        ParticlePool pool(4096);
        EmitterParams ep;
        ep.shape = EmitterShape::Disc;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.radius = 0.25f;
        ep.rate = 200.0f;
        ep.speed_min = 0.4f;
        ep.speed_max = 1.0f;
        ep.spread = 0.25f;
        ep.life_min = 0.6f;
        ep.life_max = 1.1f;
        ep.size_start = 0.15f;
        ep.size_end = 0.45f;
        ep.color_start = {1.0f, 0.85f, 0.35f, 0.9f};
        ep.color_end = {1.0f, 0.1f, 0.02f, 0.0f};
        ep.drag = 1.2f;
        ep.seed = 21u;
        Emitter em{};
        init_emitter(em, ep);
        ForceField wind;
        wind.type = ForceFieldType::Directional;
        wind.vector = {1.5f, 0.0f, 0.0f};
        SimulationParams sp;
        sp.gravity = {0.0f, 1.5f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;
        const f32 frame = 1.0f / 60.0f;
        for (int i = 0; i < 60; ++i) {
            emit_step(em, pool, frame, nullptr);
            step_simulation(pool, sp, &wind, 1, frame, nullptr);
        }
        CHECK(pool.count() > 50);
        f32 sum_x = 0.0f, sum_y = 0.0f, sum_z = 0.0f;
        u32 n = 0;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            sum_x += p.pos.x;
            sum_y += p.pos.y;
            sum_z += p.pos.z;
            ++n;
        });
        CHECK(n > 0);
        const f32 inv = 1.0f / static_cast<f32>(n);
        CHECK(sum_x * inv > 0.06f);
        CHECK(sum_y * inv > 0.12f);
        CHECK(std::fabs(sum_z * inv) < 0.15f);

        ParticleRenderOptions opt;
        opt.sort = ParticleSortMode::None;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats stats{};
        build_particle_instances(pool, opt, insts, &stats);
        f32 early_g = 0.0f, late_g = 0.0f;
        u32 early_n = 0, late_n = 0;
        f32 early_size = 0.0f, late_size = 0.0f;
        f32 late_alpha = 0.0f;
        u32 late_alpha_n = 0;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            const f32 t = p.age / p.life;
            const f32 g = p.color_start.g + (p.color_end.g - p.color_start.g) * clampf(t, 0.0f, 1.0f);
            if (t < 0.3f) {
                early_g += g;
                early_size += p.size_start + (p.size_end - p.size_start) * t;
                ++early_n;
            } else if (t > 0.7f) {
                late_g += g;
                const f32 tt = clampf(t, 0.0f, 1.0f);
                late_size += p.size_start + (p.size_end - p.size_start) * tt;
                ++late_n;
                if (t > 0.9f) {
                    late_alpha += p.color_start.a + (p.color_end.a - p.color_start.a) * tt;
                    ++late_alpha_n;
                }
            }
        });
        CHECK(early_n > 0 && late_n > 0);
        if (early_n > 0 && late_n > 0) {
            CHECK(early_g / static_cast<f32>(early_n) > late_g / static_cast<f32>(late_n) + 0.2f);
            CHECK(late_size / static_cast<f32>(late_n) > early_size / static_cast<f32>(early_n) + 0.1f);
        }
        if (late_alpha_n > 0) {
            CHECK(late_alpha / static_cast<f32>(late_alpha_n) < 0.15f);
        }
    }
    // vortex + attraction
    {
        ParticlePool pool(8);
        ParticleHandle h = pool.spawn(make_basic_particle({2.0f, 0.0f, 0.0f}, {}, 10.0f));
        ForceField fs[2];
        fs[0].type = ForceFieldType::Radial;
        fs[0].origin = {};
        fs[0].strength = -4.0f;
        fs[0].radius = 6.0f;
        fs[1].type = ForceFieldType::Vortex;
        fs[1].origin = {};
        fs[1].axis = {0.0f, 1.0f, 0.0f};
        fs[1].strength = 1.5f;
        fs[1].radius = 6.0f;
        SimulationParams sp;
        sp.gravity = {};
        sp.fixed_dt = 0.005f;
        sp.max_substeps = 100;
        step_simulation(pool, sp, fs, 2, 0.5f);
        const Particle *p = pool.get(h);
        CHECK(p->pos.length() < 2.0f);
        CHECK(p->vel.z < -0.05f);
    }
}

static void test_emitter_backlog()
{
    // rate backlog is kept while full and emitted once space frees up
    {
        ParticlePool pool(10);
        EmitterParams ep;
        ep.rate = 20.0f;
        ep.speed_min = ep.speed_max = 1.0f;
        ep.life_min = ep.life_max = 5.0f;
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 1.0f) == 10);
        CHECK(pool.count() == 10);
        CHECK(near_f(em.accumulator, 10.0f, 1e-3f));
        CHECK(emit_step(em, pool, 1.0f) == 0);
        CHECK(pool.count() == 10);
        CHECK(near_f(em.accumulator, 30.0f, 1e-3f));

        std::vector<ParticleHandle> handles;
        pool.for_each([&](const Particle &, ParticleHandle h) { handles.push_back(h); });
        CHECK(handles.size() == 10);
        for (int i = 0; i < 5; ++i) CHECK(pool.destroy(handles[static_cast<std::size_t>(i)]));
        CHECK(pool.count() == 5);
        CHECK(emit_step(em, pool, 0.001f) == 5);
        CHECK(pool.count() == 10);
        CHECK(em.accumulator >= 25.0f && em.accumulator <= 25.1f);

        pool.clear();
        CHECK(emit_step(em, pool, 0.001f) == 10);
        CHECK(em.accumulator >= 15.0f && em.accumulator <= 15.1f);
    }
    // backlog is clamped to kMaxEmitBacklog while full
    {
        ParticlePool tiny(1);
        EmitterParams ep;
        ep.rate = 1000.0f;
        ep.speed_min = ep.speed_max = 0.0f;
        ep.life_min = ep.life_max = 5.0f;
        Emitter em{};
        init_emitter(em, ep);
        for (int i = 0; i < 1000; ++i) emit_step(em, tiny, 1.0f);
        CHECK(tiny.count() == 1);
        CHECK(near_f(em.accumulator, kMaxEmitBacklog, 1e-2f));
        tiny.clear();
        CHECK(emit_step(em, tiny, 0.001f) == 1);
        CHECK(tiny.count() == 1);
        CHECK(em.accumulator > kMaxEmitBacklog - 2.0f);
        CHECK(em.accumulator <= kMaxEmitBacklog);
    }
    // burst backlog is kept while full and drained later
    {
        ParticlePool pool(3);
        EmitterParams ep;
        ep.rate = 0.0f;
        ep.burst_count = 5;
        ep.burst_interval = 0.0f;
        ep.speed_min = ep.speed_max = 0.0f;
        ep.life_min = ep.life_max = 5.0f;
        Emitter em{};
        init_emitter(em, ep);
        CHECK(emit_step(em, pool, 0.1f) == 3);
        CHECK(pool.count() == 3);
        CHECK(em.burst_pending == 2);
        std::vector<ParticleHandle> hs;
        pool.for_each([&](const Particle &, ParticleHandle h) { hs.push_back(h); });
        CHECK(hs.size() == 3);
        CHECK(pool.destroy(hs[0]) && pool.destroy(hs[1]));
        CHECK(emit_step(em, pool, 0.1f) == 2);
        CHECK(pool.count() == 3);
        CHECK(em.burst_pending == 0);

        ParticlePool p2(2);
        EmitterParams ip;
        ip.rate = 0.0f;
        ip.burst_count = 3;
        ip.burst_interval = 0.5f;
        ip.speed_min = ip.speed_max = 0.0f;
        ip.life_min = ip.life_max = 5.0f;
        Emitter ie{};
        init_emitter(ie, ip);
        CHECK(emit_step(ie, p2, 0.1f) == 2);
        CHECK(ie.burst_pending == 1);
        for (int i = 0; i < 10; ++i) emit_step(ie, p2, 0.1f);
        CHECK(ie.burst_pending == 7);
        p2.clear();
        CHECK(emit_step(ie, p2, 0.0001f) == 2);
        CHECK(ie.burst_pending == 5);
    }
}

static void test_collision_shapes()
{
    // sphere outward
    {
        SphereCollision sc;
        sc.center = {};
        sc.radius = 1.0f;
        sc.restitution = 0.5f;
        sc.friction = 0.0f;
        sc.particle_radius = 0.0f;
        sc.inward = false;
        Particle p = make_basic_particle({0.0f, 1.0f, 0.0f}, {0.0f, -2.0f, 0.0f});
        vec3 next{0.0f, 0.8f, 0.0f};
        vec3 n{};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_v(next, {0.0f, 1.0f, 0.0f}, 1e-4f));
        CHECK(near_v(n, {0.0f, 1.0f, 0.0f}, 1e-4f));
        CHECK(near_v(p.vel, {0.0f, 1.0f, 0.0f}, 1e-4f));

        p = make_basic_particle({0.0f, 1.0f, 0.0f}, {2.0f, -2.0f, 0.0f});
        next = {0.0f, 0.8f, 0.0f};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_v(p.vel, {2.0f, 1.0f, 0.0f}, 1e-4f));

        sc.friction = 0.5f;
        p = make_basic_particle({0.0f, 1.0f, 0.0f}, {2.0f, -2.0f, 0.0f});
        next = {0.0f, 0.8f, 0.0f};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_v(p.vel, {1.0f, 1.0f, 0.0f}, 1e-4f));
        sc.friction = 0.0f;

        p = make_basic_particle({0.0f, 1.5f, 0.0f}, {0.0f, -1.0f, 0.0f});
        next = {0.0f, 1.5f, 0.0f};
        CHECK(!collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_v(p.vel, {0.0f, -1.0f, 0.0f}, 1e-5f));

        sc.particle_radius = 0.25f;
        p = make_basic_particle({0.0f, 1.2f, 0.0f}, {0.0f, -3.0f, 0.0f});
        next = {0.0f, 1.1f, 0.0f};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_f(next.y, 1.25f, 1e-4f));
        CHECK(near_v(n, {0.0f, 1.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.y, 1.5f, 1e-4f));

        sc.particle_radius = 0.0f;
        sc.restitution = 0.0f;
        p = make_basic_particle({}, {});
        next = {};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_f(next.length(), 1.0f, 1e-4f));
        CHECK(near_f(n.length(), 1.0f, 1e-4f));

        SphereCollision bad = sc;
        bad.radius = 0.0f;
        CHECK(!collide_sphere(&bad, p, next, n, 0.016f));
        bad = sc;
        bad.center.x = kNaN;
        CHECK(!collide_sphere(&bad, p, next, n, 0.016f));
        CHECK(!collide_sphere(nullptr, p, next, n, 0.016f));
    }
    // sphere inward
    {
        SphereCollision sc;
        sc.center = {};
        sc.radius = 2.0f;
        sc.restitution = 0.5f;
        sc.friction = 0.0f;
        sc.particle_radius = 0.0f;
        sc.inward = true;
        Particle p = make_basic_particle({0.0f, 1.9f, 0.0f}, {0.0f, 3.0f, 0.0f});
        vec3 next{0.0f, 2.2f, 0.0f};
        vec3 n{};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_f(next.y, 2.0f, 1e-4f));
        CHECK(near_v(n, {0.0f, -1.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.y, -1.5f, 1e-4f));

        p = make_basic_particle({0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
        next = {0.0f, 1.1f, 0.0f};
        CHECK(!collide_sphere(&sc, p, next, n, 0.016f));

        sc.particle_radius = 0.5f;
        p = make_basic_particle({0.0f, 1.3f, 0.0f}, {0.0f, 3.0f, 0.0f});
        next = {0.0f, 1.6f, 0.0f};
        CHECK(collide_sphere(&sc, p, next, n, 0.016f));
        CHECK(near_f(next.y, 1.5f, 1e-4f));
    }
    // box outward
    {
        BoxCollision bc;
        bc.bounds.lo = {-1.0f, -1.0f, -1.0f};
        bc.bounds.hi = {1.0f, 1.0f, 1.0f};
        bc.restitution = 0.5f;
        bc.friction = 0.0f;
        bc.particle_radius = 0.0f;
        bc.inside = false;
        Particle p = make_basic_particle({0.2f, 1.05f, 0.1f}, {0.0f, -3.0f, 0.0f});
        vec3 next{0.2f, 0.9f, 0.1f};
        vec3 n{};
        CHECK(collide_box(&bc, p, next, n, 0.016f));
        CHECK(near_f(next.y, 1.0f, 1e-4f));
        CHECK(near_v(n, {0.0f, 1.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.y, 1.5f, 1e-4f));

        p = make_basic_particle({1.05f, 0.0f, 0.0f}, {-3.0f, 0.0f, 0.0f});
        next = {0.95f, 0.0f, 0.0f};
        CHECK(collide_box(&bc, p, next, n, 0.016f));
        CHECK(near_f(next.x, 1.0f, 1e-4f));
        CHECK(near_v(n, {1.0f, 0.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.x, 1.5f, 1e-4f));

        bc.particle_radius = 0.25f;
        p = make_basic_particle({0.0f, 1.2f, 0.0f}, {0.0f, -2.0f, 0.0f});
        next = {0.0f, 1.2f, 0.0f};
        CHECK(collide_box(&bc, p, next, n, 0.016f));
        CHECK(near_f(next.y, 1.25f, 1e-4f));

        bc.particle_radius = 0.0f;
        p = make_basic_particle({2.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
        next = {2.0f, 0.0f, 0.0f};
        CHECK(!collide_box(&bc, p, next, n, 0.016f));

        BoxCollision bad = bc;
        bad.bounds.lo = {2.0f, 0.0f, 0.0f};
        bad.bounds.hi = {-1.0f, 1.0f, 1.0f};
        CHECK(!collide_box(&bad, p, next, n, 0.016f));
        CHECK(!collide_box(nullptr, p, next, n, 0.016f));
    }
    // box inward
    {
        BoxCollision bc;
        bc.bounds.lo = {-2.0f, -1.0f, -2.0f};
        bc.bounds.hi = {2.0f, 1.0f, 2.0f};
        bc.restitution = 0.5f;
        bc.friction = 0.0f;
        bc.particle_radius = 0.0f;
        bc.inside = true;
        Particle p = make_basic_particle({1.5f, 0.0f, 0.0f}, {3.0f, 0.5f, 0.0f});
        vec3 next{2.5f, 0.1f, 0.0f};
        vec3 n{};
        CHECK(collide_box(&bc, p, next, n, 0.016f));
        CHECK(near_f(next.x, 2.0f, 1e-4f));
        CHECK(near_f(next.y, 0.1f, 1e-4f));
        CHECK(near_v(n, {-1.0f, 0.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.x, -1.5f, 1e-4f));
        CHECK(near_f(p.vel.y, 0.5f, 1e-4f));

        p = make_basic_particle({1.5f, 0.8f, 0.0f}, {3.0f, 3.0f, 0.0f});
        next = {2.2f, 1.3f, 0.0f};
        CHECK(collide_box(&bc, p, next, n, 0.016f));
        CHECK(near_f(next.x, 2.0f, 1e-4f));
        CHECK(near_f(next.y, 1.0f, 1e-4f));
        CHECK(p.vel.x < 0.0f && p.vel.y < 0.0f);
        CHECK(n.length() > 0.5f);

        p = make_basic_particle({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
        next = {0.5f, 0.1f, 0.0f};
        CHECK(!collide_box(&bc, p, next, n, 0.016f));

        BoxCollision thin = bc;
        thin.bounds.lo = {-1.0f, -1.0f, -0.1f};
        thin.bounds.hi = {1.0f, 1.0f, 0.1f};
        thin.particle_radius = 0.25f;
        p = make_basic_particle({0.0f, 0.0f, 0.0f}, {});
        next = {1.5f, 0.0f, 0.5f};
        CHECK(collide_box(&thin, p, next, n, 0.016f));
        CHECK(near_f(next.x, 0.75f, 1e-4f));
        CHECK(near_f(next.z, 0.5f, 1e-5f));
    }
    // combined collider set
    {
        ParticleCollisionSet set{};
        set.plane_count = 1;
        set.planes[0].height = 0.0f;
        set.planes[0].restitution = 0.5f;
        set.sphere_count = 1;
        set.spheres[0].center = {3.0f, 0.0f, 0.0f};
        set.spheres[0].radius = 0.5f;
        set.spheres[0].restitution = 0.5f;
        set.box_count = 1;
        set.boxes[0].bounds.lo = {6.0f, -1.0f, -1.0f};
        set.boxes[0].bounds.hi = {8.0f, 1.0f, 1.0f};
        set.boxes[0].restitution = 0.5f;

        Particle p = make_basic_particle({0.0f, 0.5f, 0.0f}, {0.0f, -2.0f, 0.0f});
        vec3 next{0.0f, -0.1f, 0.0f};
        vec3 n{};
        CHECK(collide_colliders(&set, p, next, n, 0.016f));
        CHECK(near_f(next.y, 0.0f, 1e-4f));
        CHECK(near_v(n, {0.0f, 1.0f, 0.0f}, 1e-4f));
        CHECK(near_f(p.vel.y, 1.0f, 1e-4f));

        Particle ps = make_basic_particle({3.0f, 0.5f, 0.0f}, {0.0f, -2.0f, 0.0f});
        next = {3.0f, 0.3f, 0.0f};
        CHECK(collide_colliders(&set, ps, next, n, 0.016f));
        CHECK(near_f(next.y, 0.5f, 1e-4f));
        CHECK(near_v(n, {0.0f, 1.0f, 0.0f}, 1e-4f));

        Particle pb = make_basic_particle({7.0f, 1.05f, 0.0f}, {0.0f, -2.0f, 0.0f});
        next = {7.0f, 0.9f, 0.0f};
        CHECK(collide_colliders(&set, pb, next, n, 0.016f));
        CHECK(near_f(next.y, 1.0f, 1e-4f));

        Particle pn = make_basic_particle({-2.0f, 2.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
        next = {-2.0f, 2.5f, 0.0f};
        CHECK(!collide_colliders(&set, pn, next, n, 0.016f));

        set.plane_count = 100;
        set.sphere_count = 100;
        set.box_count = 100;
        Particle p2 = make_basic_particle({0.0f, 0.5f, 0.0f}, {0.0f, -2.0f, 0.0f});
        next = {0.0f, -0.1f, 0.0f};
        CHECK(collide_colliders(&set, p2, next, n, 0.016f));
        CHECK(!collide_colliders(nullptr, p2, next, n, 0.016f));
    }
}

static bool same_f32_bits(f32 a, f32 b)
{
    u32 x = 0;
    u32 y = 0;
    std::memcpy(&x, &a, sizeof(x));
    std::memcpy(&y, &b, sizeof(y));
    return x == y;
}

static bool same_vec3_bits(const vec3 &a, const vec3 &b)
{
    return same_f32_bits(a.x, b.x) && same_f32_bits(a.y, b.y) && same_f32_bits(a.z, b.z);
}

static bool same_color_bits(const Color4 &a, const Color4 &b)
{
    return same_f32_bits(a.r, b.r) && same_f32_bits(a.g, b.g) && same_f32_bits(a.b, b.b) &&
           same_f32_bits(a.a, b.a);
}

static bool same_emitter(const Emitter &a, const Emitter &b)
{
    const EmitterParams &x = a.params;
    const EmitterParams &y = b.params;
    return x.shape == y.shape && same_vec3_bits(x.position, y.position) &&
           same_vec3_bits(x.direction, y.direction) && same_vec3_bits(x.box_extent, y.box_extent) &&
           same_f32_bits(x.radius, y.radius) && same_f32_bits(x.inner_radius, y.inner_radius) &&
           same_f32_bits(x.height, y.height) && same_f32_bits(x.cone_angle, y.cone_angle) &&
           same_f32_bits(x.rate, y.rate) && x.burst_count == y.burst_count &&
           same_f32_bits(x.burst_interval, y.burst_interval) &&
           same_f32_bits(x.speed_min, y.speed_min) && same_f32_bits(x.speed_max, y.speed_max) &&
           same_f32_bits(x.spread, y.spread) && same_f32_bits(x.life_min, y.life_min) &&
           same_f32_bits(x.life_max, y.life_max) && same_f32_bits(x.size_start, y.size_start) &&
           same_f32_bits(x.size_end, y.size_end) && same_color_bits(x.color_start, y.color_start) &&
           same_color_bits(x.color_end, y.color_end) &&
           same_f32_bits(x.rotation_min, y.rotation_min) &&
           same_f32_bits(x.rotation_max, y.rotation_max) && same_f32_bits(x.spin_min, y.spin_min) &&
           same_f32_bits(x.spin_max, y.spin_max) && same_f32_bits(x.drag, y.drag) &&
           same_f32_bits(x.gravity_scale, y.gravity_scale) && x.seed == y.seed &&
           same_f32_bits(a.accumulator, b.accumulator) &&
           same_f32_bits(a.burst_timer, b.burst_timer) &&
           a.burst_initialized == b.burst_initialized && a.emitted_total == b.emitted_total &&
           a.spawn_rejected_total == b.spawn_rejected_total && a.rng_state == b.rng_state &&
           a.burst_pending == b.burst_pending;
}

static bool same_effect(const ParticleEffect &a, const ParticleEffect &b)
{
    if (a.emitters.size() != b.emitters.size() || a.fields.size() != b.fields.size()) return false;
    if (!same_vec3_bits(a.simulation.gravity, b.simulation.gravity) ||
        !same_f32_bits(a.simulation.global_drag, b.simulation.global_drag) ||
        !same_f32_bits(a.simulation.fixed_dt, b.simulation.fixed_dt) ||
        a.simulation.max_substeps != b.simulation.max_substeps ||
        !same_f32_bits(a.simulation.max_speed, b.simulation.max_speed) ||
        a.simulation.kill_expired != b.simulation.kill_expired)
        return false;
    for (std::size_t i = 0; i < a.emitters.size(); ++i) {
        if (!same_emitter(a.emitters[i], b.emitters[i])) return false;
    }
    for (std::size_t i = 0; i < a.fields.size(); ++i) {
        const ForceField &x = a.fields[i];
        const ForceField &y = b.fields[i];
        if (x.type != y.type || !same_vec3_bits(x.origin, y.origin) ||
            !same_vec3_bits(x.vector, y.vector) || !same_f32_bits(x.strength, y.strength) ||
            !same_f32_bits(x.radius, y.radius) || !same_vec3_bits(x.axis, y.axis) ||
            !same_f32_bits(x.falloff, y.falloff))
            return false;
    }
    return true;
}

static ParticleEffect make_sample_effect()
{
    EmitterParams ep;
    ep.shape = EmitterShape::Disc;
    ep.position = {1.0f, 2.0f, 3.0f};
    ep.direction = {0.0f, 1.0f, 0.0f};
    ep.box_extent = {0.5f, 0.75f, 1.25f};
    ep.radius = 0.5f;
    ep.inner_radius = 0.1f;
    ep.height = 1.5f;
    ep.cone_angle = 0.4f;
    ep.rate = 12.5f;
    ep.burst_count = 5;
    ep.burst_interval = 0.25f;
    ep.speed_min = 1.0f;
    ep.speed_max = 2.5f;
    ep.spread = 0.3f;
    ep.life_min = 0.5f;
    ep.life_max = 1.25f;
    ep.size_start = 0.1f;
    ep.size_end = 0.4f;
    ep.color_start = {1.0f, 0.5f, 0.2f, 0.8f};
    ep.color_end = {0.1f, 0.2f, 0.3f, 0.0f};
    ep.rotation_min = 0.0f;
    ep.rotation_max = 6.0f;
    ep.spin_min = -1.0f;
    ep.spin_max = 1.0f;
    ep.drag = 0.5f;
    ep.gravity_scale = 0.75f;
    ep.seed = 0x11223344u;
    Emitter e1{};
    init_emitter(e1, ep);
    e1.accumulator = 0.75f;
    e1.burst_timer = 0.125f;
    e1.burst_initialized = true;
    e1.emitted_total = 42;
    e1.spawn_rejected_total = 3;
    e1.rng_state = 0x12345678u;
    e1.burst_pending = 7;
    Emitter e2 = e1;
    e2.params.shape = EmitterShape::Sphere;
    e2.params.seed = 0x55667788u;
    e2.rng_state = 0x9ABCDEF0u;
    e2.burst_initialized = false;
    e2.burst_pending = 0;

    ParticleEffect fx;
    fx.emitters = {e1, e2};
    fx.simulation.gravity = {0.0f, -9.8f, 1.5f};
    fx.simulation.global_drag = 0.2f;
    fx.simulation.fixed_dt = 1.0f / 240.0f;
    fx.simulation.max_substeps = 16;
    fx.simulation.max_speed = 12.0f;
    fx.simulation.kill_expired = false;
    ForceField f1;
    f1.type = ForceFieldType::Directional;
    f1.origin = {1.0f, 2.0f, 3.0f};
    f1.vector = {1.0f, 0.5f, -0.25f};
    f1.strength = 2.0f;
    f1.radius = 4.0f;
    f1.axis = {0.0f, 1.0f, 0.0f};
    f1.falloff = 0.5f;
    ForceField f2;
    f2.type = ForceFieldType::Vortex;
    f2.origin = {0.0f, 1.0f, 0.0f};
    f2.axis = {0.0f, 0.0f, 1.0f};
    f2.strength = 3.0f;
    f2.radius = 5.0f;
    f2.falloff = 1.0f;
    fx.fields = {f1, f2};
    return fx;
}

static void rewrite_effect_crc(std::vector<u8> &v)
{
    if (v.size() < 16) return;
    const u32 sz = static_cast<u32>(v.size() - 16);
    for (int i = 0; i < 4; ++i) v[8 + i] = static_cast<u8>((sz >> (8 * i)) & 0xFFu);
    const u32 crc = particle_effect_crc32(v.data() + 16, sz);
    for (int i = 0; i < 4; ++i) v[12 + i] = static_cast<u8>((crc >> (8 * i)) & 0xFFu);
}

static void test_effect_io()
{
    ensure_out_dir();
    const u8 vec[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(particle_effect_crc32(vec, 9) == 0xCBF43926u);
    CHECK(particle_effect_crc32(nullptr, 0) == 0);

    const ParticleEffect fx = make_sample_effect();
    std::vector<u8> bytes;
    CHECK(serialize_particle_effect(fx, bytes));
    CHECK(bytes.size() > 16);
    CHECK(bytes[0] == 'O' && bytes[1] == 'C' && bytes[2] == 'T' && bytes[3] == 'P');
    CHECK(bytes[4] == 1 && bytes[5] == 0 && bytes[6] == 0 && bytes[7] == 0);
    ParticleEffect loaded;
    CHECK(deserialize_particle_effect(bytes.data(), bytes.size(), loaded));
    CHECK(same_effect(fx, loaded));

    const std::string path = out_file("effect_roundtrip.octapfx");
    CHECK(save_particle_effect(fx, path.c_str()));
    ParticleEffect file_loaded;
    CHECK(load_particle_effect(path.c_str(), file_loaded));
    CHECK(same_effect(fx, file_loaded));
    ParticleEffect sentinel = make_sample_effect();
    sentinel.emitters.clear();
    sentinel.fields.clear();
    CHECK(!load_particle_effect((path + ".missing").c_str(), sentinel));
    CHECK(sentinel.emitters.empty() && sentinel.fields.empty());
    CHECK(!save_particle_effect(fx, (path + ".nodir/x.octapfx").c_str()));
    CHECK(!save_particle_effect(fx, nullptr));
    CHECK(!load_particle_effect(nullptr, sentinel));
    std::error_code rm_ec;
    std::filesystem::remove(path, rm_ec);

    // serialization failures keep out unchanged
    std::vector<u8> sentinel_bytes = {1, 2, 3, 4};
    ParticleEffect bad_fx = fx;
    bad_fx.emitters[0].params.life_min = 0.0f;
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    CHECK(sentinel_bytes.size() == 4 && sentinel_bytes[0] == 1 && sentinel_bytes[3] == 4);
    bad_fx = fx;
    bad_fx.simulation.fixed_dt = 0.0f;
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    bad_fx = fx;
    bad_fx.simulation.gravity.y = kNaN;
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    bad_fx = fx;
    bad_fx.fields[0].falloff = -1.0f;
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    bad_fx = fx;
    bad_fx.emitters[0].accumulator = -1.0f;
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    bad_fx = fx;
    bad_fx.fields.assign(kMaxEffectFields + 1, ForceField{});
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    bad_fx = fx;
    bad_fx.emitters.assign(kMaxEffectEmitters + 1, Emitter{});
    CHECK(!serialize_particle_effect(bad_fx, sentinel_bytes));
    CHECK(sentinel_bytes.size() == 4);

    // corrupted / malformed inputs are rejected without modifying out
    {
        ParticleEffect keep = make_sample_effect();
        keep.emitters.clear();
        keep.fields.clear();
        std::vector<u8> bad = bytes;
        bad[20] ^= 0x5Au;
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));
        CHECK(keep.emitters.empty() && keep.fields.empty());

        bad = bytes;
        bad.resize(bad.size() - 1);
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        bad = bytes;
        bad.push_back(0xEE);
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        bad = bytes;
        bad[0] = 'X';
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        bad = bytes;
        bad[4] = 2;
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        bad = bytes;
        bad[6] = 1;
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        bad = bytes;
        bad[8] = static_cast<u8>(bad[8] + 1);
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        CHECK(!deserialize_particle_effect(nullptr, 0, keep));
        CHECK(!deserialize_particle_effect(bytes.data(), 8, keep));

        bad = bytes;
        bad[16] = 0xFF;
        bad[17] = 0xFF;
        bad[18] = 0x00;
        bad[19] = 0x00;
        rewrite_effect_crc(bad);
        CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));

        // payload offset 20 = first emitter shape, 73 = first emitter rate
        bad = bytes;
        if (bad.size() > 77 && bad[20] == static_cast<u8>(EmitterShape::Disc)) {
            bad[73] = 0x00;
            bad[74] = 0x00;
            bad[75] = 0xC0;
            bad[76] = 0x7F;
            rewrite_effect_crc(bad);
            CHECK(!deserialize_particle_effect(bad.data(), bad.size(), keep));
        } else {
            CHECK(false);
        }
        CHECK(keep.emitters.empty());
    }

    // empty effect round trip
    {
        ParticleEffect empty;
        std::vector<u8> b2;
        CHECK(serialize_particle_effect(empty, b2));
        ParticleEffect out2;
        CHECK(deserialize_particle_effect(b2.data(), b2.size(), out2));
        CHECK(out2.emitters.empty() && out2.fields.empty());
    }
}

// ---------------------------------------------------------------------------
// GPU 渲染验证
// ---------------------------------------------------------------------------

struct Camera {
    mat4 view;
    mat4 proj;
    mat4 vp;
    vec3 right{1.0f, 0.0f, 0.0f};
    vec3 up{0.0f, 1.0f, 0.0f};
};

static Camera make_camera(const vec3 &eye, const vec3 &target, f32 fov_deg, f32 aspect)
{
    Camera c{};
    c.view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
    c.proj = mat4::perspective(radians(fov_deg), aspect, 0.1f, 100.0f);
    c.vp = c.proj * c.view;
    c.right = {c.view.m[0], c.view.m[4], c.view.m[8]};
    c.up = {c.view.m[1], c.view.m[5], c.view.m[9]};
    return c;
}

static const u8 kBgR = 5;
static const u8 kBgG = 5;
static const u8 kBgB = 15;

static ParticleInstance make_inst(f32 x, f32 y, f32 z, f32 size, f32 r, f32 g, f32 b, f32 a,
                                  f32 rot = 0.0f)
{
    ParticleInstance i{};
    i.x = x;
    i.y = y;
    i.z = z;
    i.size = size;
    i.r = r;
    i.g = g;
    i.b = b;
    i.a = a;
    i.rotation = rot;
    return i;
}

static bool gpu_draw(rhi::Device &dev, rhi::FramebufferHandle fbo, u32 w, u32 h,
                     ParticleRenderer &renderer, const std::vector<ParticleInstance> &insts,
                     const Camera &cam, const ParticleRenderParams &base = ParticleRenderParams{},
                     ParticleRenderStats *stats = nullptr, const ParticleRenderHooks *hooks = nullptr)
{
    dev.bind_framebuffer(fbo);
    dev.set_viewport(0, 0, w, h);
    dev.clear(0.02f, 0.02f, 0.06f, 1.0f);
    ParticleRenderParams p = base;
    p.view_proj = cam.vp.m;
    p.camera_right = cam.right;
    p.camera_up = cam.up;
    return renderer.render(dev, insts.empty() ? nullptr : insts.data(),
                           static_cast<u32>(insts.size()), p, stats, hooks);
}

static std::vector<u8> read_fbo(rhi::Device &dev, rhi::FramebufferHandle fbo, u32 w, u32 h)
{
    std::vector<u8> px(static_cast<std::size_t>(w) * h * 4, 0);
    dev.bind_framebuffer(fbo);
    const bool ok = dev.read_pixels(0, 0, w, h, px.data(), static_cast<u32>(px.size()));
    dev.bind_framebuffer(kInvalidHandle);
    if (!ok) px.assign(px.size(), 0);
    return px;
}

static const u8 *px_at(const std::vector<u8> &px, u32 w, u32 x, u32 y)
{
    return &px[(static_cast<std::size_t>(y) * w + x) * 4];
}

static void write_ppm(const std::string &path, const std::vector<u8> &rgba, u32 w, u32 h)
{
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        std::printf("  WARN: cannot write %s\n", path.c_str());
        return;
    }
    f << "P6\n" << w << ' ' << h << "\n255\n";
    for (u32 row = h; row-- > 0;) {
        for (u32 x = 0; x < w; ++x) {
            const u8 *p = px_at(rgba, w, x, row);
            f.write(reinterpret_cast<const char *>(p), 3);
        }
    }
}

struct PxStats {
    u32 count = 0;
    f64 sum_r = 0.0, sum_g = 0.0, sum_b = 0.0, sum_luma = 0.0;
    f32 max_luma = 0.0f;
    u32 warm = 0, cool = 0, gray = 0;
    f32 mean_r() const { return count ? static_cast<f32>(sum_r / count) : 0.0f; }
    f32 mean_g() const { return count ? static_cast<f32>(sum_g / count) : 0.0f; }
    f32 mean_b() const { return count ? static_cast<f32>(sum_b / count) : 0.0f; }
    f32 mean_luma() const { return count ? static_cast<f32>(sum_luma / count) : 0.0f; }
};

static int iabs_i(int v)
{
    return v < 0 ? -v : v;
}

static PxStats analyze(const std::vector<u8> &px, u32 w, u32 h, int thresh = 10)
{
    PxStats s;
    const std::size_t n = static_cast<std::size_t>(w) * h;
    for (std::size_t i = 0; i < n; ++i) {
        const u8 *p = &px[i * 4];
        const int diff = iabs_i(static_cast<int>(p[0]) - kBgR) +
                         iabs_i(static_cast<int>(p[1]) - kBgG) +
                         iabs_i(static_cast<int>(p[2]) - kBgB);
        if (diff <= thresh) continue;
        ++s.count;
        s.sum_r += p[0];
        s.sum_g += p[1];
        s.sum_b += p[2];
        const f32 luma = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        s.sum_luma += luma;
        if (luma > s.max_luma) s.max_luma = luma;
        if (static_cast<int>(p[0]) > static_cast<int>(p[2]) + 20) ++s.warm;
        if (static_cast<int>(p[2]) > static_cast<int>(p[0]) + 20) ++s.cool;
        if (iabs_i(static_cast<int>(p[0]) - static_cast<int>(p[1])) <= 18 &&
            iabs_i(static_cast<int>(p[1]) - static_cast<int>(p[2])) <= 18)
            ++s.gray;
    }
    return s;
}

static void print_fx(const char *name, const PxStats &s, u32 w, u32 h, u32 instances)
{
    std::printf("[particle-test] fx=%s instances=%u coverage=%.2f%% mean_rgb=(%.1f,%.1f,%.1f) "
                "max_luma=%.1f warm=%u cool=%u gray=%u\n",
                name, instances, 100.0 * static_cast<f64>(s.count) / (static_cast<f64>(w) * h),
                s.mean_r(), s.mean_g(), s.mean_b(), s.max_luma, s.warm, s.cool, s.gray);
}

static void simulate_loop(Emitter &em, ParticlePool &pool, const SimulationParams &sp,
                          const ForceField *fields, u32 field_count, const ParticleHooks *hooks,
                          int frames, f32 frame_dt)
{
    for (int i = 0; i < frames; ++i) {
        emit_step(em, pool, frame_dt, hooks);
        step_simulation(pool, sp, fields, field_count, frame_dt, hooks);
    }
}

static void test_gpu_particles(rhi::Device &dev, rhi::FramebufferHandle fbo, u32 W, u32 H,
                               ParticleRenderer &renderer)
{
    auto make_state = [](f32 x, f32 y, f32 z, f32 vx, f32 vy, f32 vz, f32 life, f32 age = 0.0f,
                         f32 drag = 0.0f, f32 grav = 1.0f) {
        GpuParticleState s{};
        s.x = x;
        s.y = y;
        s.z = z;
        s.vx = vx;
        s.vy = vy;
        s.vz = vz;
        s.life = life;
        s.age = age;
        s.size_start = 0.5f;
        s.size_end = 0.5f;
        s.r = 1.0f;
        s.g = 1.0f;
        s.b = 1.0f;
        s.a = 1.0f;
        s.drag = drag;
        s.gravity_scale = grav;
        return s;
    };
    auto render_gpu_points = [&](GpuParticleSystem &sys, const Camera &cam, u32 w, u32 h,
                                 const GpuParticleRenderParams &base, std::vector<u8> &out,
                                 GpuParticleSystemStats *st = nullptr) -> bool {
        dev.bind_framebuffer(fbo);
        dev.set_viewport(0, 0, w, h);
        dev.clear(0.02f, 0.02f, 0.06f, 1.0f);
        GpuParticleRenderParams p = base;
        p.view_proj = &cam.vp;
        p.view = &cam.view;
        p.projection = &cam.proj;
        p.viewport_height = h;
        const bool ok = sys.render_points(dev, p, st);
        out = read_fbo(dev, fbo, w, h);
        return ok;
    };
    auto measure_radius = [&](const std::vector<u8> &px, u32 w, u32 h) -> int {
        const int cy = static_cast<int>(h) / 2;
        const int cx = static_cast<int>(w) / 2;
        int last = 0;
        for (int dx = 0; dx < static_cast<int>(w) / 2; ++dx) {
            const u8 *p = px_at(px, w, static_cast<u32>(cx + dx), static_cast<u32>(cy));
            const int diff = iabs_i(static_cast<int>(p[0]) - kBgR) +
                             iabs_i(static_cast<int>(p[1]) - kBgG) +
                             iabs_i(static_cast<int>(p[2]) - kBgB);
            if (diff > 10) last = dx;
        }
        return last;
    };

    // state validity / conversion
    {
        GpuParticleState s{};
        CHECK(gpu_particle_state_valid(s));
        GpuParticleState bad = s;
        bad.x = kNaN;
        CHECK(!gpu_particle_state_valid(bad));
        bad = s;
        bad.life = -1.0f;
        CHECK(!gpu_particle_state_valid(bad));
        bad = s;
        bad.size_end = -0.1f;
        CHECK(!gpu_particle_state_valid(bad));
        bad = s;
        bad.drag = -0.5f;
        CHECK(!gpu_particle_state_valid(bad));
        bad = s;
        bad.age = -0.01f;
        CHECK(!gpu_particle_state_valid(bad));

        Particle p = make_basic_particle({1.0f, 2.0f, 3.0f}, {4.0f, 5.0f, 6.0f}, 2.5f);
        p.age = 0.5f;
        p.size_start = 0.25f;
        p.size_end = 1.25f;
        p.color_start = {0.2f, 0.4f, 0.6f, 0.8f};
        p.rotation = 0.75f;
        p.spin = 2.0f;
        p.drag = 0.3f;
        p.gravity_scale = 0.6f;
        p.user_flags = 7u;
        const GpuParticleState g = gpu_particle_state_from_particle(p);
        CHECK(gpu_particle_state_valid(g));
        CHECK(near_f(g.x, 1.0f) && near_f(g.y, 2.0f) && near_f(g.z, 3.0f) &&
              near_f(g.life, 2.5f));
        CHECK(near_f(g.vx, 4.0f) && near_f(g.vy, 5.0f) && near_f(g.vz, 6.0f) &&
              near_f(g.age, 0.5f));
        CHECK(near_f(g.size_start, 0.25f) && near_f(g.size_end, 1.25f));
        CHECK(near_f(g.rotation, 0.75f) && near_f(g.spin, 2.0f));
        CHECK(near_f(g.r, 0.2f) && near_f(g.g, 0.4f) && near_f(g.b, 0.6f) && near_f(g.a, 0.8f));
        CHECK(near_f(g.drag, 0.3f) && near_f(g.gravity_scale, 0.6f) && near_f(g.flags, 7.0f));
        Particle back{};
        CHECK(gpu_particle_state_to_particle(g, back));
        CHECK(near_v(back.pos, p.pos, 1e-5f));
        CHECK(near_v(back.vel, p.vel, 1e-5f));
        CHECK(near_f(back.life, p.life) && near_f(back.age, p.age));
        CHECK(near_f(back.size_start, p.size_start) && near_f(back.size_end, p.size_end));
        CHECK(near_f(back.color_start.r, 0.2f) && near_f(back.color_start.a, 0.8f));
        CHECK(near_f(back.color_end.a, 0.0f));
        CHECK(near_f(back.rotation, p.rotation + p.spin * p.age, 1e-4f));
        CHECK(near_f(back.spin, p.spin) && near_f(back.drag, p.drag) &&
              near_f(back.gravity_scale, p.gravity_scale));
        CHECK(back.user_flags == 7u);
        GpuParticleState dead = g;
        dead.life = 0.0f;
        Particle tmp{};
        CHECK(!gpu_particle_state_to_particle(dead, tmp));
        dead = g;
        dead.x = kNaN;
        CHECK(!gpu_particle_state_to_particle(dead, tmp));
    }

    // system init / upload / validation
    GpuParticleSystem gpu;
    {
        CHECK(!gpu.initialized());
        CHECK(!gpu.init(dev, 0));
        CHECK(gpu.init(dev, 256));
        CHECK(gpu.initialized());
        CHECK(gpu.capacity() == 256);
        CHECK(gpu.active_count() == 0);
        CHECK(dev.max_point_size() >= 16.0f);

        std::vector<GpuParticleState> init;
        init.push_back(make_state(0.0f, 2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 5.0f));
        init.push_back(make_state(1.0f, 3.0f, -1.0f, 0.0f, -1.0f, 2.0f, 5.0f));
        CHECK(gpu.upload(dev, init.data(), 2));
        CHECK(gpu.active_count() == 2);
        CHECK(!gpu.upload(dev, nullptr, 1));
        CHECK(!gpu.upload(dev, init.data(), 257));
        GpuParticleState bad = init[0];
        bad.y = kNaN;
        CHECK(!gpu.upload(dev, &bad, 1));
        CHECK(gpu.active_count() == 2);
        bad = init[0];
        bad.drag = -0.1f;
        CHECK(!gpu.upload(dev, &bad, 1));
        CHECK(!gpu.upload_range(dev, 250, init.data(), 10));
        CHECK(!gpu.upload_range(dev, 0, nullptr, 1));
        CHECK(gpu.upload_range(dev, 128, init.data(), 2));
        CHECK(gpu.active_count() == 130);
        CHECK(gpu.upload_range(dev, 128, nullptr, 0));
        CHECK(!gpu.set_active_count(300));
        CHECK(gpu.set_active_count(2));
        CHECK(gpu.upload(dev, nullptr, 0));
        CHECK(gpu.active_count() == 0);
    }

    // GPU simulation parity with CPU step_simulation
    auto check_sim_parity = [&](const std::vector<GpuParticleState> &initial,
                                const GpuSimParams &gp, f32 dt, f32 eps, const char *label) {
        (void)label;
        CHECK(gpu.upload(dev, initial.data(), static_cast<u32>(initial.size())));
        const u32 passes = gpu.simulate(dev, gp, dt);
        CHECK(passes > 0);
        std::vector<GpuParticleState> back(initial.size());
        CHECK(gpu.readback(dev, back.data(), 0, static_cast<u32>(initial.size())));
        ParticlePool pool(initial.size() + 4);
        std::vector<ParticleHandle> handles;
        for (const GpuParticleState &s : initial) {
            Particle p{};
            p.pos = {s.x, s.y, s.z};
            p.vel = {s.vx, s.vy, s.vz};
            p.life = s.life;
            p.age = s.age;
            p.size_start = s.size_start;
            p.size_end = s.size_end;
            p.color_start = {s.r, s.g, s.b, s.a};
            p.color_end = p.color_start;
            p.rotation = s.rotation;
            p.spin = s.spin;
            p.drag = s.drag;
            p.gravity_scale = s.gravity_scale;
            handles.push_back(pool.spawn(p));
        }
        SimulationParams sp;
        sp.gravity = gp.gravity;
        sp.global_drag = gp.global_drag;
        sp.fixed_dt = gp.fixed_dt;
        sp.max_substeps = gp.max_substeps;
        sp.max_speed = gp.max_speed;
        step_simulation(pool, sp, gp.fields, gp.field_count, dt);
        for (std::size_t i = 0; i < initial.size(); ++i) {
            const Particle *p = pool.get(handles[i]);
            CHECK(p != nullptr);
            if (!p) continue;
            const GpuParticleState &g = back[i];
            CHECK(near_f(g.x, p->pos.x, eps) && near_f(g.y, p->pos.y, eps) &&
                  near_f(g.z, p->pos.z, eps));
            CHECK(near_f(g.vx, p->vel.x, eps) && near_f(g.vy, p->vel.y, eps) &&
                  near_f(g.vz, p->vel.z, eps));
            CHECK(near_f(g.age, p->age, eps));
            CHECK(near_f(g.size_start, initial[i].size_start) &&
                  near_f(g.size_end, initial[i].size_end));
            CHECK(near_f(g.r, initial[i].r) && near_f(g.b, initial[i].b));
        }
    };
    {
        std::vector<GpuParticleState> init;
        init.push_back(make_state(0.0f, 2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 10.0f));
        init.push_back(make_state(1.0f, 3.0f, -1.0f, 0.0f, -1.0f, 2.0f, 10.0f, 0.0f, 0.5f, 0.5f));
        init.push_back(make_state(-2.0f, 1.0f, 0.0f, 2.0f, 1.0f, 0.5f, 10.0f, 0.0f, 2.0f, 0.0f));
        init.push_back(make_state(0.5f, 0.5f, 0.5f, -1.0f, 2.0f, -1.0f, 20.0f, 0.0f, 5.0f, 1.0f));
        GpuSimParams gp;
        gp.gravity = {0.0f, -9.81f, 0.0f};
        gp.global_drag = 0.3f;
        gp.fixed_dt = 0.05f;
        gp.max_substeps = 8;
        check_sim_parity(init, gp, 0.2f, 5e-3f, "gravity+drag");
        // max_speed clamp
        gp.max_speed = 2.0f;
        gp.gravity = {0.0f, -100.0f, 0.0f};
        gp.global_drag = 0.0f;
        check_sim_parity(init, gp, 0.2f, 5e-3f, "max_speed");
        std::vector<GpuParticleState> one = {init[0]};
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(gpu.simulate(dev, gp, 0.2f) == 4);
        std::vector<GpuParticleState> back(1);
        CHECK(gpu.readback(dev, back.data(), 0, 1));
        CHECK(near_f(back[0].vx * back[0].vx + back[0].vy * back[0].vy +
                         back[0].vz * back[0].vz,
                     4.0f, 0.02f));
        // substep cap drops excess time
        GpuSimParams capped;
        capped.gravity = {0.0f, -10.0f, 0.0f};
        capped.fixed_dt = 0.02f;
        capped.max_substeps = 3;
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(gpu.simulate(dev, capped, 1.0f) == 3);
        CHECK(gpu.readback(dev, back.data(), 0, 1));
        CHECK(near_f(back[0].age, 0.06f, 1e-4f));
    }
    // field parity (Directional + Radial + Vortex)
    {
        std::vector<GpuParticleState> init;
        init.push_back(make_state(1.0f, 2.0f, 0.0f, 0.5f, 0.0f, 0.0f, 10.0f));
        init.push_back(make_state(-1.5f, 1.0f, 1.0f, 0.0f, 0.5f, 0.0f, 10.0f));
        init.push_back(make_state(0.5f, 3.0f, -1.0f, 0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.4f, 0.8f));
        GpuSimParams gp;
        gp.gravity = {0.0f, 0.0f, 0.0f};
        gp.global_drag = 0.1f;
        gp.fixed_dt = 0.05f;
        gp.max_substeps = 8;
        gp.field_count = 3;
        gp.fields[0].type = ForceFieldType::Directional;
        gp.fields[0].vector = {1.0f, 0.5f, -0.25f};
        gp.fields[1].type = ForceFieldType::Radial;
        gp.fields[1].origin = {0.0f, 2.0f, 0.0f};
        gp.fields[1].strength = 6.0f;
        gp.fields[1].radius = 6.0f;
        gp.fields[1].falloff = 1.0f;
        gp.fields[2].type = ForceFieldType::Vortex;
        gp.fields[2].origin = {0.0f, 2.0f, 0.0f};
        gp.fields[2].axis = {0.0f, 1.0f, 0.0f};
        gp.fields[2].strength = 2.5f;
        gp.fields[2].radius = 6.0f;
        gp.fields[2].falloff = 0.0f;
        check_sim_parity(init, gp, 0.2f, 8e-3f, "fields");
        // bad sim params rejected
        GpuSimParams bad = gp;
        bad.fixed_dt = 0.0f;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.gravity.x = kNaN;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.global_drag = -1.0f;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.max_speed = kNaN;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.field_count = 5;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.fields[1].strength = kNaN;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        bad = gp;
        bad.fields[2].falloff = -1.0f;
        CHECK(gpu.simulate(dev, bad, 0.1f) == 0);
        CHECK(gpu.simulate(dev, gp, 0.0f) == 0);
        CHECK(gpu.simulate(dev, gp, kNaN) == 0);
    }
    // expired particles freeze on GPU and are skipped by readback_to_pool
    {
        std::vector<GpuParticleState> init;
        init.push_back(make_state(0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.3f, 0.25f));  // expires
        init.push_back(make_state(2.0f, 1.0f, 0.0f, 0.5f, 0.0f, 0.0f, 10.0f, 0.0f));  // alive
        init.push_back(make_state(-1.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 5.0f, 0.0f));
        init[2].rotation = 1.0f;
        init[2].spin = 2.0f;
        init[2].size_start = 0.4f;
        init[2].size_end = 0.9f;
        init[2].r = 0.25f;
        init[2].g = 0.5f;
        init[2].b = 0.75f;
        init[2].a = 0.8f;
        init[2].drag = 0.25f;
        init[2].gravity_scale = 0.5f;
        init[2].flags = 5.0f;
        GpuSimParams gp;
        gp.gravity = {0.0f, -1.0f, 0.0f};
        gp.fixed_dt = 0.05f;
        gp.max_substeps = 16;
        CHECK(gpu.upload(dev, init.data(), 3));
        CHECK(gpu.simulate(dev, gp, 0.5f) == 10);
        std::vector<GpuParticleState> back(3);
        CHECK(gpu.readback(dev, back.data(), 0, 3));
        CHECK(back[0].age >= 0.3f - 1e-4f);
        const GpuParticleState frozen = back[0];
        CHECK(gpu.simulate(dev, gp, 0.5f) == 10);
        CHECK(gpu.readback(dev, back.data(), 0, 3));
        CHECK(near_f(back[0].x, frozen.x, 1e-6f) && near_f(back[0].y, frozen.y, 1e-6f) &&
              near_f(back[0].z, frozen.z, 1e-6f) && near_f(back[0].age, frozen.age, 1e-6f));
        CHECK(near_f(back[1].age, 1.0f, 1e-3f));
        CHECK(near_f(back[2].age, 1.0f, 1e-3f));

        ParticlePool pool(8);
        const u32 added = gpu.readback_to_pool(dev, pool, 0, 3);
        CHECK(added == 2);
        CHECK(pool.count() == 2);
        // find the converted particle at (-1,2,0)-ish and validate fields
        bool found = false;
        pool.for_each([&](const Particle &p, ParticleHandle) {
            if (near_f(p.color_start.r, 0.25f, 1e-3f) && near_f(p.color_start.b, 0.75f, 1e-3f)) {
                found = true;
                CHECK(near_f(p.size_start, 0.4f) && near_f(p.size_end, 0.9f));
                CHECK(near_f(p.color_start.g, 0.5f) && near_f(p.color_start.a, 0.8f));
                CHECK(near_f(p.color_end.a, 0.0f));
                CHECK(near_f(p.drag, 0.25f) && near_f(p.gravity_scale, 0.5f));
                CHECK(near_f(p.spin, 2.0f));
                CHECK(near_f(p.rotation, 1.0f + 2.0f * back[2].age, 5e-3f));
                CHECK(p.user_flags == 5u);
            }
        });
        CHECK(found);
        ParticlePool small(1);
        CHECK(gpu.readback_to_pool(dev, small, 0, 3) == 1);
        CHECK(small.count() == 1 && small.dropped_total() == 1);
        CHECK(gpu.readback_to_pool(dev, pool, 0, 0) == 0);
        GpuParticleState dummy{};
        CHECK(gpu.readback(dev, nullptr, 0, 0));
        CHECK(!gpu.readback(dev, nullptr, 0, 1));
        CHECK(!gpu.readback(dev, &dummy, 255, 2));
    }

    // GPU point sprite rendering (direct state buffer)
    const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                   static_cast<f32>(W) / static_cast<f32>(H));
    {
        std::vector<GpuParticleState> one;
        GpuParticleState s = make_state(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f);
        s.size_start = 2.0f;
        s.size_end = 2.0f;
        s.r = 1.0f;
        s.g = 0.5f;
        s.b = 0.2f;
        s.a = 1.0f;
        s.gravity_scale = 0.0f;
        one.push_back(s);
        CHECK(gpu.upload(dev, one.data(), 1));
        GpuParticleRenderParams rp;
        rp.soft_circle = true;
        rp.softness = 0.55f;
        rp.intensity = 1.0f;
        std::vector<u8> px;
        GpuParticleSystemStats st{};
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        CHECK(st.active == 1 && st.draw_points == 1 && st.capacity == 256);
        const u8 *c = px_at(px, W, W / 2, H / 2);
        CHECK(c[0] >= 248 && c[1] >= 115 && c[1] <= 142 && c[2] >= 38 && c[2] <= 66);
        const u8 *corner = px_at(px, W, 2, 2);
        CHECK(iabs_i(corner[0] - kBgR) <= 2 && iabs_i(corner[1] - kBgG) <= 2 &&
              iabs_i(corner[2] - kBgB) <= 2);
        const PxStats s1 = analyze(px, W, H);
        CHECK(s1.count >= 15000 && s1.count <= 26000);
        const int rad = measure_radius(px, W, H);
        CHECK(rad >= 72 && rad <= 86);

        // size interpolation over life (size 1 at age 0 -> smaller radius)
        s.size_start = 1.0f;
        s.size_end = 1.0f;
        s.age = 0.0f;
        one[0] = s;
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const int rad_small = measure_radius(px, W, H);
        CHECK(rad_small >= 33 && rad_small <= 44);
        // midpoint interpolation: start 1 -> end 2 at age=life/2 => size 1.5
        s.size_start = 1.0f;
        s.size_end = 2.0f;
        s.age = 1.0f;
        s.life = 2.0f;
        one[0] = s;
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const int rad_mid = measure_radius(px, W, H);
        CHECK(rad_mid >= 52 && rad_mid <= 64);

        // alpha fades with age/life (t=0.5 -> alpha 0.5 over background)
        s.size_start = 2.0f;
        s.size_end = 2.0f;
        s.age = 1.0f;
        s.life = 2.0f;
        one[0] = s;
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const u8 *c_half = px_at(px, W, W / 2, H / 2);
        CHECK(c_half[0] >= 120 && c_half[0] <= 140);
        CHECK(c_half[1] >= 58 && c_half[1] <= 76);
        CHECK(c_half[2] >= 25 && c_half[2] <= 42);

        // distance scaling: camera farther -> smaller point
        const Camera cam_far = make_camera({0.0f, 0.0f, 15.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                           static_cast<f32>(W) / static_cast<f32>(H));
        s.age = 0.0f;
        s.life = 2.0f;
        one[0] = s;
        CHECK(gpu.upload(dev, one.data(), 1));
        CHECK(render_gpu_points(gpu, cam_far, W, H, rp, px, &st));
        const int rad_far = measure_radius(px, W, H);
        CHECK(rad_far >= 22 && rad_far <= 31);

        // texture modulation
        std::vector<u8> texdata(4 * 4 * 4);
        for (u32 i = 0; i < 16; ++i) {
            texdata[i * 4 + 0] = 255;
            texdata[i * 4 + 1] = 128;
            texdata[i * 4 + 2] = 64;
            texdata[i * 4 + 3] = 255;
        }
        rhi::TextureDesc td;
        td.width = 4;
        td.height = 4;
        td.format = rhi::TextureFormat::RGBA8;
        td.min_filter = rhi::TextureFilter::Linear;
        td.mag_filter = rhi::TextureFilter::Linear;
        td.data = texdata.data();
        const rhi::TextureHandle tex = dev.create_texture(td);
        CHECK(tex != kInvalidHandle);
        if (tex != kInvalidHandle) {
            s.r = 1.0f;
            s.g = 1.0f;
            s.b = 1.0f;
            s.a = 1.0f;
            s.age = 0.0f;
            one[0] = s;
            CHECK(gpu.upload(dev, one.data(), 1));
            GpuParticleRenderParams trp = rp;
            trp.use_texture = true;
            trp.texture = tex;
            CHECK(render_gpu_points(gpu, cam, W, H, trp, px, &st));
            const u8 *ct = px_at(px, W, W / 2, H / 2);
            CHECK(iabs_i(ct[0] - 255) <= 3 && iabs_i(ct[1] - 128) <= 3 &&
                  iabs_i(ct[2] - 64) <= 3);
            trp.use_texture = true;
            trp.texture = kInvalidHandle;
            dev.bind_framebuffer(fbo);
            CHECK(!gpu.render_points(dev, trp));
            dev.destroy_texture(tex);
        }

        // dead particles are hidden
        std::vector<GpuParticleState> dead;
        GpuParticleState ds = make_state(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
        ds.age = 2.0f;
        ds.size_start = ds.size_end = 2.0f;
        dead.push_back(ds);
        CHECK(gpu.upload(dev, dead.data(), 1));
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        CHECK(analyze(px, W, H).count == 0);

        // blend modes for GPU points: two red 0.5 alpha particles
        std::vector<GpuParticleState> redtwo;
        for (int i = 0; i < 2; ++i) {
            GpuParticleState r = make_state(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f);
            r.size_start = r.size_end = 2.0f;
            r.r = 1.0f;
            r.g = 0.0f;
            r.b = 0.0f;
            r.a = 0.5f;
            r.gravity_scale = 0.0f;
            redtwo.push_back(r);
        }
        CHECK(gpu.upload(dev, redtwo.data(), 2));
        rp.soft_circle = false;
        rp.blend = ParticleBlendMode::Alpha;
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const u8 *pa2 = px_at(px, W, W / 2, H / 2);
        CHECK(pa2[0] >= 180 && pa2[0] <= 205);
        rp.blend = ParticleBlendMode::Additive;
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const u8 *padd = px_at(px, W, W / 2, H / 2);
        CHECK(padd[0] >= 245);
        CHECK(padd[0] > pa2[0] + 30);
        CHECK(padd[1] <= 10);
        rp.blend = ParticleBlendMode::Premultiplied;
        CHECK(render_gpu_points(gpu, cam, W, H, rp, px, &st));
        const u8 *ppre = px_at(px, W, W / 2, H / 2);
        CHECK(iabs_i(static_cast<int>(ppre[0]) - static_cast<int>(pa2[0])) <= 3);
        rp.blend = ParticleBlendMode::Alpha;
        std::vector<GpuParticleState> mul_one;
        GpuParticleState ms = make_state(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f);
        ms.size_start = ms.size_end = 2.0f;
        ms.r = ms.g = ms.b = 0.5f;
        ms.a = 1.0f;
        ms.gravity_scale = 0.0f;
        mul_one.push_back(ms);
        CHECK(gpu.upload(dev, mul_one.data(), 1));
        GpuParticleRenderParams mrp = rp;
        mrp.blend = ParticleBlendMode::Multiply;
        mrp.view_proj = &cam.vp;
        mrp.view = &cam.view;
        mrp.projection = &cam.proj;
        mrp.viewport_height = H;
        dev.bind_framebuffer(fbo);
        dev.set_viewport(0, 0, W, H);
        dev.clear(0.8f, 0.6f, 0.4f, 1.0f);
        CHECK(gpu.render_points(dev, mrp));
        const std::vector<u8> px_mul = read_fbo(dev, fbo, W, H);
        const u8 *pm = px_at(px_mul, W, W / 2, H / 2);
        CHECK(pm[0] >= 95 && pm[0] <= 109);
        CHECK(pm[1] >= 70 && pm[1] <= 84);
        CHECK(pm[2] >= 44 && pm[2] <= 58);

        // parameter validation for GPU point rendering
        CHECK(gpu.upload(dev, one.data(), 1));
        rp = GpuParticleRenderParams{};
        CHECK(!gpu.render_points(dev, rp));
        GpuParticleRenderParams vp = rp;
        vp.view_proj = &cam.vp;
        CHECK(!gpu.render_points(dev, vp));
        vp.view = &cam.view;
        CHECK(!gpu.render_points(dev, vp));
        vp.projection = &cam.proj;
        CHECK(!gpu.render_points(dev, vp));
        vp.viewport_height = H;
        CHECK(gpu.render_points(dev, vp));
        GpuParticleRenderParams badp = vp;
        badp.blend = static_cast<ParticleBlendMode>(8);
        CHECK(!gpu.render_points(dev, badp));
        badp = vp;
        badp.softness = kNaN;
        CHECK(!gpu.render_points(dev, badp));
        badp = vp;
        badp.intensity = -1.0f;
        CHECK(!gpu.render_points(dev, badp));
        badp = vp;
        badp.use_texture = true;
        badp.texture = kInvalidHandle;
        CHECK(!gpu.render_points(dev, badp));
        mat4 nan_v = cam.view;
        nan_v.m[3] = kNaN;
        badp = vp;
        badp.view = &nan_v;
        CHECK(!gpu.render_points(dev, badp));
        mat4 nan_p = cam.proj;
        nan_p.m[5] = 0.0f;
        badp = vp;
        badp.projection = &nan_p;
        CHECK(!gpu.render_points(dev, badp));
        CHECK(gpu.upload(dev, nullptr, 0));
        CHECK(gpu.active_count() == 0);
        CHECK(gpu.render_points(dev, vp));
        rp = vp;
    }

    // ParticleRenderer point sprite path (CPU instance stream)
    {
        std::vector<ParticleInstance> insts;
        insts.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.5f, 0.2f, 1.0f));
        ParticleRenderParams pp;
        pp.view = &cam.view;
        pp.projection = &cam.proj;
        pp.viewport_height = H;
        ParticleRenderStats st{};
        pp.point_sprites = true;
        pp.softness = 0.55f;
        CHECK(gpu_draw(dev, fbo, W, H, renderer, insts, cam, pp, &st));
        CHECK(st.submitted == 1 && st.drawn == 1 && st.draw_calls == 1);
        const std::vector<u8> px = read_fbo(dev, fbo, W, H);
        const u8 *c = px_at(px, W, W / 2, H / 2);
        CHECK(c[0] >= 248 && c[1] >= 115 && c[1] <= 142 && c[2] >= 38 && c[2] <= 66);
        const PxStats s1 = analyze(px, W, H);
        CHECK(s1.count >= 15000 && s1.count <= 26000);
        const int rad = measure_radius(px, W, H);
        CHECK(rad >= 72 && rad <= 86);
        const u8 *corner = px_at(px, W, 2, 2);
        CHECK(iabs_i(corner[0] - kBgR) <= 2 && iabs_i(corner[1] - kBgG) <= 2 &&
              iabs_i(corner[2] - kBgB) <= 2);

        // missing point-sprite params rejected
        ParticleRenderParams badp = pp;
        badp.view = nullptr;
        CHECK(!gpu_draw(dev, fbo, W, H, renderer, insts, cam, badp, &st));
        badp = pp;
        badp.projection = nullptr;
        CHECK(!gpu_draw(dev, fbo, W, H, renderer, insts, cam, badp, &st));
        badp = pp;
        badp.viewport_height = 0;
        CHECK(!gpu_draw(dev, fbo, W, H, renderer, insts, cam, badp, &st));
        mat4 zero_proj = cam.proj;
        zero_proj.m[5] = 0.0f;
        badp = pp;
        badp.projection = &zero_proj;
        CHECK(!gpu_draw(dev, fbo, W, H, renderer, insts, cam, badp, &st));
        mat4 nan_proj = cam.proj;
        nan_proj.m[0] = kNaN;
        badp = pp;
        badp.projection = &nan_proj;
        CHECK(!gpu_draw(dev, fbo, W, H, renderer, insts, cam, badp, &st));

        // additive blend through point sprite path
        std::vector<ParticleInstance> redtwo;
        for (int i = 0; i < 2; ++i) {
            redtwo.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.0f, 0.0f, 0.5f));
        }
        ParticleRenderParams addp = pp;
        addp.soft_circle = false;
        addp.blend = ParticleBlendMode::Additive;
        CHECK(gpu_draw(dev, fbo, W, H, renderer, redtwo, cam, addp, &st));
        const std::vector<u8> px_add = read_fbo(dev, fbo, W, H);
        CHECK(px_at(px_add, W, W / 2, H / 2)[0] >= 245);

        // distance scaling on the instance path too
        const Camera cam_far = make_camera({0.0f, 0.0f, 15.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                           static_cast<f32>(W) / static_cast<f32>(H));
        ParticleRenderParams farp = pp;
        farp.view = &cam_far.view;
        farp.projection = &cam_far.proj;
        CHECK(gpu_draw(dev, fbo, W, H, renderer, insts, cam_far, farp, &st));
        const std::vector<u8> px_far = read_fbo(dev, fbo, W, H);
        const int rad_far = measure_radius(px_far, W, H);
        CHECK(rad_far >= 22 && rad_far <= 31);

        // empty instance list is a successful no-op
        std::vector<ParticleInstance> none;
        CHECK(gpu_draw(dev, fbo, W, H, renderer, none, cam, pp, &st));
        CHECK(st.submitted == 0 && st.draw_calls == 0);
    }

    // GPU effect image: two clusters of state particles simulated and rendered on GPU
    {
        std::vector<GpuParticleState> batch;
        u32 seed = 0x1234567u;
        auto rnd = [&seed]() -> f32 {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return static_cast<f32>(seed >> 8) * (1.0f / 16777216.0f);
        };
        for (int i = 0; i < 220; ++i) {
            GpuParticleState s{};
            const bool cool = i < 120;
            const f32 theta = rnd() * 6.2831853f;
            const f32 z = rnd() * 2.0f - 1.0f;
            const f32 r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            const f32 speed = 0.6f + rnd() * 1.8f;
            s.x = (cool ? -1.2f : 1.2f) + (rnd() - 0.5f) * 0.2f;
            s.y = (cool ? 0.6f : 1.4f) + (rnd() - 0.5f) * 0.2f;
            s.z = (rnd() - 0.5f) * 0.3f;
            s.vx = std::cos(theta) * r * speed * (cool ? 1.0f : 0.8f);
            s.vy = z * speed * (cool ? 1.0f : 0.6f) + (cool ? 0.8f : 0.4f);
            s.vz = std::sin(theta) * r * speed * 0.5f;
            s.life = 1.2f + rnd() * 0.8f;
            s.age = rnd() * 0.6f;
            s.size_start = 0.16f + rnd() * 0.08f;
            s.size_end = 0.4f + rnd() * 0.2f;
            s.rotation = rnd() * 6.2831853f;
            s.spin = (rnd() - 0.5f) * 2.0f;
            if (cool) {
                s.r = 0.25f;
                s.g = 0.7f;
                s.b = 1.0f;
            } else {
                s.r = 1.0f;
                s.g = 0.45f + rnd() * 0.2f;
                s.b = 0.15f;
            }
            s.a = 1.0f;
            s.drag = 0.6f;
            s.gravity_scale = 0.2f;
            batch.push_back(s);
        }
        CHECK(gpu.upload(dev, batch.data(), static_cast<u32>(batch.size())));
        GpuSimParams gp;
        gp.gravity = {0.0f, -1.0f, 0.0f};
        gp.global_drag = 0.4f;
        gp.fixed_dt = 1.0f / 120.0f;
        gp.max_substeps = 8;
        CHECK(gpu.simulate(dev, gp, 0.35f) == 8);
        const Camera fxc = make_camera({0.0f, 1.4f, 7.2f}, {0.0f, 1.1f, 0.0f}, 45.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        GpuParticleRenderParams rp;
        rp.soft_circle = true;
        rp.softness = 0.75f;
        rp.intensity = 1.2f;
        std::vector<u8> px;
        GpuParticleSystemStats st{};
        CHECK(render_gpu_points(gpu, fxc, W, H, rp, px, &st));
        write_ppm(out_file("gpu_points.ppm"), px, W, H);
        const PxStats s = analyze(px, W, H);
        std::printf("[particle-test] fx=gpu_points instances=%u coverage=%.2f%% "
                    "mean_rgb=(%.1f,%.1f,%.1f) max_luma=%.1f warm=%u cool=%u gray=%u\n",
                    st.draw_points, 100.0 * static_cast<f64>(s.count) /
                                        (static_cast<f64>(W) * H),
                    s.mean_r(), s.mean_g(), s.mean_b(), s.max_luma, s.warm, s.cool, s.gray);
        CHECK(st.draw_points == 220);
        CHECK(s.count > 2000);
        CHECK(s.warm > 200 && s.cool > 200);
        CHECK(s.max_luma > 120.0f);
    }

    // shutdown / reinit / rejected ops
    {
        gpu.shutdown(dev);
        CHECK(!gpu.initialized());
        CHECK(gpu.capacity() == 0);
        GpuSimParams gp;
        CHECK(gpu.simulate(dev, gp, 0.1f) == 0);
        GpuParticleState s{};
        CHECK(!gpu.upload(dev, &s, 1));
        GpuParticleRenderParams rp;
        CHECK(!gpu.render_points(dev, rp));
        CHECK(gpu.init(dev, 16));
        CHECK(gpu.capacity() == 16);
        CHECK(gpu.upload(dev, &s, 1));
        gpu.shutdown(dev);
    }
}

static void test_gpu()
{
    const u32 W = 512;
    const u32 H = 384;
    ensure_out_dir();

    platform::Window window;
    platform::WindowDesc wd;
    wd.title = "OctaEngine Particle Test";
    wd.width = 320;
    wd.height = 240;
    wd.resizable = false;
    wd.vsync = false;
    const bool win_ok = window.create(wd) && window.make_context_current();
    CHECK(win_ok);
    if (!win_ok) {
        std::printf("[particle-test] failed to create GL window; GPU checks skipped\n");
        return;
    }
    std::unique_ptr<rhi::Device> dev(rhi::create_gl_device());
    const bool dev_ok = dev && dev->init();
    CHECK(dev_ok);
    if (!dev_ok) {
        if (dev) dev->shutdown();
        window.destroy();
        return;
    }

    rhi::FramebufferDesc fd;
    fd.width = W;
    fd.height = H;
    fd.color_format = rhi::TextureFormat::RGBA8;
    fd.depth = true;
    const rhi::FramebufferHandle fbo = dev->create_framebuffer(fd);
    CHECK(fbo != kInvalidHandle);
    if (fbo == kInvalidHandle) {
        dev->shutdown();
        window.destroy();
        return;
    }

    ParticleRenderer renderer;
    CHECK(renderer.init(*dev, 4096));
    CHECK(renderer.initialized());
    CHECK(renderer.capacity() == 4096);

    // single soft particle
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> insts;
        insts.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.5f, 0.2f, 1.0f));
        ParticleRenderParams params;
        params.soft_circle = true;
        params.softness = 0.55f;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        CHECK(stats.submitted == 1 && stats.drawn == 1 && stats.draw_calls == 1);
        CHECK(!stats.custom_draw);
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        write_ppm(out_file("single_soft.ppm"), px, W, H);

        const u8 *corner = px_at(px, W, 2, 2);
        CHECK(iabs_i(corner[0] - kBgR) <= 2 && iabs_i(corner[1] - kBgG) <= 2 &&
              iabs_i(corner[2] - kBgB) <= 2);
        const u8 *c = px_at(px, W, W / 2, H / 2);
        CHECK(c[0] >= 248);
        CHECK(c[1] >= 115 && c[1] <= 142);
        CHECK(c[2] >= 38 && c[2] <= 66);

        // radial symmetry and falloff
        const u8 *left = px_at(px, W, W / 2 - 40, H / 2);
        const u8 *right = px_at(px, W, W / 2 + 40, H / 2);
        const u8 *up = px_at(px, W, W / 2, H / 2 + 40);
        const u8 *down = px_at(px, W, W / 2, H / 2 - 40);
        CHECK(iabs_i(static_cast<int>(left[0]) - static_cast<int>(right[0])) <= 6);
        CHECK(iabs_i(static_cast<int>(up[0]) - static_cast<int>(down[0])) <= 6);
        CHECK(iabs_i(static_cast<int>(left[0]) - static_cast<int>(up[0])) <= 6);
        const u8 *diag_a = px_at(px, W, W / 2 + 28, H / 2 + 28);
        const u8 *diag_b = px_at(px, W, W / 2 - 28, H / 2 - 28);
        CHECK(iabs_i(static_cast<int>(diag_a[0]) - static_cast<int>(diag_b[0])) <= 6);

        const int offs[5] = {0, 20, 40, 60, 78};
        int vals[5] = {};
        for (int i = 0; i < 5; ++i) {
            vals[i] = px_at(px, W, W / 2 + offs[i], H / 2)[0];
        }
        for (int i = 1; i < 5; ++i) CHECK(vals[i] <= vals[i - 1] + 1);
        CHECK(vals[0] - vals[3] > 80);
        // outside the disc
        const u8 *outside = px_at(px, W, W / 2 + 84, H / 2);
        CHECK(iabs_i(outside[0] - kBgR) <= 3 && iabs_i(outside[1] - kBgG) <= 3 &&
              iabs_i(outside[2] - kBgB) <= 3);
        const PxStats s = analyze(px, W, H);
        CHECK(s.count >= 16000 && s.count <= 25000);

        // softness comparison: softer edge is dimmer at 40px offset
        params.softness = 0.95f;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px2 = read_fbo(*dev, fbo, W, H);
        const int soft40 = px_at(px2, W, W / 2 + 40, H / 2)[0];
        CHECK(soft40 < left[0]);

        // square mode draws corners too
        params.soft_circle = false;
        params.softness = 0.55f;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px3 = read_fbo(*dev, fbo, W, H);
        const u8 *sq = px_at(px3, W, W / 2 + 70, H / 2 + 70);
        CHECK(sq[0] >= 240);
        const PxStats s3 = analyze(px3, W, H);
        CHECK(s3.count > s.count);

        // intensity scaling
        params.soft_circle = true;
        params.intensity = 0.5f;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px4 = read_fbo(*dev, fbo, W, H);
        const u8 *dim = px_at(px4, W, W / 2, H / 2);
        CHECK(dim[0] >= 118 && dim[0] <= 140);
    }

    // sort / alpha blend order
    {
        const Camera cam = make_camera({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticlePool pool(8);
        Particle farp = make_basic_particle({0.0f, 0.0f, 0.0f});
        farp.size_start = farp.size_end = 3.0f;
        farp.color_start = farp.color_end = {1.0f, 0.0f, 0.0f, 0.5f};
        Particle nearp = make_basic_particle({0.0f, 0.0f, 1.0f});
        nearp.size_start = nearp.size_end = 3.0f;
        nearp.color_start = nearp.color_end = {0.0f, 0.0f, 1.0f, 0.5f};
        pool.spawn(nearp);
        pool.spawn(farp);

        std::vector<ParticleInstance> insts;
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 0.0f, 6.0f};
        opt.sort = ParticleSortMode::BackToFront;
        CHECK(build_particle_instances(pool, opt, insts) == 2);
        CHECK(near_f(insts[0].z, 0.0f) && near_f(insts[1].z, 1.0f));
        CHECK(near_f(insts[0].r, 1.0f) && near_f(insts[1].b, 1.0f));
        ParticleRenderParams params;
        params.soft_circle = false;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        const u8 *c = px_at(px, W, W / 2, H / 2);
        CHECK(c[2] > c[0] + 40);
        CHECK(c[0] >= 45 && c[0] <= 90);
        CHECK(c[2] >= 105 && c[2] <= 150);

        // unsorted (pool order near, far) flips the blend result
        opt.sort = ParticleSortMode::None;
        CHECK(build_particle_instances(pool, opt, insts) == 2);
        CHECK(near_f(insts[0].z, 1.0f));
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px_unsorted = read_fbo(*dev, fbo, W, H);
        const u8 *cu = px_at(px_unsorted, W, W / 2, H / 2);
        CHECK(cu[0] > cu[2] + 40);
    }

    // culled / empty draw leaves background intact
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticlePool pool(8);
        pool.spawn(make_basic_particle({0.0f, 0.0f, 20.0f}));
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 0.0f, 5.0f};
        opt.view_proj = &cam.vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats bst{};
        CHECK(build_particle_instances(pool, opt, insts, &bst) == 0);
        CHECK(bst.culled_frustum == 1);
        ParticleRenderStats stats{};
        ParticleRenderParams params;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        CHECK(stats.submitted == 0 && stats.draw_calls == 0 && stats.drawn == 0);
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        CHECK(analyze(px, W, H).count == 0);
    }

    // effect scene: fountain
    {
        ParticlePool pool(4096);
        EmitterParams ep;
        ep.shape = EmitterShape::Point;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.rate = 140.0f;
        ep.speed_min = 5.0f;
        ep.speed_max = 7.0f;
        ep.spread = 0.35f;
        ep.life_min = 1.5f;
        ep.life_max = 2.2f;
        ep.size_start = 0.16f;
        ep.size_end = 0.06f;
        ep.color_start = {0.55f, 0.8f, 1.0f, 1.0f};
        ep.color_end = {0.15f, 0.35f, 1.0f, 0.0f};
        ep.drag = 0.1f;
        ep.seed = 7u;
        Emitter em{};
        init_emitter(em, ep);
        PlaneCollision pc;
        pc.height = 0.0f;
        pc.restitution = 0.35f;
        pc.friction = 0.2f;
        ParticleHooks hooks{};
        hooks.ctx = &pc;
        hooks.collide = collide_plane_y;
        SimulationParams sp;
        sp.gravity = {0.0f, -9.81f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;
        simulate_loop(em, pool, sp, nullptr, 0, &hooks, 72, 1.0f / 60.0f);
        CHECK(pool.count() > 50);
        const Camera cam = make_camera({0.0f, 2.5f, 7.5f}, {0.0f, 2.0f, 0.0f}, 45.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 2.5f, 7.5f};
        opt.view_proj = &cam.vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats bst{};
        const u32 n = build_particle_instances(pool, opt, insts, &bst);
        CHECK(n > 50);
        ParticleRenderParams params;
        params.softness = 0.7f;
        params.intensity = 1.2f;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        write_ppm(out_file("fountain.ppm"), px, W, H);
        const PxStats s = analyze(px, W, H);
        print_fx("fountain", s, W, H, n);
        CHECK(s.count > 1200);
        CHECK(s.mean_b() > s.mean_r());
        CHECK(s.max_luma > 150.0f);
    }

    // effect scene: fire
    {
        ParticlePool pool(4096);
        EmitterParams ep;
        ep.shape = EmitterShape::Disc;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.radius = 0.28f;
        ep.rate = 260.0f;
        ep.speed_min = 0.4f;
        ep.speed_max = 1.1f;
        ep.spread = 0.25f;
        ep.life_min = 0.6f;
        ep.life_max = 1.1f;
        ep.size_start = 0.18f;
        ep.size_end = 0.55f;
        ep.color_start = {1.0f, 0.85f, 0.35f, 0.9f};
        ep.color_end = {1.0f, 0.1f, 0.02f, 0.0f};
        ep.drag = 1.2f;
        ep.seed = 21u;
        Emitter em{};
        init_emitter(em, ep);
        ForceField wind;
        wind.type = ForceFieldType::Directional;
        wind.vector = {0.8f, 0.0f, 0.0f};
        SimulationParams sp;
        sp.gravity = {0.0f, 1.5f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;
        simulate_loop(em, pool, sp, &wind, 1, nullptr, 60, 1.0f / 60.0f);
        CHECK(pool.count() > 60);
        const Camera cam = make_camera({0.0f, 1.2f, 3.6f}, {0.0f, 0.8f, 0.0f}, 45.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 1.2f, 3.6f};
        opt.view_proj = &cam.vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats bst{};
        const u32 n = build_particle_instances(pool, opt, insts, &bst);
        CHECK(n > 50);
        ParticleRenderParams params;
        params.softness = 0.75f;
        params.intensity = 1.15f;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        write_ppm(out_file("fire.ppm"), px, W, H);
        const PxStats s = analyze(px, W, H);
        print_fx("fire", s, W, H, n);
        CHECK(s.count > 3000);
        CHECK(s.mean_r() > s.mean_g() + 8.0f);
        CHECK(s.mean_g() > s.mean_b());
        CHECK(s.warm > s.cool);
    }

    // effect scene: fireworks (two bursts, warm + cool)
    {
        ParticlePool pool(4096);
        ForceField *no_fields = nullptr;
        SimulationParams sp;
        sp.gravity = {0.0f, -3.5f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;

        EmitterParams gold;
        gold.shape = EmitterShape::SphereShell;
        gold.radius = 0.1f;
        gold.direction = {0.0f, 1.0f, 0.0f};
        gold.burst_count = 150;
        gold.burst_interval = 0.0f;
        gold.speed_min = 2.0f;
        gold.speed_max = 5.0f;
        gold.spread = kPi;
        gold.life_min = 1.0f;
        gold.life_max = 1.6f;
        gold.size_start = 0.16f;
        gold.size_end = 0.05f;
        gold.color_start = {1.0f, 0.85f, 0.3f, 1.0f};
        gold.color_end = {1.0f, 0.25f, 0.05f, 0.0f};
        gold.drag = 0.4f;
        gold.seed = 101u;
        Emitter gold_em{};
        init_emitter(gold_em, gold);

        EmitterParams cool = gold;
        cool.burst_count = 130;
        cool.speed_min = 1.5f;
        cool.speed_max = 4.0f;
        cool.color_start = {0.3f, 0.9f, 1.0f, 1.0f};
        cool.color_end = {0.1f, 0.3f, 1.0f, 0.0f};
        cool.seed = 202u;
        Emitter cool_em{};
        init_emitter(cool_em, cool);

        for (int i = 0; i < 30; ++i) {
            const f32 h = 1.0f / 60.0f;
            emit_step(gold_em, pool, h, nullptr);
            emit_step(cool_em, pool, h, nullptr);
            step_simulation(pool, sp, no_fields, 0, h, nullptr);
        }
        CHECK(pool.count() >= 270);
        const Camera cam = make_camera({0.0f, 0.8f, 6.5f}, {0.0f, 0.5f, 0.0f}, 45.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 0.8f, 6.5f};
        opt.view_proj = &cam.vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats bst{};
        const u32 n = build_particle_instances(pool, opt, insts, &bst);
        CHECK(n >= 270);
        ParticleRenderParams params;
        params.softness = 0.7f;
        params.intensity = 1.25f;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        write_ppm(out_file("fireworks.ppm"), px, W, H);
        const PxStats s = analyze(px, W, H);
        print_fx("fireworks", s, W, H, n);
        CHECK(s.count > 2500);
        CHECK(s.warm > 200);
        CHECK(s.cool > 200);
        u32 left_count = 0;
        u32 right_count = 0;
        for (u32 y = 0; y < H; ++y) {
            for (u32 x = 0; x < W; ++x) {
                const u8 *p = px_at(px, W, x, y);
                const int diff = iabs_i(static_cast<int>(p[0]) - kBgR) +
                                 iabs_i(static_cast<int>(p[1]) - kBgG) +
                                 iabs_i(static_cast<int>(p[2]) - kBgB);
                if (diff <= 10) continue;
                if (x < W / 2) ++left_count;
                else ++right_count;
            }
        }
        const f32 ratio = static_cast<f32>(left_count + 1) / static_cast<f32>(right_count + 1);
        CHECK(ratio > 0.5f && ratio < 2.0f);
    }

    // effect scene: smoke
    {
        ParticlePool pool(4096);
        EmitterParams ep;
        ep.shape = EmitterShape::Disc;
        ep.position = {};
        ep.direction = {0.0f, 1.0f, 0.0f};
        ep.radius = 0.3f;
        ep.rate = 130.0f;
        ep.speed_min = 0.3f;
        ep.speed_max = 0.7f;
        ep.spread = 0.5f;
        ep.life_min = 1.2f;
        ep.life_max = 2.0f;
        ep.size_start = 0.5f;
        ep.size_end = 1.5f;
        ep.color_start = {0.55f, 0.55f, 0.6f, 0.35f};
        ep.color_end = {0.35f, 0.35f, 0.4f, 0.0f};
        ep.drag = 0.8f;
        ep.seed = 33u;
        Emitter em{};
        init_emitter(em, ep);
        ForceField wind;
        wind.type = ForceFieldType::Directional;
        wind.vector = {0.6f, 0.0f, 0.1f};
        SimulationParams sp;
        sp.gravity = {0.0f, 0.6f, 0.0f};
        sp.fixed_dt = 1.0f / 120.0f;
        sp.max_substeps = 8;
        simulate_loop(em, pool, sp, &wind, 1, nullptr, 84, 1.0f / 60.0f);
        CHECK(pool.count() > 60);
        const Camera cam = make_camera({0.0f, 1.6f, 6.5f}, {0.0f, 1.0f, 0.0f}, 45.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        ParticleRenderOptions opt;
        opt.eye = {0.0f, 1.6f, 6.5f};
        opt.view_proj = &cam.vp;
        std::vector<ParticleInstance> insts;
        ParticleBuildStats bst{};
        const u32 n = build_particle_instances(pool, opt, insts, &bst);
        CHECK(n > 50);
        ParticleRenderParams params;
        params.softness = 0.9f;
        params.intensity = 1.0f;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        write_ppm(out_file("smoke.ppm"), px, W, H);
        const PxStats s = analyze(px, W, H);
        print_fx("smoke", s, W, H, n);
        CHECK(s.count > 5000);
        CHECK(s.gray * 10 >= s.count * 7);
        CHECK(s.mean_r() < 170.0f);
        CHECK(std::fabs(s.mean_r() - s.mean_b()) < 20.0f);
    }

    // custom render hooks + texture mode + error paths
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> insts;
        insts.push_back(make_inst(0.0f, 0.0f, 0.0f, 3.0f, 1.0f, 1.0f, 1.0f, 1.0f));
        struct HookCtx {
            rhi::FramebufferHandle fbo = kInvalidHandle;
            int pre = 0;
            int post = 0;
            int draw = 0;
            bool succeed = true;
            bool pre_ok = true;
        } hc;
        hc.fbo = fbo;
        ParticleRenderHooks hooks{};
        hooks.ctx = &hc;
        hooks.pre_render = [](void *ctx, rhi::Device &, const ParticleRenderParams &) -> bool {
            auto *c = static_cast<HookCtx *>(ctx);
            ++c->pre;
            return c->pre_ok;
        };
        hooks.render_instances = [](void *ctx, rhi::Device &device, const ParticleInstance *, u32,
                                    const ParticleRenderParams &) -> bool {
            auto *c = static_cast<HookCtx *>(ctx);
            ++c->draw;
            if (!c->succeed) return false;
            device.bind_framebuffer(c->fbo);
            device.clear(0.3f, 0.1f, 0.5f, 1.0f);
            return true;
        };
        hooks.post_render = [](void *ctx, rhi::Device &, const ParticleRenderParams &) {
            ++static_cast<HookCtx *>(ctx)->post;
        };
        ParticleRenderParams params;
        ParticleRenderStats stats{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats, &hooks));
        CHECK(hc.pre == 1 && hc.draw == 1 && hc.post == 1);
        CHECK(stats.custom_draw);
        CHECK(stats.submitted == 1 && stats.drawn == 1 && stats.draw_calls == 1);
        const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
        const u8 *c = px_at(px, W, 10, 10);
        CHECK(iabs_i(c[0] - 77) <= 2 && iabs_i(c[1] - 26) <= 2 && iabs_i(c[2] - 128) <= 2);

        hc.succeed = false;
        stats = ParticleRenderStats{};
        CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats, &hooks));
        CHECK(hc.pre == 2 && hc.draw == 2 && hc.post == 2);
        CHECK(stats.custom_draw && stats.drawn == 0);

        hc.succeed = true;
        hc.pre_ok = false;
        stats = ParticleRenderStats{};
        CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats, &hooks));
        CHECK(hc.pre == 3 && hc.post == 2);
    }
    // texture mode
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<u8> texdata(4 * 4 * 4);
        for (u32 i = 0; i < 16; ++i) {
            texdata[i * 4 + 0] = 255;
            texdata[i * 4 + 1] = 128;
            texdata[i * 4 + 2] = 64;
            texdata[i * 4 + 3] = 255;
        }
        rhi::TextureDesc td;
        td.width = 4;
        td.height = 4;
        td.format = rhi::TextureFormat::RGBA8;
        td.min_filter = rhi::TextureFilter::Linear;
        td.mag_filter = rhi::TextureFilter::Linear;
        td.data = texdata.data();
        const rhi::TextureHandle tex = dev->create_texture(td);
        CHECK(tex != kInvalidHandle);
        if (tex != kInvalidHandle) {
            std::vector<ParticleInstance> insts;
            insts.push_back(make_inst(0.0f, 0.0f, 0.0f, 3.0f, 1.0f, 1.0f, 1.0f, 1.0f));
            ParticleRenderParams params;
            params.use_texture = true;
            params.texture = tex;
            params.soft_circle = false;
            ParticleRenderStats stats{};
            CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
            const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
            const u8 *c = px_at(px, W, W / 2, H / 2);
            CHECK(iabs_i(c[0] - 255) <= 3 && iabs_i(c[1] - 128) <= 3 && iabs_i(c[2] - 64) <= 3);
            const u8 *off = px_at(px, W, W / 2 + 60, H / 2 + 60);
            CHECK(iabs_i(off[0] - 255) <= 3 && iabs_i(off[1] - 128) <= 3);

            params.texture = kInvalidHandle;
            stats = ParticleRenderStats{};
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, params, &stats));
            dev->destroy_texture(tex);
        }
    }

    // blend modes (Alpha / Additive / Premultiplied / Multiply)
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> semi;
        semi.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 0.6f, 0.6f, 0.6f, 0.5f));
        ParticleRenderParams p;
        p.soft_circle = false;
        ParticleRenderStats st{};

        p.blend = ParticleBlendMode::Alpha;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, semi, cam, p, &st));
        const std::vector<u8> px_alpha = read_fbo(*dev, fbo, W, H);
        const u8 *pa = px_at(px_alpha, W, W / 2, H / 2);
        CHECK(pa[0] >= 73 && pa[0] <= 86);
        CHECK(pa[2] >= 78 && pa[2] <= 90);

        p.blend = ParticleBlendMode::Premultiplied;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, semi, cam, p, &st));
        const std::vector<u8> px_pre = read_fbo(*dev, fbo, W, H);
        const u8 *pp = px_at(px_pre, W, W / 2, H / 2);
        CHECK(pp[0] >= 73 && pp[0] <= 86);
        CHECK(iabs_i(static_cast<int>(pp[0]) - static_cast<int>(pa[0])) <= 2);

        std::vector<ParticleInstance> redtwo;
        for (int i = 0; i < 2; ++i) {
            redtwo.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.0f, 0.0f, 0.5f));
        }
        p.blend = ParticleBlendMode::Alpha;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, redtwo, cam, p, &st));
        const std::vector<u8> px_a2 = read_fbo(*dev, fbo, W, H);
        const u8 *pa2 = px_at(px_a2, W, W / 2, H / 2);
        CHECK(pa2[0] >= 180 && pa2[0] <= 205);
        p.blend = ParticleBlendMode::Additive;
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, redtwo, cam, p, &st));
        const std::vector<u8> px_add = read_fbo(*dev, fbo, W, H);
        const u8 *padd = px_at(px_add, W, W / 2, H / 2);
        CHECK(padd[0] >= 245);
        CHECK(padd[0] > pa2[0] + 30);
        CHECK(padd[1] <= 10);

        std::vector<ParticleInstance> mul_one;
        mul_one.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 0.5f, 0.5f, 0.5f, 1.0f));
        ParticleRenderParams mp = p;
        mp.blend = ParticleBlendMode::Multiply;
        mp.view_proj = cam.vp.m;
        mp.camera_right = cam.right;
        mp.camera_up = cam.up;
        dev->bind_framebuffer(fbo);
        dev->set_viewport(0, 0, W, H);
        dev->clear(0.8f, 0.6f, 0.4f, 1.0f);
        CHECK(renderer.render(*dev, mul_one.data(), 1, mp, &st));
        const std::vector<u8> px_mul = read_fbo(*dev, fbo, W, H);
        const u8 *pm = px_at(px_mul, W, W / 2, H / 2);
        CHECK(pm[0] >= 95 && pm[0] <= 109);
        CHECK(pm[1] >= 70 && pm[1] <= 84);
        CHECK(pm[2] >= 44 && pm[2] <= 58);
        const u8 *mc = px_at(px_mul, W, 2, 2);
        CHECK(iabs_i(mc[0] - 204) <= 2 && iabs_i(mc[1] - 153) <= 2 &&
              iabs_i(mc[2] - 102) <= 2);
    }

    // optional directional lighting
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> one;
        one.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 0.8f, 0.8f, 0.8f, 1.0f));
        ParticleRenderParams p;
        p.soft_circle = true;
        p.softness = 0.5f;
        ParticleRenderStats st{};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, one, cam, p, &st));
        const std::vector<u8> px0 = read_fbo(*dev, fbo, W, H);
        const int r0 = px_at(px0, W, W / 2 + 40, H / 2)[0];
        const int l0 = px_at(px0, W, W / 2 - 40, H / 2)[0];
        CHECK(iabs_i(r0 - l0) <= 3);
        CHECK(r0 >= 190);

        p.lit = true;
        p.light_dir = {1.0f, 0.0f, 0.3f};
        p.light_color = {1.0f, 1.0f, 1.0f};
        p.ambient = {0.2f, 0.2f, 0.2f};
        CHECK(gpu_draw(*dev, fbo, W, H, renderer, one, cam, p, &st));
        const std::vector<u8> px1 = read_fbo(*dev, fbo, W, H);
        const int r1 = px_at(px1, W, W / 2 + 40, H / 2)[0];
        const int l1 = px_at(px1, W, W / 2 - 40, H / 2)[0];
        CHECK(r1 > l1 + 60);
        CHECK(r1 >= 130 && r1 <= 230);
        CHECK(l1 <= 80);

        p.light_dir = {0.0f, 0.0f, 0.0f};
        CHECK(!gpu_draw(*dev, fbo, W, H, renderer, one, cam, p, &st));
        p.light_dir = {kNaN, 0.0f, 1.0f};
        CHECK(!gpu_draw(*dev, fbo, W, H, renderer, one, cam, p, &st));
        p.light_dir = {1.0f, 0.0f, 0.3f};
        p.ambient.x = kNaN;
        CHECK(!gpu_draw(*dev, fbo, W, H, renderer, one, cam, p, &st));
        p.ambient = {0.25f, 0.25f, 0.25f};
        p.lit = false;
    }

    // optional shadow sampling from a caller-provided depth texture
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<u32> depth(8 * 8);
        const u32 d_near = static_cast<u32>(0.2 * 4294967295.0);
        for (u32 y = 0; y < 8; ++y) {
            for (u32 x = 0; x < 8; ++x) depth[static_cast<std::size_t>(y) * 8 + x] =
                (x < 4) ? d_near : 0xFFFFFFFFu;
        }
        rhi::TextureDesc td;
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::Depth24;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = depth.data();
        const rhi::TextureHandle shadow = dev->create_texture(td);
        CHECK(shadow != kInvalidHandle);
        if (shadow != kInvalidHandle) {
            std::vector<ParticleInstance> insts;
            insts.push_back(make_inst(-1.0f, 0.0f, 0.0f, 1.2f, 1.0f, 1.0f, 1.0f, 1.0f));
            insts.push_back(make_inst(1.0f, 0.0f, 0.0f, 1.2f, 1.0f, 1.0f, 1.0f, 1.0f));
            ParticleRenderParams p;
            p.soft_circle = false;
            const mat4 light_vp = mat4::ortho(-2.0f, 2.0f, -2.0f, 2.0f, -1.0f, 1.0f);
            p.shadow_depth = shadow;
            p.light_view_proj = light_vp.m;
            p.shadow_bias = 0.002f;
            p.shadow_strength = 0.5f;
            ParticleRenderStats st{};
            CHECK(gpu_draw(*dev, fbo, W, H, renderer, insts, cam, p, &st));
            const std::vector<u8> px = read_fbo(*dev, fbo, W, H);
            const u8 *sh = px_at(px, W, W / 2 - 82, H / 2);
            const u8 *litp = px_at(px, W, W / 2 + 82, H / 2);
            CHECK(sh[0] >= 110 && sh[0] <= 150);
            CHECK(litp[0] >= 245);

            ParticleRenderParams bad = p;
            bad.light_view_proj = nullptr;
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, bad, &st));
            bad = p;
            bad.shadow_depth = kInvalidHandle;
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, bad, &st));
            bad = p;
            bad.shadow_bias = kNaN;
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, bad, &st));
            bad = p;
            bad.shadow_strength = kInf;
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, bad, &st));
            mat4 nan_lv = light_vp;
            nan_lv.m[5] = kNaN;
            bad = p;
            bad.light_view_proj = nan_lv.m;
            CHECK(!gpu_draw(*dev, fbo, W, H, renderer, insts, cam, bad, &st));
            dev->destroy_texture(shadow);
        }
    }

    test_gpu_particles(*dev, fbo, W, H, renderer);

    // renderer error paths
    {
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> empty;
        ParticleRenderParams base;
        ParticleRenderStats stats{};

        // uninitialized renderer
        ParticleRenderer uninit;
        base.view_proj = cam.vp.m;
        CHECK(!uninit.render(*dev, nullptr, 0, base, &stats));
        CHECK(!uninit.init(*dev, 0));
        CHECK(!uninit.initialized());

        // null instances with count > 0
        base.view_proj = cam.vp.m;
        base.camera_right = cam.right;
        base.camera_up = cam.up;
        CHECK(!renderer.render(*dev, nullptr, 1, base, &stats));
        // null view_proj
        std::vector<ParticleInstance> one;
        one.push_back(make_inst(0, 0, 0, 1.0f, 1, 1, 1, 1));
        ParticleRenderParams bad = base;
        bad.view_proj = nullptr;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        // NaN view_proj
        mat4 nan_vp = cam.vp;
        nan_vp.m[0] = kNaN;
        bad = base;
        bad.view_proj = nan_vp.m;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        // NaN camera vectors
        bad = base;
        bad.camera_right.x = kNaN;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        bad = base;
        bad.camera_up.y = kInf;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        // NaN / negative intensity / NaN softness
        bad = base;
        bad.intensity = kNaN;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        bad = base;
        bad.intensity = -1.0f;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        bad = base;
        bad.softness = kNaN;
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        // invalid blend mode / lit params
        bad = base;
        bad.blend = static_cast<ParticleBlendMode>(9);
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        bad = base;
        bad.lit = true;
        bad.light_dir = {0.0f, 0.0f, 0.0f};
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        bad = base;
        bad.lit = true;
        bad.light_color = {kNaN, 0.0f, 0.0f};
        CHECK(!renderer.render(*dev, one.data(), 1, bad, &stats));
        // count over capacity
        const u32 big = renderer.capacity() + 1;
        CHECK(!renderer.render(*dev, one.data(), big, base, &stats));
        CHECK(stats.submitted == 0);

        // zero count is a successful no-op
        ParticleRenderParams zero = base;
        CHECK(renderer.render(*dev, nullptr, 0, zero, &stats));
        CHECK(stats.submitted == 0 && stats.drawn == 0 && stats.draw_calls == 0);

        // re-init replaces resources
        CHECK(renderer.init(*dev, 512));
        CHECK(renderer.capacity() == 512);
        CHECK(renderer.render(*dev, one.data(), 1, base, &stats));
        CHECK(stats.drawn == 1);
        CHECK(!renderer.render(*dev, one.data(), 600, base, &stats));
        renderer.shutdown(*dev);
        CHECK(!renderer.initialized());
        CHECK(!renderer.render(*dev, one.data(), 1, base, &stats));
    }

    dev->destroy_framebuffer(fbo);

    // lifecycle: renderer object outlives the device; destruction does not touch the device
    {
        rhi::FramebufferHandle life_fbo = dev->create_framebuffer(fd);
        CHECK(life_fbo != kInvalidHandle);
        ParticleRenderer late;
        CHECK(late.init(*dev, 64));
        CHECK(late.initialized());
        const Camera cam = make_camera({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, 50.0f,
                                       static_cast<f32>(W) / static_cast<f32>(H));
        std::vector<ParticleInstance> insts;
        insts.push_back(make_inst(0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.5f, 0.2f, 1.0f));
        ParticleRenderParams p;
        p.view_proj = cam.vp.m;
        p.camera_right = cam.right;
        p.camera_up = cam.up;
        ParticleRenderStats st{};
        CHECK(late.render(*dev, insts.data(), 1, p, &st));
        CHECK(st.drawn == 1);
        late.shutdown(*dev);
        CHECK(!late.initialized());
        CHECK(!late.render(*dev, insts.data(), 1, p, &st));
        CHECK(late.init(*dev, 64));
        CHECK(late.render(*dev, insts.data(), 1, p, &st));
        // leave 'late' initialized while the device shuts down and is destroyed first
        dev->shutdown();
        dev.reset();
    }
    window.destroy();
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
            g_out_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: particle_test [--out-dir DIR]\n");
            return 0;
        } else {
            std::printf("unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    test_pool();
    test_emitter();
    test_simulation();
    test_force_fields();
    test_collision();
    test_hooks();
    test_instances();
    test_effects_cpu();
    test_emitter_backlog();
    test_collision_shapes();
    test_effect_io();
    test_gpu();

    std::printf("[particle-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
