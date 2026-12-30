// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RHI/Descriptors.hpp"
#include "RHI/Types.hpp"
#include "RHI/webgpu/WgpuCommon.hpp"

// RHI -> WebGPU enum / flag translation. Pure functions (no device needed), unit-tested
// (tests/WgpuConvertTests.cpp): a wrong row here is a silent rendering bug.
namespace rhi::Wgpu {
    // Stencil op + packed float format names, aliased once so the converters never spell the
    // webgpu.h names inline. BOTH header families this backend is built against — wgpu-native
    // (external/webgpu, the native builds) and Dawn (the browser's emdawnwebgpu, the Dawn
    // package) — name them the same: WGPUStencilOperation / WGPUStencilOperation_* and
    // WGPUTextureFormat_RG11B10Ufloat. The 2026-12-01 "flavor layer" that keyed these on
    // WEBGPU_BACKEND_WGPU was a phantom: its #else branch (WGPUStencilOp_* /
    // R11G11B10Ufloat — names NO header has, the very names the native build first broke on)
    // is what the browser build choked on today. One spelling set, both flavors.
    using StencilOpNative = WGPUStencilOperation;
    constexpr StencilOpNative kStencilKeep             = WGPUStencilOperation_Keep;
    constexpr StencilOpNative kStencilZero             = WGPUStencilOperation_Zero;
    constexpr StencilOpNative kStencilReplace          = WGPUStencilOperation_Replace;
    constexpr StencilOpNative kStencilInvert           = WGPUStencilOperation_Invert;
    constexpr StencilOpNative kStencilIncrementClamp   = WGPUStencilOperation_IncrementClamp;
    constexpr StencilOpNative kStencilDecrementClamp   = WGPUStencilOperation_DecrementClamp;
    constexpr StencilOpNative kStencilIncrementWrap    = WGPUStencilOperation_IncrementWrap;
    constexpr StencilOpNative kStencilDecrementWrap    = WGPUStencilOperation_DecrementWrap;
    constexpr WGPUTextureFormat kFormatR11G11B10Ufloat = WGPUTextureFormat_RG11B10Ufloat;
    // R1 compressed formats. webgpu.h (wgpu-native v29 and Dawn) spells them
    // WGPUTextureFormat_BC1RGBAUnorm / BC3RGBAUnorm / BC5RGUnorm / BC7RGBAUnorm /
    // ASTC4x4Unorm (the RGB(A) parts are uppercase, and ASTC has no Rgba infix) —
    // aliased here once so the converter never spells the C names inline (the same
    // pattern as the stencil ops above).
    constexpr WGPUTextureFormat kFormatBC1RGBA = WGPUTextureFormat_BC1RGBAUnorm;
    constexpr WGPUTextureFormat kFormatBC3RGBA = WGPUTextureFormat_BC3RGBAUnorm;
    constexpr WGPUTextureFormat kFormatBC5RG   = WGPUTextureFormat_BC5RGUnorm;
    constexpr WGPUTextureFormat kFormatBC7RGBA = WGPUTextureFormat_BC7RGBAUnorm;
    constexpr WGPUTextureFormat kFormatASTC4x4RGBA = WGPUTextureFormat_ASTC4x4Unorm;

    WGPUTextureFormat ToWgpu(Format f);
    // The formats a canvas can be configured with and the RHI can name; Undefined for anything else.
    Format FromWgpu(WGPUTextureFormat f);

    WGPUVertexFormat ToWgpu(VertexFormat f);
    WGPUVertexStepMode ToWgpu(VertexStep s);
    WGPUIndexFormat ToWgpu(IndexType t);
    WGPUPrimitiveTopology ToWgpu(PrimitiveTopology t);
    WGPUCullMode ToWgpu(CullMode c);
    WGPUFrontFace ToWgpu(FrontFace f);
    WGPUCompareFunction ToWgpu(CompareOp op);
    StencilOpNative ToWgpu(StencilOp op);          // M0 stencil: Keep/Zero/Replace/... (flavor-aliased above)
    WGPUStencilFaceState ToWgpu(const StencilFaceState& face);
    WGPUBlendFactor ToWgpu(BlendFactor f);
    WGPUBlendOperation ToWgpu(BlendOp op);
    WGPULoadOp ToWgpu(LoadOp op);   // DontCare maps to Clear: WebGPU has no "undefined" load for attachments
    WGPUStoreOp ToWgpu(StoreOp op);
    WGPUFilterMode ToWgpu(FilterMode f);
    WGPUMipmapFilterMode ToWgpuMip(FilterMode f);
    WGPUAddressMode ToWgpu(AddressMode m);

    WGPUShaderStage ToWgpu(ShaderStage s);
    WGPUColorWriteMask ToWgpu(ColorWriteMask m);
    WGPUBufferUsage ToWgpu(BufferUsage u);
    WGPUTextureUsage ToWgpu(TextureUsage u);
    WGPUTextureViewDimension ToWgpu(TextureViewDimension d); // M0: cube / array / 3D views

    // Textures made of 8-bit RGBA texels: the family the backend builds a CPU mip chain for (see WgpuDevice).
    constexpr bool IsRgba8(Format f) {
        return f == Format::RGBA8Unorm || f == Format::RGBA8Srgb || f == Format::BGRA8Unorm || f == Format::BGRA8Srgb;
    }
}
