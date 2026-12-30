// SPDX-License-Identifier: Apache-2.0
#pragma once

// D3D12: pure RHI → D3D12 conversion tables (Phase 4). The numeric constants are the STABLE
// ABI values of d3d12.h / dxgi (they have never changed since D3D12's release), spelled out
// here so the tables stay pure and OS-INDEPENDENT: D3D12ConvertTests compiles and runs them on
// every OS (the FakeGL / FakeWebGPU pattern). The backend itself (D3D12Device.cpp) includes the
// real d3d12.h / dxgi1_6.h from the Windows SDK and casts through these values; a static_assert
// in D3D12Device.cpp pins every constant against the SDK header so a drift would fail the build.

#include <cstdint>
#include <stdexcept>
#include <string>

#include "RHI/Types.hpp"

namespace rhi {
    // ---- the stable DXGI / D3D12 ABI numbers (see the static_asserts in D3D12Device.cpp) -------
    namespace D3D12Abi {
        // DXGI_FORMAT
        inline constexpr uint32_t kFormatUnknown = 0;
        inline constexpr uint32_t kFormatR8Unorm = 61;
        inline constexpr uint32_t kFormatRG8Unorm = 49;
        inline constexpr uint32_t kFormatRGBA8Unorm = 28;             // R8G8B8A8_UNORM
        inline constexpr uint32_t kFormatB8G8R8A8Unorm = 87;          // B8G8R8A8_UNORM (the FLIP back buffer)
        inline constexpr uint32_t kFormatBC1Unorm = 71;               // BC1_UNORM
        inline constexpr uint32_t kFormatBC3Unorm = 77;               // BC3_UNORM
        inline constexpr uint32_t kFormatBC5Unorm = 83;               // BC5_UNORM
        inline constexpr uint32_t kFormatBC7Unorm = 98;               // BC7_UNORM
        inline constexpr uint32_t kFormatR16G16Float = 34;      // R16G16_FLOAT
        inline constexpr uint32_t kFormatR11G11B10Float = 26;   // R11G11B10_FLOAT
        inline constexpr uint32_t kFormatR10G10B10A2Unorm = 24; // R10G10B10A2_UNORM
        inline constexpr uint32_t kFormatR16G16B16A16Float = 10;
        inline constexpr uint32_t kFormatR32G32B32A32Float = 2;
        inline constexpr uint32_t kFormatR32G32B32Float = 6;          // R32G32B32_FLOAT (NOT 27: that is R8G8B8A8_TYPELESS)
        inline constexpr uint32_t kFormatR32G32Float = 16;            // R32G32_FLOAT
        inline constexpr uint32_t kFormatR32Float = 41;               // R32_FLOAT
        inline constexpr uint32_t kFormatR32Uint = 42;                // R32_UINT
        inline constexpr uint32_t kFormatD32Float = 40;
        inline constexpr uint32_t kFormatD24UnormS8Uint = 45;

