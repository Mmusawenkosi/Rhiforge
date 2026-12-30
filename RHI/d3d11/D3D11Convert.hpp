// SPDX-License-Identifier: Apache-2.0
#pragma once

// D3D11: pure RHI -> D3D11 / DXGI conversion tables. Like D3D12Convert.hpp the numbers are the
// STABLE ABI values of d3d11.h / dxgiformat.h, spelled out so the tables stay OS-independent
// (D3D11ConvertTests runs them on every OS); D3D11Device.cpp static_asserts every constant
// against the real SDK headers, so a drift fails the Windows build instead of corrupting state.
//
// The colour regime is the as-is one shared with D3D12 / GL / WebGPU: sRGB spellings map onto
// their UNORM DXGI twins, the swapchain is B8G8R8A8_UNORM and IsSrgbEncoded() is false.

#include <cstdint>

#include "RHI/Types.hpp"

namespace rhi {
    namespace D3D11Abi {
        // DXGI_FORMAT
        inline constexpr uint32_t kFormatUnknown = 0;
        inline constexpr uint32_t kFormatR32G32B32A32Float = 2;
        inline constexpr uint32_t kFormatR32G32B32Float = 6;
        inline constexpr uint32_t kFormatR16G16B16A16Float = 10;
        inline constexpr uint32_t kFormatR32G32Float = 16;
        inline constexpr uint32_t kFormatR11G11B10Float = 26;
        inline constexpr uint32_t kFormatR8G8B8A8Unorm = 28;
        inline constexpr uint32_t kFormatR16G16Float = 34;
        inline constexpr uint32_t kFormatR32Typeless = 39;
        inline constexpr uint32_t kFormatD32Float = 40;
        inline constexpr uint32_t kFormatR32Float = 41;
        inline constexpr uint32_t kFormatR32Uint = 42;
        inline constexpr uint32_t kFormatR24G8Typeless = 44;
        inline constexpr uint32_t kFormatD24UnormS8Uint = 45;
        inline constexpr uint32_t kFormatR24UnormX8Typeless = 46;
        inline constexpr uint32_t kFormatR8G8Unorm = 49;
        inline constexpr uint32_t kFormatR16Uint = 57;
        inline constexpr uint32_t kFormatR8Unorm = 61;
        inline constexpr uint32_t kFormatBC1Unorm = 71;
        inline constexpr uint32_t kFormatBC3Unorm = 77;
        inline constexpr uint32_t kFormatBC5Unorm = 83;
        inline constexpr uint32_t kFormatB8G8R8A8Unorm = 87;
        inline constexpr uint32_t kFormatBC7Unorm = 98;

        // D3D11_COMPARISON_FUNC
        inline constexpr uint32_t kCmpNever = 1, kCmpLess = 2, kCmpEqual = 3, kCmpLessEqual = 4,
            kCmpGreater = 5, kCmpNotEqual = 6, kCmpGreaterEqual = 7, kCmpAlways = 8;
        // D3D11_STENCIL_OP
        inline constexpr uint32_t kStencilKeep = 1, kStencilZero = 2, kStencilReplace = 3,
            kStencilIncrSat = 4, kStencilDecrSat = 5, kStencilInvert = 6, kStencilIncr = 7, kStencilDecr = 8;
        // D3D11_BLEND
        inline constexpr uint32_t kBlendZero = 1, kBlendOne = 2, kBlendSrcColor = 3, kBlendInvSrcColor = 4,
            kBlendSrcAlpha = 5, kBlendInvSrcAlpha = 6, kBlendDestAlpha = 7, kBlendInvDestAlpha = 8,
            kBlendDestColor = 9, kBlendInvDestColor = 10;
        // D3D11_BLEND_OP
        inline constexpr uint32_t kBlendOpAdd = 1, kBlendOpSubtract = 2, kBlendOpRevSubtract = 3, kBlendOpMin = 4, kBlendOpMax = 5;
        // D3D11_TEXTURE_ADDRESS_MODE
        inline constexpr uint32_t kAddressWrap = 1, kAddressMirror = 2, kAddressClamp = 3;
        // D3D11_FILTER (a bit field: 0x10 min linear, 0x4 mag linear, 0x1 mip linear)
        inline constexpr uint32_t kFilterAnisotropic = 0x55;
        // D3D11_CULL_MODE / D3D11_FILL_MODE
        inline constexpr uint32_t kCullNone = 1, kCullFront = 2, kCullBack = 3, kFillSolid = 3;
        // D3D_PRIMITIVE_TOPOLOGY
        inline constexpr uint32_t kTopoPointList = 1, kTopoLineList = 2, kTopoTriangleList = 4, kTopoTriangleStrip = 5;
        // D3D11_INPUT_CLASSIFICATION
        inline constexpr uint32_t kInputPerVertex = 0, kInputPerInstance = 1;
        // D3D11_USAGE
        inline constexpr uint32_t kUsageDefault = 0, kUsageImmutable = 1, kUsageDynamic = 2, kUsageStaging = 3;
        // D3D11_BIND_FLAG
        inline constexpr uint32_t kBindVertex = 0x1, kBindIndex = 0x2, kBindConstant = 0x4, kBindShaderResource = 0x8,
            kBindRenderTarget = 0x20, kBindDepthStencil = 0x40, kBindUnordered = 0x80;
        // D3D11_CPU_ACCESS_FLAG
        inline constexpr uint32_t kCpuWrite = 0x10000, kCpuRead = 0x20000;
        // D3D11_RESOURCE_MISC_FLAG
        inline constexpr uint32_t kMiscTextureCube = 0x4, kMiscDrawIndirectArgs = 0x10, kMiscBufferAllowRaw = 0x20, kMiscBufferStructured = 0x40;
        // D3D_FEATURE_LEVEL
        inline constexpr uint32_t kFeatureLevel10_0 = 0xA000, kFeatureLevel10_1 = 0xA100, kFeatureLevel11_0 = 0xB000, kFeatureLevel11_1 = 0xB100;
        // Limits of one shader stage's binding tables (D3D11_COMMONSHADER_*).
        inline constexpr uint32_t kMaxConstantBufferSlots = 14, kMaxSrvSlots = 128, kMaxSamplerSlots = 16;
        inline constexpr uint32_t kMaxConstantBufferBytes = 65536; // 4096 constants of 16 bytes
    }

