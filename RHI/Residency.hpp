// SPDX-License-Identifier: Apache-2.0
#pragma once

// Phase 3: texture residency planning (PURE logic — unit-tested, no device behind it).
//
// The renderer tracks the textures that stream in after creation. Per frame it hands the
// tracked list plus the device's VRAM budget to PlanResidency and applies the returned
// promote/demote targets with WriteTextureMip (stream in) or by simply not re-uploading an
// evicted level (the renderer clamps sampling to the smallest resident mip, so an evicted
// high-detail mip is never read). The plan is deliberately amortized: at most `maxSteps`
// transfers per frame so a budget drop cannot stall one frame with gigabytes of copies.

#include <cstdint>
#include <vector>

#include "RHI/Export.hpp"

namespace rhi {

    // One texture the streaming system tracks. Mips are indexed 0 = largest (full detail);
    // mipBytes[i] is that level's byte size (FormatBytesForExtent at the mip's extent), and
    // levels >= mipCount do not exist. Resident mips are the SMALLEST ones: the resident set is
    // always the contiguous tail [mipCount - residentMips, mipCount), because the renderer can
    // only clamp sampling to one max LOD — holes inside the chain would still be sampled.
    struct ResidencyTexture {
        uint64_t id = 0;             // caller's identity (e.g. TextureHandle::Index())
        uint64_t mipBytes[16] = {};  // byte size per level; only i < mipCount is meaningful
        uint32_t mipCount = 0;       // levels that exist (>= 1)
        uint32_t residentMips = 0;   // how many of the smallest levels are on the GPU now
        uint64_t lastUsedFrame = 0;  // frame the renderer last sampled it (LRU demotion key)
    };

    struct ResidencyDecision {
        uint64_t id = 0;
        uint32_t targetMips = 0;     // the resident count the texture should move to (unchanged textures are not returned)
    };

    // Bytes the resident tail occupies when `residentMips` levels are resident.
    constexpr uint64_t ResidencyBytesFor(uint32_t residentMips, const ResidencyTexture& t) {
        if (t.mipCount == 0) return 0;
        if (residentMips > t.mipCount) residentMips = t.mipCount;
        uint64_t bytes = 0;
        for (uint32_t i = t.mipCount - residentMips; i < t.mipCount; ++i) bytes += t.mipBytes[i];
        return bytes;
    }

    // Bytes the FULL chain would occupy (the promotion ceiling for one texture).
    constexpr uint64_t ResidencyFullBytes(const ResidencyTexture& t) {
        return ResidencyBytesFor(t.mipCount, t);
    }

    // Bytes the texture's CURRENT resident tail occupies.
    constexpr uint64_t ResidencyBytes(const ResidencyTexture& t) {
        return ResidencyBytesFor(t.residentMips, t);
    }

    // The per-frame decision. Deterministic: identical inputs give identical outputs.
    // Policy:
    //   * DEMOTE while over budget: the least-recently-used texture (smallest lastUsedFrame;
    //     ties by id for determinism) loses its largest resident mip — one level per step.
    //     Never below one level: a streamed-in texture is useless with zero mips resident.
    //   * PROMOTE while under budget: textures the renderer USED THIS FRAME
    //     (lastUsedFrame == currentFrame) grow one level per step, cheapest next level first
    //     (the smallest next-mip delta wins; ties by id). Full chains cap the growth.
    //   * maxSteps bounds the transfers per frame in BOTH directions (amortized streaming).
    RHI_API std::vector<ResidencyDecision> PlanResidency(std::vector<ResidencyTexture>& tracked,
                                                 uint64_t budgetBytes, uint64_t currentFrame,
                                                 uint32_t maxSteps);

} // namespace rhi