        // D3D12_COMPARISON_FUNC
        inline constexpr uint32_t kCmpNever = 1, kCmpLess = 2, kCmpEqual = 3, kCmpLessEqual = 4,
            kCmpGreater = 5, kCmpNotEqual = 6, kCmpGreaterEqual = 7, kCmpAlways = 8;
        // D3D12_STENCIL_OP
        inline constexpr uint32_t kStencilKeep = 1, kStencilZero = 2, kStencilReplace = 3,
            kStencilIncrSaturate = 4, kStencilDecrSaturate = 5, kStencilInvert = 6,
            kStencilIncr = 7, kStencilDecr = 8;
        // D3D12_BLEND
        inline constexpr uint32_t kBlendZero = 1, kBlendOne = 2, kBlendSrcColor = 3,
            kBlendInvSrcColor = 4, kBlendSrcAlpha = 5, kBlendInvSrcAlpha = 6,
            kBlendDstAlpha = 7, kBlendInvDstAlpha = 8, kBlendDstColor = 9, kBlendInvDstColor = 10;
        // D3D12_BLEND_OP
        inline constexpr uint32_t kBlendOpAdd = 1, kBlendOpSubtract = 2, kBlendOpRevSubtract = 3,
            kBlendOpMin = 4, kBlendOpMax = 5;
        // D3D12_TEXTURE_ADDRESS_MODE
        inline constexpr uint32_t kAddressWrap = 1, kAddressMirror = 2, kAddressClamp = 3;
        // D3D12_FILTER
        inline constexpr uint32_t kFilterMinMagMipPoint = 0;
        inline constexpr uint32_t kFilterMinMagLinearMipPoint = 0x14;     // MIN_MAG_LINEAR_MIP_POINT
        inline constexpr uint32_t kFilterMinMagMipLinear = 0x15;          // MIN_MAG_MIP_LINEAR
        inline constexpr uint32_t kFilterAnisotropic = 0x55;
        // D3D12_PRIMITIVE_TOPOLOGY_TYPE
        inline constexpr uint32_t kTopoTriangle = 3, kTopoLine = 2, kTopoPoint = 1;
        // D3D12_PRIMITIVE_TOPOLOGY (ID3D12GraphicsCommandList::IASetPrimitiveTopology)
        inline constexpr uint32_t kTopoTriangleList = 4, kTopoTriangleStrip = 5,
            kTopoLineList = 2, kTopoPointList = 1;
        // D3D12_INPUT_CLASSIFICATION
        inline constexpr uint32_t kInputPerVertex = 0, kInputPerInstance = 1;
        // DXGI swapchain flags / present paths
        inline constexpr uint32_t kPresentAllowTearing = 0x200;           // DXGI_PRESENT_ALLOW_TEARING
        inline constexpr uint32_t kSwapFlagAllowTearing = 2048;           // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
        inline constexpr uint32_t kSwapEffectFlipDiscard = 4;             // DXGI_SWAP_EFFECT_FLIP_DISCARD
        inline constexpr uint32_t kFormatB8G8R8A8Unorm2 = 87;             // alias for readability
    }

    // RHI Format → DXGI_FORMAT. The swapchain rule (the as-is color regime shared with GL and
    // WebGPU): the D3D12 back buffer is B8G8R8A8_UNORM and sRGB textures sample AS-IS — the
    // RHI maps RGBA8Srgb/BGRA8Srgb onto their UNORM DXGI twins so nothing decodes on sample and
    // nothing encodes on write (an SRGB view without an SRGB RTV made GL and WebGPU frames dark;
    // D3D12 does the round trip Vulkan does by NEVER decoding in the first place).
    constexpr uint32_t ToDxgiFormat(Format f) {
        using namespace D3D12Abi;
        switch (f) {
            case Format::R8Unorm: return kFormatR8Unorm;
            case Format::RG8Unorm: return kFormatRG8Unorm;
            case Format::RGBA8Unorm: case Format::RGBA8Srgb: return kFormatRGBA8Unorm;
            case Format::BGRA8Unorm: case Format::BGRA8Srgb: return kFormatB8G8R8A8Unorm;
            case Format::RG16Float: return kFormatR16G16Float;
            case Format::R11G11B10Float: return kFormatR11G11B10Float;
            case Format::RGB10A2Unorm: return kFormatR10G10B10A2Unorm;
            case Format::RGBA16Float: return kFormatR16G16B16A16Float;
            case Format::RGBA32Float: return kFormatR32G32B32A32Float;
            case Format::Depth32Float: return kFormatD32Float;
            case Format::Depth24Stencil8: return kFormatD24UnormS8Uint;
            case Format::BC1RGBAUnorm: return kFormatBC1Unorm;
            case Format::BC3RGBAUnorm: return kFormatBC3Unorm;
            case Format::BC5RGUnorm: return kFormatBC5Unorm;
            case Format::BC7RGBAUnorm: return kFormatBC7Unorm;
            default: return kFormatUnknown;
        }
    }

