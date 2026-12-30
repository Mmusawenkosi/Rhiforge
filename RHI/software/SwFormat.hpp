// SPDX-License-Identifier: Apache-2.0
// Software backend - texel encode / decode for every uncompressed colour format of rhi::Format.
// Decoding returns LINEAR colour (sRGB formats are decoded), encoding takes linear colour (sRGB formats are
// encoded, UNORM formats clamp): exactly the contract a GPU's fixed-function sampler / ROP has.
#pragma once

#include <cstddef>
#include <cstdint>

#include "RHI/Types.hpp"
#include "RHI/software/SwMath.hpp"

#include <array>

namespace rhi::Software {
    // 8-bit -> float tables (sRGB-decoded and plain /255), shared by the texel codecs and the sampler fast paths.
    extern const std::array<float, 256> g_srgb8ToLinear;
    extern const std::array<float, 256> g_unorm8ToFloat;

    float SrgbToLinear(float c);
    float LinearToSrgb(float c);

    // False for compressed (BC / ASTC) and depth formats: those have no colour texel layout here.
    bool IsColorTexelFormat(Format f);
    // Float targets keep out-of-range blend results; UNORM / sRGB ones clamp to [0, 1].
    bool IsFloatColorFormat(Format f);

    Vec4 DecodeTexel(Format f, const std::byte* p);
    void EncodeTexel(Format f, std::byte* p, Vec4 linear);

    // IEEE half <-> float (RG16Float / RGBA16Float).
    float HalfToFloat(uint16_t h);
    uint16_t FloatToHalf(float f);
}
