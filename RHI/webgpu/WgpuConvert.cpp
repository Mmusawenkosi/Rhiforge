// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgpu/WgpuConvert.hpp"

namespace rhi::Wgpu {
    WGPUTextureFormat ToWgpu(Format f) {
        switch (f) {
            case Format::R8Unorm: return WGPUTextureFormat_R8Unorm;
            case Format::RG8Unorm: return WGPUTextureFormat_RG8Unorm;
            case Format::RGBA8Unorm: return WGPUTextureFormat_RGBA8Unorm;
            case Format::RGBA8Srgb: return WGPUTextureFormat_RGBA8Unorm; // sampled AS-IS: the canvas is Unorm and nothing encodes on output — an UnormSrgb view decoded on sample without re-encoding, darkening the frame
            case Format::BGRA8Unorm: return WGPUTextureFormat_BGRA8Unorm;
            case Format::BGRA8Srgb: return WGPUTextureFormat_BGRA8Unorm; // sampled AS-IS (see RGBA8Srgb)
            case Format::RGBA16Float: return WGPUTextureFormat_RGBA16Float;
            case Format::RG16Float: return WGPUTextureFormat_RG16Float;
            case Format::R11G11B10Float: return kFormatR11G11B10Ufloat; // 10/11/11 packed float, unsigned (flavor-aliased)
            case Format::RGB10A2Unorm: return WGPUTextureFormat_RGB10A2Unorm;
            case Format::RGBA32Float: return WGPUTextureFormat_RGBA32Float;
            case Format::Depth32Float: return WGPUTextureFormat_Depth32Float;
            case Format::Depth24Stencil8: return WGPUTextureFormat_Depth24PlusStencil8;
            case Format::BC1RGBAUnorm: return kFormatBC1RGBA;
            case Format::BC3RGBAUnorm: return kFormatBC3RGBA;
            case Format::BC5RGUnorm: return kFormatBC5RG;
            case Format::BC7RGBAUnorm: return kFormatBC7RGBA;
            case Format::ASTC4x4Unorm: return kFormatASTC4x4RGBA;
            case Format::Undefined: break;
        }
        return WGPUTextureFormat_Undefined;
    }

    Format FromWgpu(WGPUTextureFormat f) {
        switch (f) {
            case WGPUTextureFormat_R8Unorm: return Format::R8Unorm;
            case WGPUTextureFormat_RG8Unorm: return Format::RG8Unorm;
            case WGPUTextureFormat_RGBA8Unorm: return Format::RGBA8Unorm;
            case WGPUTextureFormat_RGBA8UnormSrgb: return Format::RGBA8Srgb;
            case WGPUTextureFormat_BGRA8Unorm: return Format::BGRA8Unorm;
            case WGPUTextureFormat_BGRA8UnormSrgb: return Format::BGRA8Srgb;
            case WGPUTextureFormat_RGBA16Float: return Format::RGBA16Float;
            case WGPUTextureFormat_RG16Float: return Format::RG16Float;
            case kFormatR11G11B10Ufloat: return Format::R11G11B10Float;
            case WGPUTextureFormat_RGB10A2Unorm: return Format::RGB10A2Unorm;
            case WGPUTextureFormat_RGBA32Float: return Format::RGBA32Float;
            case WGPUTextureFormat_Depth32Float: return Format::Depth32Float;
            case WGPUTextureFormat_Depth24PlusStencil8: return Format::Depth24Stencil8;
            case kFormatBC1RGBA: return Format::BC1RGBAUnorm;
            case kFormatBC3RGBA: return Format::BC3RGBAUnorm;
            case kFormatBC5RG: return Format::BC5RGUnorm;
            case kFormatBC7RGBA: return Format::BC7RGBAUnorm;
            case kFormatASTC4x4RGBA: return Format::ASTC4x4Unorm;
            default: return Format::Undefined;
        }
    }

