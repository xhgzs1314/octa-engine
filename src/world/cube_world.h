#pragma once

#include "core/math.h"
#include "core/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::resource {
struct MeshData;
}

namespace octa::world {

// cube 类型：实心、水、草、天空；Empty 表示空气
enum class CubeKind : u32 { Empty = 0, Solid = 1, Water = 2, Grass = 3, Sky = 4 };

struct CubeNode {
    CubeKind kind = CubeKind::Empty;
    u32 material = 0;
    u8 children = 0;       // 第 i 位表示该 octant 已细分
    u32 lightmap_id = 0;
    vec4 lightmap_uv{0, 0, 0, 0};  // (u, v, w, h)，0 表示未设置
    // .ogz 逐面 lightmap 索引与四角绝对图集 UV（仅 orbit 曲面块填充）
    std::array<u32, 6> face_lm_id{};
    std::array<std::array<vec2, 4>, 6> face_corner_uv{};
    std::array<bool, 6> face_has_uv{};
};

struct CubeRayHit {
    vec3 point{};
    vec3 normal{};
    f32 dist = 0.0f;
    CubeKind kind = CubeKind::Empty;
    u32 material = 0;
    i32 x = 0, y = 0, z = 0;
};

struct CubeLeaf {
    u32 level = 0;
    i32 ox = 0, oy = 0, oz = 0;
    i32 side = 1;
    CubeNode node;
};

// 一个可见面（实心面剔除后的 quad），供网格构建、光照图集烘焙与 PVS 剔除共用
struct CubeFace {
    std::string vslot_name;
    CubeKind kind = CubeKind::Empty;
    u32 material = 0;
    i32 ox = 0, oy = 0, oz = 0;
    i32 side = 1;
    std::array<vec3, 4> corners{};
    vec3 normal{};
    std::array<vec2, 4> uv{};
    bool reverse = false;
    u32 lm_id = 0;
    std::array<vec2, 4> corner_uv{};
    bool has_corner_uv = false;

    Aabb bounds() const
    {
        Aabb b;
        for (const vec3 &p : corners) b.expand(p);
        return b;
    }
};

// 分层稀疏八叉树 cube 世界：按 (level, x, y, z) 索引节点，支持细分/合并、
// 邻居面剔除、特殊 cube 几何与 DDA 光线投射。坐标为整数格 [0, 2^size)。
class CubeWorld {
public:
    explicit CubeWorld(u32 size = 6);

    bool valid() const { return size_ >= 1 && size_ <= 12; }
    u32 size() const { return size_; }
    u32 extent() const { return 1u << size_; }
    u32 cube_count() const { return static_cast<u32>(nodes_.size()); }
    bool within(i32 x, i32 y, i32 z) const;

    bool set_cube(i32 x, i32 y, i32 z, CubeKind kind, u32 material = 0);
    bool get_cube(i32 x, i32 y, i32 z, CubeNode &out) const;
    // 直接写入某层的节点（供 .ogz 八叉树解码填充）
    bool set_node(u32 level, i32 x, i32 y, i32 z, const CubeNode &node);
    bool subdivide(i32 x, i32 y, i32 z);
    bool collapse(i32 x, i32 y, i32 z, CubeKind kind = CubeKind::Empty);
    void clear(CubeKind kind = CubeKind::Empty, u32 material = 0);

    bool raycast(const Ray &ray, f32 max_dist, CubeRayHit &out) const;
    // 枚举可见面（实心面剔除 + 水面/草片/天空盒特殊几何），供网格/烘焙/PVS 共用
    void collect_faces(std::vector<CubeFace> &out, f32 cube_scale = 1.0f) const;
    // 生成可渲染网格：实心面剔除 + 水面/草片/天空盒特殊几何；按 VSlot 分组
    bool build_mesh(resource::MeshData &out, f32 cube_scale = 1.0f) const;
    // 枚举所有叶子 cube（供烘焙/可见性计算）
    void collect_leaves(std::vector<CubeLeaf> &out) const;

private:
    static u64 make_key(u32 level, i32 x, i32 y, i32 z);
    static u32 octant_of(i32 x, i32 y, i32 z, i32 step);
    CubeLeaf find_leaf(i32 x, i32 y, i32 z) const;
    bool ensure_path(i32 x, i32 y, i32 z, CubeNode *&leaf_out);
    void erase_descendants(u32 level, i32 x, i32 y, i32 z);

    u32 size_ = 6;
    std::unordered_map<u64, CubeNode> nodes_;
};

}  // namespace octa::world