    // DX12 has no sRGB-encoded UNORM view in this regime: IsSrgbEncoded() is false (as-is), so
    // a shared sRGB texture's round trip lands on its UNORM twin — pinned by D3D12ConvertTests.
    constexpr uint32_t kDxgiFormatRGBA8Unorm = D3D12Abi::kFormatRGBA8Unorm;
    constexpr uint32_t kDxgiFormatB8G8R8A8Unorm = D3D12Abi::kFormatB8G8R8A8Unorm;

    constexpr uint32_t ToD3D12Compare(CompareOp op) {
        using namespace D3D12Abi;
        switch (op) {
            case CompareOp::Never: return kCmpNever;
            case CompareOp::Less: return kCmpLess;
            case CompareOp::Equal: return kCmpEqual;
            case CompareOp::LessEqual: return kCmpLessEqual;
            case CompareOp::Greater: return kCmpGreater;
            case CompareOp::NotEqual: return kCmpNotEqual;
            case CompareOp::GreaterEqual: return kCmpGreaterEqual;
            case CompareOp::Always: return kCmpAlways;
        }
        return kCmpAlways;
    }

    constexpr uint32_t ToD3D12StencilOp(StencilOp op) {
        using namespace D3D12Abi;
        switch (op) {
            case StencilOp::Keep: return kStencilKeep;
            case StencilOp::Zero: return kStencilZero;
            case StencilOp::Replace: return kStencilReplace;
            case StencilOp::IncrementClamp: return kStencilIncrSaturate;
            case StencilOp::DecrementClamp: return kStencilDecrSaturate;
            case StencilOp::Invert: return kStencilInvert;
            case StencilOp::IncrementWrap: return kStencilIncr;
            case StencilOp::DecrementWrap: return kStencilDecr;
        }
        return kStencilKeep;
    }

    constexpr uint32_t ToD3D12Blend(BlendFactor f) {
        using namespace D3D12Abi;
        switch (f) {
            case BlendFactor::Zero: return kBlendZero;
            case BlendFactor::One: return kBlendOne;
            case BlendFactor::SrcColor: return kBlendSrcColor;
            case BlendFactor::OneMinusSrcColor: return kBlendInvSrcColor;
            case BlendFactor::SrcAlpha: return kBlendSrcAlpha;
            case BlendFactor::OneMinusSrcAlpha: return kBlendInvSrcAlpha;
            case BlendFactor::DstColor: return kBlendDstColor;
            case BlendFactor::OneMinusDstColor: return kBlendInvDstColor;
            case BlendFactor::DstAlpha: return kBlendDstAlpha;
            case BlendFactor::OneMinusDstAlpha: return kBlendInvDstAlpha;
        }
        return kBlendOne;
    }

    constexpr uint32_t ToD3D12BlendOp(BlendOp op) {
        using namespace D3D12Abi;
        switch (op) {
            case BlendOp::Add: return kBlendOpAdd;
            case BlendOp::Subtract: return kBlendOpSubtract;
            case BlendOp::ReverseSubtract: return kBlendOpRevSubtract;
            case BlendOp::Min: return kBlendOpMin;
            case BlendOp::Max: return kBlendOpMax;
        }
        return kBlendOpAdd;
    }

    constexpr uint32_t ToD3D12Address(AddressMode a) {
        using namespace D3D12Abi;
        switch (a) {
            case AddressMode::Repeat: return kAddressWrap;
            case AddressMode::MirrorRepeat: return kAddressMirror;
            case AddressMode::ClampToEdge: return kAddressClamp;
        }
        return kAddressWrap;
    }

