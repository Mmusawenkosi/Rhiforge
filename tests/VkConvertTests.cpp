// RHI -> Vulkan translation tables, compiled against the REAL Vulkan headers. Constants only: no device, no GPU.
// If a vk:: name below does not exist in your header version this fails to COMPILE (the early warning we want).

#include <gtest/gtest.h>

#include "RHI/vulkan/VkConvert.hpp"

using namespace rhi;
using namespace rhi::Vk;

TEST(VkConvert, TextureFormatsAreNotMixedUp) {
    EXPECT_EQ(ToVk(Format::RGBA8Unorm), vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(ToVk(Format::RGBA8Srgb), vk::Format::eR8G8B8A8Srgb);
    EXPECT_EQ(ToVk(Format::BGRA8Unorm), vk::Format::eB8G8R8A8Unorm);
    EXPECT_EQ(ToVk(Format::BGRA8Srgb), vk::Format::eB8G8R8A8Srgb);
    EXPECT_EQ(ToVk(Format::Depth32Float), vk::Format::eD32Sfloat);
    EXPECT_EQ(ToVk(Format::Depth24Stencil8), vk::Format::eD24UnormS8Uint);
    EXPECT_EQ(ToVk(Format::R8Unorm), vk::Format::eR8Unorm);
    EXPECT_EQ(ToVk(Format::RG8Unorm), vk::Format::eR8G8Unorm);
    EXPECT_EQ(ToVk(Format::RGBA16Float), vk::Format::eR16G16B16A16Sfloat);
    EXPECT_EQ(ToVk(Format::RGBA32Float), vk::Format::eR32G32B32A32Sfloat);
    EXPECT_EQ(ToVk(Format::Undefined), vk::Format::eUndefined);
}

TEST(VkConvert, EveryFormatRoundTrips) {
    for (Format f : {Format::R8Unorm, Format::RG8Unorm, Format::RGBA8Unorm, Format::RGBA8Srgb, Format::BGRA8Unorm, Format::BGRA8Srgb,
                     Format::RGBA16Float, Format::RGBA32Float, Format::Depth32Float, Format::Depth24Stencil8, Format::RGB10A2Unorm}) {
        EXPECT_EQ(FromVk(ToVk(f)), f);
    }
    EXPECT_EQ(FromVk(vk::Format::eUndefined), Format::Undefined);
    EXPECT_EQ(FromVk(vk::Format::eR5G6B5UnormPack16), Format::Undefined); // not nameable: the swapchain refuses it
}

TEST(VkConvert, DepthHelpers) {
    EXPECT_TRUE(IsDepthFormatVk(vk::Format::eD32Sfloat));
    EXPECT_TRUE(IsDepthFormatVk(vk::Format::eD32SfloatS8Uint));
    EXPECT_FALSE(IsDepthFormatVk(vk::Format::eR8G8B8A8Unorm));
    EXPECT_TRUE(HasStencilVk(vk::Format::eD24UnormS8Uint));
    EXPECT_FALSE(HasStencilVk(vk::Format::eD32Sfloat));
}

TEST(VkConvert, VertexAndIndexFormats) {
    EXPECT_EQ(ToVk(VertexFormat::Float32), vk::Format::eR32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x2), vk::Format::eR32G32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x3), vk::Format::eR32G32B32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x4), vk::Format::eR32G32B32A32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::UInt32), vk::Format::eR32Uint);
    EXPECT_EQ(ToVk(VertexFormat::Unorm8x4), vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(ToVk(VertexStep::PerVertex), vk::VertexInputRate::eVertex);
    EXPECT_EQ(ToVk(VertexStep::PerInstance), vk::VertexInputRate::eInstance);
    EXPECT_EQ(ToVk(IndexType::UInt16), vk::IndexType::eUint16);
    EXPECT_EQ(ToVk(IndexType::UInt32), vk::IndexType::eUint32);
}