    WGPUVertexFormat ToWgpu(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: return WGPUVertexFormat_Float32;
            case VertexFormat::Float32x2: return WGPUVertexFormat_Float32x2;
            case VertexFormat::Float32x3: return WGPUVertexFormat_Float32x3;
            case VertexFormat::Float32x4: return WGPUVertexFormat_Float32x4;
            case VertexFormat::UInt32: return WGPUVertexFormat_Uint32;
            case VertexFormat::Unorm8x4: return WGPUVertexFormat_Unorm8x4;
        }
        return WGPUVertexFormat_Float32x3;
    }

    WGPUVertexStepMode ToWgpu(VertexStep s) { return s == VertexStep::PerInstance ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex; }
    WGPUIndexFormat ToWgpu(IndexType t) { return t == IndexType::UInt16 ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32; }

    WGPUPrimitiveTopology ToWgpu(PrimitiveTopology t) {
        switch (t) {
            case PrimitiveTopology::TriangleList: return WGPUPrimitiveTopology_TriangleList;
            case PrimitiveTopology::TriangleStrip: return WGPUPrimitiveTopology_TriangleStrip;
            case PrimitiveTopology::LineList: return WGPUPrimitiveTopology_LineList;
            case PrimitiveTopology::PointList: return WGPUPrimitiveTopology_PointList;
        }
        return WGPUPrimitiveTopology_TriangleList;
    }

    WGPUCullMode ToWgpu(CullMode c) {
        switch (c) {
            case CullMode::None: return WGPUCullMode_None;
            case CullMode::Front: return WGPUCullMode_Front;
            case CullMode::Back: return WGPUCullMode_Back;
        }
        return WGPUCullMode_None;
    }

    WGPUFrontFace ToWgpu(FrontFace f) { return f == FrontFace::CW ? WGPUFrontFace_CW : WGPUFrontFace_CCW; }

    WGPUCompareFunction ToWgpu(CompareOp op) {
        switch (op) {
            case CompareOp::Never: return WGPUCompareFunction_Never;
            case CompareOp::Less: return WGPUCompareFunction_Less;
            case CompareOp::Equal: return WGPUCompareFunction_Equal;
            case CompareOp::LessEqual: return WGPUCompareFunction_LessEqual;
            case CompareOp::Greater: return WGPUCompareFunction_Greater;
            case CompareOp::NotEqual: return WGPUCompareFunction_NotEqual;
            case CompareOp::GreaterEqual: return WGPUCompareFunction_GreaterEqual;
            case CompareOp::Always: return WGPUCompareFunction_Always;
        }
        return WGPUCompareFunction_Always;
    }

    StencilOpNative ToWgpu(StencilOp op) {
        switch (op) {
            case StencilOp::Keep: return kStencilKeep;
            case StencilOp::Zero: return kStencilZero;
            case StencilOp::Replace: return kStencilReplace;
            case StencilOp::IncrementClamp: return kStencilIncrementClamp;
            case StencilOp::DecrementClamp: return kStencilDecrementClamp;
            case StencilOp::Invert: return kStencilInvert;
            case StencilOp::IncrementWrap: return kStencilIncrementWrap;
            case StencilOp::DecrementWrap: return kStencilDecrementWrap;
        }
        return kStencilKeep;
    }

    WGPUStencilFaceState ToWgpu(const StencilFaceState& face) {
        WGPUStencilFaceState out = {};
        out.compare = ToWgpu(face.compare);
        out.failOp = ToWgpu(face.failOp);
        out.depthFailOp = ToWgpu(face.depthFailOp);
        out.passOp = ToWgpu(face.passOp);
        return out;
    }

    WGPUBlendFactor ToWgpu(BlendFactor f) {
        switch (f) {
            case BlendFactor::Zero: return WGPUBlendFactor_Zero;
            case BlendFactor::One: return WGPUBlendFactor_One;
            case BlendFactor::SrcColor: return WGPUBlendFactor_Src;
            case BlendFactor::OneMinusSrcColor: return WGPUBlendFactor_OneMinusSrc;
            case BlendFactor::SrcAlpha: return WGPUBlendFactor_SrcAlpha;
            case BlendFactor::OneMinusSrcAlpha: return WGPUBlendFactor_OneMinusSrcAlpha;
            case BlendFactor::DstColor: return WGPUBlendFactor_Dst;
            case BlendFactor::OneMinusDstColor: return WGPUBlendFactor_OneMinusDst;
            case BlendFactor::DstAlpha: return WGPUBlendFactor_DstAlpha;
            case BlendFactor::OneMinusDstAlpha: return WGPUBlendFactor_OneMinusDstAlpha;
        }
        return WGPUBlendFactor_One;
    }

    WGPUBlendOperation ToWgpu(BlendOp op) {
        switch (op) {
            case BlendOp::Add: return WGPUBlendOperation_Add;
            case BlendOp::Subtract: return WGPUBlendOperation_Subtract;
            case BlendOp::ReverseSubtract: return WGPUBlendOperation_ReverseSubtract;
            case BlendOp::Min: return WGPUBlendOperation_Min;
            case BlendOp::Max: return WGPUBlendOperation_Max;
        }
        return WGPUBlendOperation_Add;
    }

    WGPULoadOp ToWgpu(LoadOp op) { return op == LoadOp::Load ? WGPULoadOp_Load : WGPULoadOp_Clear; }
    WGPUStoreOp ToWgpu(StoreOp op) { return op == StoreOp::DontCare ? WGPUStoreOp_Discard : WGPUStoreOp_Store; }
    WGPUFilterMode ToWgpu(FilterMode f) { return f == FilterMode::Nearest ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear; }
    WGPUMipmapFilterMode ToWgpuMip(FilterMode f) { return f == FilterMode::Nearest ? WGPUMipmapFilterMode_Nearest : WGPUMipmapFilterMode_Linear; }

    WGPUAddressMode ToWgpu(AddressMode m) {
        switch (m) {
            case AddressMode::Repeat: return WGPUAddressMode_Repeat;
            case AddressMode::MirrorRepeat: return WGPUAddressMode_MirrorRepeat;
            case AddressMode::ClampToEdge: return WGPUAddressMode_ClampToEdge;
        }
        return WGPUAddressMode_Repeat;
    }

    WGPUShaderStage ToWgpu(ShaderStage s) {
        WGPUShaderStage out = 0;
        if (HasFlag(s, ShaderStage::Vertex)) out |= WGPUShaderStage_Vertex;
        if (HasFlag(s, ShaderStage::Fragment)) out |= WGPUShaderStage_Fragment;
        if (HasFlag(s, ShaderStage::Compute)) out |= WGPUShaderStage_Compute;
        return out;
    }

    WGPUColorWriteMask ToWgpu(ColorWriteMask m) {
        WGPUColorWriteMask out = 0;
        if (HasFlag(m, ColorWriteMask::R)) out |= WGPUColorWriteMask_Red;
        if (HasFlag(m, ColorWriteMask::G)) out |= WGPUColorWriteMask_Green;
        if (HasFlag(m, ColorWriteMask::B)) out |= WGPUColorWriteMask_Blue;
        if (HasFlag(m, ColorWriteMask::A)) out |= WGPUColorWriteMask_Alpha;
        return out;
    }

    WGPUBufferUsage ToWgpu(BufferUsage u) {
        WGPUBufferUsage out = 0;
        if (HasFlag(u, BufferUsage::Vertex)) out |= WGPUBufferUsage_Vertex;
        if (HasFlag(u, BufferUsage::Index)) out |= WGPUBufferUsage_Index;
        if (HasFlag(u, BufferUsage::Uniform)) out |= WGPUBufferUsage_Uniform;
        if (HasFlag(u, BufferUsage::Storage)) out |= WGPUBufferUsage_Storage;
        if (HasFlag(u, BufferUsage::CopySrc)) out |= WGPUBufferUsage_CopySrc;
        if (HasFlag(u, BufferUsage::CopyDst)) out |= WGPUBufferUsage_CopyDst;
        if (HasFlag(u, BufferUsage::Indirect)) out |= WGPUBufferUsage_Indirect;
        return out;
    }

    WGPUTextureUsage ToWgpu(TextureUsage u) {
        WGPUTextureUsage out = 0;
        if (HasFlag(u, TextureUsage::Sampled)) out |= WGPUTextureUsage_TextureBinding;
        if (HasFlag(u, TextureUsage::RenderTarget) || HasFlag(u, TextureUsage::DepthStencil)) out |= WGPUTextureUsage_RenderAttachment;
        if (HasFlag(u, TextureUsage::Storage)) out |= WGPUTextureUsage_StorageBinding;
        if (HasFlag(u, TextureUsage::CopySrc)) out |= WGPUTextureUsage_CopySrc;
        if (HasFlag(u, TextureUsage::CopyDst)) out |= WGPUTextureUsage_CopyDst;
        return out;
    }

    WGPUTextureViewDimension ToWgpu(TextureViewDimension d) {
        switch (d) {
            case TextureViewDimension::D2: return WGPUTextureViewDimension_2D;
            case TextureViewDimension::D2Array: return WGPUTextureViewDimension_2DArray;
            case TextureViewDimension::Cube: return WGPUTextureViewDimension_Cube;
            case TextureViewDimension::D3: return WGPUTextureViewDimension_3D;
        }
        return WGPUTextureViewDimension_2D;
    }
}