    // RHI Format -> the TYPED DXGI format (the RTV / DSV / vertex format). sRGB spellings land on UNORM.
    constexpr uint32_t ToDxgiFormat11(Format f) {
        using namespace D3D11Abi;
        switch (f) {
            case Format::R8Unorm: return kFormatR8Unorm;
            case Format::RG8Unorm: return kFormatR8G8Unorm;
            case Format::RGBA8Unorm: case Format::RGBA8Srgb: return kFormatR8G8B8A8Unorm;
            case Format::BGRA8Unorm: case Format::BGRA8Srgb: return kFormatB8G8R8A8Unorm;
            case Format::RG16Float: return kFormatR16G16Float;
            case Format::R11G11B10Float: return kFormatR11G11B10Float;
            case Format::RGBA16Float: return kFormatR16G16B16A16Float;
            case Format::RGBA32Float: return kFormatR32G32B32A32Float;
            case Format::Depth32Float: return kFormatD32Float;
            case Format::Depth24Stencil8: return kFormatD24UnormS8Uint;
            case Format::BC1RGBAUnorm: return kFormatBC1Unorm;
            case Format::BC3RGBAUnorm: return kFormatBC3Unorm;
            case Format::BC5RGUnorm: return kFormatBC5Unorm;
            case Format::BC7RGBAUnorm: return kFormatBC7Unorm;
            default: return kFormatUnknown; // ASTC and Undefined have no D3D11 equivalent
        }
    }

    // A depth texture that is also sampled needs a TYPELESS resource (DSV = depth format, SRV = a
    // colour-compatible one); every other format is created typed.
    constexpr uint32_t ToDxgiResourceFormat11(Format f, bool depthStencilUsage) {
        using namespace D3D11Abi;
        if (depthStencilUsage) {
            if (f == Format::Depth32Float) return kFormatR32Typeless;
            if (f == Format::Depth24Stencil8) return kFormatR24G8Typeless;
        }
        return ToDxgiFormat11(f);
    }

    constexpr uint32_t ToDxgiSrvFormat11(Format f) {
        using namespace D3D11Abi;
        if (f == Format::Depth32Float) return kFormatR32Float;
        if (f == Format::Depth24Stencil8) return kFormatR24UnormX8Typeless;
        return ToDxgiFormat11(f);
    }

    constexpr uint32_t ToDxgiVertexFormat11(VertexFormat f) {
        using namespace D3D11Abi;
        switch (f) {
            case VertexFormat::Float32: return kFormatR32Float;
            case VertexFormat::Float32x2: return kFormatR32G32Float;
            case VertexFormat::Float32x3: return kFormatR32G32B32Float;
            case VertexFormat::Float32x4: return kFormatR32G32B32A32Float;
            case VertexFormat::UInt32: return kFormatR32Uint;
            case VertexFormat::Unorm8x4: return kFormatR8G8B8A8Unorm;
        }
        return kFormatUnknown;
    }

