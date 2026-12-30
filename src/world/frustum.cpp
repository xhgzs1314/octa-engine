#include "world/frustum.h"

namespace octa::world {

void Frustum::set_from_view_proj(const mat4 &vp)
{
    const f32 *m = vp.m;  // m[col * 4 + row]
    auto row = [m](int r) -> vec4 {
        return {m[r], m[4 + r], m[8 + r], m[12 + r]};
    };
    const vec4 r0 = row(0);
    const vec4 r1 = row(1);
    const vec4 r2 = row(2);
    const vec4 r3 = row(3);
    const vec4 raw[6] = {
        {r3.x + r0.x, r3.y + r0.y, r3.z + r0.z, r3.w + r0.w},  // left
        {r3.x - r0.x, r3.y - r0.y, r3.z - r0.z, r3.w - r0.w},  // right
        {r3.x + r1.x, r3.y + r1.y, r3.z + r1.z, r3.w + r1.w},  // bottom
        {r3.x - r1.x, r3.y - r1.y, r3.z - r1.z, r3.w - r1.w},  // top
        {r3.x + r2.x, r3.y + r2.y, r3.z + r2.z, r3.w + r2.w},  // near
        {r3.x - r2.x, r3.y - r2.y, r3.z - r2.z, r3.w - r2.w},  // far
    };
    for (int i = 0; i < 6; ++i) {
        planes_[i].n = {raw[i].x, raw[i].y, raw[i].z};
        planes_[i].d = raw[i].w;
        planes_[i].normalize();
    }
}

Frustum::Visibility Frustum::test_aabb(const Aabb &box) const
{
    if (!box.valid()) return Visibility::Out;
    const vec3 c = box.center();
    const vec3 e = box.extent();
    bool partial = false;
    for (const Plane &p : planes_) {
        const f32 dc = p.dist(c);
        const f32 dr = std::fabs(p.n.x) * e.x + std::fabs(p.n.y) * e.y +
                       std::fabs(p.n.z) * e.z;
        if (dc + dr < 0.0f) return Visibility::Out;
        if (dc - dr < 0.0f) partial = true;
    }
    return partial ? Visibility::Partial : Visibility::Full;
}

Frustum::Visibility Frustum::test_sphere(const vec3 &center, f32 radius) const
{
    bool partial = false;
    for (const Plane &p : planes_) {
        const f32 dc = p.dist(center);
        if (dc + radius < 0.0f) return Visibility::Out;
        if (dc - radius < 0.0f) partial = true;
    }
    return partial ? Visibility::Partial : Visibility::Full;
}

u32 Frustum::distance_bucket(const vec3 &eye, const vec3 &center, f32 bucket_size)
{
    if (bucket_size <= 0.0f) return 0;
    return static_cast<u32>((center - eye).length() / bucket_size);
}

}  // namespace octa::world
