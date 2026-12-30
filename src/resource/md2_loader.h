#pragma once

#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

// MD2 (IDP2 / version 8) 顶点关键帧动画加载器；frame 为浮点帧号，自动循环与线性插值
bool md2_info(const std::vector<u8> &bytes, u32 &frame_count, u32 &vertex_count,
              u32 &triangle_count);
bool load_md2(const std::vector<u8> &bytes, f32 frame, MeshData &out,
              const std::string &vslot_name = "md2");

}  // namespace octa::resource
