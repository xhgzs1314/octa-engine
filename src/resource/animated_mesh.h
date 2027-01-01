#pragma once

#include "resource/animation.h"
#include "resource/md2_loader.h"
#include "resource/md3_loader.h"
#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

enum class AnimFormat : u32 { None, Md2, Md3, Md5, Iqm, Smd };

// 根据扩展名或文件魔数识别动画格式
AnimFormat detect_anim_format(const std::vector<u8> &bytes, const std::string &extension = "");

// 统一动画网格：保留原始字节与解析后的骨架/权重/片段，采样时输出具体帧 MeshData
struct AnimatedMeshData {
    AnimFormat format = AnimFormat::None;
    std::vector<u8> bytes;
    MeshData rest_mesh;
    std::vector<SkinWeight> weights;
    Skeleton skeleton;
    std::vector<AnimationClip> clips;
    // 顶点关键帧格式（MD2）的帧名分段 clip；time 以帧号计
    std::vector<FrameClip> frame_clips;
    u32 frame_count = 0;
    f32 frame_fps = 24.0f;
    bool has_skeleton = false;

    bool valid() const { return format != AnimFormat::None && rest_mesh.valid(); }
};

bool load_animated_mesh(AnimFormat fmt, const std::vector<u8> &bytes, AnimatedMeshData &out);
// clip_name 为空时取第一个片段；骨骼格式 time 单位为秒，顶点关键帧格式 time 单位为帧号。
// MD2 支持按帧名分段 clip：未知 clip 名返回 false，帧号在 clip 区间内循环插值。
bool sample_animated_mesh(const AnimatedMeshData &anim, const std::string &clip_name,
                          f32 time, MeshData &out, bool dual_quat = true);

}  // namespace octa::resource
