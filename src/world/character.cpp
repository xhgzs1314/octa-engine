#include "world/character.h"

#include <algorithm>
#include <cmath>

namespace octa::world {

namespace {

bool sweep_capsule_local(const Bih &bih, const BihMeshView &mesh, const vec3 &foot,
                         const vec3 &dir, f32 max_dist, f32 radius, f32 height,
                         SphereCastHit &out)
{
    const f32 ys[3] = {radius, height * 0.5f, height - radius};
    bool any = false;
    f32 best = max_dist;
    SphereCastHit best_hit{};
    for (int i = 0; i < 3; ++i) {
        if (i > 0 && (std::fabs(ys[i] - ys[i - 1]) < 1e-5f)) continue;
        const vec3 c{foot.x, foot.y + ys[i], foot.z};
        SphereCastHit h;
        if (!bih.sphere_cast(mesh, c, radius, dir, any ? best : max_dist, BihCull::None, h)) {
            continue;
        }
        if (!any || h.dist < best) {
            any = true;
            best = h.dist;
            best_hit = h;
        }
    }
    if (any) {
        out = best_hit;
        out.dist = best;
        return true;
    }
    return false;
}

}  // namespace

CharacterController::CharacterController(const Bih &bih, const BihMeshView &mesh, f32 scale)
    : bih_(bih), mesh_(mesh), scale_(scale > 1e-8f ? scale : 1.0f)
{
}

bool CharacterController::capsule_cast(const vec3 &feet_world, const vec3 &dir, f32 max_dist,
                                       const CharacterParams &params, SphereCastHit &hit) const
{
    hit = SphereCastHit{};
    if (!bih_.valid() || !mesh_.indices) return false;
    const f32 inv = 1.0f / scale_;
    const f32 lr = params.radius * inv;
    f32 lh = params.height * inv;
    if (lr <= 0.0f || lh <= 0.0f || max_dist < 0.0f) return false;
    if (lh < lr * 2.0f) lh = lr * 2.0f;
    const f32 len = dir.length();
    if (len < 1e-8f) return false;
    const vec3 d = dir * (1.0f / len);
    const f32 local_max = max_dist * inv;
    const vec3 foot = feet_world * inv;
    SphereCastHit local;
    if (!sweep_capsule_local(bih_, mesh_, foot, d, local_max, lr, lh, local)) return false;
    hit = local;
    hit.dist = local.dist * scale_;
    hit.point = local.point * scale_;
    return true;
}

bool CharacterController::move(const vec3 &feet_world, const vec3 &displacement,
                               const CharacterParams &params, CharacterMoveResult &out) const
{
    out = CharacterMoveResult{};
    out.position = feet_world;
    if (!bih_.valid() || !mesh_.indices) return false;
    const f32 inv = 1.0f / scale_;
    const f32 lr = params.radius * inv;
    f32 lh = params.height * inv;
    if (lr <= 0.0f || lh <= 0.0f) return false;
    if (lh < lr * 2.0f) lh = lr * 2.0f;
    const f32 lstep = std::max(0.0f, params.step_height * inv);
    const f32 lskin = std::max(0.0f, params.skin * inv);
    const f32 probe = std::max(lskin * 2.0f, 0.08f * inv);
    const vec3 disp = displacement * inv;
    vec3 pos = feet_world * inv;

    bool grounded = false;
    vec3 ground_n{0.0f, 1.0f, 0.0f};
    bool hit_wall = false;
    vec3 wall_n{0.0f, 1.0f, 0.0f};
    bool hit_ceiling = false;
    vec3 ceiling_n{0.0f, -1.0f, 0.0f};
    bool stepped = false;

    auto sweep = [&](const vec3 &foot, const vec3 &dir, f32 maxd, SphereCastHit &h) -> bool {
        return sweep_capsule_local(bih_, mesh_, foot, dir, maxd, lr, lh, h);
    };
    auto probe_down = [&](const vec3 &foot, f32 maxd, SphereCastHit &h) -> bool {
        const vec3 center{foot.x, foot.y + lr, foot.z};
        return bih_.sphere_cast(mesh_, center, lr, {0.0f, -1.0f, 0.0f}, maxd,
                                BihCull::None, h);
    };

    // 起始贴地：仅在非上升位移时吸附到地面
    if (disp.y <= 1e-6f) {
        SphereCastHit gh;
        if (probe_down(pos, probe, gh) && gh.normal.y >= 0.5f) {
            grounded = true;
            ground_n = gh.normal;
            const f32 snap = std::min(gh.dist, probe);
            pos.y -= snap;
        }
    }

    // 水平滑动（沿接触法线剔除穿透分量）
    const vec3 h_disp{disp.x, 0.0f, disp.z};
    const vec3 pos_before_h = pos;
    auto horizontal_move = [&](vec3 &cur, vec3 rem, vec3 &out_normal) -> bool {
        bool blocked = false;
        for (int iter = 0; iter < 4; ++iter) {
            const f32 len = rem.length();
            if (len < 1e-5f) break;
            const vec3 dir = rem * (1.0f / len);
            SphereCastHit hh;
            if (!sweep(cur, dir, len, hh)) {
                cur += rem;
                break;
            }
            const f32 travel = std::max(0.0f, std::min(len, hh.dist - lskin));
            cur += dir * travel;
            blocked = true;
            out_normal = hh.normal;
            vec3 left = dir * (len - travel);
            const f32 into = left.dot(hh.normal);
            if (into < 0.0f) left = left - hh.normal * into;
            left.y = 0.0f;
            if (left.length() < 1e-5f) break;
            if (travel < 1e-5f && iter >= 2) break;
            rem = left;
        }
        return blocked;
    };
    vec3 wall_normal_h{0.0f, 1.0f, 0.0f};
    const bool blocked = horizontal_move(pos, h_disp, wall_normal_h);
    if (blocked) {
        hit_wall = true;
        wall_n = wall_normal_h;
    }

    // 台阶跨越：仅在贴地且非上升时尝试
    if (blocked && grounded && lstep > 0.0f && disp.y <= 1e-6f) {
        SphereCastHit up_hit;
        f32 up_allow = lstep;
        if (sweep(pos, {0.0f, 1.0f, 0.0f}, lstep, up_hit)) {
            up_allow = std::max(0.0f, std::min(lstep, up_hit.dist - lskin));
        }
        if (up_allow > lskin * 2.0f) {
            const vec3 pos_up = pos + vec3{0.0f, up_allow, 0.0f};
            const vec3 flat = pos - pos_before_h;
            const vec3 h_len = h_disp;
            const f32 want_len = h_len.length();
            vec3 dir_h{0.0f, 0.0f, 0.0f};
            f32 rem_len = 0.0f;
            if (want_len > 1e-5f) {
                dir_h = h_len * (1.0f / want_len);
                const f32 done = flat.dot(dir_h);
                rem_len = std::max(0.0f, want_len - done);
            }
            if (rem_len > 1e-5f) {
                vec3 pos_fwd = pos_up;
                SphereCastHit fwd_hit;
                f32 fwd_travel = rem_len;
                if (sweep(pos_fwd, dir_h, rem_len, fwd_hit)) {
                    fwd_travel = std::max(0.0f, std::min(rem_len, fwd_hit.dist - lskin));
                }
                pos_fwd += dir_h * fwd_travel;
                SphereCastHit down_hit;
                if (sweep(pos_fwd, {0.0f, -1.0f, 0.0f}, up_allow, down_hit) &&
                    down_hit.normal.y >= 0.5f) {
                    const f32 drop = std::max(0.0f, std::min(up_allow, down_hit.dist - lskin));
                    const vec3 pos_land = pos_fwd + vec3{0.0f, -drop, 0.0f};
                    const f32 base_y = pos_before_h.y;
                    const f32 flat_prog = flat.dot(dir_h);
                    const f32 step_prog = (pos_land - pos_before_h).dot(dir_h);
                    if (step_prog > flat_prog + 1e-4f &&
                        pos_land.y >= base_y - 1e-4f &&
                        pos_land.y <= base_y + lstep + 1e-4f) {
                        pos = pos_land;
                        stepped = true;
                        grounded = true;
                        ground_n = down_hit.normal;
                        if ((pos - pos_before_h).length() >= want_len - 1e-4f) {
                            hit_wall = false;
                        }
                    }
                }
            }
        }
    }

    // 水平移动后重新确认脚下地面（走出边缘则失去 grounded）
    if (grounded && !stepped && disp.y <= 1e-6f) {
        SphereCastHit gh;
        if (!probe_down(pos, probe, gh) || gh.normal.y < 0.5f) {
            grounded = false;
        } else {
            ground_n = gh.normal;
            const f32 snap = std::min(gh.dist, probe);
            pos.y -= snap;
        }
    }

    // 垂直位移：上升检测天花板，下降检测地面
    if (disp.y > 1e-6f) {
        SphereCastHit ch;
        if (sweep(pos, {0.0f, 1.0f, 0.0f}, disp.y, ch)) {
            const f32 travel = std::max(0.0f, std::min(disp.y, ch.dist - lskin));
            pos.y += travel;
            hit_ceiling = true;
            ceiling_n = ch.normal;
        } else {
            pos.y += disp.y;
        }
        grounded = false;
    } else if (disp.y < -1e-6f) {
        SphereCastHit dh;
        const f32 down = -disp.y;
        if (sweep(pos, {0.0f, -1.0f, 0.0f}, down, dh)) {
            const f32 travel = std::max(0.0f, std::min(down, dh.dist - lskin));
            pos.y -= travel;
            if (dh.normal.y >= 0.5f) {
                grounded = true;
                ground_n = dh.normal;
            }
        } else {
            pos.y -= down;
            grounded = false;
        }
    }

    out.position = pos * scale_;
    out.grounded = grounded;
    out.ground_normal = ground_n;
    out.hit_wall = hit_wall;
    out.wall_normal = wall_n;
    out.hit_ceiling = hit_ceiling;
    out.ceiling_normal = ceiling_n;
    out.stepped = stepped;
    return true;
}

}  // namespace octa::world
