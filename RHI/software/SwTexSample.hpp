// SPDX-License-Identifier: Apache-2.0
// Software backend - texel fetch, filtered sampling (nearest / bilinear / trilinear, repeat / mirror / clamp), depth
// comparison and mip-chain generation over SwTexture.
#pragma once

#include "RHI/software/SwResources.hpp"

namespace rhi::Software {
    // Unfiltered texel, coordinates clamped to the image. Depth textures return (depth, 0, 0, 1).
    Vec4 FetchTexel(const SwTexture& texture, uint32_t mip, uint32_t slice, int32_t x, int32_t y);
    Vec4 SampleTexture(const SwTexture& texture, const SamplerDesc& sampler, const SampleParams& params);
    float SampleDepthCompare(const SwTexture& texture, const SamplerDesc& sampler, Vec2 uv, float layer, float reference);
    // Fills mips 1..N-1 of every layer from mip 0 with a 2x2 box filter (colour textures only).
    void GenerateMipChain(SwTexture& texture);
}
