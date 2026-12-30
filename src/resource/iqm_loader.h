#pragma once

#include "resource/animation.h"
#include "resource/obj_loader.h"

#include <string>
#include <vector>

namespace octa::resource {

// IQM v2 (INTERQUAKEMODEL) 骨骼动画模型加载器
bool load_iqm(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips);

}  // namespace octa::resource