    // D3D12_FILTER is a bit field: 0x10 = min linear, 0x4 = mag linear, 0x1 = mip linear. Building it
    // bit by bit keeps the MIXED combinations right - notably the scene sampler (nearest magnification
    // for pixel art, linear minification + mips = MIN_LINEAR_MAG_POINT_MIP_LINEAR 0x11), which the old
    // table collapsed to all-linear (blurry sprites on D3D12).
    constexpr uint32_t ToD3D12Filter(FilterMode minF, FilterMode magF, FilterMode mipF, bool aniso) {
        using namespace D3D12Abi;
        if (aniso) return kFilterAnisotropic;
        return (minF == FilterMode::Linear ? 0x10u : 0u) | (magF == FilterMode::Linear ? 0x4u : 0u) | (mipF == FilterMode::Linear ? 0x1u : 0u);
    }

    constexpr uint32_t ToD3D12TopologyType(PrimitiveTopology t) {
        using namespace D3D12Abi;
        switch (t) {
            case PrimitiveTopology::TriangleList: case PrimitiveTopology::TriangleStrip: return kTopoTriangle;
            case PrimitiveTopology::LineList: return kTopoLine;
            case PrimitiveTopology::PointList: return kTopoPoint;
        }
        return kTopoTriangle;
    }

    constexpr uint32_t ToD3D12Topology(PrimitiveTopology t) {
        using namespace D3D12Abi;
        switch (t) {
            case PrimitiveTopology::TriangleList: return kTopoTriangleList;
            case PrimitiveTopology::TriangleStrip: return kTopoTriangleStrip;
            case PrimitiveTopology::LineList: return kTopoLineList;
            case PrimitiveTopology::PointList: return kTopoPointList;
        }
        return kTopoTriangleList;
    }

    constexpr uint32_t ToD3D12InputStep(VertexStep s) {
        return s == VertexStep::PerInstance ? D3D12Abi::kInputPerInstance : D3D12Abi::kInputPerVertex;
    }

    // DXGI input slot classification needs the per-attribute FORMAT:
    //   Float32 -> R32_FLOAT(41), Float32x2 -> R32G32_FLOAT(16), Float32x3 -> R32G32B32_FLOAT(6),
    //   Float32x4 -> R32G32B32A32_FLOAT(2), UInt32 -> R32_UINT(42), Unorm8x4 -> R8G8B8A8_UNORM(28).
    // (Float32x3 used to be 27 = R8G8B8A8_TYPELESS: an invalid input-layout format, so EVERY mesh
    // pipeline - position / colour / normal are float3 - failed CreateGraphicsPipelineState.)
    constexpr uint32_t ToDxgiVertexFormat(VertexFormat f) {
        using namespace D3D12Abi;
        switch (f) {
            case VertexFormat::Float32: return kFormatR32Float;
            case VertexFormat::Float32x2: return kFormatR32G32Float;
            case VertexFormat::Float32x3: return kFormatR32G32B32Float;
            case VertexFormat::Float32x4: return kFormatR32G32B32A32Float;
            case VertexFormat::UInt32: return kFormatR32Uint;
            case VertexFormat::Unorm8x4: return kFormatRGBA8Unorm;
        }
        return kFormatUnknown;
    }

    // D3D12 root-signature visibility flags (D3D12_SHADER_VISIBILITY)
    constexpr uint32_t ToD3D12ShaderVisibility(ShaderStage stages) {
        // D3D12_SHADER_VISIBILITY: All=0, Vertex=1, Pixel=5. The RHI's portable split is
        // vertex / fragment only; compute root signatures use All (visibility is illegal on
        // compute root signatures anyway).
        if (stages == ShaderStage::Vertex) return 1;
        if (stages == ShaderStage::Fragment) return 5;
        return 0;
    }

    // A readable name for the factory / fallback logs.
    inline std::string DescribeFormatForD3D12(Format f) {
        return std::string(ToString(f)) + " (DXGI " + std::to_string(ToDxgiFormat(f)) + ")";
    }
}
