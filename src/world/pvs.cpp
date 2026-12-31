#include "world/pvs.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace octa::world {

namespace {

constexpr f32 kEps = 1e-4f;

u64 hash_words(const u64 *words, u32 count)
{
    u64 h = 14695981039346656037ull;
    for (u32 i = 0; i < count; ++i) {
        u64 w = words[i];
        for (int b = 0; b < 8; ++b) {
            h ^= (w >> (b * 8)) & 0xFFull;
            h *= 1099511628211ull;
        }
    }
    return h;
}

f32 axis_lo(const Aabb &b, int a) { return a == 0 ? b.lo.x : (a == 1 ? b.lo.y : b.lo.z); }
f32 axis_hi(const Aabb &b, int a) { return a == 0 ? b.hi.x : (a == 1 ? b.hi.y : b.hi.z); }

bool aabb_intersects(const Aabb &a, const Aabb &b)
{
    return a.lo.x <= b.hi.x && a.hi.x >= b.lo.x &&
           a.lo.y <= b.hi.y && a.hi.y >= b.lo.y &&
           a.lo.z <= b.hi.z && a.hi.z >= b.lo.z;
}

void set_axis(Aabb &b, int axis, bool hi, f32 value)
{
    if (axis == 0) { if (hi) b.hi.x = value; else b.lo.x = value; }
    else if (axis == 1) { if (hi) b.hi.y = value; else b.lo.y = value; }
    else { if (hi) b.hi.z = value; else b.lo.z = value; }
}

// 轴对齐贪心合并相邻实心盒（对应 Sauerbraten 每轴实体区间思路）：
// 仅当另两轴范围完全一致且当前轴共面时合并，保证合并盒内部全实心（严格保守）
std::vector<Aabb> collect_solid_occluders(const CubeWorld &world)
{
    std::vector<CubeLeaf> leaves;
    world.collect_leaves(leaves);
    std::vector<Aabb> boxes;
    boxes.reserve(leaves.size());
    for (const CubeLeaf &leaf : leaves) {
        if (leaf.node.kind == CubeKind::Solid) {
            const f32 s = static_cast<f32>(leaf.side);
            boxes.push_back({{static_cast<f32>(leaf.ox), static_cast<f32>(leaf.oy),
                              static_cast<f32>(leaf.oz)},
                             {static_cast<f32>(leaf.ox) + s, static_cast<f32>(leaf.oy) + s,
                              static_cast<f32>(leaf.oz) + s}});
        }
    }
    auto same_other_axes = [](const Aabb &a, const Aabb &b, int axis) {
        for (int u = 0; u < 3; ++u) {
            if (u == axis) continue;
            if (std::fabs(axis_lo(a, u) - axis_lo(b, u)) > kEps ||
                std::fabs(axis_hi(a, u) - axis_hi(b, u)) > kEps) return false;
        }
        return true;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        std::vector<Aabb> next;
        std::vector<bool> used(boxes.size(), false);
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            if (used[i]) continue;
            Aabb cur = boxes[i];
            bool grew = true;
            while (grew) {
                grew = false;
                for (std::size_t j = i + 1; j < boxes.size(); ++j) {
                    if (used[j]) continue;
                    for (int axis = 0; axis < 3; ++axis) {
                        if (!same_other_axes(cur, boxes[j], axis)) continue;
                        if (std::fabs(axis_hi(cur, axis) - axis_lo(boxes[j], axis)) < kEps) {
                            set_axis(cur, axis, true, axis_hi(boxes[j], axis));
                            used[j] = true; grew = true; changed = true; break;
                        }
                        if (std::fabs(axis_lo(cur, axis) - axis_hi(boxes[j], axis)) < kEps) {
                            set_axis(cur, axis, false, axis_lo(boxes[j], axis));
                            used[j] = true; grew = true; changed = true; break;
                        }
                    }
                    if (grew) break;
                }
            }
            next.push_back(cur);
        }
        boxes.swap(next);
    }
    std::sort(boxes.begin(), boxes.end(), [](const Aabb &a, const Aabb &b) {
        const f32 va = (a.hi.x - a.lo.x) * (a.hi.y - a.lo.y) * (a.hi.z - a.lo.z);
        const f32 vb = (b.hi.x - b.lo.x) * (b.hi.y - b.lo.y) * (b.hi.z - b.lo.z);
        return va != vb ? va > vb : a.lo.x < b.lo.x;
    });
    if (boxes.size() > 256) boxes.resize(256);
    return boxes;
}

}  // namespace

