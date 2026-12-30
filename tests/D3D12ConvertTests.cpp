// Phase 4: the D3D12 conversion tables — pure, OS-independent, so they run in CI without the
// Windows SDK (the FakeGL / FakeWebGPU pattern). The ABI constants they return are pinned
// against the real SDK headers inside D3D12Device.cpp's static_asserts.

#include <gtest/gtest.h>

#include "RHI/d3d12/D3D12Convert.hpp"

using namespace rhi;
using D3D12Abi::kFormatR8Unorm;
using D3D12Abi::kFormatRG8Unorm;

TEST(D3D12Convert, ColorFormats) {
    EXPECT_EQ(ToDxgiFormat(Format::R8Unorm), kFormatR8Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::RG8Unorm), kFormatRG8Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::RGBA16Float), D3D12Abi::kFormatR16G16B16A16Float);
    EXPECT_EQ(ToDxgiFormat(Format::RGBA32Float), D3D12Abi::kFormatR32G32B32A32Float);
    EXPECT_EQ(ToDxgiFormat(Format::Depth32Float), D3D12Abi::kFormatD32Float);
    EXPECT_EQ(ToDxgiFormat(Format::RGB10A2Unorm), D3D12Abi::kFormatR10G10B10A2Unorm); // 24: DXGI_FORMAT_R10G10B10A2_UNORM
    EXPECT_EQ(ToDxgiFormat(Format::Depth24Stencil8), D3D12Abi::kFormatD24UnormS8Uint);
    EXPECT_EQ(ToDxgiFormat(Format::BC1RGBAUnorm), D3D12Abi::kFormatBC1Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::BC7RGBAUnorm), D3D12Abi::kFormatBC7Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::Undefined), D3D12Abi::kFormatUnknown);
}

TEST(D3D12Convert, SrgbSamplesAsIs) {
    // The as-is color regime shared with GL and WebGPU: the Srgb spellings collapse onto their
    // UNORM DXGI twins (decode-on-sample without re-encode darkened the GL/WebGPU frames — see
    // GLConvert / WgpuConvert), and the back buffer is BGRA8 (FLIP_DISCARD) with
    // IsSrgbEncoded() == false.
    EXPECT_EQ(ToDxgiFormat(Format::RGBA8Srgb), kDxgiFormatRGBA8Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::RGBA8Unorm), kDxgiFormatRGBA8Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::BGRA8Srgb), kDxgiFormatB8G8R8A8Unorm);
    EXPECT_EQ(ToDxgiFormat(Format::BGRA8Unorm), kDxgiFormatB8G8R8A8Unorm);
    EXPECT_NE(ToDxgiFormat(Format::RGBA8Unorm), ToDxgiFormat(Format::BGRA8Unorm)); // R8G8B8A8 vs B8G8R8A8
}

TEST(D3D12Convert, PipelineStateTables) {
    EXPECT_EQ(ToD3D12Compare(CompareOp::Less), D3D12Abi::kCmpLess);
    EXPECT_EQ(ToD3D12Compare(CompareOp::GreaterEqual), D3D12Abi::kCmpGreaterEqual);
    EXPECT_EQ(ToD3D12Compare(CompareOp::Always), D3D12Abi::kCmpAlways);
    EXPECT_EQ(ToD3D12StencilOp(StencilOp::IncrementClamp), D3D12Abi::kStencilIncrSaturate);
    EXPECT_EQ(ToD3D12StencilOp(StencilOp::IncrementWrap), D3D12Abi::kStencilIncr);
    EXPECT_EQ(ToD3D12Blend(BlendFactor::OneMinusSrcAlpha), D3D12Abi::kBlendInvSrcAlpha);
    EXPECT_EQ(ToD3D12Blend(BlendFactor::SrcAlpha), D3D12Abi::kBlendSrcAlpha);
    EXPECT_EQ(ToD3D12BlendOp(BlendOp::ReverseSubtract), D3D12Abi::kBlendOpRevSubtract);
    EXPECT_EQ(ToD3D12Address(AddressMode::Repeat), D3D12Abi::kAddressWrap);
    EXPECT_EQ(ToD3D12Address(AddressMode::ClampToEdge), D3D12Abi::kAddressClamp);
}

