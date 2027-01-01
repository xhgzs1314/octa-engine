#pragma once

#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

// MD2 帧名分段：连续同前缀帧组成一个 clip（如 idle_00..03 -> idle）
struct FrameClip {
    std::string name;
    u32 start_frame = 0;
    u32 frame_count = 0;
};

// MD2 (IDP2 / version 8) 顶点关键帧动画加载器；frame 为浮点帧号，自动循环与线性插值
bool md2_info(const std::vector<u8> &bytes, u32 &frame_count, u32 &vertex_count,
              u32 &triangle_count);
bool md2_clips(const std::vector<u8> &bytes, std::vector<FrameClip> &out);
bool load_md2(const std::vector<u8> &bytes, f32 frame, MeshData &out,
              const std::string &vslot_name = "md2");
// 按 clip 区间采样：frame 为 clip 内帧号（可越界按 frame_count 循环），clip 越界失败
bool load_md2_clip(const std::vector<u8> &bytes, const FrameClip &clip, f32 frame,
                   MeshData &out, const std::string &vslot_name = "md2");

}  // namespace octa::resource
