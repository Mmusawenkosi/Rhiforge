// RHI -> WebGPU translation tables, compiled against the REAL webgpu.h of the configured toolchain
// (Dawn / wgpu-native). Constants only: no device, no GPU, no Dawn runtime. If a constant name below does
// not exist in your header version this fails to COMPILE, which is exactly the early warning we want.

#include <gtest/gtest.h>

#include "RHI/webgpu/WgpuConvert.hpp"

using namespace rhi;
using namespace rhi::Wgpu;

TEST(WgpuConvert, TextureFormatsAreNotMixedUp) {
    EXPECT_EQ(ToWgpu(Format::RGBA8Unorm), WGPUTextureFormat_RGBA8Unorm);
    EXPECT_EQ(ToWgpu(Format::RGBA8Srgb), WGPUTextureFormat_RGBA8Unorm); // sampled AS-IS: the Unorm canvas never encodes on output, so an UnormSrgb view would decode without re-encoding (dark frames)
    EXPECT_EQ(ToWgpu(Format::BGRA8Unorm), WGPUTextureFormat_BGRA8Unorm);
    EXPECT_EQ(ToWgpu(Format::BGRA8Srgb), WGPUTextureFormat_BGRA8Unorm); // sampled AS-IS (see RGBA8Srgb)
    EXPECT_EQ(ToWgpu(Format::Depth32Float), WGPUTextureFormat_Depth32Float);
    EXPECT_EQ(ToWgpu(Format::Depth24Stencil8), WGPUTextureFormat_Depth24PlusStencil8);
    EXPECT_EQ(ToWgpu(Format::R8Unorm), WGPUTextureFormat_R8Unorm);
    EXPECT_EQ(ToWgpu(Format::RG8Unorm), WGPUTextureFormat_RG8Unorm);
    EXPECT_EQ(ToWgpu(Format::RGBA16Float), WGPUTextureFormat_RGBA16Float);
    EXPECT_EQ(ToWgpu(Format::RGBA32Float), WGPUTextureFormat_RGBA32Float);
    // R1 compressed formats (the exact header spellings this test exists to catch).
    EXPECT_EQ(ToWgpu(Format::BC1RGBAUnorm), WGPUTextureFormat_BC1RGBAUnorm);
    EXPECT_EQ(ToWgpu(Format::BC3RGBAUnorm), WGPUTextureFormat_BC3RGBAUnorm);
    EXPECT_EQ(ToWgpu(Format::BC5RGUnorm), WGPUTextureFormat_BC5RGUnorm);
    EXPECT_EQ(ToWgpu(Format::BC7RGBAUnorm), WGPUTextureFormat_BC7RGBAUnorm);
    EXPECT_EQ(ToWgpu(Format::ASTC4x4Unorm), WGPUTextureFormat_ASTC4x4Unorm);
    EXPECT_EQ(ToWgpu(Format::Undefined), WGPUTextureFormat_Undefined);
}

TEST(WgpuConvert, EveryFormatRoundTrips) {
    for (Format f : {Format::R8Unorm, Format::RG8Unorm, Format::RGBA8Unorm, Format::RGBA16Float, Format::RGBA32Float,
                     Format::Depth32Float, Format::Depth24Stencil8,
                     Format::BC1RGBAUnorm, Format::BC3RGBAUnorm, Format::BC5RGUnorm, Format::BC7RGBAUnorm, Format::ASTC4x4Unorm}) {
        EXPECT_EQ(FromWgpu(ToWgpu(f)), f);
    }
    // The Srgb formats collapse onto their Unorm spelling by design (sampled AS-IS into the
    // Unorm canvas — decode-on-sample without re-encode darkened the frame), so the round
    // trip lands on the Unorm twin, not the original.
    EXPECT_EQ(FromWgpu(ToWgpu(Format::RGBA8Srgb)), Format::RGBA8Unorm);
    EXPECT_EQ(FromWgpu(ToWgpu(Format::BGRA8Srgb)), Format::BGRA8Unorm);
    EXPECT_EQ(FromWgpu(WGPUTextureFormat_Undefined), Format::Undefined);
}

