#pragma once

#include "core/math.h"
#include "core/types.h"
#include "world/bih.h"

namespace octa::world {

struct CharacterParams {
    f32 radius = 0.32f;
    f32 height = 1.80f;       // 脚底到头顶总高，>= 2*radius
    f32 step_height = 0.35f;  // 可自动跨越的台阶高度
    f32 skin = 0.02f;         // 碰撞保持的微小间隙
};

struct CharacterMoveResult {
    vec3 position{};          // 最终脚底位置
    bool grounded = false;
    vec3 ground_normal{0.0f, 1.0f, 0.0f};
    bool hit_wall = false;
    vec3 wall_normal{0.0f, 1.0f, 0.0f};
    bool hit_ceiling = false;
    vec3 ceiling_normal{0.0f, -1.0f, 0.0f};
    bool stepped = false;     // 本次位移发生台阶跨越
};

// 基于 Bih 三角网格的竖直胶囊角色移动原语：
// - 连续球扫掠（CCD）不穿薄墙，碰撞沿接触法线滑动；
// - 按 step_height 自动跨越台阶；
// - scale 用于把网格局部单位映射到世界单位（网格按 scale 等比缩放）。
class CharacterController {
public:
    CharacterController(const Bih &bih, const BihMeshView &mesh, f32 scale = 1.0f);

    // 球扫掠（胶囊近似）：dir 不必归一化；max_dist 为世界单位距离
    bool capsule_cast(const vec3 &feet_world, const vec3 &dir, f32 max_dist,
                      const CharacterParams &params, SphereCastHit &hit) const;

    // 移动角色脚底：displacement = 速度 * dt（含水平与垂直分量）
    bool move(const vec3 &feet_world, const vec3 &displacement,
              const CharacterParams &params, CharacterMoveResult &out) const;

private:
    const Bih &bih_;
    BihMeshView mesh_;
    f32 scale_ = 1.0f;
};

}  // namespace octa::world
