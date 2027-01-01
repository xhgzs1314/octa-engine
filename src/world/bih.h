#pragma once

#include "core/math.h"
#include "core/types.h"

#include <cstring>
#include <vector>

namespace octa::world {

// 三角面剔除/透明掩码标志（位组合）
enum class BihCull : u32 {
    None = 0,
    Backface = 1u << 0,
    Alpha = 1u << 1,
};
constexpr BihCull operator|(BihCull a, BihCull b)
{
    return static_cast<BihCull>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr bool has_cull(BihCull f, BihCull bit)
{
    return (static_cast<u32>(f) & static_cast<u32>(bit)) != 0;
}

// 外部顶点视图：BIH 不复制顶点，按步长与偏移访问 vec3 位置
struct BihMeshView {
    const u8 *vertices = nullptr;
    u32 vertex_stride = 0;
    u32 pos_offset = 0;
    const u32 *indices = nullptr;
    u32 tri_count = 0;
    bool (*alpha_mask)(const BihMeshView &, u32 tri_index, void *user) = nullptr;
    void *alpha_user = nullptr;

    vec3 vertex(u32 index) const
    {
        const u8 *p = vertices + static_cast<std::size_t>(index) * vertex_stride + pos_offset;
        vec3 v;
        std::memcpy(&v, p, sizeof(vec3));
        return v;
    }
};

struct BihHit {
    bool hit = false;
    f32 dist = 0.0f;
    u32 tri_index = 0;
    vec3 point{};
    vec3 normal{};
};

// 球体沿方向扫掠的最近接触结果（连续扫掠，不穿透薄面）
struct SphereCastHit {
    bool hit = false;
    f32 dist = 0.0f;      // 球心沿 dir 的位移
    u32 tri_index = 0;
    vec3 point{};         // 三角面上的接触点
    vec3 normal{};        // 由三角面指向球心的接触法线（用于滑动）
};

// 参考 BIH 思路独立实现：最长轴中点划分、外部顶点步长访问、迭代射线遍历、按方向排序子节点。
// 使用 std::vector 与显式节点/三角顺序数组，无全局状态。
class Bih {
public:
    static constexpr u32 kMaxDepth = 32;
    static constexpr u32 kLeafTris = 4;
    static constexpr u32 kStackDepth = 128;

    using TriVisitor = bool (*)(u32 tri_index, f32 dist, const vec3 &normal, void *user);

    bool build(const BihMeshView &mesh);
    void clear();
    bool valid() const { return !nodes_.empty(); }

    // 迭代遍历可能命中的三角并执行精确求交；返回 false 可提前中止
    void traverse(const BihMeshView &mesh, const Ray &ray, f32 max_dist, BihCull cull,
                  TriVisitor visitor, void *user) const;
    // 求最近命中（返回 true 并填充 hit）
    bool raycast(const BihMeshView &mesh, const Ray &ray, f32 max_dist, BihCull cull,
                 BihHit &hit) const;
    // 球体连续扫掠求最早接触（支持起点已重叠返回 dist=0）
    bool sphere_cast(const BihMeshView &mesh, const vec3 &origin, f32 radius, const vec3 &dir,
                     f32 max_dist, BihCull cull, SphereCastHit &hit) const;
    // 粗剔除：给定世界球（可由变换后的包围盒导出）是否可能命中任何几何
    bool may_intersect_sphere(const vec3 &center, f32 radius) const;

    u32 node_count() const { return static_cast<u32>(nodes_.size()); }
    u32 tri_count() const { return static_cast<u32>(tris_.size()); }
    const Aabb &bounds() const { return root_bounds_; }

private:
    struct Node {
        u32 left_or_begin = 0;
        u32 right_or_count = 0;
        u8 axis = 0;
        u8 leaf = 1;
    };
    struct TriInfo {
        u32 index = 0;
        Aabb bounds;
        vec3 center{};
    };

    u32 build_recursive(u32 begin, u32 end, u32 depth);

    std::vector<Node> nodes_;
    std::vector<Aabb> node_bounds_;
    std::vector<TriInfo> tris_;
    Aabb root_bounds_;
};

}  // namespace octa::world