TEST(VkConvert, PipelineState) {
    EXPECT_EQ(ToVk(PrimitiveTopology::TriangleList), vk::PrimitiveTopology::eTriangleList);
    EXPECT_EQ(ToVk(PrimitiveTopology::TriangleStrip), vk::PrimitiveTopology::eTriangleStrip);
    EXPECT_EQ(ToVk(PrimitiveTopology::LineList), vk::PrimitiveTopology::eLineList);
    EXPECT_EQ(ToVk(PrimitiveTopology::PointList), vk::PrimitiveTopology::ePointList);
    EXPECT_TRUE(ToVk(CullMode::None) == vk::CullModeFlags(vk::CullModeFlagBits::eNone));
    EXPECT_TRUE(ToVk(CullMode::Front) == vk::CullModeFlags(vk::CullModeFlagBits::eFront));
    EXPECT_TRUE(ToVk(CullMode::Back) == vk::CullModeFlags(vk::CullModeFlagBits::eBack));
    // direct: the projection already flips Y for Vulkan
    EXPECT_EQ(ToVk(FrontFace::CCW), vk::FrontFace::eCounterClockwise);
    EXPECT_EQ(ToVk(FrontFace::CW), vk::FrontFace::eClockwise);
}

TEST(VkConvert, CompareBlendAndOps) {
    EXPECT_EQ(ToVk(CompareOp::Less), vk::CompareOp::eLess);
    EXPECT_EQ(ToVk(CompareOp::LessEqual), vk::CompareOp::eLessOrEqual);
    EXPECT_EQ(ToVk(CompareOp::GreaterEqual), vk::CompareOp::eGreaterOrEqual);
    EXPECT_EQ(ToVk(CompareOp::Always), vk::CompareOp::eAlways);
    EXPECT_EQ(ToVk(CompareOp::Never), vk::CompareOp::eNever);
    EXPECT_EQ(ToVk(CompareOp::Equal), vk::CompareOp::eEqual);
    EXPECT_EQ(ToVk(CompareOp::NotEqual), vk::CompareOp::eNotEqual);
    EXPECT_EQ(ToVk(CompareOp::Greater), vk::CompareOp::eGreater);

    EXPECT_EQ(ToVk(BlendFactor::SrcAlpha), vk::BlendFactor::eSrcAlpha);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusSrcAlpha), vk::BlendFactor::eOneMinusSrcAlpha);
    EXPECT_EQ(ToVk(BlendFactor::One), vk::BlendFactor::eOne);
    EXPECT_EQ(ToVk(BlendFactor::Zero), vk::BlendFactor::eZero);
    EXPECT_EQ(ToVk(BlendFactor::SrcColor), vk::BlendFactor::eSrcColor);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusSrcColor), vk::BlendFactor::eOneMinusSrcColor);
    EXPECT_EQ(ToVk(BlendFactor::DstColor), vk::BlendFactor::eDstColor);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusDstColor), vk::BlendFactor::eOneMinusDstColor);
    EXPECT_EQ(ToVk(BlendFactor::DstAlpha), vk::BlendFactor::eDstAlpha);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusDstAlpha), vk::BlendFactor::eOneMinusDstAlpha);
    EXPECT_EQ(ToVk(BlendOp::Add), vk::BlendOp::eAdd);
    EXPECT_EQ(ToVk(BlendOp::Subtract), vk::BlendOp::eSubtract);
    EXPECT_EQ(ToVk(BlendOp::ReverseSubtract), vk::BlendOp::eReverseSubtract);
    EXPECT_EQ(ToVk(BlendOp::Min), vk::BlendOp::eMin);
    EXPECT_EQ(ToVk(BlendOp::Max), vk::BlendOp::eMax);
}

