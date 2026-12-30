#pragma once

#include "world/cube_world.h"
#include "world/lightmap.h"

#include <string>
#include <vector>

namespace octa::world {

struct OgzEntity {
    i32 type = 0;
    vec3 position{};
    i32 attr[5] = {};
};

struct OgzVSlot {
    u32 changed = 0;
    i32 prev = -1;
    f32 scale = 1.0f;
    i32 rotation = 0;
    vec2 offset{};
    vec2 scroll{};
    i32 layer = 0;
    f32 alpha_front = 1.0f;
    f32 alpha_back = 1.0f;
    vec3 color_scale{1.0f, 1.0f, 1.0f};
};

struct OgzMap {
    u32 version = 0;
    u32 world_size = 0;
    u32 num_pvs = 0;
    std::vector<OgzEntity> entities;
    std::vector<OgzVSlot> vslots;
    std::vector<LightmapData> lightmaps;
    std::vector<u16> texture_mru;
    CubeWorld world;
    u32 solid_cubes = 0;
    u32 water_cubes = 0;

    bool valid() const { return world.valid() && world_size > 0; }
};

// 只读解析 gzip 压缩或裸 OCTA 地图；坏头/版本/截断/解压失败返回 false
bool load_ogz(const std::vector<u8> &bytes, OgzMap &out);
bool load_ogz_file(const std::string &path, OgzMap &out);

}  // namespace octa::world