// 保守体素束：若目标盒完全落在「视线格盒 → 遮挡盒」沿主轴收束的锥体内，
// 则从视线格内任一点到目标盒内任一点的线段都先穿过遮挡盒，可安全隐藏。
bool Pvs::shaft_blocks(const Aabb &view, const Aabb &blocker, const Aabb &target)
{
    const vec3 d = blocker.center() - view.center();
    // 主轴选遮挡体相对视线格中心位移最大的轴
    const f32 ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
    const int axis = ax >= ay && ax >= az ? 0 : (ay >= az ? 1 : 2);
    const f32 d_axis = axis == 0 ? d.x : (axis == 1 ? d.y : d.z);
    // 负方向遮挡：沿主轴镜像后统一按「视线格 → 遮挡体 → 目标」处理
    Aabb v = view, b = blocker, t = target;
    if (d_axis < 0.0f) {
        auto mirror_axis = [axis](const Aabb &x) -> Aabb {
            Aabb r = x;
            if (axis == 0) { r.lo.x = -x.hi.x; r.hi.x = -x.lo.x; }
            else if (axis == 1) { r.lo.y = -x.hi.y; r.hi.y = -x.lo.y; }
            else { r.lo.z = -x.hi.z; r.hi.z = -x.lo.z; }
            return r;
        };
        v = mirror_axis(view);
        b = mirror_axis(blocker);
        t = mirror_axis(target);
    }
    if (axis_hi(v, axis) > axis_lo(b, axis) + kEps) return false;
    if (axis_hi(b, axis) > axis_lo(t, axis) + kEps) return false;
    const f32 bfar = axis_hi(b, axis);
    const f32 denom_lo = axis_lo(t, axis) - axis_lo(v, axis);
    const f32 denom_hi = axis_hi(t, axis) - axis_lo(v, axis);
    if (denom_lo <= kEps || denom_hi <= kEps) return false;
    // 交点参数 t = (bfar - p_a)/(q_a - p_a) 的两个极值端点
    const f32 ts[2] = {(bfar - axis_hi(v, axis)) / denom_hi,
                       (bfar - axis_lo(v, axis)) / denom_lo};
    for (int k = 0; k < 2; ++k) {
        const f32 s = std::clamp(ts[k], 0.0f, 1.0f);
        for (int u = 0; u < 3; ++u) {
            if (u == axis) continue;
            const f32 lo = (1.0f - s) * axis_lo(v, u) + s * axis_lo(t, u);
            const f32 hi = (1.0f - s) * axis_hi(v, u) + s * axis_hi(t, u);
            if (lo < axis_lo(b, u) - kEps || hi > axis_hi(b, u) + kEps) {
                return false;
            }
        }
    }
    return true;
}

void Pvs::build_occluders(const CubeWorld &world)
{
    occluder_boxes_ = collect_solid_occluders(world);
    const f32 pad = static_cast<f32>(cell_size_) * 0.5f;
    coarse_occluders_.clear();
    coarse_occluders_.reserve(occluder_boxes_.size());
    for (const Aabb &b : occluder_boxes_) {
        coarse_occluders_.push_back({{b.lo.x - pad, b.lo.y - pad, b.lo.z - pad},
                                     {b.hi.x + pad, b.hi.y + pad, b.hi.z + pad}});
    }
}

