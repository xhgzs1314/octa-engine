#pragma once

#include "core/math.h"
#include "core/types.h"
#include "rhi/rhi.h"
#include "world/bih.h"

#include <cstddef>
#include <string>
#include <vector>

namespace octa::resource {

// 材质槽/VSlot：把模型的几何分组（usemtl / o / g）映射到纹理与渲染管线参数
struct VSlot {
    std::string name = "default";
    std::string texture = "";       // VFS 虚拟路径；空表示纯色
    std::string pipeline = "textured";  // textured / glow / compressed / solid
    f32 emissive = 1.0f;
    vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    // M9 延迟/法线：可选法线贴图路径与强度（RGB = normal*0.5+0.5 切线空间）
    std::string normal_map = "";
    f32 normal_strength = 1.0f;
    rhi::TextureWrap wrap_u = rhi::TextureWrap::Repeat;
    rhi::TextureWrap wrap_v = rhi::TextureWrap::ClampToEdge;
};

struct Submesh {
    std::string vslot_name;
    u32 index_offset = 0;
    u32 index_count = 0;
};

struct ObjVertex {
    vec3 pos{};
    vec3 normal{};
    vec2 uv{};
};
static_assert(sizeof(ObjVertex) == 32, "ObjVertex must be 32 bytes");

struct MeshData {
    std::vector<ObjVertex> vertices;
    std::vector<u32> indices;
    std::vector<VSlot> vslots;
    std::vector<Submesh> submeshes;
    Aabb bounds;

    bool valid() const { return !vertices.empty() && !indices.empty(); }

    world::BihMeshView view() const
    {
        world::BihMeshView v;
        v.vertices = reinterpret_cast<const u8 *>(vertices.data());
        v.vertex_stride = sizeof(ObjVertex);
        v.pos_offset = static_cast<u32>(offsetof(ObjVertex, pos));
        v.indices = indices.data();
        v.tri_count = static_cast<u32>(indices.size() / 3);
        return v;
    }
};

bool load_obj(const std::vector<u8> &bytes, MeshData &out);
bool load_obj_file(const std::string &vfs_path, class Vfs &vfs, MeshData &out);

}  // namespace octa::resource
