#include "world/bih.h"
#include "core/log.h"

#include <algorithm>
#include <array>

namespace octa::world {

void Bih::clear()
{
    nodes_.clear();
    node_bounds_.clear();
    tris_.clear();
    root_bounds_.reset();
}

bool Bih::build(const BihMeshView &mesh)
{
    clear();
    if (!mesh.vertices || !mesh.indices || mesh.vertex_stride < sizeof(vec3) ||
        mesh.tri_count == 0) {
        log(LogLevel::Error, "bih: invalid mesh view (vertices=%s indices=%s stride=%u tris=%u)",
            mesh.vertices ? "ok" : "null", mesh.indices ? "ok" : "null",
            mesh.vertex_stride, mesh.tri_count);
        return false;
    }
    tris_.reserve(mesh.tri_count);
    for (u32 t = 0; t < mesh.tri_count; ++t) {
        const u32 i0 = mesh.indices[t * 3 + 0];
        const u32 i1 = mesh.indices[t * 3 + 1];
        const u32 i2 = mesh.indices[t * 3 + 2];
        TriInfo info;
        info.index = t;
        info.bounds.expand(mesh.vertex(i0));
        info.bounds.expand(mesh.vertex(i1));
        info.bounds.expand(mesh.vertex(i2));
        info.center = info.bounds.center();
        tris_.push_back(info);
    }
    const u32 root = build_recursive(0, static_cast<u32>(tris_.size()), 0);
    root_bounds_ = node_bounds_[root];
    return true;
}

u32 Bih::build_recursive(u32 begin, u32 end, u32 depth)
{
    Aabb bounds;
    for (u32 i = begin; i < end; ++i) bounds.expand(tris_[i].bounds);
    const u32 node_idx = static_cast<u32>(nodes_.size());
    nodes_.push_back(Node{});
    node_bounds_.push_back(bounds);

    const u32 count = end - begin;
    if (count <= kLeafTris || depth >= kMaxDepth) {
        nodes_[node_idx].left_or_begin = begin;
        nodes_[node_idx].right_or_count = count;
        nodes_[node_idx].leaf = 1;
        return node_idx;
    }

    const vec3 ext = bounds.extent();
    u32 axis = (ext.x >= ext.y && ext.x >= ext.z) ? 0 : (ext.y >= ext.z ? 1 : 2);
    const auto coord = [axis](const TriInfo &ti) -> f32 {
        return axis == 0 ? ti.center.x : (axis == 1 ? ti.center.y : ti.center.z);
    };
    const f32 split_plane = axis == 0 ? bounds.center().x
        : (axis == 1 ? bounds.center().y : bounds.center().z);

    const auto first_split = std::partition(tris_.begin() + begin, tris_.begin() + end,
                                            [&](const TriInfo &ti) {
                                                return coord(ti) < split_plane;
                                            });
    u32 split = static_cast<u32>(
        std::partition_point(tris_.begin() + begin, first_split,
                             [&](const TriInfo &ti) { return coord(ti) < split_plane; }) -
        tris_.begin());
    // 退化回退：质心同侧时按中位数切分，保证深度受控
    if (split == begin || split == end) {
        const u32 mid = begin + count / 2;
        std::nth_element(tris_.begin() + begin, tris_.begin() + mid, tris_.begin() + end,
                         [&](const TriInfo &a, const TriInfo &b) {
                             return coord(a) < coord(b);
                         });
        split = mid;
    }
    nodes_[node_idx].leaf = 0;
    nodes_[node_idx].axis = static_cast<u8>(axis);
    const u32 left = build_recursive(begin, split, depth + 1);
    const u32 right = build_recursive(split, end, depth + 1);
    nodes_[node_idx].left_or_begin = left;
    nodes_[node_idx].right_or_count = right;
    return node_idx;
}

void Bih::traverse(const BihMeshView &mesh, const Ray &ray, f32 max_dist, BihCull cull,
                   TriVisitor visitor, void *user) const
{
    if (nodes_.empty() || !visitor || max_dist <= 0.0f || !mesh.indices) return;
    std::array<u32, kStackDepth> stack{};
    u32 sp = 0;
    stack[sp++] = 0;
    const f32 dir[3] = {ray.dir.x, ray.dir.y, ray.dir.z};
    const bool cull_back = has_cull(cull, BihCull::Backface);
    const bool use_alpha = has_cull(cull, BihCull::Alpha) && mesh.alpha_mask != nullptr;

    while (sp > 0) {
        const u32 idx = stack[--sp];
        const Node &node = nodes_[idx];
        f32 t_box = 0.0f;
        if (!ray_box_intersect(ray, node_bounds_[idx], 0.0f, max_dist, t_box)) continue;
        if (node.leaf) {
            const u32 begin = node.left_or_begin;
            const u32 end = begin + node.right_or_count;
            for (u32 i = begin; i < end; ++i) {
                const TriInfo &ti = tris_[i];
                if (!ray_box_intersect(ray, ti.bounds, 0.0f, max_dist, t_box)) continue;
                if (use_alpha && !mesh.alpha_mask(mesh, ti.index, mesh.alpha_user)) continue;
                const u32 t3 = ti.index * 3;
                const vec3 a = mesh.vertex(mesh.indices[t3 + 0]);
                const vec3 b = mesh.vertex(mesh.indices[t3 + 1]);
                const vec3 c = mesh.vertex(mesh.indices[t3 + 2]);
                f32 t = 0.0f, u = 0.0f, v = 0.0f;
                if (!ray_triangle_intersect(ray, a, b, c, cull_back, t, u, v)) continue;
                if (t > max_dist) continue;
                vec3 normal = (b - a).cross(c - a).normalized();
                if (normal.dot(ray.dir) > 0.0f) normal = -normal;
                if (!visitor(ti.index, t, normal, user)) return;
            }
        } else {
            const u32 left = node.left_or_begin;
            const u32 right = node.right_or_count;
            const bool near_left = dir[node.axis] >= 0.0f;
            const u32 near_node = near_left ? left : right;
            const u32 far_node = near_left ? right : left;
            if (sp + 2 <= kStackDepth) {
                stack[sp++] = far_node;
                stack[sp++] = near_node;
            }
        }
    }
}

namespace {

struct RaycastContext {
    const Ray *ray = nullptr;
    BihHit *hit = nullptr;
    f32 best = 1e30f;
};

bool record_nearest(u32 tri_index, f32 dist, const vec3 &normal, void *user)
{
    auto *ctx = static_cast<RaycastContext *>(user);
    if (dist >= ctx->best) return true;
    ctx->best = dist;
    ctx->hit->hit = true;
    ctx->hit->dist = dist;
    ctx->hit->tri_index = tri_index;
    ctx->hit->point = ctx->ray->origin + ctx->ray->dir * dist;
    ctx->hit->normal = normal;
    return true;
}

}  // namespace

bool Bih::raycast(const BihMeshView &mesh, const Ray &ray, f32 max_dist, BihCull cull,
                  BihHit &hit) const
{
    hit = BihHit{};
    RaycastContext ctx;
    ctx.ray = &ray;
    ctx.hit = &hit;
    ctx.best = max_dist;
    traverse(mesh, ray, max_dist, cull, &record_nearest, &ctx);
    return hit.hit;
}

bool Bih::may_intersect_sphere(const vec3 &center, f32 radius) const
{
    if (!root_bounds_.valid()) return false;
    return root_bounds_.distance_squared(center) <= radius * radius;
}

}  // namespace octa::world
