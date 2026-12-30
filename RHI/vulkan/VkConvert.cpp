// SPDX-License-Identifier: Apache-2.0
#include "RHI/vulkan/VkConvert.hpp"

namespace rhi::Vk {
    vk::Format ToVk(Format f) {
        switch (f) {
            case Format::R8Unorm: return vk::Format::eR8Unorm;
            case Format::RG8Unorm: return vk::Format::eR8G8Unorm;
            case Format::RGBA8Unorm: return vk::Format::eR8G8B8A8Unorm;
            case Format::RGBA8Srgb: return vk::Format::eR8G8B8A8Srgb;
            case Format::BGRA8Unorm: return vk::Format::eB8G8R8A8Unorm;
            case Format::BGRA8Srgb: return vk::Format::eB8G8R8A8Srgb;
            case Format::RGBA16Float: return vk::Format::eR16G16B16A16Sfloat;
            case Format::RG16Float: return vk::Format::eR16G16Sfloat;
            case Format::R11G11B10Float: return vk::Format::eB10G11R11UfloatPack32; // same 10/11/11 packing, reversed name
            case Format::RGB10A2Unorm: return vk::Format::eA2B10G10R10UnormPack32;  // R in the low bits, like DXGI R10G10B10A2
            case Format::RGBA32Float: return vk::Format::eR32G32B32A32Sfloat;
            case Format::Depth32Float: return vk::Format::eD32Sfloat;
            case Format::Depth24Stencil8: return vk::Format::eD24UnormS8Uint;
            case Format::BC1RGBAUnorm: return vk::Format::eBc1RgbaUnormBlock;
            case Format::BC3RGBAUnorm: return vk::Format::eBc3UnormBlock;
            case Format::BC5RGUnorm: return vk::Format::eBc5UnormBlock;
            case Format::BC7RGBAUnorm: return vk::Format::eBc7UnormBlock;
            case Format::ASTC4x4Unorm: return vk::Format::eAstc4x4UnormBlock;
            case Format::Undefined: break;
        }
        return vk::Format::eUndefined;
    }

    Format FromVk(vk::Format f) {
        switch (f) {
            case vk::Format::eR8Unorm: return Format::R8Unorm;
            case vk::Format::eR8G8Unorm: return Format::RG8Unorm;
            case vk::Format::eR8G8B8A8Unorm: return Format::RGBA8Unorm;
            case vk::Format::eR8G8B8A8Srgb: return Format::RGBA8Srgb;
            case vk::Format::eB8G8R8A8Unorm: return Format::BGRA8Unorm;
            case vk::Format::eB8G8R8A8Srgb: return Format::BGRA8Srgb;
            case vk::Format::eR16G16B16A16Sfloat: return Format::RGBA16Float;
            case vk::Format::eR16G16Sfloat: return Format::RG16Float;
            case vk::Format::eB10G11R11UfloatPack32: return Format::R11G11B10Float;
            case vk::Format::eA2B10G10R10UnormPack32: return Format::RGB10A2Unorm;
            case vk::Format::eR32G32B32A32Sfloat: return Format::RGBA32Float;
            case vk::Format::eD32Sfloat: return Format::Depth32Float;
            case vk::Format::eD24UnormS8Uint: return Format::Depth24Stencil8;
            case vk::Format::eBc1RgbaUnormBlock: return Format::BC1RGBAUnorm;
            case vk::Format::eBc3UnormBlock: return Format::BC3RGBAUnorm;
            case vk::Format::eBc5UnormBlock: return Format::BC5RGUnorm;
            case vk::Format::eBc7UnormBlock: return Format::BC7RGBAUnorm;
            case vk::Format::eAstc4x4UnormBlock: return Format::ASTC4x4Unorm;
            default: return Format::Undefined;
        }
    }