TEST(WgpuConvert, VertexAndIndexFormats) {
    EXPECT_EQ(ToWgpu(VertexFormat::Float32x2), WGPUVertexFormat_Float32x2);
    EXPECT_EQ(ToWgpu(VertexFormat::Float32x3), WGPUVertexFormat_Float32x3);
    EXPECT_EQ(ToWgpu(VertexFormat::Float32x4), WGPUVertexFormat_Float32x4);
    EXPECT_EQ(ToWgpu(VertexFormat::Float32), WGPUVertexFormat_Float32);
    EXPECT_EQ(ToWgpu(VertexFormat::UInt32), WGPUVertexFormat_Uint32);
    EXPECT_EQ(ToWgpu(VertexFormat::Unorm8x4), WGPUVertexFormat_Unorm8x4);
    EXPECT_EQ(ToWgpu(VertexStep::PerVertex), WGPUVertexStepMode_Vertex);
    EXPECT_EQ(ToWgpu(VertexStep::PerInstance), WGPUVertexStepMode_Instance);
    EXPECT_EQ(ToWgpu(IndexType::UInt16), WGPUIndexFormat_Uint16);
    EXPECT_EQ(ToWgpu(IndexType::UInt32), WGPUIndexFormat_Uint32);
}

TEST(WgpuConvert, PipelineState) {
    EXPECT_EQ(ToWgpu(CullMode::None), WGPUCullMode_None);
    EXPECT_EQ(ToWgpu(CullMode::Front), WGPUCullMode_Front);
    EXPECT_EQ(ToWgpu(CullMode::Back), WGPUCullMode_Back);
    EXPECT_EQ(ToWgpu(FrontFace::CCW), WGPUFrontFace_CCW);
    EXPECT_EQ(ToWgpu(FrontFace::CW), WGPUFrontFace_CW);
    EXPECT_EQ(ToWgpu(PrimitiveTopology::TriangleList), WGPUPrimitiveTopology_TriangleList);
    EXPECT_EQ(ToWgpu(PrimitiveTopology::TriangleStrip), WGPUPrimitiveTopology_TriangleStrip);
    EXPECT_EQ(ToWgpu(PrimitiveTopology::LineList), WGPUPrimitiveTopology_LineList);
    EXPECT_EQ(ToWgpu(PrimitiveTopology::PointList), WGPUPrimitiveTopology_PointList);
}

TEST(WgpuConvert, CompareBlendAndOps) {
    EXPECT_EQ(ToWgpu(CompareOp::Less), WGPUCompareFunction_Less);
    EXPECT_EQ(ToWgpu(CompareOp::LessEqual), WGPUCompareFunction_LessEqual);
    EXPECT_EQ(ToWgpu(CompareOp::Greater), WGPUCompareFunction_Greater);
    EXPECT_EQ(ToWgpu(CompareOp::GreaterEqual), WGPUCompareFunction_GreaterEqual);
    EXPECT_EQ(ToWgpu(CompareOp::Always), WGPUCompareFunction_Always);
    EXPECT_EQ(ToWgpu(CompareOp::Never), WGPUCompareFunction_Never);
    EXPECT_EQ(ToWgpu(CompareOp::Equal), WGPUCompareFunction_Equal);
    EXPECT_EQ(ToWgpu(CompareOp::NotEqual), WGPUCompareFunction_NotEqual);

    EXPECT_EQ(ToWgpu(BlendFactor::SrcAlpha), WGPUBlendFactor_SrcAlpha);
    EXPECT_EQ(ToWgpu(BlendFactor::OneMinusSrcAlpha), WGPUBlendFactor_OneMinusSrcAlpha);
    EXPECT_EQ(ToWgpu(BlendFactor::One), WGPUBlendFactor_One);
    EXPECT_EQ(ToWgpu(BlendFactor::Zero), WGPUBlendFactor_Zero);
    EXPECT_EQ(ToWgpu(BlendFactor::SrcColor), WGPUBlendFactor_Src);
    EXPECT_EQ(ToWgpu(BlendFactor::OneMinusSrcColor), WGPUBlendFactor_OneMinusSrc);
    EXPECT_EQ(ToWgpu(BlendFactor::DstColor), WGPUBlendFactor_Dst);
    EXPECT_EQ(ToWgpu(BlendFactor::OneMinusDstColor), WGPUBlendFactor_OneMinusDst);
    EXPECT_EQ(ToWgpu(BlendFactor::DstAlpha), WGPUBlendFactor_DstAlpha);
    EXPECT_EQ(ToWgpu(BlendFactor::OneMinusDstAlpha), WGPUBlendFactor_OneMinusDstAlpha);
    EXPECT_EQ(ToWgpu(BlendOp::Add), WGPUBlendOperation_Add);
    EXPECT_EQ(ToWgpu(BlendOp::Subtract), WGPUBlendOperation_Subtract);
    EXPECT_EQ(ToWgpu(BlendOp::ReverseSubtract), WGPUBlendOperation_ReverseSubtract);
    EXPECT_EQ(ToWgpu(BlendOp::Min), WGPUBlendOperation_Min);
    EXPECT_EQ(ToWgpu(BlendOp::Max), WGPUBlendOperation_Max);
}

