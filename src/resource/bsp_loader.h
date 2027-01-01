#pragma once

#include "core/math.h"
#include "core/types.h"
#include "resource/image.h"
#include "resource/obj_loader.h"

#include <string>
#include <utility>
#include <vector>

namespace octa::resource {

// GoldSrc BSP v30 实体（键值对表）
struct BspEntity {
    std::string classname;
    std::vector<std::pair<std::string, std::string>> props;

    const std::string *find(const char *key) const;
    bool find_float(const char *key, f32 &out) const;
    bool find_vec3(const char *key, vec3 &out) const;
};

// BSP miptex：embedded=true 时 pixels 有效（RGBA8，行序自底向上）
struct BspTexture {
    std::string name;       // miptex 原名
    std::string slot_name;  // 归一化材质槽名（去 +0A / ~ 前缀并小写）
    u32 width = 0;
    u32 height = 0;
    bool embedded = false;
    ImageData pixels;
};

struct BspData {
    std::vector<BspEntity> entities;
    std::vector<BspTexture> textures;
    MeshData geometry;  // BSP 世界坐标（Z-up），submesh 按材质槽分段
    bool valid() const { return geometry.valid(); }
};

// 解析 GoldSrc BSP v30（几何/内嵌贴图/实体）；失败返回 false 且 error 给出原因。
// 全部 lump 读取带偏移/长度/计数边界校验；version != 30、截断、越界一律拒绝。
bool load_bsp(const u8 *data, std::size_t size, BspData &out, std::string &error);

}  // namespace octa::resource