    vk::Format ToVk(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: return vk::Format::eR32Sfloat;
            case VertexFormat::Float32x2: return vk::Format::eR32G32Sfloat;
            case VertexFormat::Float32x3: return vk::Format::eR32G32B32Sfloat;
            case VertexFormat::Float32x4: return vk::Format::eR32G32B32A32Sfloat;
            case VertexFormat::UInt32: return vk::Format::eR32Uint;
            case VertexFormat::Unorm8x4: return vk::Format::eR8G8B8A8Unorm;
        }
        return vk::Format::eR32G32B32Sfloat;
    }

    vk::VertexInputRate ToVk(VertexStep s) { return s == VertexStep::PerInstance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex; }
    vk::IndexType ToVk(IndexType t) { return t == IndexType::UInt16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32; }

    vk::PrimitiveTopology ToVk(PrimitiveTopology t) {
        switch (t) {
            case PrimitiveTopology::TriangleList: return vk::PrimitiveTopology::eTriangleList;
            case PrimitiveTopology::TriangleStrip: return vk::PrimitiveTopology::eTriangleStrip;
            case PrimitiveTopology::LineList: return vk::PrimitiveTopology::eLineList;
            case PrimitiveTopology::PointList: return vk::PrimitiveTopology::ePointList;
        }
        return vk::PrimitiveTopology::eTriangleList;
    }

    vk::CullModeFlags ToVk(CullMode c) {
        switch (c) {
            case CullMode::None: return vk::CullModeFlagBits::eNone;
            case CullMode::Front: return vk::CullModeFlagBits::eFront;
            case CullMode::Back: return vk::CullModeFlagBits::eBack;
        }
        return vk::CullModeFlagBits::eNone;
    }

    vk::FrontFace ToVk(FrontFace f) { return f == FrontFace::CW ? vk::FrontFace::eClockwise : vk::FrontFace::eCounterClockwise; }

    vk::CompareOp ToVk(CompareOp op) {
        switch (op) {
            case CompareOp::Never: return vk::CompareOp::eNever;
            case CompareOp::Less: return vk::CompareOp::eLess;
            case CompareOp::Equal: return vk::CompareOp::eEqual;
            case CompareOp::LessEqual: return vk::CompareOp::eLessOrEqual;
            case CompareOp::Greater: return vk::CompareOp::eGreater;
            case CompareOp::NotEqual: return vk::CompareOp::eNotEqual;
            case CompareOp::GreaterEqual: return vk::CompareOp::eGreaterOrEqual;
            case CompareOp::Always: return vk::CompareOp::eAlways;
        }
        return vk::CompareOp::eAlways;
    }

    vk::StencilOp ToVk(StencilOp op) {
        switch (op) {
            case StencilOp::Keep: return vk::StencilOp::eKeep;
            case StencilOp::Zero: return vk::StencilOp::eZero;
            case StencilOp::Replace: return vk::StencilOp::eReplace;
            case StencilOp::IncrementClamp: return vk::StencilOp::eIncrementAndClamp;
            case StencilOp::DecrementClamp: return vk::StencilOp::eDecrementAndClamp;
            case StencilOp::Invert: return vk::StencilOp::eInvert;
            case StencilOp::IncrementWrap: return vk::StencilOp::eIncrementAndWrap;
            case StencilOp::DecrementWrap: return vk::StencilOp::eDecrementAndWrap;
        }
        return vk::StencilOp::eKeep;
    }

    vk::StencilOpState ToVk(const StencilFaceState& face, uint32_t readMask, uint32_t writeMask, uint32_t reference) {
        vk::StencilOpState out;
        out.failOp = ToVk(face.failOp);
        out.passOp = ToVk(face.passOp);
        out.depthFailOp = ToVk(face.depthFailOp);
        out.compareOp = ToVk(face.compare);
        out.compareMask = readMask;
        out.writeMask = writeMask;
        out.reference = reference;
        return out;
    }

    vk::BlendFactor ToVk(BlendFactor f) {
        switch (f) {
            case BlendFactor::Zero: return vk::BlendFactor::eZero;
            case BlendFactor::One: return vk::BlendFactor::eOne;
            case BlendFactor::SrcColor: return vk::BlendFactor::eSrcColor;
            case BlendFactor::OneMinusSrcColor: return vk::BlendFactor::eOneMinusSrcColor;
            case BlendFactor::SrcAlpha: return vk::BlendFactor::eSrcAlpha;
            case BlendFactor::OneMinusSrcAlpha: return vk::BlendFactor::eOneMinusSrcAlpha;
            case BlendFactor::DstColor: return vk::BlendFactor::eDstColor;
            case BlendFactor::OneMinusDstColor: return vk::BlendFactor::eOneMinusDstColor;
            case BlendFactor::DstAlpha: return vk::BlendFactor::eDstAlpha;
            case BlendFactor::OneMinusDstAlpha: return vk::BlendFactor::eOneMinusDstAlpha;
        }
        return vk::BlendFactor::eOne;
    }

    vk::BlendOp ToVk(BlendOp op) {
        switch (op) {
            case BlendOp::Add: return vk::BlendOp::eAdd;
            case BlendOp::Subtract: return vk::BlendOp::eSubtract;
            case BlendOp::ReverseSubtract: return vk::BlendOp::eReverseSubtract;
            case BlendOp::Min: return vk::BlendOp::eMin;
            case BlendOp::Max: return vk::BlendOp::eMax;
        }
        return vk::BlendOp::eAdd;
    }

    vk::AttachmentLoadOp ToVk(LoadOp op) {
        switch (op) {
            case LoadOp::Load: return vk::AttachmentLoadOp::eLoad;
            case LoadOp::Clear: return vk::AttachmentLoadOp::eClear;
            case LoadOp::DontCare: return vk::AttachmentLoadOp::eDontCare;
        }
        return vk::AttachmentLoadOp::eClear;
    }

    vk::AttachmentStoreOp ToVk(StoreOp op) { return op == StoreOp::DontCare ? vk::AttachmentStoreOp::eDontCare : vk::AttachmentStoreOp::eStore; }
    vk::Filter ToVk(FilterMode f) { return f == FilterMode::Nearest ? vk::Filter::eNearest : vk::Filter::eLinear; }
    vk::SamplerMipmapMode ToVkMip(FilterMode f) { return f == FilterMode::Nearest ? vk::SamplerMipmapMode::eNearest : vk::SamplerMipmapMode::eLinear; }

    vk::SamplerAddressMode ToVk(AddressMode m) {
        switch (m) {
            case AddressMode::Repeat: return vk::SamplerAddressMode::eRepeat;
            case AddressMode::MirrorRepeat: return vk::SamplerAddressMode::eMirroredRepeat;
            case AddressMode::ClampToEdge: return vk::SamplerAddressMode::eClampToEdge;
        }
        return vk::SamplerAddressMode::eRepeat;
    }

    vk::ShaderStageFlags ToVk(ShaderStage s) {
        vk::ShaderStageFlags out{};
        if (HasFlag(s, ShaderStage::Vertex)) out |= vk::ShaderStageFlagBits::eVertex;
        if (HasFlag(s, ShaderStage::Fragment)) out |= vk::ShaderStageFlagBits::eFragment;
        if (HasFlag(s, ShaderStage::Compute)) out |= vk::ShaderStageFlagBits::eCompute;
        return out;
    }

    vk::ColorComponentFlags ToVk(ColorWriteMask m) {
        vk::ColorComponentFlags out{};
        if (HasFlag(m, ColorWriteMask::R)) out |= vk::ColorComponentFlagBits::eR;
        if (HasFlag(m, ColorWriteMask::G)) out |= vk::ColorComponentFlagBits::eG;
        if (HasFlag(m, ColorWriteMask::B)) out |= vk::ColorComponentFlagBits::eB;
        if (HasFlag(m, ColorWriteMask::A)) out |= vk::ColorComponentFlagBits::eA;
        return out;
    }

    vk::BufferUsageFlags ToVk(BufferUsage u) {
        vk::BufferUsageFlags out{};
        if (HasFlag(u, BufferUsage::Vertex)) out |= vk::BufferUsageFlagBits::eVertexBuffer;
        if (HasFlag(u, BufferUsage::Index)) out |= vk::BufferUsageFlagBits::eIndexBuffer;
        if (HasFlag(u, BufferUsage::Uniform)) out |= vk::BufferUsageFlagBits::eUniformBuffer;
        if (HasFlag(u, BufferUsage::Storage)) out |= vk::BufferUsageFlagBits::eStorageBuffer;
        if (HasFlag(u, BufferUsage::CopySrc)) out |= vk::BufferUsageFlagBits::eTransferSrc;
        if (HasFlag(u, BufferUsage::CopyDst)) out |= vk::BufferUsageFlagBits::eTransferDst;
        if (HasFlag(u, BufferUsage::Indirect)) out |= vk::BufferUsageFlagBits::eIndirectBuffer;
        // RHI-V2 (optional path): the address-query road (Caps::bufferDeviceAddress). The usage bit
        // must ride the buffer from creation, or vkGetBufferDeviceAddress refuses it later.
        if (HasFlag(u, BufferUsage::ShaderDeviceAddress)) out |= vk::BufferUsageFlagBits::eShaderDeviceAddress;
        return out;
    }

    vk::ImageUsageFlags ToVk(TextureUsage u) {
        vk::ImageUsageFlags out{};
        if (HasFlag(u, TextureUsage::Sampled)) out |= vk::ImageUsageFlagBits::eSampled;
        if (HasFlag(u, TextureUsage::RenderTarget)) out |= vk::ImageUsageFlagBits::eColorAttachment;
        if (HasFlag(u, TextureUsage::DepthStencil)) out |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
        if (HasFlag(u, TextureUsage::Storage)) out |= vk::ImageUsageFlagBits::eStorage;
        if (HasFlag(u, TextureUsage::CopySrc)) out |= vk::ImageUsageFlagBits::eTransferSrc;
        if (HasFlag(u, TextureUsage::CopyDst)) out |= vk::ImageUsageFlagBits::eTransferDst;
        return out;
    }

    vk::DescriptorType ToVk(BindingType t, bool dynamicOffset) {
        switch (t) {
            case BindingType::UniformBuffer: return dynamicOffset ? vk::DescriptorType::eUniformBufferDynamic : vk::DescriptorType::eUniformBuffer;
            case BindingType::StorageBuffer: return dynamicOffset ? vk::DescriptorType::eStorageBufferDynamic : vk::DescriptorType::eStorageBuffer;
            case BindingType::SampledTexture: return vk::DescriptorType::eSampledImage;
            case BindingType::Sampler: return vk::DescriptorType::eSampler;
            case BindingType::StorageTexture: return vk::DescriptorType::eStorageImage; // refused earlier: caps.storageTextures is false
        }
        return vk::DescriptorType::eUniformBuffer;
    }

    vk::SampleCountFlagBits ToVkSamples(uint32_t samples) {
        switch (samples) {
            case 2: return vk::SampleCountFlagBits::e2;
            case 4: return vk::SampleCountFlagBits::e4;
            case 8: return vk::SampleCountFlagBits::e8;
            default: return vk::SampleCountFlagBits::e1;
        }
    }

    vk::ImageLayout ToVk(Layout l) {
        switch (l) {
            case Layout::Undefined: return vk::ImageLayout::eUndefined;
            case Layout::TransferSrc: return vk::ImageLayout::eTransferSrcOptimal;
            case Layout::TransferDst: return vk::ImageLayout::eTransferDstOptimal;
            case Layout::ShaderReadOnly: return vk::ImageLayout::eShaderReadOnlyOptimal;
            case Layout::ColorAttachment: return vk::ImageLayout::eColorAttachmentOptimal;
            case Layout::DepthStencilAttachment: return vk::ImageLayout::eDepthStencilAttachmentOptimal;
            case Layout::PresentSrc: return vk::ImageLayout::ePresentSrcKHR;
            // Phase 0: the read-only depth and storage-image layouts the new Usage states need
            case Layout::DepthStencilReadOnly: return vk::ImageLayout::eDepthStencilReadOnlyOptimal;
            case Layout::General: return vk::ImageLayout::eGeneral;
        }
        return vk::ImageLayout::eUndefined;
    }

    vk::PipelineStageFlags2 ToVk(Stage s) {
        vk::PipelineStageFlags2 out{};
        if (HasFlag(s, Stage::TopOfPipe)) out |= vk::PipelineStageFlagBits2::eTopOfPipe;
        if (HasFlag(s, Stage::Transfer)) out |= vk::PipelineStageFlagBits2::eAllTransfer;
        if (HasFlag(s, Stage::FragmentShader)) out |= vk::PipelineStageFlagBits2::eFragmentShader;
        if (HasFlag(s, Stage::ComputeShader)) out |= vk::PipelineStageFlagBits2::eComputeShader;
        if (HasFlag(s, Stage::ColorOutput)) out |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        if (HasFlag(s, Stage::FragmentTests)) out |= vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests;
        if (HasFlag(s, Stage::BottomOfPipe)) out |= vk::PipelineStageFlagBits2::eBottomOfPipe;
        // Phase 0: vertex/indirect/host scopes for real buffer barriers and vertex-stage image reads
        if (HasFlag(s, Stage::DrawIndirect)) out |= vk::PipelineStageFlagBits2::eDrawIndirect;
        if (HasFlag(s, Stage::VertexInput)) out |= vk::PipelineStageFlagBits2::eVertexInput;
        if (HasFlag(s, Stage::VertexShader)) out |= vk::PipelineStageFlagBits2::eVertexShader;
        if (HasFlag(s, Stage::Host)) out |= vk::PipelineStageFlagBits2::eHost;
        if (HasFlag(s, Stage::AllCommands)) out |= vk::PipelineStageFlagBits2::eAllCommands;
        return out;
    }

    vk::AccessFlags2 ToVk(Access a) {
        vk::AccessFlags2 out{};
        if (HasFlag(a, Access::TransferRead)) out |= vk::AccessFlagBits2::eTransferRead;
        if (HasFlag(a, Access::TransferWrite)) out |= vk::AccessFlagBits2::eTransferWrite;
        if (HasFlag(a, Access::ShaderRead)) out |= vk::AccessFlagBits2::eShaderRead;
        if (HasFlag(a, Access::ShaderWrite)) out |= vk::AccessFlagBits2::eShaderWrite;
        if (HasFlag(a, Access::ColorRead)) out |= vk::AccessFlagBits2::eColorAttachmentRead;
        if (HasFlag(a, Access::ColorWrite)) out |= vk::AccessFlagBits2::eColorAttachmentWrite;
        if (HasFlag(a, Access::DepthRead)) out |= vk::AccessFlagBits2::eDepthStencilAttachmentRead;
        if (HasFlag(a, Access::DepthWrite)) out |= vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        if (HasFlag(a, Access::IndirectCommandRead)) out |= vk::AccessFlagBits2::eIndirectCommandRead;
        // Phase 0: the buffer-side access scopes (vertex/index fetch, UBO reads, host memory)
        if (HasFlag(a, Access::VertexAttributeRead)) out |= vk::AccessFlagBits2::eVertexAttributeRead;
        if (HasFlag(a, Access::IndexRead)) out |= vk::AccessFlagBits2::eIndexRead;
        if (HasFlag(a, Access::UniformRead)) out |= vk::AccessFlagBits2::eUniformRead;
        if (HasFlag(a, Access::MemoryRead)) out |= vk::AccessFlagBits2::eMemoryRead;
        if (HasFlag(a, Access::MemoryWrite)) out |= vk::AccessFlagBits2::eMemoryWrite;
        return out;
    }
}
