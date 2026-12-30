#include "world/pvs.h"

#include "world/cube_world.h"

#include <algorithm>
#include <cmath>

namespace octa::world {

bool Pvs::compute_from_world(const CubeWorld &world, u32 max_cells)
{
    *this = Pvs{};
    if (!world.valid() || max_cells == 0) return false;
    u32 dim = 1;
    while (dim * 2 <= max_cells && dim * 2 <= world.extent() && dim < 8) dim *= 2;
    grid_dim_ = dim;
    cell_size_ = world.extent() / dim;
    cell_count_ = dim * dim * dim;
    words_per_cell_ = (cell_count_ + 63u) / 64u;
    bits_.assign(static_cast<std::size_t>(cell_count_) * words_per_cell_, 0);

    auto cell_center = [&](u32 c) -> vec3 {
        const u32 cx = c % dim;
        const u32 cy = (c / dim) % dim;
        const u32 cz = c / (dim * dim);
        const f32 s = static_cast<f32>(cell_size_);
        return {(static_cast<f32>(cx) + 0.5f) * s,
                (static_cast<f32>(cy) + 0.5f) * s,
                (static_cast<f32>(cz) + 0.5f) * s};
    };
    for (u32 from = 0; from < cell_count_; ++from) {
        const vec3 a = cell_center(from);
        const auto set_bit = [&](u32 to) {
            bits_[static_cast<std::size_t>(from) * words_per_cell_ + to / 64u] |=
                (1ull << (to % 64u));
        };
        set_bit(from);
        CubeNode origin_node;
        if (world.get_cube(static_cast<i32>(a.x), static_cast<i32>(a.y),
                           static_cast<i32>(a.z), origin_node) &&
            origin_node.kind == CubeKind::Solid) {
            continue;
        }
        for (u32 to = 0; to < cell_count_; ++to) {
            if (to == from) continue;
            const vec3 b = cell_center(to);
            const vec3 delta = b - a;
            const f32 dist = delta.length();
            if (dist < 1e-5f) continue;
            const Ray ray{a, delta * (1.0f / dist)};
            CubeRayHit hit;
            if (!world.raycast(ray, dist - 0.01f, hit)) set_bit(to);
        }
    }
    return true;
}

u32 Pvs::cell_of(i32 x, i32 y, i32 z) const
{
    if (!valid()) return 0;
    const i32 d = static_cast<i32>(grid_dim_);
    const u32 cx = static_cast<u32>(std::clamp(x / static_cast<i32>(cell_size_), 0, d - 1));
    const u32 cy = static_cast<u32>(std::clamp(y / static_cast<i32>(cell_size_), 0, d - 1));
    const u32 cz = static_cast<u32>(std::clamp(z / static_cast<i32>(cell_size_), 0, d - 1));
    return (cx * grid_dim_ + cy) * grid_dim_ + cz;
}

bool Pvs::is_visible(u32 from_cell, u32 to_cell) const
{
    if (!valid() || from_cell >= cell_count_ || to_cell >= cell_count_) return false;
    return (bits_[static_cast<std::size_t>(from_cell) * words_per_cell_ + to_cell / 64u] &
            (1ull << (to_cell % 64u))) != 0;
}

u32 Pvs::visible_count(u32 from_cell) const
{
    if (!valid() || from_cell >= cell_count_) return 0;
    u32 count = 0;
    for (u32 i = 0; i < words_per_cell_; ++i) {
        u64 w = bits_[static_cast<std::size_t>(from_cell) * words_per_cell_ + i];
        if (i + 1 == words_per_cell_ && cell_count_ % 64u != 0) {
            w &= (1ull << (cell_count_ % 64u)) - 1ull;
        }
        while (w) {
            count += static_cast<u32>(w & 1ull);
            w >>= 1;
        }
    }
    return count;
}

}  // namespace octa::world
