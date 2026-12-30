#pragma once

#include "core/math.h"
#include "core/types.h"

#include <array>

namespace octa::world {

// 参考 5 平面视锥剔除思路独立实现；适配列主序 mat4
class Frustum {
public:
    enum class Visibility : u32 { Full, Partial, Out };

    void set_from_view_proj(const mat4 &view_proj);
    Visibility test_aabb(const Aabb &box) const;
    Visibility test_sphere(const vec3 &center, f32 radius) const;
    bool is_visible(const Aabb &box) const { return test_aabb(box) != Visibility::Out; }
    bool is_visible(const vec3 &center, f32 radius) const
    {
        return test_sphere(center, radius) != Visibility::Out;
    }
    static u32 distance_bucket(const vec3 &eye, const vec3 &center, f32 bucket_size = 8.0f);
    u32 plane_count() const { return static_cast<u32>(planes_.size()); }
    const Plane &plane(u32 index) const { return planes_[index]; }

private:
    std::array<Plane, 6> planes_{};
};

}  // namespace octa::world