    constexpr uint32_t ToD3D11Compare(CompareOp op) {
        using namespace D3D11Abi;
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

    constexpr uint32_t ToD3D11StencilOp(StencilOp op) {
        using namespace D3D11Abi;
        switch (op) {
            case StencilOp::Keep: return kStencilKeep;
            case StencilOp::Zero: return kStencilZero;
            case StencilOp::Replace: return kStencilReplace;
            case StencilOp::IncrementClamp: return kStencilIncrSat;
            case StencilOp::DecrementClamp: return kStencilDecrSat;
            case StencilOp::Invert: return kStencilInvert;
            case StencilOp::IncrementWrap: return kStencilIncr;
            case StencilOp::DecrementWrap: return kStencilDecr;
        }
        return kStencilKeep;
    }

    constexpr uint32_t ToD3D11Blend(BlendFactor f) {
        using namespace D3D11Abi;
        switch (f) {
            case BlendFactor::Zero: return kBlendZero;
            case BlendFactor::One: return kBlendOne;
            case BlendFactor::SrcColor: return kBlendSrcColor;
            case BlendFactor::OneMinusSrcColor: return kBlendInvSrcColor;
            case BlendFactor::SrcAlpha: return kBlendSrcAlpha;
            case BlendFactor::OneMinusSrcAlpha: return kBlendInvSrcAlpha;
            case BlendFactor::DstColor: return kBlendDestColor;
            case BlendFactor::OneMinusDstColor: return kBlendInvDestColor;
            case BlendFactor::DstAlpha: return kBlendDestAlpha;
            case BlendFactor::OneMinusDstAlpha: return kBlendInvDestAlpha;
        }
        return kBlendOne;
    }

    constexpr uint32_t ToD3D11BlendOp(BlendOp op) {
        using namespace D3D11Abi;
        switch (op) {
            case BlendOp::Add: return kBlendOpAdd;
            case BlendOp::Subtract: return kBlendOpSubtract;
            case BlendOp::ReverseSubtract: return kBlendOpRevSubtract;
            case BlendOp::Min: return kBlendOpMin;
            case BlendOp::Max: return kBlendOpMax;
        }
        return kBlendOpAdd;
    }

    constexpr uint32_t ToD3D11Address(AddressMode a) {
        using namespace D3D11Abi;
        switch (a) {
            case AddressMode::Repeat: return kAddressWrap;
            case AddressMode::MirrorRepeat: return kAddressMirror;
            case AddressMode::ClampToEdge: return kAddressClamp;
        }
        return kAddressWrap;
    }

    // D3D11_FILTER is built bit by bit so mixed combinations (nearest mag + linear min/mips) stay right.
    constexpr uint32_t ToD3D11Filter(FilterMode minF, FilterMode magF, FilterMode mipF, bool aniso) {
        if (aniso) return D3D11Abi::kFilterAnisotropic;
        return (minF == FilterMode::Linear ? 0x10u : 0u) | (magF == FilterMode::Linear ? 0x4u : 0u) | (mipF == FilterMode::Linear ? 0x1u : 0u);
    }

    constexpr uint32_t ToD3D11Topology(PrimitiveTopology t) {
        using namespace D3D11Abi;
        switch (t) {
            case PrimitiveTopology::TriangleList: return kTopoTriangleList;
            case PrimitiveTopology::TriangleStrip: return kTopoTriangleStrip;
            case PrimitiveTopology::LineList: return kTopoLineList;
            case PrimitiveTopology::PointList: return kTopoPointList;
        }
        return kTopoTriangleList;
    }

    constexpr uint32_t ToD3D11Cull(CullMode c) {
        using namespace D3D11Abi;
        return c == CullMode::None ? kCullNone : c == CullMode::Front ? kCullFront : kCullBack;
    }

    constexpr uint32_t ToD3D11InputStep(VertexStep s) {
        return s == VertexStep::PerInstance ? D3D11Abi::kInputPerInstance : D3D11Abi::kInputPerVertex;
    }

    // D3D11CalcSubresource: mip + slice * mipLevels.
    constexpr uint32_t CalcSubresource11(uint32_t mip, uint32_t slice, uint32_t mipLevels) { return mip + slice * mipLevels; }

    constexpr uint64_t AlignUp11(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

    // The HLSL target profile for a stage on a feature level. SM5.0 needs FL11_0; FL10_x devices get
    // the SM4 profiles (no compute: caps.compute is false there).
    constexpr const char* ShaderProfile11(ShaderStage stage, uint32_t featureLevel) {
        const bool sm5 = featureLevel >= D3D11Abi::kFeatureLevel11_0;
        const bool sm41 = featureLevel == D3D11Abi::kFeatureLevel10_1;
        if (stage == ShaderStage::Vertex) return sm5 ? "vs_5_0" : sm41 ? "vs_4_1" : "vs_4_0";
        if (stage == ShaderStage::Fragment) return sm5 ? "ps_5_0" : sm41 ? "ps_4_1" : "ps_4_0";
        return "cs_5_0";
    }
}
