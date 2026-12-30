#include "resource/animation.h"

#include <algorithm>
#include <cmath>

namespace octa::resource {

namespace {

Quat quat_mul(const Quat &a, const Quat &b)
{
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat quat_add(const Quat &a, const Quat &b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w};
}

inline vec3 lerp_vec(const vec3 &a, const vec3 &b, f32 t)
{
    return a + (b - a) * t;
}

inline Quat lerp_vec(const Quat &a, const Quat &b, f32 t)
{
    return a.slerp(b, t);
}

template <typename T>
T lerp(const T &a, const T &b, f32 t)
{
    return lerp_vec(a, b, t);
}

Quat quat_from_mat3(const f32 m[16])
{
    // 先剔除列缩放，得到纯正交旋转（DQ 蒙皮不支持非均匀缩放）
    f32 r[3][3];
    for (int c = 0; c < 3; ++c) {
        const f32 len = std::sqrt(m[c * 4 + 0] * m[c * 4 + 0] +
                                  m[c * 4 + 1] * m[c * 4 + 1] +
                                  m[c * 4 + 2] * m[c * 4 + 2]);
        const f32 inv = len > 1e-8f ? 1.0f / len : 0.0f;
        for (int row = 0; row < 3; ++row) r[row][c] = m[c * 4 + row] * inv;
    }
    const f32 r00 = r[0][0], r01 = r[0][1], r02 = r[0][2];
    const f32 r10 = r[1][0], r11 = r[1][1], r12 = r[1][2];
    const f32 r20 = r[2][0], r21 = r[2][1], r22 = r[2][2];
    const f32 trace = r00 + r11 + r22;
    Quat q{};
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r21 - r12) / s;
        q.y = (r02 - r20) / s;
        q.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const f32 s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q.w = (r21 - r12) / s;
        q.x = 0.25f * s;
        q.y = (r01 + r10) / s;
        q.z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const f32 s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q.w = (r02 - r20) / s;
        q.x = (r01 + r10) / s;
        q.y = 0.25f * s;
        q.z = (r12 + r21) / s;
    } else {
        const f32 s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q.w = (r10 - r01) / s;
        q.x = (r02 + r20) / s;
        q.y = (r12 + r21) / s;
        q.z = 0.25f * s;
    }
    return q.normalize();
}

template <typename T>
T sample_keys(const std::vector<AnimKey<T>> &keys, f32 time, const T &fallback)
{
    if (keys.empty()) return fallback;
    if (keys.size() == 1 || time <= keys.front().time) return keys.front().value;
    if (time >= keys.back().time) return keys.back().value;
    for (std::size_t i = 1; i < keys.size(); ++i) {
        if (time <= keys[i].time) {
            const f32 dt = keys[i].time - keys[i - 1].time;
            const f32 t = dt > 1e-7f ? (time - keys[i - 1].time) / dt : 0.0f;
            return lerp(keys[i - 1].value, keys[i].value, clampf(t, 0.0f, 1.0f));
        }
    }
    return keys.back().value;
}

}  // namespace

vec3 lerp_vec3(const vec3 &a, const vec3 &b, f32 t)
{
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

Quat lerp_quat(const Quat &a, const Quat &b, f32 t)
{
    return a.slerp(b, t);
}

Quat Quat::from_axis_angle(const vec3 &axis, f32 rad)
{
    const f32 len = axis.length();
    if (len < 1e-8f) return identity();
    const f32 half = rad * 0.5f;
    const f32 s = std::sin(half) / len;
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(half)};
}

Quat Quat::from_euler_deg(const vec3 &deg)
{
    return quat_mul(quat_mul(Quat::from_axis_angle({0, 0, 1}, radians(deg.z)),
                             Quat::from_axis_angle({0, 1, 0}, radians(deg.y))),
                    Quat::from_axis_angle({1, 0, 0}, radians(deg.x))).normalize();
}

Quat Quat::normalize() const
{
    const f32 len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len < 1e-8f) return identity();
    return {x / len, y / len, z / len, w / len};
}

Quat Quat::slerp(const Quat &o, f32 t) const
{
    Quat b = o.normalize();
    const Quat a = normalize();
    f32 d = a.dot(b);
    if (d < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    d = clampf(d, -1.0f, 1.0f);
    if (d > 0.9995f) {
        return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                    a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t}.normalize();
    }
    const f32 theta = std::acos(d);
    const f32 sin_theta = std::sin(theta);
    const f32 s0 = std::sin((1.0f - t) * theta) / sin_theta;
    const f32 s1 = std::sin(t * theta) / sin_theta;
    return {a.x * s0 + b.x * s1, a.y * s0 + b.y * s1, a.z * s0 + b.z * s1,
            a.w * s0 + b.w * s1};
}

