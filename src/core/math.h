#pragma once

#include "core/types.h"

#include <cmath>

namespace octa {

constexpr f32 kPi = 3.14159265358979323846f;

constexpr f32 radians(f32 degrees) { return degrees * (kPi / 180.0f); }

constexpr f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct ivec3 {
    i32 x = 0, y = 0, z = 0;
    bool operator==(const ivec3 &o) const { return x == o.x && y == o.y && z == o.z; }
};

struct vec3 {
    f32 x = 0, y = 0, z = 0;

    vec3 operator+(const vec3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
    vec3 operator-(const vec3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
    vec3 operator*(f32 s) const { return {x * s, y * s, z * s}; }
    vec3 operator/(f32 s) const { return {x / s, y / s, z / s}; }
    vec3 operator-() const { return {-x, -y, -z}; }
    vec3 &operator+=(const vec3 &o)
    {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    vec3 &operator-=(const vec3 &o)
    {
        x -= o.x;
        y -= o.y;
        z -= o.z;
        return *this;
    }
    vec3 &operator*=(f32 s)
    {
        x *= s;
        y *= s;
        z *= s;
        return *this;
    }
    f32 dot(const vec3 &o) const { return x * o.x + y * o.y + z * o.z; }
    vec3 cross(const vec3 &o) const
    {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    f32 length() const { return std::sqrt(dot(*this)); }
    vec3 normalized() const
    {
        f32 l = length();
        return l > 0 ? (*this) * (1.0f / l) : vec3{};
    }
};

// 列主序 4x4，与 OpenGL 矩阵约定一致：m[col * 4 + row]
struct mat4 {
    f32 m[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };

    mat4 operator*(const mat4 &o) const
    {
        mat4 r{};
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                f32 sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    sum += m[k * 4 + row] * o.m[c * 4 + k];
                }
                r.m[c * 4 + row] = sum;
            }
        }
        return r;
    }

    static mat4 zero()
    {
        mat4 r{};
        for (f32 &v : r.m) v = 0.0f;
        return r;
    }

    static mat4 perspective(f32 fovy_rad, f32 aspect, f32 near, f32 far)
    {
        f32 f = 1.0f / std::tan(fovy_rad * 0.5f);
        f32 nf = 1.0f / (near - far);
        mat4 r = zero();
        r.m[0] = f / aspect;
        r.m[5] = f;
        r.m[10] = (far + near) * nf;
        r.m[11] = -1.0f;
        r.m[14] = 2.0f * far * near * nf;
        return r;
    }

    // 右手系正交投影，z 映射到 [-1, 1]（near/far 为视空间负 z 的正距离）
    static mat4 ortho(f32 left, f32 right, f32 bottom, f32 top, f32 near, f32 far)
    {
        mat4 r = zero();
        r.m[0] = 2.0f / (right - left);
        r.m[5] = 2.0f / (top - bottom);
        r.m[10] = -2.0f / (far - near);
        r.m[12] = -(right + left) / (right - left);
        r.m[13] = -(top + bottom) / (top - bottom);
        r.m[14] = -(far + near) / (far - near);
        r.m[15] = 1.0f;
        return r;
    }

    static mat4 translate(const vec3 &v)
    {
        mat4 r{};
        r.m[12] = v.x;
        r.m[13] = v.y;
        r.m[14] = v.z;
        return r;
    }

    static mat4 scale(const vec3 &v)
    {
        mat4 r{};
        r.m[0] = v.x;
        r.m[5] = v.y;
        r.m[10] = v.z;
        return r;
    }

    static mat4 rotate_x(f32 rad)
    {
        f32 c = std::cos(rad);
        f32 s = std::sin(rad);
        mat4 r{};
        r.m[5] = c;
        r.m[6] = s;
        r.m[9] = -s;
        r.m[10] = c;
        return r;
    }

    static mat4 rotate_y(f32 rad)
    {
        f32 c = std::cos(rad);
        f32 s = std::sin(rad);
        mat4 r{};
        r.m[0] = c;
        r.m[2] = -s;
        r.m[8] = s;
        r.m[10] = c;
        return r;
    }

    static mat4 rotate_z(f32 rad)
    {
        f32 c = std::cos(rad);
        f32 s = std::sin(rad);
        mat4 r{};
        r.m[0] = c;
        r.m[1] = s;
        r.m[4] = -s;
        r.m[5] = c;
        return r;
    }

    // 右手系观察矩阵：eye 位于原点、看向 target、up 为上方向
    static mat4 look_at(const vec3 &eye, const vec3 &target, const vec3 &up)
    {
        const vec3 f = (target - eye).normalized();
        const vec3 s = f.cross(up).normalized();
        const vec3 u = s.cross(f);
        mat4 r = zero();
        r.m[0] = s.x;
        r.m[1] = u.x;
        r.m[2] = -f.x;
        r.m[4] = s.y;
        r.m[5] = u.y;
        r.m[6] = -f.y;
        r.m[8] = s.z;
        r.m[9] = u.z;
        r.m[10] = -f.z;
        r.m[12] = -s.dot(eye);
        r.m[13] = -u.dot(eye);
        r.m[14] = f.dot(eye);
        r.m[15] = 1.0f;
        return r;
    }

    vec3 transform_point(const vec3 &p) const
    {
        const f32 x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12];
        const f32 y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13];
        const f32 z = m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14];
        const f32 w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
        if (w != 0.0f && w != 1.0f) {
            return {x / w, y / w, z / w};
        }
        return {x, y, z};
    }

    // 列主序 4x4 求逆；奇异矩阵返回单位阵
    mat4 invert() const
    {
        f32 a[4][8];
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) a[r][c] = m[c * 4 + r];
            for (int c = 0; c < 4; ++c) a[r][4 + c] = (r == c) ? 1.0f : 0.0f;
        }
        for (int col = 0; col < 4; ++col) {
            int pivot = col;
            for (int r = col + 1; r < 4; ++r) {
                if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
            }
            if (std::fabs(a[pivot][col]) < 1e-12f) return mat4{};
            if (pivot != col) {
                for (int c = 0; c < 8; ++c) {
                    f32 tmp = a[col][c];
                    a[col][c] = a[pivot][c];
                    a[pivot][c] = tmp;
                }
            }
            const f32 inv = 1.0f / a[col][col];
            for (int c = 0; c < 8; ++c) a[col][c] *= inv;
            for (int r = 0; r < 4; ++r) {
                if (r == col) continue;
                const f32 f = a[r][col];
                if (f == 0.0f) continue;
                for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
            }
        }
        mat4 out = zero();
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) out.m[c * 4 + r] = a[r][4 + c];
        }
        return out;
    }
};