TEST(VkConvert, StencilOpsAndFaceState) {
    EXPECT_EQ(ToVk(StencilOp::Keep), vk::StencilOp::eKeep);
    EXPECT_EQ(ToVk(StencilOp::Zero), vk::StencilOp::eZero);
    EXPECT_EQ(ToVk(StencilOp::Replace), vk::StencilOp::eReplace);
    EXPECT_EQ(ToVk(StencilOp::IncrementClamp), vk::StencilOp::eIncrementAndClamp);
    EXPECT_EQ(ToVk(StencilOp::DecrementClamp), vk::StencilOp::eDecrementAndClamp);
    EXPECT_EQ(ToVk(StencilOp::Invert), vk::StencilOp::eInvert);
    EXPECT_EQ(ToVk(StencilOp::IncrementWrap), vk::StencilOp::eIncrementAndWrap);
    EXPECT_EQ(ToVk(StencilOp::DecrementWrap), vk::StencilOp::eDecrementAndWrap);

    StencilFaceState face; // default: Always / Keep / Keep / Keep
    const vk::StencilOpState state = ToVk(face, 0xFFu, 0xF0u, 6u);
    EXPECT_EQ(state.compareOp, vk::CompareOp::eAlways);
    EXPECT_EQ(state.failOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.depthFailOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.passOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.compareMask, 0xFFu);
    EXPECT_EQ(state.writeMask, 0xF0u);
    EXPECT_EQ(state.reference, 6u);
}

TEST(VkConvert, LoadStoreSamplerAndAddress) {
    EXPECT_EQ(ToVk(LoadOp::Load), vk::AttachmentLoadOp::eLoad);
    EXPECT_EQ(ToVk(LoadOp::Clear), vk::AttachmentLoadOp::eClear);
    EXPECT_EQ(ToVk(LoadOp::DontCare), vk::AttachmentLoadOp::eDontCare);
    EXPECT_EQ(ToVk(StoreOp::Store), vk::AttachmentStoreOp::eStore);
    EXPECT_EQ(ToVk(StoreOp::DontCare), vk::AttachmentStoreOp::eDontCare);
    EXPECT_EQ(ToVk(FilterMode::Nearest), vk::Filter::eNearest);
    EXPECT_EQ(ToVk(FilterMode::Linear), vk::Filter::eLinear);
    EXPECT_EQ(ToVkMip(FilterMode::Nearest), vk::SamplerMipmapMode::eNearest);
    EXPECT_EQ(ToVkMip(FilterMode::Linear), vk::SamplerMipmapMode::eLinear);
    EXPECT_EQ(ToVk(AddressMode::Repeat), vk::SamplerAddressMode::eRepeat);
    EXPECT_EQ(ToVk(AddressMode::MirrorRepeat), vk::SamplerAddressMode::eMirroredRepeat);
    EXPECT_EQ(ToVk(AddressMode::ClampToEdge), vk::SamplerAddressMode::eClampToEdge);
}

TEST(VkConvert, FlagsAreTranslatedBitByBit) {
    EXPECT_TRUE(ToVk(ShaderStage::Vertex | ShaderStage::Fragment) == (vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment));
    EXPECT_TRUE(ToVk(ShaderStage::Compute) == vk::ShaderStageFlags(vk::ShaderStageFlagBits::eCompute));

    EXPECT_TRUE(ToVk(BufferUsage::Vertex | BufferUsage::CopyDst) == (vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eTransferDst));
    EXPECT_TRUE(ToVk(BufferUsage::Index) == vk::BufferUsageFlags(vk::BufferUsageFlagBits::eIndexBuffer));
    EXPECT_TRUE(ToVk(BufferUsage::Uniform) == vk::BufferUsageFlags(vk::BufferUsageFlagBits::eUniformBuffer));
    EXPECT_TRUE(ToVk(BufferUsage::Storage | BufferUsage::CopySrc) == (vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferSrc));

    EXPECT_TRUE(ToVk(TextureUsage::Sampled | TextureUsage::CopyDst) == (vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst));
    EXPECT_TRUE(ToVk(TextureUsage::RenderTarget) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eColorAttachment));
    EXPECT_TRUE(ToVk(TextureUsage::DepthStencil) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eDepthStencilAttachment));
    EXPECT_TRUE(ToVk(TextureUsage::Storage) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eStorage));
    EXPECT_TRUE(ToVk(TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst) ==
                (vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst));

    EXPECT_TRUE(ToVk(ColorWriteMask::All) == (vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA));
    EXPECT_TRUE(ToVk(ColorWriteMask::R | ColorWriteMask::A) == (vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eA));
}