mat4 Quat::to_mat4() const
{
    const Quat q = normalize();
    const f32 xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const f32 xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const f32 wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    mat4 r = mat4::zero();
    r.m[0] = 1.0f - 2.0f * (yy + zz);
    r.m[4] = 2.0f * (xy - wz);
    r.m[8] = 2.0f * (xz + wy);
    r.m[1] = 2.0f * (xy + wz);
    r.m[5] = 1.0f - 2.0f * (xx + zz);
    r.m[9] = 2.0f * (yz - wx);
    r.m[2] = 2.0f * (xz - wy);
    r.m[6] = 2.0f * (yz + wx);
    r.m[10] = 1.0f - 2.0f * (xx + yy);
    r.m[15] = 1.0f;
    return r;
}

vec3 Quat::rotate_vec(const vec3 &v) const
{
    const vec3 qv{x, y, z};
    const vec3 t = qv.cross(v) * 2.0f;
    return v + t * w + qv.cross(t);
}

DualQuat DualQuat::from_translation_rotation(const vec3 &t, const Quat &r)
{
    const Quat real = r.normalize();
    const Quat tq{t.x, t.y, t.z, 0.0f};
    const Quat d = quat_mul(tq, real);
    const Quat dual{d.x * 0.5f, d.y * 0.5f, d.z * 0.5f, d.w * 0.5f};
    return {real, dual};
}

DualQuat DualQuat::from_mat4(const mat4 &m)
{
    const vec3 t{m.m[12], m.m[13], m.m[14]};
    return from_translation_rotation(t, quat_from_mat3(m.m));
}

mat4 DualQuat::to_mat4() const
{
    DualQuat q = *this;
    q.normalize();
    mat4 r = q.real.to_mat4();
    const Quat t = quat_mul(q.dual, q.real.conjugate());
    r.m[12] = 2.0f * t.x;
    r.m[13] = 2.0f * t.y;
    r.m[14] = 2.0f * t.z;
    return r;
}

void DualQuat::normalize()
{
    const f32 mag = std::sqrt(real.dot(real));
    if (mag < 1e-8f) {
        *this = identity();
        return;
    }
    const f32 inv = 1.0f / mag;
    real = {real.x * inv, real.y * inv, real.z * inv, real.w * inv};
    dual = {dual.x * inv, dual.y * inv, dual.z * inv, dual.w * inv};
    const f32 d = real.dot(dual);
    dual = {dual.x - real.x * d, dual.y - real.y * d, dual.z - real.z * d,
            dual.w - real.w * d};
}

DualQuat DualQuat::blend(const DualQuat &o, f32 t) const
{
    DualQuat b = o;
    if (real.dot(b.real) < 0.0f) {
        b.real = {-b.real.x, -b.real.y, -b.real.z, -b.real.w};
        b.dual = {-b.dual.x, -b.dual.y, -b.dual.z, -b.dual.w};
    }
    const f32 s0 = 1.0f - t;
    DualQuat r{{real.x * s0 + b.real.x * t, real.y * s0 + b.real.y * t,
                real.z * s0 + b.real.z * t, real.w * s0 + b.real.w * t},
               {dual.x * s0 + b.dual.x * t, dual.y * s0 + b.dual.y * t,
                dual.z * s0 + b.dual.z * t, dual.w * s0 + b.dual.w * t}};
    r.normalize();
    return r;
}

DualQuat DualQuat::operator*(const DualQuat &o) const
{
    return {quat_mul(real, o.real),
            quat_add(quat_mul(real, o.dual), quat_mul(dual, o.real))};
}

DualQuat blend_dual_quats(const std::vector<DualQuat> &dqs, const f32 *weights, u32 count)
{
    DualQuat acc{{0, 0, 0, 0}, {0, 0, 0, 0}};
    bool has_any = false;
    for (u32 i = 0; i < count; ++i) {
        if (weights[i] <= 0.0f || static_cast<std::size_t>(i) >= dqs.size()) continue;
        const DualQuat &dq = dqs[i];
        const f32 sign = has_any && acc.real.dot(dq.real) < 0.0f ? -1.0f : 1.0f;
        const f32 w = weights[i] * sign;
        acc.real = {acc.real.x + dq.real.x * w, acc.real.y + dq.real.y * w,
                    acc.real.z + dq.real.z * w, acc.real.w + dq.real.w * w};
        acc.dual = {acc.dual.x + dq.dual.x * w, acc.dual.y + dq.dual.y * w,
                    acc.dual.z + dq.dual.z * w, acc.dual.w + dq.dual.w * w};
        has_any = true;
    }
    if (!has_any) return dqs.empty() ? DualQuat::identity() : dqs[0];
    acc.normalize();
    return acc;
}

