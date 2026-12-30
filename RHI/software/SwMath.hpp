// SPDX-License-Identifier: Apache-2.0
// Software backend - the small vector / matrix toolbox the shader programs and the rasterizer share.
// Deliberately dependency-free (no glm): RHI/ stays a standalone library. Matrices are COLUMN-MAJOR (m[col*4+row]),
// the layout glm writes into uniform buffers, so `mat * vec` here is the shader's mul(matrix, vector).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rhi::Software {
    struct Vec2 { float x = 0, y = 0; };
    struct Vec3 { float x = 0, y = 0, z = 0; };
    struct Vec4 {
        float x = 0, y = 0, z = 0, w = 0;
        float& operator[](int i) { return (&x)[i]; }
        const float& operator[](int i) const { return (&x)[i]; }
        Vec3 xyz() const { return {x, y, z}; }
    };

    constexpr Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
    constexpr Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
    constexpr Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
    constexpr Vec2 operator*(Vec2 a, Vec2 b) { return {a.x * b.x, a.y * b.y}; }

    constexpr Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    constexpr Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    constexpr Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
    constexpr Vec3 operator*(float s, Vec3 a) { return a * s; }
    constexpr Vec3 operator*(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
    constexpr Vec3 operator-(Vec3 a) { return {-a.x, -a.y, -a.z}; }
    constexpr Vec3& operator+=(Vec3& a, Vec3 b) { a = a + b; return a; }

    constexpr Vec4 operator+(Vec4 a, Vec4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
    constexpr Vec4 operator-(Vec4 a, Vec4 b) { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
    constexpr Vec4 operator*(Vec4 a, float s) { return {a.x * s, a.y * s, a.z * s, a.w * s}; }
    constexpr Vec4 operator*(float s, Vec4 a) { return a * s; }
    constexpr Vec4 operator*(Vec4 a, Vec4 b) { return {a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w}; }
    constexpr Vec4& operator+=(Vec4& a, Vec4 b) { a = a + b; return a; }

    constexpr Vec4 MakeVec4(Vec3 v, float w) { return {v.x, v.y, v.z, w}; }
    constexpr float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    constexpr float Dot(Vec4 a, Vec4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
    constexpr Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
    inline float Length(Vec3 v) { return std::sqrt(Dot(v, v)); }
    inline Vec3 Normalize(Vec3 v) {
        const float l = Length(v);
        return l > 1e-20f ? v * (1.0f / l) : Vec3{};
    }
    constexpr float Saturate(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    constexpr float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
    constexpr float Mix(float a, float b, float t) { return a + (b - a) * t; }
    constexpr Vec3 Mix(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
    constexpr Vec4 Mix(Vec4 a, Vec4 b, float t) { return a + (b - a) * t; }
    constexpr Vec4 Saturate(Vec4 v) { return {Saturate(v.x), Saturate(v.y), Saturate(v.z), Saturate(v.w)}; }
    constexpr Vec3 Saturate(Vec3 v) { return {Saturate(v.x), Saturate(v.y), Saturate(v.z)}; }
    constexpr float Min(float a, float b) { return a < b ? a : b; }
    constexpr float Max(float a, float b) { return a > b ? a : b; }
    constexpr float SmoothStep(float e0, float e1, float x) {
        const float t = Saturate((x - e0) / (e1 - e0));
        return t * t * (3.0f - 2.0f * t);
    }

    // Column-major 4x4 (m[col * 4 + row]).
    struct Mat4 {
        float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    };
    inline Vec4 operator*(const Mat4& a, Vec4 v) {
        return {a.m[0] * v.x + a.m[4] * v.y + a.m[8] * v.z + a.m[12] * v.w,
                a.m[1] * v.x + a.m[5] * v.y + a.m[9] * v.z + a.m[13] * v.w,
                a.m[2] * v.x + a.m[6] * v.y + a.m[10] * v.z + a.m[14] * v.w,
                a.m[3] * v.x + a.m[7] * v.y + a.m[11] * v.z + a.m[15] * v.w};
    }
    inline Mat4 operator*(const Mat4& a, const Mat4& b) {
        Mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
                r.m[c * 4 + row] = s;
            }
        return r;
    }
    // Reads 16 floats (a glm::mat4 / HLSL float4x4 as the CPU wrote it) from a uniform block.
    inline Mat4 LoadMat4(const std::byte* p) { Mat4 r; std::memcpy(r.m, p, sizeof(r.m)); return r; }
    inline Vec4 LoadVec4(const std::byte* p) { Vec4 r; std::memcpy(&r, p, sizeof(r)); return r; }
    inline float LoadFloat(const std::byte* p) { float r; std::memcpy(&r, p, sizeof(r)); return r; }
    inline uint32_t LoadUInt(const std::byte* p) { uint32_t r; std::memcpy(&r, p, sizeof(r)); return r; }
    inline int32_t LoadInt(const std::byte* p) { int32_t r; std::memcpy(&r, p, sizeof(r)); return r; }
}