TEST(VkConvert, DescriptorTypesAndSamples) {
    EXPECT_EQ(ToVk(BindingType::UniformBuffer, false), vk::DescriptorType::eUniformBuffer);
    EXPECT_EQ(ToVk(BindingType::UniformBuffer, true), vk::DescriptorType::eUniformBufferDynamic);
    EXPECT_EQ(ToVk(BindingType::StorageBuffer, false), vk::DescriptorType::eStorageBuffer);
    EXPECT_EQ(ToVk(BindingType::StorageBuffer, true), vk::DescriptorType::eStorageBufferDynamic);
    EXPECT_EQ(ToVk(BindingType::SampledTexture, false), vk::DescriptorType::eSampledImage);   // separate image + sampler, like WGSL
    EXPECT_EQ(ToVk(BindingType::Sampler, false), vk::DescriptorType::eSampler);
    EXPECT_EQ(ToVkSamples(1), vk::SampleCountFlagBits::e1);
    EXPECT_EQ(ToVkSamples(2), vk::SampleCountFlagBits::e2);
    EXPECT_EQ(ToVkSamples(4), vk::SampleCountFlagBits::e4);
    EXPECT_EQ(ToVkSamples(8), vk::SampleCountFlagBits::e8);
}

TEST(VkConvert, BarrierValuesReachTheRightVulkanFlags) {
    EXPECT_EQ(ToVk(Layout::Undefined), vk::ImageLayout::eUndefined);
    EXPECT_EQ(ToVk(Layout::TransferSrc), vk::ImageLayout::eTransferSrcOptimal);
    EXPECT_EQ(ToVk(Layout::TransferDst), vk::ImageLayout::eTransferDstOptimal);
    EXPECT_EQ(ToVk(Layout::ShaderReadOnly), vk::ImageLayout::eShaderReadOnlyOptimal);
    EXPECT_EQ(ToVk(Layout::ColorAttachment), vk::ImageLayout::eColorAttachmentOptimal);
    EXPECT_EQ(ToVk(Layout::DepthStencilAttachment), vk::ImageLayout::eDepthStencilAttachmentOptimal);
    EXPECT_EQ(ToVk(Layout::PresentSrc), vk::ImageLayout::ePresentSrcKHR);

    EXPECT_TRUE(ToVk(Stage::ColorOutput) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eColorAttachmentOutput));
    EXPECT_TRUE(ToVk(Stage::FragmentTests) == (vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests));
    EXPECT_TRUE(ToVk(Stage::BottomOfPipe) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eBottomOfPipe));
    EXPECT_TRUE(ToVk(Stage::TopOfPipe) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eTopOfPipe));
    EXPECT_TRUE(ToVk(Stage::Transfer) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eAllTransfer));
    EXPECT_TRUE(ToVk(Stage::FragmentShader) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eFragmentShader));
    EXPECT_TRUE(ToVk(Stage::None) == vk::PipelineStageFlags2{});

    EXPECT_TRUE(ToVk(Access::ColorRead | Access::ColorWrite) == (vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite));
    EXPECT_TRUE(ToVk(Access::DepthRead | Access::DepthWrite) == (vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite));
    EXPECT_TRUE(ToVk(Access::TransferRead) == vk::AccessFlags2(vk::AccessFlagBits2::eTransferRead));
    EXPECT_TRUE(ToVk(Access::TransferWrite) == vk::AccessFlags2(vk::AccessFlagBits2::eTransferWrite));
    EXPECT_TRUE(ToVk(Access::ShaderRead) == vk::AccessFlags2(vk::AccessFlagBits2::eShaderRead));
    EXPECT_TRUE(ToVk(Access::None) == vk::AccessFlags2{});
}