mat4 JointPose::matrix() const
{
    return mat4::translate(translation) * rotation.to_mat4() * mat4::scale(scale);
}

JointPose JointPose::from_matrix(const mat4 &m)
{
    JointPose p;
    p.translation = {m.m[12], m.m[13], m.m[14]};
    p.rotation = quat_from_mat3(m.m);
    f32 sx = std::sqrt(m.m[0] * m.m[0] + m.m[1] * m.m[1] + m.m[2] * m.m[2]);
    f32 sy = std::sqrt(m.m[4] * m.m[4] + m.m[5] * m.m[5] + m.m[6] * m.m[6]);
    f32 sz = std::sqrt(m.m[8] * m.m[8] + m.m[9] * m.m[9] + m.m[10] * m.m[10]);
    p.scale = {sx, sy, sz};
    return p;
}

i32 Skeleton::find(const std::string &name) const
{
    auto it = by_name.find(name);
    return it == by_name.end() ? -1 : it->second;
}

void Skeleton::rebuild_index()
{
    by_name.clear();
    for (std::size_t i = 0; i < joints.size(); ++i) {
        by_name[joints[i].name] = static_cast<i32>(i);
    }
}

std::vector<mat4> Skeleton::bind_pose_world() const
{
    std::vector<mat4> world(joints.size());
    for (std::size_t i = 0; i < joints.size(); ++i) {
        const mat4 local = mat4::translate(joints[i].bind_translation) *
                           joints[i].bind_rotation.to_mat4() *
                           mat4::scale(joints[i].bind_scale);
        world[i] = joints[i].parent >= 0 ? world[joints[i].parent] * local : local;
    }
    return world;
}

std::vector<DualQuat> Skeleton::evaluate_dual_quats(
    const std::vector<mat4> &local_matrices) const
{
    const std::size_t n = joints.size();
    std::vector<mat4> world(n);
    std::vector<DualQuat> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const mat4 &local = i < local_matrices.size() ? local_matrices[i] : mat4{};
        world[i] = joints[i].parent >= 0 ? world[joints[i].parent] * local : local;
        out[i] = DualQuat::from_mat4(world[i] * joints[i].bind_inverse);
    }
    return out;
}

vec3 AnimTrack::sample_translation(f32 time) const
{
    return sample_keys(translations, time, vec3{});
}

Quat AnimTrack::sample_rotation(f32 time) const
{
    return sample_keys(rotations, time, Quat::identity());
}

vec3 AnimTrack::sample_scale(f32 time) const
{
    return sample_keys(scales, time, vec3{1.0f, 1.0f, 1.0f});
}

Pose AnimationSampler::sample(const Skeleton &skeleton, const AnimationClip &clip, f32 time,
                              bool loop)
{
    Pose pose;
    pose.joints.resize(skeleton.joints.size());
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i) {
        pose.joints[i] = {skeleton.joints[i].bind_translation,
                          skeleton.joints[i].bind_rotation, skeleton.joints[i].bind_scale};
    }
    if (clip.duration <= 0.0f || clip.tracks.empty()) return pose;
    f32 t = time;
    if (loop) {
        t = std::fmod(std::max(t, 0.0f), clip.duration);
    } else {
        t = clampf(t, 0.0f, clip.duration);
    }
    const std::size_t count = std::min(skeleton.joints.size(), clip.tracks.size());
    for (std::size_t i = 0; i < count; ++i) {
        const AnimTrack &tr = clip.tracks[i];
        const vec3 tr_p = tr.sample_translation(t);
        const Quat tr_r = tr.sample_rotation(t);
        const vec3 tr_s = tr.sample_scale(t);
        if (!tr.translations.empty()) pose.joints[i].translation = tr_p;
        if (!tr.rotations.empty()) pose.joints[i].rotation = tr_r;
        if (!tr.scales.empty()) pose.joints[i].scale = tr_s;
    }
    return pose;
}

