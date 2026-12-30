// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace rhi {
    // Typed, generational handle: 20-bit slot index | 12-bit generation. 0 is the null handle.
    // A handle to a destroyed object never aliases a live one (the generation differs), so a
    // stale handle is detected by HandlePool / the validation layer instead of crashing.
    //
    // NOTE: rhi::TextureHandle is NOT Titan::TextureHandle (the AssetManager's id). Always write
    // rhi::TextureHandle outside this namespace and never `using namespace rhi`.
    template <typename Tag>
    struct Handle {
        static constexpr uint32_t kIndexBits = 18; // 262,143 live objects per pool; 14 generation bits (16,383 reuses of one slot)
        static constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1u;
        static constexpr uint32_t kMaxGeneration = (1u << (32 - kIndexBits)) - 1u;

        uint32_t value = 0;

        constexpr uint32_t Index() const { return value & kIndexMask; }
        constexpr uint32_t Generation() const { return value >> kIndexBits; }
        constexpr bool IsValid() const { return value != 0; }
        constexpr explicit operator bool() const { return value != 0; }
        constexpr bool operator==(const Handle&) const = default;

        static constexpr Handle Make(uint32_t index, uint32_t generation) {
            return Handle{(generation << kIndexBits) | (index & kIndexMask)};
        }
    };

    using BufferHandle         = Handle<struct BufferTag>;
    using TextureHandle        = Handle<struct TextureTag>;
    using SamplerHandle        = Handle<struct SamplerTag>;
    using ShaderHandle         = Handle<struct ShaderTag>;
    using BindLayoutHandle     = Handle<struct BindLayoutTag>;
    using BindGroupHandle      = Handle<struct BindGroupTag>;
    using PipelineLayoutHandle = Handle<struct PipelineLayoutTag>;
    using PipelineHandle       = Handle<struct PipelineTag>;
    // Distinct handle type (and distinct pool in every backend): a compute pipeline cannot be
    // bound into a render pass, and a graphics pipeline not into a compute pass — the validation
    // layer enforces that, which needs the kinds to be distinguishable.
    using ComputePipelineHandle = Handle<struct ComputePipelineTag>;
    // M0: a query pool (GPU timestamps / pipeline statistics; see QueryPoolDesc).
    using QueryPoolHandle = Handle<struct QueryPoolTag>;
}

template <typename Tag>
struct std::hash<rhi::Handle<Tag>> {
    size_t operator()(const rhi::Handle<Tag>& h) const noexcept { return std::hash<uint32_t>{}(h.value); }
};
