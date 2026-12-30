#pragma once

#include "core/types.h"

#include <vector>

namespace octa::world {

class CubeWorld;

// 基于 cube 世界射线遮挡的粗粒度可见性位集（PVS）
class Pvs {
public:
    // max_cells 为每轴的粗格上限（取不超过它的最大 2 的幂，≤ 8）
    bool compute_from_world(const CubeWorld &world, u32 max_cells = 8);
    bool is_visible(u32 from_cell, u32 to_cell) const;
    u32 visible_count(u32 from_cell) const;
    u32 cell_of(i32 x, i32 y, i32 z) const;
    u32 cell_count() const { return cell_count_; }
    u32 grid_dim() const { return grid_dim_; }
    u32 cell_size() const { return cell_size_; }
    bool valid() const { return cell_count_ > 0 && !bits_.empty(); }

private:
    u32 grid_dim_ = 0;
    u32 cell_size_ = 1;
    u32 cell_count_ = 0;
    u32 words_per_cell_ = 0;
    std::vector<u64> bits_;
};

}  // namespace octa::world