bool Pvs::compute_view_cells(const CubeWorld &world, u32 viewcell_size)
{
    *this = Pvs{};
    if (!world.valid()) return false;
    const u32 ext = world.extent();
    u32 dim = viewcell_size > 0 ? ext / viewcell_size : 0;
    while (dim > 1 && dim * dim * dim > 512) dim /= 2;
    if (dim == 0) dim = 1;
    grid_dim_ = dim;
    cell_size_ = ext / dim;
    cell_count_ = dim * dim * dim;
    words_per_cell_ = (cell_count_ + 63u) / 64u;
    build_occluders(world);

    cell_bounds_.resize(cell_count_);
    for (u32 c = 0; c < cell_count_; ++c) {
        const u32 cx = c % dim;
        const u32 cy = (c / dim) % dim;
        const u32 cz = c / (dim * dim);
        const f32 s = static_cast<f32>(cell_size_);
        cell_bounds_[c] = {{static_cast<f32>(cx) * s, static_cast<f32>(cy) * s,
                            static_cast<f32>(cz) * s},
                           {static_cast<f32>(cx + 1) * s, static_cast<f32>(cy + 1) * s,
                            static_cast<f32>(cz + 1) * s}};
    }
    hidden_offset_.assign(cell_count_, 0);
    u64 total_visible = 0;
    std::map<u64, std::vector<u32>> pool_by_hash;
    for (u32 from = 0; from < cell_count_; ++from) {
        const Aabb &vb = cell_bounds_[from];
        std::vector<u32> sorted(coarse_occluders_.size());
        for (u32 i = 0; i < sorted.size(); ++i) sorted[i] = i;
        const vec3 vc = vb.center();
        std::sort(sorted.begin(), sorted.end(), [&](u32 a, u32 b) {
            const vec3 da = coarse_occluders_[a].center() - vc;
            const vec3 db = coarse_occluders_[b].center() - vc;
            return da.dot(da) < db.dot(db);
        });
        std::vector<u64> bits(words_per_cell_, 0);
        auto set_bit = [&](u32 to) {
            bits[to / 64u] |= 1ull << (to % 64u);
        };
        set_bit(from);
        for (u32 to = 0; to < cell_count_; ++to) {
            if (to == from) continue;
            const vec3 tc = cell_bounds_[to].center();
            const Aabb probe{{tc.x - 0.25f, tc.y - 0.25f, tc.z - 0.25f},
                             {tc.x + 0.25f, tc.y + 0.25f, tc.z + 0.25f}};
            bool blocked = false;
            for (u32 idx : sorted) {
                if (shaft_blocks(vb, coarse_occluders_[idx], probe)) {
                    blocked = true;
                    break;
                }
            }
            if (!blocked) set_bit(to);
        }
        const u64 h = hash_words(bits.data(), words_per_cell_);
        u32 offset = 0;
        bool reused = false;
        auto &bucket = pool_by_hash[h];
        for (u32 cand : bucket) {
            bool same = true;
            for (u32 w = 0; w < words_per_cell_; ++w) {
                if (hidden_pool_[cand + w] != bits[w]) { same = false; break; }
            }
            if (same) {
                offset = cand;
                reused = true;
                ++stats_.dedup_saved;
                break;
            }
        }
        if (!reused) {
            offset = static_cast<u32>(hidden_pool_.size());
            hidden_pool_.insert(hidden_pool_.end(), bits.begin(), bits.end());
            bucket.push_back(offset);
        }
        hidden_offset_[from] = offset;
        total_visible += visible_count(from);
    }
    stats_.view_cells = cell_count_;
    stats_.occluder_nodes = static_cast<u32>(occluder_boxes_.size());
    stats_.hidden_entries = static_cast<u32>(hidden_pool_.size() / words_per_cell_);
    stats_.avg_visible_ratio = static_cast<f32>(total_visible) /
                               static_cast<f32>(cell_count_ * cell_count_);
    active_cell_ = 0;
    return valid();
}

bool Pvs::compute_from_world(const CubeWorld &world, u32 max_cells)
{
    if (!world.valid() || max_cells == 0) return false;
    u32 dim = 1;
    while (dim * 2 <= max_cells && dim * 2 <= world.extent() && dim < 8) dim *= 2;
    return compute_view_cells(world, world.extent() / dim);
}

