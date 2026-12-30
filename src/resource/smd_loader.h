#pragma once

#include "resource/animation.h"
#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

// SMD（skeleton / triangles / vertices）骨骼动画模型加载器
bool load_smd(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips);

}  // namespace octa::resource
