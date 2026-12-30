// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstdint>
#include <type_traits>

namespace rhi {
    // Limits the RHI itself guarantees on every backend. Phase 0 raised the colour-attachment
    // ceiling to 8 (the plan: "colour attachments from 4 to 8") — bind groups stay a floor of 4
    // for the portable layout, with the DEVICE limit exposed through caps.maxBindGroups
    // (Vulkan fills it from maxBoundDescriptorSets; WebGPU's default is 4).
    inline constexpr uint32_t kMaxColorAttachments = 8;
    inline constexpr uint32_t kMaxBindGroups       = 4;   // the portable floor; see caps.maxBindGroups
    inline constexpr uint32_t kMaxVertexBuffers    = 4;
    inline constexpr uint32_t kMaxVertexAttributes = 16;
    inline constexpr uint32_t kMaxBindingsPerGroup = 16;

#define RHI_FLAGS(E)                                                                                      \
    constexpr E operator|(E a, E b) {                                                                           \
        return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) | static_cast<std::underlying_type_t<E>>(b)); \
    }                                                                                                           \
    constexpr E operator&(E a, E b) {                                                                           \
        return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) & static_cast<std::underlying_type_t<E>>(b)); \
    }                                                                                                           \
    constexpr E& operator|=(E& a, E b) { return a = a | b; }                                                    \
    constexpr E operator~(E a) { return static_cast<E>(~static_cast<std::underlying_type_t<E>>(a)); }           \
    constexpr bool HasFlag(E value, E flag) { return (value & flag) == flag; }                                  \
    constexpr bool Any(E value) { return static_cast<std::underlying_type_t<E>>(value) != 0; }

    enum class Format : uint8_t {
        Undefined,
        R8Unorm, RG8Unorm,
        RGBA8Unorm, RGBA8Srgb, BGRA8Unorm, BGRA8Srgb,
        RG16Float, R11G11B10Float, RGBA16Float, RGBA32Float,
        Depth32Float, Depth24Stencil8,
        // R1 compressed formats (the plan's "BC1/3/5/7 decode on desktop and ASTC on Android,
        // with KTX2 transcode targets"). Every one is a 4x4-block format; `FormatBytes` returns
        // BYTES PER BLOCK for them (not per texel), and the copy / upload size math goes through
        // FormatBytesForExtent below. They are sample-only images: no render-target, no storage,
        // no multisampling (validation refuses those uses), and each backend gates creation on
        // caps.textureCompressionBC / caps.textureCompressionASTC.
        BC1RGBAUnorm,   // DXT1: 8 bytes per block, 1-bit alpha (the KTX2 ETC1S transcode target)
        BC3RGBAUnorm,   // DXT5: 16 bytes per block, interpolated alpha (UASTC's standard desktop target)
        BC5RGUnorm,     // two independent BC4 channels: normal maps (RG), no blue
        BC7RGBAUnorm,   // high-quality RGB(A), the UASTC->BC7 transcode target
        ASTC4x4Unorm,   // ASTC LDR 4x4: 16 bytes per block, the Android / mobile target
        RGB10A2Unorm,   // 10-bit RGB + 2-bit alpha, 4 bytes: the HDR10 (ST2084) swapchain format (appended: numeric order is relied on above)
    };
    constexpr bool IsDepthFormat(Format f) { return f == Format::Depth32Float || f == Format::Depth24Stencil8; }
    constexpr bool HasStencil(Format f) { return f == Format::Depth24Stencil8; }
    constexpr bool IsSrgbFormat(Format f) { return f == Format::RGBA8Srgb || f == Format::BGRA8Srgb; }
    // R1: block-compressed formats (BC / ASTC). Everything else is one bytes-per-texel table.
    constexpr bool IsCompressedFormat(Format f) {
        return f == Format::BC1RGBAUnorm || f == Format::BC3RGBAUnorm || f == Format::BC5RGUnorm ||
               f == Format::BC7RGBAUnorm || f == Format::ASTC4x4Unorm;
    }
    constexpr bool IsBcFormat(Format f) {
        return f == Format::BC1RGBAUnorm || f == Format::BC3RGBAUnorm || f == Format::BC5RGUnorm || f == Format::BC7RGBAUnorm;
    }
    constexpr bool IsAstcFormat(Format f) { return f == Format::ASTC4x4Unorm; }
    // R1: the texel footprint of one format's compression block (1x1 for every uncompressed format).
    constexpr uint32_t FormatBlockWidth(Format f) { return IsCompressedFormat(f) ? 4u : 1u; }
    constexpr uint32_t FormatBlockHeight(Format f) { return IsCompressedFormat(f) ? 4u : 1u; }
    // For an uncompressed format this is per texel; for a block-compressed one per 4x4 block.
    // The width*height*FormatBytes() size math must go through FormatBytesForExtent, which turns
    // the per-block table into per-extent bytes for the compressed rows.
    constexpr uint32_t FormatBytes(Format f) {
        switch (f) {
            case Format::R8Unorm: return 1;
            case Format::RG8Unorm: return 2;
            case Format::RGBA8Unorm: case Format::RGBA8Srgb: case Format::BGRA8Unorm: case Format::BGRA8Srgb:
            case Format::R11G11B10Float: case Format::RGB10A2Unorm:
            case Format::Depth32Float: case Format::Depth24Stencil8: return 4;
            case Format::RG16Float: return 4;
            case Format::RGBA16Float: return 8;
            case Format::RGBA32Float: return 16;
            case Format::BC1RGBAUnorm: return 8;
            case Format::BC3RGBAUnorm: case Format::BC5RGUnorm: case Format::BC7RGBAUnorm: case Format::ASTC4x4Unorm: return 16;
            default: return 0;
        }
    }
    // R1: bytes of a width x height extent of `format` (the size every upload / copy validates
    // against). Uncompressed: width*height*texel bytes. Compressed: one row of ceil(width/4)
    // blocks per ceil(height/4) block rows.
    constexpr uint64_t FormatBytesForExtent(Format f, uint32_t width, uint32_t height) {
        const uint64_t blocksW = (uint64_t(width) + FormatBlockWidth(f) - 1) / FormatBlockWidth(f);
        const uint64_t blocksH = (uint64_t(height) + FormatBlockHeight(f) - 1) / FormatBlockHeight(f);
        return blocksW * blocksH * FormatBytes(f);
    }
    // R1: the byte length of one row of `width` texels (a copy's bytesPerRow / the tight pitch).
    constexpr uint64_t FormatRowPitch(Format f, uint32_t width) {
        return FormatBytesForExtent(f, width, FormatBlockHeight(f));
    }
    constexpr const char* ToString(Format f) {        switch (f) {
            case Format::R8Unorm: return "R8Unorm";
            case Format::RG8Unorm: return "RG8Unorm";
            case Format::RGBA8Unorm: return "RGBA8Unorm";
            case Format::RGBA8Srgb: return "RGBA8Srgb";
            case Format::BGRA8Unorm: return "BGRA8Unorm";
            case Format::BGRA8Srgb: return "BGRA8Srgb";
            case Format::RG16Float: return "RG16Float";
            case Format::R11G11B10Float: return "R11G11B10Float";
            case Format::RGB10A2Unorm: return "RGB10A2Unorm";
            case Format::RGBA16Float: return "RGBA16Float";
            case Format::RGBA32Float: return "RGBA32Float";
            case Format::Depth32Float: return "Depth32Float";
            case Format::Depth24Stencil8: return "Depth24Stencil8";
            case Format::BC1RGBAUnorm: return "BC1RGBAUnorm";
            case Format::BC3RGBAUnorm: return "BC3RGBAUnorm";
            case Format::BC5RGUnorm: return "BC5RGUnorm";
            case Format::BC7RGBAUnorm: return "BC7RGBAUnorm";
            case Format::ASTC4x4Unorm: return "ASTC4x4Unorm";
            default: return "Undefined";
        }
    }

    enum class VertexFormat : uint8_t { Float32, Float32x2, Float32x3, Float32x4, UInt32, Unorm8x4 };
    constexpr uint32_t VertexFormatBytes(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: case VertexFormat::UInt32: case VertexFormat::Unorm8x4: return 4;
            case VertexFormat::Float32x2: return 8;
            case VertexFormat::Float32x3: return 12;
            case VertexFormat::Float32x4: return 16;
        }
        return 0;
    }
    enum class VertexStep : uint8_t { PerVertex, PerInstance };

    enum class IndexType : uint8_t { UInt16, UInt32 };
    constexpr uint32_t IndexBytes(IndexType t) { return t == IndexType::UInt16 ? 2u : 4u; }

    enum class PrimitiveTopology : uint8_t { TriangleList, TriangleStrip, LineList, PointList };
    enum class CullMode : uint8_t { None, Front, Back };
    // Winding as it appears ON SCREEN after the renderer's MakeProjection (so a triangle that is CCW in
    // the right-handed world is CCW here on every backend). The Vulkan backend, whose projection flips
    // Y, maps this to the opposite native front face.
    enum class FrontFace : uint8_t { CCW, CW };
    enum class CompareOp : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
    enum class StencilOp : uint8_t { Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap };
    enum class BlendFactor : uint8_t { Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha, DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha };
    enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
    enum class LoadOp : uint8_t { Load, Clear, DontCare };
    enum class StoreOp : uint8_t { Store, DontCare };
    enum class FilterMode : uint8_t { Nearest, Linear };
    enum class AddressMode : uint8_t { Repeat, MirrorRepeat, ClampToEdge };
    // M0: what a texture IS (and what a bind-group layout entry expects to sample). A Cube texture
    // is one image with 6 (or a multiple of 6) array layers; D2Array is layers of 2D slices; D3 is a
    // volume. Multisampling is 2D-only in the RHI (the portable subset).
    enum class TextureViewDimension : uint8_t { D2, D2Array, Cube, D3 };
    constexpr const char* ToString(TextureViewDimension d) {
        switch (d) {
            case TextureViewDimension::D2: return "2D";
            case TextureViewDimension::D2Array: return "2D array";
            case TextureViewDimension::Cube: return "cube";
            case TextureViewDimension::D3: return "3D";
        }
        return "2D";
    }
    enum class ShaderLanguage : uint8_t { SPIRV, WGSL, GLSL, GLSL_ES, HLSL };
    // R1 (async compute): which queue a command list records for. Graphics is the frame list
    // every backend has; AsyncCompute is the optional dedicated compute queue (caps.asyncCompute).
    // Backends without one submit the list to the graphics queue in order (the plan's "WebGPU and
    // GL serialize through the frame list"), and the RenderGraph's queue-tagged passes fall back
    // to the same ordering.
    enum class QueueType : uint8_t { Graphics, AsyncCompute };
    // StorageTexture: a texture the compute shader WRITES (never reads; the portable subset: HLSL
    // RWTexture2D, GLSL writeonly image2D, WGSL texture_storage_2d<fmt, write>). It needs
    // TextureUsage::Storage, a 2D single-sample texture of RGBA8Unorm / RGBA16Float / RGBA32Float
    // (BindingDesc::storageFormat), compute visibility only, and caps.storageTextures.
    enum class BindingType : uint8_t { UniformBuffer, StorageBuffer, SampledTexture, Sampler, StorageTexture };
    // SampledTexture only: what the shader expects to read out of the texture. WebGPU validates
    // the bind group layout against the ACTUAL texture view format (a Depth32Float shadow map
    // bound through a Float layout entry fails with "Texture binding N expects sample type Float,
    // but was given a view with format Depth32Float"); Vulkan and GL have no equivalent constraint.
    enum class TextureSampleType : uint8_t { Float, UnfilterableFloat, Depth };
    enum class MemoryType : uint8_t { GpuOnly, Upload, Readback };

    enum class ColorWriteMask : uint8_t { None = 0, R = 1, G = 2, B = 4, A = 8, All = 15 };
    RHI_FLAGS(ColorWriteMask)

    enum class ShaderStage : uint8_t { None = 0, Vertex = 1, Fragment = 2, Compute = 4 };
    RHI_FLAGS(ShaderStage)

    // Indirect (GPU-driven): the args buffer of DrawIndirect / DrawIndexedIndirect needs this usage
    // (Vulkan: eIndirectBuffer, WebGPU: WGPUBufferUsage_Indirect). Storage is what a compute pass
    // that PRODUCES those args needs; a GPU-driven pipeline typically requests Storage | Indirect | CopyDst.
    // ShaderDeviceAddress (RHI-V2, optional path): the buffer's device address is retrievable through
    // IDevice::BufferDeviceAddress when Caps::bufferDeviceAddress is set (Vulkan: eShaderDeviceAddress;
    // other backends accept the flag and report 0).
    enum class BufferUsage : uint32_t { None = 0, Vertex = 1, Index = 2, Uniform = 4, Storage = 8, CopySrc = 16, CopyDst = 32, Indirect = 64, ShaderDeviceAddress = 128 };
    RHI_FLAGS(BufferUsage)

    enum class TextureUsage : uint32_t { None = 0, Sampled = 1, RenderTarget = 2, DepthStencil = 4, Storage = 8, CopySrc = 16, CopyDst = 32 };
    RHI_FLAGS(TextureUsage)

    // Number of mip levels of a full chain for a width x height image (both > 0): floor(log2(max)) + 1.
    constexpr uint32_t MipLevelCount(uint32_t width, uint32_t height) {
        return static_cast<uint32_t>(std::bit_width(width > height ? width : height));
    }

    struct Rect2D {
        int32_t x = 0, y = 0;
        uint32_t width = 0, height = 0;
    };
    struct Viewport {
        float x = 0, y = 0, width = 0, height = 0;
        float minDepth = 0, maxDepth = 1;
    };
}