TEST(WgpuConvert, LoadStoreSamplerAndAddress) {
    EXPECT_EQ(ToWgpu(LoadOp::Load), WGPULoadOp_Load);
    EXPECT_EQ(ToWgpu(LoadOp::Clear), WGPULoadOp_Clear);
    EXPECT_EQ(ToWgpu(LoadOp::DontCare), WGPULoadOp_Clear); // WebGPU has no "undefined" load for attachments
    EXPECT_EQ(ToWgpu(StoreOp::Store), WGPUStoreOp_Store);
    EXPECT_EQ(ToWgpu(StoreOp::DontCare), WGPUStoreOp_Discard);
    EXPECT_EQ(ToWgpu(FilterMode::Nearest), WGPUFilterMode_Nearest);
    EXPECT_EQ(ToWgpu(FilterMode::Linear), WGPUFilterMode_Linear);
    EXPECT_EQ(ToWgpuMip(FilterMode::Nearest), WGPUMipmapFilterMode_Nearest);
    EXPECT_EQ(ToWgpuMip(FilterMode::Linear), WGPUMipmapFilterMode_Linear);
    EXPECT_EQ(ToWgpu(AddressMode::Repeat), WGPUAddressMode_Repeat);
    EXPECT_EQ(ToWgpu(AddressMode::MirrorRepeat), WGPUAddressMode_MirrorRepeat);
    EXPECT_EQ(ToWgpu(AddressMode::ClampToEdge), WGPUAddressMode_ClampToEdge);
}

TEST(WgpuConvert, FlagsAreTranslatedBitByBit) {
    EXPECT_EQ(ToWgpu(ShaderStage::Vertex | ShaderStage::Fragment), WGPUShaderStage_Vertex | WGPUShaderStage_Fragment);
    EXPECT_EQ(ToWgpu(ShaderStage::Compute), WGPUShaderStage_Compute);
    EXPECT_EQ(ToWgpu(ShaderStage::None), WGPUShaderStage(0));

    EXPECT_EQ(ToWgpu(BufferUsage::Vertex | BufferUsage::CopyDst), WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
    EXPECT_EQ(ToWgpu(BufferUsage::Index), WGPUBufferUsage_Index);
    EXPECT_EQ(ToWgpu(BufferUsage::Uniform | BufferUsage::CopyDst), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    EXPECT_EQ(ToWgpu(BufferUsage::Storage | BufferUsage::CopySrc), WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc);

    EXPECT_EQ(ToWgpu(TextureUsage::Sampled | TextureUsage::CopyDst), WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
    EXPECT_EQ(ToWgpu(TextureUsage::RenderTarget), WGPUTextureUsage_RenderAttachment);
    EXPECT_EQ(ToWgpu(TextureUsage::DepthStencil), WGPUTextureUsage_RenderAttachment); // both are attachments in WebGPU
    EXPECT_EQ(ToWgpu(TextureUsage::Storage), WGPUTextureUsage_StorageBinding);
    EXPECT_EQ(ToWgpu(TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst),
              WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst);

    EXPECT_EQ(ToWgpu(ColorWriteMask::All), WGPUColorWriteMask_All);
    EXPECT_EQ(ToWgpu(ColorWriteMask::R | ColorWriteMask::A), WGPUColorWriteMask_Red | WGPUColorWriteMask_Alpha);
}

TEST(WgpuConvert, Rgba8FamilyIsTheOneGettingACpuMipChain) {
    EXPECT_TRUE(IsRgba8(Format::RGBA8Unorm));
    EXPECT_TRUE(IsRgba8(Format::RGBA8Srgb));
    EXPECT_TRUE(IsRgba8(Format::BGRA8Unorm));
    EXPECT_FALSE(IsRgba8(Format::R8Unorm));
    EXPECT_FALSE(IsRgba8(Format::RGBA16Float));
    EXPECT_FALSE(IsRgba8(Format::Depth32Float));
}
