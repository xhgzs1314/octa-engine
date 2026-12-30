#pragma once

#include "resource/animation.h"
#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

// MD5Mesh：解析绑定姿态骨架、网格、UV 与骨骼权重
bool load_md5_mesh(const std::vector<u8> &bytes, MeshData &out,
                   std::vector<SkinWeight> &weights, Skeleton &skeleton);
// MD5Anim：基于已解析骨架生成 AnimationClip
bool load_md5_anim(const std::vector<u8> &bytes, const Skeleton &skeleton, AnimationClip &clip);
// 组合文件（MD5Mesh + MD5Anim 连续两段）或带可选 .md5anim 的解析入口
bool load_md5(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips);

}  // namespace octa::resource
