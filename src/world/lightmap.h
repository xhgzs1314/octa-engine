#pragma once

#include "core/math.h"
#include "core/types.h"

#include <vector>

namespace octa::world {

class CubeWorld;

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

// 为 cube 世界烘焙简单方向光 + 高度差 AO 光照贴图（resolution x resolution）
bool bake_simple_lightmap(const CubeWorld &world, LightmapData &out, u32 resolution = 64);

}  // namespace octa::world