std::vector<mat4> AnimationSampler::local_matrices(const Pose &pose, const Skeleton &skeleton)
{
    std::vector<mat4> locals(pose.joints.size());
    for (std::size_t i = 0; i < pose.joints.size(); ++i) {
        locals[i] = pose.joints[i].matrix();
    }
    (void)skeleton;
    return locals;
}

std::vector<DualQuat> AnimationSampler::evaluate_dual_quats(const Skeleton &skeleton,
                                                            const Pose &pose)
{
    return skeleton.evaluate_dual_quats(local_matrices(pose, skeleton));
}

bool skin_dual_quat(const std::vector<vec3> &rest_positions,
                    const std::vector<vec3> &rest_normals,
                    const std::vector<SkinWeight> &weights,
                    const std::vector<DualQuat> &bone_dqs,
                    std::vector<vec3> &out_positions,
                    std::vector<vec3> &out_normals)
{
    if (rest_positions.size() != weights.size() ||
        (!rest_normals.empty() && rest_normals.size() != rest_positions.size())) {
        return false;
    }
    out_positions.resize(rest_positions.size());
    out_normals.resize(rest_normals.size());
    for (std::size_t i = 0; i < rest_positions.size(); ++i) {
        const SkinWeight &w = weights[i];
        f32 sum = w.weight[0] + w.weight[1] + w.weight[2] + w.weight[3];
        f32 ws[4] = {w.weight[0], w.weight[1], w.weight[2], w.weight[3]};
        u32 js[4] = {w.joint[0], w.joint[1], w.joint[2], w.joint[3]};
        if (sum <= 1e-8f) {
            ws[0] = 1.0f;
            ws[1] = ws[2] = ws[3] = 0.0f;
            sum = 1.0f;
        }
        std::vector<DualQuat> selected;
        std::vector<f32> norm_weights;
        for (u32 k = 0; k < 4; ++k) {
            if (ws[k] <= 0.0f || js[k] >= bone_dqs.size()) continue;
            selected.push_back(bone_dqs[js[k]]);
            norm_weights.push_back(ws[k] / sum);
        }
        const DualQuat dq = blend_dual_quats(selected, norm_weights.data(),
                                             static_cast<u32>(norm_weights.size()));
        const mat4 m = dq.to_mat4();
        out_positions[i] = m.transform_point(rest_positions[i]);
        if (!rest_normals.empty()) {
            const vec3 n = dq.real.rotate_vec(rest_normals[i]);
            out_normals[i] = n.length() > 1e-8f ? n.normalized() : rest_normals[i];
        }
    }
    return true;
}

bool skin_linear(const std::vector<vec3> &rest_positions,
                 const std::vector<vec3> &rest_normals,
                 const std::vector<SkinWeight> &weights,
                 const std::vector<mat4> &bone_matrices,
                 std::vector<vec3> &out_positions,
                 std::vector<vec3> &out_normals)
{
    if (rest_positions.size() != weights.size() ||
        (!rest_normals.empty() && rest_normals.size() != rest_positions.size())) {
        return false;
    }
    out_positions.assign(rest_positions.size(), vec3{});
    out_normals.assign(rest_normals.size(), vec3{});
    for (std::size_t i = 0; i < rest_positions.size(); ++i) {
        const SkinWeight &w = weights[i];
        f32 sum = w.weight[0] + w.weight[1] + w.weight[2] + w.weight[3];
        const u32 js[4] = {w.joint[0], w.joint[1], w.joint[2], w.joint[3]};
        f32 ws[4] = {w.weight[0], w.weight[1], w.weight[2], w.weight[3]};
        if (sum <= 1e-8f) {
            ws[0] = 1.0f;
            ws[1] = ws[2] = ws[3] = 0.0f;
            sum = 1.0f;
        }
        vec3 p{}, n{};
        for (u32 k = 0; k < 4; ++k) {
            if (ws[k] <= 0.0f || js[k] >= bone_matrices.size()) continue;
            const f32 t = ws[k] / sum;
            p = p + bone_matrices[js[k]].transform_point(rest_positions[i]) * t;
            if (!rest_normals.empty()) {
                const Quat r = quat_from_mat3(bone_matrices[js[k]].m);
                n = n + r.rotate_vec(rest_normals[i]) * t;
            }
        }
        out_positions[i] = p;
        if (!rest_normals.empty()) {
            out_normals[i] = n.length() > 1e-8f ? n.normalized() : rest_normals[i];
        }
    }
    return true;
}

}  // namespace octa::resource
