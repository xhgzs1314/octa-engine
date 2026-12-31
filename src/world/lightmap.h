#pragma once

#include "core/math.h"
#include "core/types.h"
#include "world/cube_world.h"
#include "world/pvs.h"

#include <memory>
#include <string>
#include <vector>

namespace octa::world {

struct OgzMap;

// 光照贴图：RGBA8 像素，采样时 u/v 为 [0,1] 归一化坐标
struct LightmapData {
    u32 width = 0;
    u32 height = 0;
    u32 channels = 3;
    std::vector<u8> pixels;

    bool valid() const
    {
        return width > 0 && height > 0 && (channels == 3 || channels == 4) &&
               pixels.size() >= static_cast<std::size_t>(width) * height * channels;
    }
    vec4 sample(f32 u, f32 v) const;
};

// 烘焙光源（方向光或点光）
struct BakeLight {
    enum class Type : u32 { Directional = 0, Point = 1 };
    Type type = Type::Directional;
    // 方向光：光传播方向（从光源指向场景）；点光：世界空间位置
    vec3 dir{0.0f, -1.0f, 0.0f};
    vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 radius = 0.0f;  // 点光衰减半径
};

struct BakeParams {
    u32 atlas_size = 512;          // 图集边长
    u32 max_surface_size = 32;     // 单面最大 texel 边长
    f32 texels_per_unit = 1.0f;    // 每世界单位 texel 密度
    u32 sky_rays = 9;              // 上半球天空/反弹射线数
    vec3 ambient{0.16f, 0.18f, 0.21f};
    vec3 skylight{0.48f, 0.58f, 0.72f};
    f32 bounce = 0.45f;            // 天空/反弹光强度
    f32 color_variation = 0.08f;   // 表面色差幅度
    bool shadows = true;           // 阴影射线
    bool adaptive_aa = false;      // 每 texel 4 偏移自适应抗锯齿
    u32 blur_border = 1;           // 防渗色边距（texel）
    u32 max_atlases = 8;
    u32 lighterror = 8;            // 常量面塌缩阈值（0..255）
    u32 bounce_passes = 0;         // 多次漫反射反弹 pass 数（0=仅天空射线近似，1..4=真实间接光）
    bool direction_maps = false;   // 额外烘焙逐 texel 主光方向图（RGBA8）
};

struct SurfaceLightmap {
    u32 atlas_id = 0;
    vec4 uv_rect{0, 0, 0, 0};  // 图集内归一化 (u0, v0, w, h)
    u32 width = 0;
    u32 height = 0;
    bool constant = false;
};

struct BakeStats {
    u32 surfaces = 0;
    u32 texels = 0;
    u32 atlases = 0;
    u32 dedup = 0;
    u32 constant_faces = 0;
    u32 shadowed_texels = 0;
    u32 bounce_passes = 0;
    u32 bounce_texels = 0;
};

// 完整光照图集集合：按面顺序索引 surfaces，atlas_id 指向 atlases
struct LightmapSet {
    std::vector<LightmapData> atlases;
    std::vector<SurfaceLightmap> surfaces;
    std::vector<LightmapData> direction_atlases;  // 与 atlases 同布局的主光方向图（RGB=方向*0.5+0.5，A=强度）
    BakeParams params;
    BakeStats stats;
    bool direct_uv = false;  // true：面 UV 直接来自 CubeFace::corner_uv（.ogz 自带图集）

    bool valid() const { return !atlases.empty() && (!surfaces.empty() || direct_uv); }
    vec4 sample(u32 surface_id, f32 u, f32 v) const;
    vec4 sample_direction(u32 surface_id, f32 u, f32 v) const;
    u32 atlas_count() const { return static_cast<u32>(atlases.size()); }
};

// 保留旧接口（简单方向光 + 高度差 AO 快速路径）
bool bake_simple_lightmap(const CubeWorld &world, LightmapData &out, u32 resolution = 64);

// 完整图集烘焙：逐可见面 2D 基 + 二叉图集打包 + 常量塌缩/去重 +
// 方向光/点光 DDA 阴影射线 + 上半球天空/反弹 + 颜色变化 + 可选自适应 AA
bool bake_lightmaps(const CubeWorld &world, const std::vector<BakeLight> &lights,
                    LightmapSet &out, const BakeParams &params = {},
                    BakeStats *stats = nullptr);

// 带真实图集 lightmap UV 的 cube 专用顶点（texcoord0=纹理 UV，texcoord1=图集 UV）
struct CubeVertex {
    vec3 pos{};
    vec3 normal{};
    vec2 uv{};
    vec2 lm_uv{};
};
static_assert(sizeof(CubeVertex) == 40, "CubeVertex must be 40 bytes");

struct CubeSubmesh {
    std::string vslot_name;
    u32 atlas_id = 0;
    u32 index_offset = 0;
    u32 index_count = 0;
};

struct LightmappedCubeMesh {
    std::vector<CubeVertex> vertices;
    std::vector<u32> indices;
    std::vector<CubeSubmesh> submeshes;
    std::vector<Aabb> submesh_bounds;
    u32 total_faces = 0;
    u32 culled_faces = 0;
    bool valid() const { return !vertices.empty() && !indices.empty(); }
};

// 按与 bake_lightmaps 完全相同的面顺序构建 GPU 网格；
// 可选 PVS 会按相机所在视线格剔除被遮挡面（含动态遮挡体，culled_faces 记录真实剔除数）
bool build_lightmapped_cube_mesh(const CubeWorld &world, const LightmapSet &lm,
                                 LightmappedCubeMesh &out, f32 cube_scale = 1.0f,
                                 const Pvs *pvs = nullptr, const vec3 &eye = {});

// 把 .ogz 自带的 512² lightmap 与逐面 corner_uv 转为 LightmapSet（direct_uv=true）
bool build_ogz_lightmap_set(const OgzMap &map, LightmapSet &out);

// 增量/实时光照烘焙器：全量烘焙 + 按脏包围盒局部重算并原地写回图集
class LightmapBaker {
public:
    LightmapBaker();
    ~LightmapBaker();
    LightmapBaker(const LightmapBaker &) = delete;
    LightmapBaker &operator=(const LightmapBaker &) = delete;

    bool init(const CubeWorld &world, const std::vector<BakeLight> &lights,
              const BakeParams &params = {});
    bool rebake(const std::vector<BakeLight> &lights);
    // 仅重算与 dirty_boxes 相交的面，dirty_atlases 输出需重新上传 GPU 的图集 id
    bool rebuild_dirty(const std::vector<Aabb> &dirty_boxes,
                       const std::vector<BakeLight> &lights,
                       std::vector<u32> &dirty_atlases);
    const LightmapSet &lightmaps() const;
    u32 last_dirty_faces() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace octa::world
