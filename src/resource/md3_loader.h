#pragma once

#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

struct Md3Tag {
    std::string name;
    vec3 origin{};
    vec3 x_axis{};
    vec3 y_axis{};
    vec3 z_axis{};
};

// MD3 (IDP3 / version 15) 多 surface 顶点关键帧加载器；frame 为浮点帧号，自动循环与插值
bool md3_info(const std::vector<u8> &bytes, u32 &frame_count, u32 &surface_count,
              u32 &triangle_count);
bool load_md3(const std::vector<u8> &bytes, f32 frame, MeshData &out,
              std::vector<Md3Tag> *tags = nullptr);

}  // namespace octa::resource