struct vec2 {
    f32 x = 0, y = 0;
    bool operator==(const vec2 &o) const { return x == o.x && y == o.y; }
};

struct vec4 {
    f32 x = 0, y = 0, z = 0, w = 0;
    bool operator==(const vec4 &o) const
    {
        return x == o.x && y == o.y && z == o.z && w == o.w;
    }
};

struct ivec2 {
    i32 x = 0, y = 0;
    bool operator==(const ivec2 &o) const { return x == o.x && y == o.y; }
};

struct ivec4 {
    i32 x = 0, y = 0, z = 0, w = 0;
    bool operator==(const ivec4 &o) const
    {
        return x == o.x && y == o.y && z == o.z && w == o.w;
    }
};

// 量化向量（BIH/world 紧凑包围盒常用思路的独立实现）
struct bvec {
    i16 x = 0, y = 0, z = 0;
    static bvec from_vec3(const vec3 &v, f32 scale = 1024.0f)
    {
        return {static_cast<i16>(clampf(v.x * scale, -32767.0f, 32767.0f)),
                static_cast<i16>(clampf(v.y * scale, -32767.0f, 32767.0f)),
                static_cast<i16>(clampf(v.z * scale, -32767.0f, 32767.0f))};
    }
    vec3 to_vec3(f32 scale = 1024.0f) const
    {
        return {x / scale, y / scale, z / scale};
    }
};

struct bvec4 {
    i16 x = 0, y = 0, z = 0, w = 0;
};

struct svec {
    i32 x = 0, y = 0, z = 0;
    static svec from_vec3(const vec3 &v, f32 scale = 1024.0f)
    {
        return {static_cast<i32>(v.x * scale), static_cast<i32>(v.y * scale),
                static_cast<i32>(v.z * scale)};
    }
    vec3 to_vec3(f32 scale = 1024.0f) const
    {
        return {x / scale, y / scale, z / scale};
    }
};

struct svec2 {
    i32 x = 0, y = 0;
};

struct Aabb {
    vec3 lo{1e30f, 1e30f, 1e30f};
    vec3 hi{-1e30f, -1e30f, -1e30f};

    bool valid() const { return lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z; }
    void reset()
    {
        lo = {1e30f, 1e30f, 1e30f};
        hi = {-1e30f, -1e30f, -1e30f};
    }
    void expand(const vec3 &p)
    {
        lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
        hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
    }
    void expand(const Aabb &o)
    {
        if (!o.valid()) return;
        expand(o.lo);
        expand(o.hi);
    }
    vec3 center() const { return (lo + hi) * 0.5f; }
    vec3 extent() const { return (hi - lo) * 0.5f; }
    bool contains(const vec3 &p) const
    {
        return p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y &&
               p.z >= lo.z && p.z <= hi.z;
    }
    f32 distance_squared(const vec3 &p) const
    {
        const f32 dx = std::max(std::max(lo.x - p.x, 0.0f), p.x - hi.x);
        const f32 dy = std::max(std::max(lo.y - p.y, 0.0f), p.y - hi.y);
        const f32 dz = std::max(std::max(lo.z - p.z, 0.0f), p.z - hi.z);
        return dx * dx + dy * dy + dz * dz;
    }
};

struct Ray {
    vec3 origin{};
    vec3 dir{0.0f, 0.0f, -1.0f};
};

struct Plane {
    vec3 n{0.0f, 1.0f, 0.0f};
    f32 d = 0.0f;