u32 Pvs::cell_of(i32 x, i32 y, i32 z) const
{
    if (!valid()) return 0;
    const i32 d = static_cast<i32>(grid_dim_);
    const i32 cs = static_cast<i32>(cell_size_);
    const u32 cx = static_cast<u32>(std::clamp(x / cs, 0, d - 1));
    const u32 cy = static_cast<u32>(std::clamp(y / cs, 0, d - 1));
    const u32 cz = static_cast<u32>(std::clamp(z / cs, 0, d - 1));
    return (cx * grid_dim_ + cy) * grid_dim_ + cz;
}

u32 Pvs::cell_of(const vec3 &p) const
{
    return cell_of(static_cast<i32>(std::floor(p.x)), static_cast<i32>(std::floor(p.y)),
                   static_cast<i32>(std::floor(p.z)));
}

void Pvs::set_view_cell(const vec3 &pos) const
{
    if (!valid()) { active_cell_ = kInvalidIndex; return; }
    active_cell_ = cell_of(pos);
}

bool Pvs::is_occluded_from(u32 from_cell, const Aabb &box,
                           const std::vector<u32> &sorted_blockers) const
{
    if (!valid() || from_cell >= cell_count_ || !box.valid()) return false;
    const Aabb &vb = cell_bounds_[from_cell];
    for (u32 idx : sorted_blockers) {
        if (shaft_blocks(vb, occluder_boxes_[idx], box)) return true;
    }
    for (const Aabb &dyn : dynamic_occluders_) {
        if (shaft_blocks(vb, dyn, box)) return true;
    }
    return false;
}

void Pvs::set_dynamic_occluders(std::vector<Aabb> boxes)
{
    dynamic_occluders_ = std::move(boxes);
}

void Pvs::add_dynamic_occluder(const Aabb &box)
{
    if (box.valid()) dynamic_occluders_.push_back(box);
}

bool Pvs::is_occluded_from(u32 from_cell, const Aabb &box) const
{
    if (!valid() || from_cell >= cell_count_) return false;
    const vec3 vc = cell_bounds_[from_cell].center();
    std::vector<u32> sorted;
    sorted.reserve(occluder_boxes_.size());
    for (u32 i = 0; i < occluder_boxes_.size(); ++i) sorted.push_back(i);
    std::sort(sorted.begin(), sorted.end(), [&](u32 a, u32 b) {
        const vec3 da = occluder_boxes_[a].center() - vc;
        const vec3 db = occluder_boxes_[b].center() - vc;
        return da.dot(da) < db.dot(db);
    });
    return is_occluded_from(from_cell, box, sorted);
}

bool Pvs::is_occluded(const Aabb &box) const
{
    if (!has_view_cell()) return false;
    return is_occluded_from(active_cell_, box);
}

bool Pvs::material_occluded(CubeKind kind, const Aabb &box) const
{
    if (!has_view_cell()) return false;
    // 非实心材质自身不构成遮挡体；与视线格相交则可见，否则随实心束隐藏
    if (kind != CubeKind::Solid && aabb_intersects(cell_bounds_[active_cell_], box)) {
        return false;
    }
    return is_occluded(box);
}

bool Pvs::is_visible(u32 from_cell, u32 to_cell) const
{
    if (!valid() || from_cell >= cell_count_ || to_cell >= cell_count_) return false;
    if (from_cell == to_cell) return true;
    const u32 off = hidden_offset_[from_cell];
    return (hidden_pool_[off + to_cell / 64u] & (1ull << (to_cell % 64u))) != 0;
}

u32 Pvs::visible_count(u32 from_cell) const
{
    if (!valid() || from_cell >= cell_count_) return 0;
    const u32 off = hidden_offset_[from_cell];
    u32 count = 0;
    for (u32 i = 0; i < words_per_cell_; ++i) {
        u64 w = hidden_pool_[off + i];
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
