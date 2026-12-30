#pragma once

#include "core/math.h"
#include "core/types.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace octa::resource {

// 四元数：w 为实部，(x,y,z) 为虚部
struct Quat {
    f32 x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;

    static Quat identity() { return {0, 0, 0, 1}; }
    static Quat from_axis_angle(const vec3 &axis, f32 rad);
    static Quat from_euler_deg(const vec3 &deg);
    Quat conjugate() const { return {-x, -y, -z, w}; }
    Quat normalize() const;
    f32 dot(const Quat &o) const { return x * o.x + y * o.y + z * o.z + w * o.w; }
    Quat slerp(const Quat &o, f32 t) const;
    mat4 to_mat4() const;
    vec3 rotate_vec(const vec3 &v) const;
};

// 对偶四元数：real 表旋转，dual 表平移；用于无体积塌陷的骨骼蒙皮
struct DualQuat {
    Quat real{};
    Quat dual{};

    static DualQuat identity() { return {Quat::identity(), {0, 0, 0, 0}}; }
    static DualQuat from_translation_rotation(const vec3 &t, const Quat &r);
    static DualQuat from_mat4(const mat4 &m);
    mat4 to_mat4() const;
    void normalize();
    DualQuat blend(const DualQuat &o, f32 t) const;
    DualQuat operator*(const DualQuat &o) const;
};

// 加权混合多根骨骼的对偶四元数（权重不要求和为 1，内部归一化）
DualQuat blend_dual_quats(const std::vector<DualQuat> &dqs, const f32 *weights, u32 count);

struct Joint {
    std::string name;
    i32 parent = -1;
    // 绑定姿态下的局部 TRS 与逆世界矩阵
    vec3 bind_translation{};
    Quat bind_rotation{};
    vec3 bind_scale{1.0f, 1.0f, 1.0f};
    mat4 bind_inverse{};
};

struct Skeleton {
    std::vector<Joint> joints;
    std::unordered_map<std::string, i32> by_name;

    i32 find(const std::string &name) const;
    void rebuild_index();
    std::vector<mat4> bind_pose_world() const;
    std::vector<DualQuat> evaluate_dual_quats(const std::vector<mat4> &local_matrices) const;
};

struct JointPose {
    vec3 translation{};
    Quat rotation{};
    vec3 scale{1.0f, 1.0f, 1.0f};

    mat4 matrix() const;
    static JointPose from_matrix(const mat4 &m);
};

struct Pose {
    std::vector<JointPose> joints;
};

template <typename T>
struct AnimKey {
    f32 time = 0.0f;
    T value{};
};

struct AnimTrack {
    std::vector<AnimKey<vec3>> translations;
    std::vector<AnimKey<Quat>> rotations;
    std::vector<AnimKey<vec3>> scales;

    vec3 sample_translation(f32 time) const;
    Quat sample_rotation(f32 time) const;
    vec3 sample_scale(f32 time) const;
};

struct AnimationClip {
    std::string name;
    f32 duration = 0.0f;
    f32 fps = 24.0f;
    bool loop = true;
    std::vector<AnimTrack> tracks;  // 与 Skeleton::joints 同序
};

// 动画采样：给定时间与循环开关，产出每根骨骼的局部 TRS 姿态
class AnimationSampler {
public:
    static Pose sample(const Skeleton &skeleton, const AnimationClip &clip, f32 time, bool loop);
    static std::vector<mat4> local_matrices(const Pose &pose, const Skeleton &skeleton);
    static std::vector<DualQuat> evaluate_dual_quats(const Skeleton &skeleton, const Pose &pose);
};

// 每顶点最多 4 骨权重；权重和为 0 的顶点视作刚体绑定 joint[0]
struct SkinWeight {
    u32 joint[4] = {0, 0, 0, 0};
    f32 weight[4] = {1.0f, 0.0f, 0.0f, 0.0f};
};

// dual-quat 蒙皮与线性蒙皮（后者用于对照验证）
bool skin_dual_quat(const std::vector<vec3> &rest_positions,
                    const std::vector<vec3> &rest_normals,
                    const std::vector<SkinWeight> &weights,
                    const std::vector<DualQuat> &bone_dqs,
                    std::vector<vec3> &out_positions,
                    std::vector<vec3> &out_normals);
bool skin_linear(const std::vector<vec3> &rest_positions,
                 const std::vector<vec3> &rest_normals,
                 const std::vector<SkinWeight> &weights,
                 const std::vector<mat4> &bone_matrices,
                 std::vector<vec3> &out_positions,
                 std::vector<vec3> &out_normals);

// 线性插值两个顶点关键帧（MD2/MD3 用）
vec3 lerp_vec3(const vec3 &a, const vec3 &b, f32 t);
Quat lerp_quat(const Quat &a, const Quat &b, f32 t);

}  // namespace octa::resource
