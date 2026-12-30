// SPDX-License-Identifier: Apache-2.0
// Software backend - helpers shared by the built-in programs (SwShaders*.cpp).
#pragma once

#include "RHI/software/SoftwareShader.hpp"

namespace rhi::Software::detail {
    // The full-screen triangle every post pass draws from SV_VertexID alone: clip (-1,-1) (3,-1) (-1,3); returns the
    // "pos" in 0..2 the GPU shaders derive. Texture v is flipped because this backend's NDC Y points UP (the WebGPU twin).
    inline void FullscreenTriangle(const VertexInput& in, VertexOutput& out, float z = 0.0f) {
        const uint32_t id = in.vertexIndex;
        const float px = static_cast<float>((id << 1u) & 2u), py = static_cast<float>(id & 2u);
        out.position = {px * 2.0f - 1.0f, py * 2.0f - 1.0f, z, 1.0f};
        out.varying[0] = {px, 1.0f - py, 0, 0};
    }

    inline Vec2 UvOf(const Vec4& v) { return {v.x, v.y}; }

    // A texture lookup with the derivatives of varying[slot]'s uv (a fragment program).
    inline Vec4 SampleUv(const ResourceAccess& r, uint32_t texSet, uint32_t texBinding, uint32_t sampSet, uint32_t sampBinding,
                         const FragmentInput& in, uint32_t slot) {
        SampleParams p;
        p.uv = {in.varying[slot].x, in.varying[slot].y};
        p.ddx = {in.ddx[slot].x, in.ddx[slot].y};
        p.ddy = {in.ddy[slot].x, in.ddy[slot].y};
        return r.Sample(texSet, texBinding, sampSet, sampBinding, p);
    }
    // SampleLevel(uv, 0).
    inline Vec4 SampleLod0(const ResourceAccess& r, uint32_t texSet, uint32_t texBinding, uint32_t sampSet, uint32_t sampBinding, Vec2 uv) {
        SampleParams p;
        p.uv = uv;
        p.explicitLod = true;
        return r.Sample(texSet, texBinding, sampSet, sampBinding, p);
    }
}