TEST(D3D12Convert, SamplerFilters) {
    // The SceneLayouts sampler: Linear mag + min + mip → MIN_MAG_MIP_LINEAR; the pixel-art one
    // is Nearest-everything → MIN_MAG_MIP_POINT; min/mip Linear + mip Nearest → the atlas filter.
    EXPECT_EQ(ToD3D12Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, false), D3D12Abi::kFilterMinMagMipLinear);
    EXPECT_EQ(ToD3D12Filter(FilterMode::Nearest, FilterMode::Nearest, FilterMode::Nearest, false), D3D12Abi::kFilterMinMagMipPoint);
    EXPECT_EQ(ToD3D12Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Nearest, false), D3D12Abi::kFilterMinMagLinearMipPoint);
    EXPECT_EQ(ToD3D12Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, true), D3D12Abi::kFilterAnisotropic);
    // the scene sampler: nearest magnification, linear minification + mips = MIN_LINEAR_MAG_POINT_MIP_LINEAR
    EXPECT_EQ(ToD3D12Filter(FilterMode::Linear, FilterMode::Nearest, FilterMode::Linear, false), 0x11u);
    EXPECT_EQ(ToD3D12Blend(BlendFactor::DstAlpha), 7u);
    EXPECT_EQ(ToD3D12Blend(BlendFactor::DstColor), 9u);
}

TEST(D3D12Convert, TopologyAndVertex) {
    EXPECT_EQ(ToD3D12Topology(PrimitiveTopology::TriangleList), D3D12Abi::kTopoTriangleList);
    EXPECT_EQ(ToD3D12Topology(PrimitiveTopology::TriangleStrip), D3D12Abi::kTopoTriangleStrip);
    EXPECT_EQ(ToD3D12TopologyType(PrimitiveTopology::TriangleStrip), D3D12Abi::kTopoTriangle);
    EXPECT_EQ(ToD3D12TopologyType(PrimitiveTopology::LineList), D3D12Abi::kTopoLine);
    EXPECT_EQ(ToD3D12InputStep(VertexStep::PerInstance), D3D12Abi::kInputPerInstance);
    EXPECT_EQ(ToD3D12InputStep(VertexStep::PerVertex), D3D12Abi::kInputPerVertex);
    // The input-slot formats: float 1/2/3/4, uint32, unorm8x4.
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::Float32), 41);         // R32_FLOAT
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::Float32x2), 16);       // R32G32_FLOAT
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::Float32x3), 6);        // R32G32B32_FLOAT (27 is R8G8B8A8_TYPELESS)
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::Float32x4), D3D12Abi::kFormatR32G32B32A32Float);
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::UInt32), 42);          // R32_UINT
    EXPECT_EQ(ToDxgiVertexFormat(VertexFormat::Unorm8x4), 28);        // R8G8B8A8_UNORM
}

TEST(D3D12Convert, ShaderVisibility) {
    // Root-parameter visibility: vertex / pixel / all (the RHI's portable split).
    EXPECT_EQ(ToD3D12ShaderVisibility(ShaderStage::Vertex), 1);        // D3D12_SHADER_VISIBILITY_VERTEX
    EXPECT_EQ(ToD3D12ShaderVisibility(ShaderStage::Fragment), 5);      // D3D12_SHADER_VISIBILITY_PIXEL
    EXPECT_EQ(ToD3D12ShaderVisibility(ShaderStage::Vertex | ShaderStage::Fragment), 0); // All
    EXPECT_EQ(ToD3D12ShaderVisibility(ShaderStage::Compute), 0);
}
