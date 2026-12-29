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
};

}  // namespace octa
