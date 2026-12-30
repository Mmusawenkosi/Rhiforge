// D3D11: the pure conversion tables - OS-independent, so they run in CI without the Windows SDK.
// The ABI constants they return are pinned against the real SDK headers by static_asserts in
// RHI/d3d11/D3D11Device.cpp.

#include <gtest/gtest.h>

#include "RHI/d3d11/D3D11Convert.hpp"

using namespace rhi;
namespace A = rhi::D3D11Abi;

TEST(D3D11Convert, ColorFormatsAreTheAsIsRegime) {
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA8Unorm), A::kFormatR8G8B8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA8Srgb), A::kFormatR8G8B8A8Unorm); // sRGB samples as-is (like D3D12 / GL / WebGPU)
    EXPECT_EQ(ToDxgiFormat11(Format::BGRA8Srgb), A::kFormatB8G8R8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::BGRA8Unorm), A::kFormatB8G8R8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::RG16Float), A::kFormatR16G16Float);
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA16Float), A::kFormatR16G16B16A16Float);
    EXPECT_EQ(ToDxgiFormat11(Format::BC7RGBAUnorm), A::kFormatBC7Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::ASTC4x4Unorm), A::kFormatUnknown); // no D3D11 equivalent
    EXPECT_EQ(ToDxgiFormat11(Format::Undefined), A::kFormatUnknown);
}

TEST(D3D11Convert, SampledDepthIsTypelessWithAColourSrv) {
    EXPECT_EQ(ToDxgiFormat11(Format::Depth32Float), A::kFormatD32Float); // the DSV view
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth32Float, true), A::kFormatR32Typeless);
    EXPECT_EQ(ToDxgiSrvFormat11(Format::Depth32Float), A::kFormatR32Float);
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth24Stencil8, true), A::kFormatR24G8Typeless);
    EXPECT_EQ(ToDxgiSrvFormat11(Format::Depth24Stencil8), A::kFormatR24UnormX8Typeless);
    // a colour format is never typeless, and a non-depth-stencil usage keeps the typed depth format
    EXPECT_EQ(ToDxgiResourceFormat11(Format::RGBA8Unorm, true), A::kFormatR8G8B8A8Unorm);
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth32Float, false), A::kFormatD32Float);
}

TEST(D3D11Convert, VertexFormatsAreDistinctAndRight) {
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x3), A::kFormatR32G32B32Float); // NOT R8G8B8A8_TYPELESS (27)
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x2), A::kFormatR32G32Float);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x4), A::kFormatR32G32B32A32Float);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::UInt32), A::kFormatR32Uint);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Unorm8x4), A::kFormatR8G8B8A8Unorm);
}

TEST(D3D11Convert, PipelineStateTables) {
    EXPECT_EQ(ToD3D11Compare(CompareOp::Less), A::kCmpLess);
    EXPECT_EQ(ToD3D11Compare(CompareOp::Always), A::kCmpAlways);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::IncrementClamp), A::kStencilIncrSat);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::IncrementWrap), A::kStencilIncr);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::DecrementWrap), A::kStencilDecr);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::SrcAlpha), A::kBlendSrcAlpha);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::OneMinusSrcAlpha), A::kBlendInvSrcAlpha);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::DstAlpha), 7u);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::DstColor), 9u);
    EXPECT_EQ(ToD3D11BlendOp(BlendOp::ReverseSubtract), A::kBlendOpRevSubtract);
    EXPECT_EQ(ToD3D11Address(AddressMode::Repeat), A::kAddressWrap);
    EXPECT_EQ(ToD3D11Address(AddressMode::ClampToEdge), A::kAddressClamp);
    EXPECT_EQ(ToD3D11Cull(CullMode::None), A::kCullNone);
    EXPECT_EQ(ToD3D11Cull(CullMode::Front), A::kCullFront);
    EXPECT_EQ(ToD3D11Cull(CullMode::Back), A::kCullBack);
    EXPECT_EQ(ToD3D11Topology(PrimitiveTopology::TriangleStrip), A::kTopoTriangleStrip);
    EXPECT_EQ(ToD3D11InputStep(VertexStep::PerInstance), A::kInputPerInstance);
}

TEST(D3D11Convert, SamplerFilters) {
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, false), 0x15u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Nearest, FilterMode::Nearest, FilterMode::Nearest, false), 0u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Nearest, false), 0x14u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, true), A::kFilterAnisotropic);
    // the scene sampler: nearest magnification, linear minification + mips (pixel art stays crisp)
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Nearest, FilterMode::Linear, false), 0x11u);
}

TEST(D3D11Convert, SubresourceMathAndAlignment) {
    EXPECT_EQ(CalcSubresource11(0, 0, 5), 0u);
    EXPECT_EQ(CalcSubresource11(2, 0, 5), 2u);
    EXPECT_EQ(CalcSubresource11(2, 3, 5), 17u); // mip + slice * mips
    EXPECT_EQ(AlignUp11(1, 256), 256u);
    EXPECT_EQ(AlignUp11(256, 256), 256u);
    EXPECT_EQ(AlignUp11(257, 256), 512u);
}

TEST(D3D11Convert, ShaderProfilesFollowTheFeatureLevel) {
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Vertex, A::kFeatureLevel11_1), "vs_5_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Fragment, A::kFeatureLevel11_0), "ps_5_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Vertex, A::kFeatureLevel10_1), "vs_4_1");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Fragment, A::kFeatureLevel10_0), "ps_4_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Compute, A::kFeatureLevel11_0), "cs_5_0");
}