    f32 dist(const vec3 &p) const { return n.dot(p) + d; }
    bool normalize()
    {
        const f32 l = n.length();
        if (l < 1e-12f) return false;
        n = n * (1.0f / l);
        d /= l;
        return true;
    }
    static Plane from_points(const vec3 &a, const vec3 &b, const vec3 &c)
    {
        Plane p;
        p.n = (b - a).cross(c - a);
        p.normalize();
        p.d = -p.n.dot(a);
        return p;
    }
    vec3 reflect(const vec3 &v) const { return v - n * (2.0f * n.dot(v)); }
};

inline bool ray_sphere_intersect(const Ray &ray, const vec3 &center, f32 radius,
                                 f32 t_min, f32 t_max, f32 &t_out)
{
    const vec3 oc = ray.origin - center;
    const f32 b = oc.dot(ray.dir);
    const f32 c = oc.dot(oc) - radius * radius;
    const f32 disc = b * b - c;
    if (disc < 0.0f) return false;
    const f32 s = std::sqrt(disc);
    f32 t = -b - s;
    if (t < t_min || t > t_max) t = -b + s;
    if (t < t_min || t > t_max) return false;
    t_out = t;
    return true;
}

// slab 法求最近正向交点；支持射线起点在盒内（返回 t_min）
inline bool ray_box_intersect(const Ray &ray, const Aabb &box, f32 t_min, f32 t_max, f32 &t_out)
{
    if (!box.valid()) return false;
    f32 t_near = t_min;
    f32 t_far = t_max;
    const f32 o[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const f32 d[3] = {ray.dir.x, ray.dir.y, ray.dir.z};
    const f32 lo[3] = {box.lo.x, box.lo.y, box.lo.z};
    const f32 hi[3] = {box.hi.x, box.hi.y, box.hi.z};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(d[axis]) < 1e-12f) {
            if (o[axis] < lo[axis] || o[axis] > hi[axis]) return false;
            continue;
        }
        const f32 inv = 1.0f / d[axis];
        f32 t1 = (lo[axis] - o[axis]) * inv;
        f32 t2 = (hi[axis] - o[axis]) * inv;
        if (t1 > t2) {
            const f32 tmp = t1;
            t1 = t2;
            t2 = tmp;
        }
        t_near = std::max(t_near, t1);
        t_far = std::min(t_far, t2);
        if (t_near > t_far) return false;
    }
    t_out = t_near;
    return true;
}

// Möller–Trumbore；cull_back 为 true 时忽略背面
inline bool ray_triangle_intersect(const Ray &ray, const vec3 &a, const vec3 &b, const vec3 &c,
                                   bool cull_back, f32 &t_out, f32 &u_out, f32 &v_out)
{
    const vec3 e1 = b - a;
    const vec3 e2 = c - a;
    const vec3 p = ray.dir.cross(e2);
    const f32 det = e1.dot(p);
    if (cull_back) {
        if (det < 1e-12f) return false;
    } else {
        if (std::fabs(det) < 1e-12f) return false;
    }
    const f32 inv_det = 1.0f / det;
    const vec3 tv = ray.origin - a;
    const f32 u = tv.dot(p) * inv_det;
    if (u < 0.0f || u > 1.0f) return false;
    const vec3 q = tv.cross(e1);
    const f32 v = ray.dir.dot(q) * inv_det;
    if (v < 0.0f || u + v > 1.0f) return false;
    const f32 t = e2.dot(q) * inv_det;
    if (t < 1e-6f) return false;
    t_out = t;
    u_out = u;
    v_out = v;
    return true;
}

// 有限圆柱（侧面 + 上下端盖），底心 base、高 height、半径 radius
inline bool ray_cylinder_intersect(const Ray &ray, const vec3 &base, f32 radius, f32 height,
                                   f32 t_min, f32 t_max, f32 &t_out)
{
    const vec3 o = ray.origin - base;
    const vec3 d = ray.dir;
    const f32 a = d.x * d.x + d.y * d.y;
    const f32 b = 2.0f * (o.x * d.x + o.y * d.y);
    const f32 c = o.x * o.x + o.y * o.y - radius * radius;
    f32 best = t_max + 1.0f;
    if (a > 1e-12f) {
        const f32 disc = b * b - 4.0f * a * c;
        if (disc >= 0.0f) {
            const f32 s = std::sqrt(disc);
            const f32 roots[2] = {(-b - s) / (2.0f * a), (-b + s) / (2.0f * a)};
            for (f32 t : roots) {
                if (t < t_min || t > t_max) continue;
                const f32 z = o.z + d.z * t;
                if (z >= 0.0f && z <= height && t < best) best = t;
            }
        }
    }
    if (std::fabs(d.z) > 1e-12f) {
        const f32 zplanes[2] = {0.0f, height};
        for (f32 zplane : zplanes) {
            const f32 t = (zplane - o.z) / d.z;
            if (t < t_min || t > t_max || t >= best) continue;
            const f32 px = o.x + d.x * t;
            const f32 py = o.y + d.y * t;
            if (px * px + py * py <= radius * radius) best = t;
        }
    }
    if (best > t_max) return false;
    t_out = best;
    return true;
}

}  // namespace octa
