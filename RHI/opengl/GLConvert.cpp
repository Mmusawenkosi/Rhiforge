// SPDX-License-Identifier: Apache-2.0
#include "RHI/opengl/GLConvert.hpp"

#include "RHI/Descriptors.hpp"

namespace rhi::Gl {
    namespace {
        constexpr GLenum kGlRgb10A2 = 0x8059;                // GL_RGB10_A2
        constexpr GLenum kGlUnsignedInt2101010Rev = 0x8368;  // GL_UNSIGNED_INT_2_10_10_10_REV
    }
    GLenum ToGlInternal(Format f) {
        switch (f) {
            case Format::R8Unorm: return GL_R8;
            case Format::RG8Unorm: return GL_RG8;
            case Format::RGBA8Unorm: return GL_RGBA8;
            case Format::RGBA8Srgb: return GL_RGBA8;     // sampled AS-IS: the GL/WebGPU regime keeps every value in display space end-to-end (decode-on-sample + no output encode made frames darker than Vulkan's decode+encode round trip)
            case Format::BGRA8Unorm: return GL_RGBA8;    // GL has no BGRA internal format for 2D storage; swap on upload
            case Format::BGRA8Srgb: return GL_RGBA8;     // sampled AS-IS (see RGBA8Srgb above); swap on upload
            case Format::RGBA16Float: return GL_RGBA16F;
            case Format::RG16Float: return GL_RG16F;
            case Format::R11G11B10Float: return GL_R11F_G11F_B10F;
            case Format::RGB10A2Unorm: return kGlRgb10A2;
            case Format::RGBA32Float: return GL_RGBA32F;
            case Format::Depth32Float: return GL_DEPTH_COMPONENT32F;
            case Format::Depth24Stencil8: return GL_DEPTH24_STENCIL8;
            case Format::BC1RGBAUnorm: return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
            case Format::BC3RGBAUnorm: return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            case Format::BC5RGUnorm: return GL_COMPRESSED_RG_RGTC2;
            case Format::BC7RGBAUnorm: return GL_COMPRESSED_RGBA_BPTC_UNORM;
            case Format::ASTC4x4Unorm: return GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
            default: return GL_RGBA8;
        }
    }

    GLenum ToGlUploadType(Format f) {
        switch (f) {
            case Format::RGBA16Float:
            case Format::RGBA32Float:
            case Format::Depth32Float: return GL_FLOAT;
            case Format::RG16Float: return GL_HALF_FLOAT;
            case Format::R11G11B10Float: return GL_UNSIGNED_INT_10F_11F_11F_REV;
            case Format::RGB10A2Unorm: return kGlUnsignedInt2101010Rev;
            case Format::Depth24Stencil8: return GL_UNSIGNED_INT_24_8;
            case Format::BGRA8Unorm:
            case Format::BGRA8Srgb: return GL_UNSIGNED_BYTE;
            // Block-compressed formats never go through the client-side layout/type upload
            // (glCompressedTexImage2D takes no layout): the value is unused, kept well-formed.
            case Format::BC1RGBAUnorm:
            case Format::BC3RGBAUnorm:
            case Format::BC5RGUnorm:
            case Format::BC7RGBAUnorm:
            case Format::ASTC4x4Unorm: return GL_UNSIGNED_BYTE;
            default: return GL_UNSIGNED_BYTE;
        }
    }

    GLenum ToGlUploadLayout(Format f) {
        switch (f) {
            case Format::R8Unorm: return GL_RED;
            case Format::RG8Unorm:
            case Format::RG16Float: return GL_RG;
            case Format::R11G11B10Float: return GL_RGB;
            case Format::RGB10A2Unorm:
            case Format::RGBA8Unorm:
            case Format::RGBA8Srgb:
            case Format::RGBA16Float:
            case Format::RGBA32Float: return GL_RGBA;
            case Format::BC1RGBAUnorm:
            case Format::BC3RGBAUnorm:
            case Format::BC5RGUnorm:
            case Format::BC7RGBAUnorm:
            case Format::ASTC4x4Unorm: return GL_RGBA; // unused for compressed uploads (see above)
            case Format::BGRA8Unorm:
            case Format::BGRA8Srgb:
#if RHI_GLES
                // GLES has no GL_BGRA (ES 3.0 headers don't declare it, and drivers rarely take
                // GL_BGRA_EXT either). BGRA8 formats exist for Vulkan/Dawn swapchain surfaces;
                // no GLES path uploads them, so RGBA is the compile-safe stand-in here.
                return GL_RGBA;
#else
                return GL_BGRA;    // accepted by desktop GL
#endif
            case Format::Depth32Float: return GL_DEPTH_COMPONENT;
            case Format::Depth24Stencil8: return GL_DEPTH_STENCIL;
            default: return GL_RGBA;
        }
    }

    GLenum ToGl(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: return GL_FLOAT;
            case VertexFormat::Float32x2: return GL_FLOAT;
            case VertexFormat::Float32x3: return GL_FLOAT;
            case VertexFormat::Float32x4: return GL_FLOAT;
            case VertexFormat::UInt32: return GL_UNSIGNED_INT;
            case VertexFormat::Unorm8x4: return GL_UNSIGNED_BYTE;
        }
        return GL_FLOAT;
    }

    GLint VertexComponents(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: case VertexFormat::UInt32: return 1;
            case VertexFormat::Float32x2: return 2;
            case VertexFormat::Float32x3: return 3;
            case VertexFormat::Float32x4: case VertexFormat::Unorm8x4: return 4;
        }
        return 4;
    }

    GLenum ToGl(IndexType t) { return t == IndexType::UInt16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT; }

    GLenum ToGl(PrimitiveTopology t) {
        switch (t) {
            case PrimitiveTopology::TriangleList: return GL_TRIANGLES;
            case PrimitiveTopology::TriangleStrip: return GL_TRIANGLE_STRIP;
            case PrimitiveTopology::LineList: return GL_LINES;
            case PrimitiveTopology::PointList: return GL_POINTS;
        }
        return GL_TRIANGLES;
    }

    GLenum ToGl(CullMode c) {
        switch (c) {
            case CullMode::None: return GL_NONE;
            case CullMode::Front: return GL_FRONT;
            case CullMode::Back: return GL_BACK;
        }
        return GL_NONE;
    }

    // GL winding is defined in window coordinates, which is what FrontFace means in the RHI
    // (winding on screen after MakeProjection): the mapping is direct.
    GLenum ToGl(FrontFace f) { return f == FrontFace::CW ? GL_CW : GL_CCW; }

    GLenum ToGl(CompareOp op) {
        switch (op) {
            case CompareOp::Never: return GL_NEVER;
            case CompareOp::Less: return GL_LESS;
            case CompareOp::Equal: return GL_EQUAL;
            case CompareOp::LessEqual: return GL_LEQUAL;
            case CompareOp::Greater: return GL_GREATER;
            case CompareOp::NotEqual: return GL_NOTEQUAL;
            case CompareOp::GreaterEqual: return GL_GEQUAL;
            case CompareOp::Always: return GL_ALWAYS;
        }
        return GL_ALWAYS;
    }

    GLenum ToGl(StencilOp op) {
        switch (op) {
            case StencilOp::Keep: return GL_KEEP;
            case StencilOp::Zero: return GL_ZERO;
            case StencilOp::Replace: return GL_REPLACE;
            case StencilOp::IncrementClamp: return GL_INCR;
            case StencilOp::DecrementClamp: return GL_DECR;
            case StencilOp::Invert: return GL_INVERT;
            case StencilOp::IncrementWrap: return GL_INCR_WRAP;
            case StencilOp::DecrementWrap: return GL_DECR_WRAP;
        }
        return GL_KEEP;
    }

    GLenum ToGl(BlendFactor f) {
        switch (f) {
            case BlendFactor::Zero: return GL_ZERO;
            case BlendFactor::One: return GL_ONE;
            case BlendFactor::SrcColor: return GL_SRC_COLOR;
            case BlendFactor::OneMinusSrcColor: return GL_ONE_MINUS_SRC_COLOR;
            case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
            case BlendFactor::OneMinusSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
            case BlendFactor::DstColor: return GL_DST_COLOR;
            case BlendFactor::OneMinusDstColor: return GL_ONE_MINUS_DST_COLOR;
            case BlendFactor::DstAlpha: return GL_DST_ALPHA;
            case BlendFactor::OneMinusDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
        }
        return GL_ONE;
    }

    GLenum ToGl(BlendOp op) {
        switch (op) {
            case BlendOp::Add: return GL_FUNC_ADD;
            case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
            case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
            case BlendOp::Min: return GL_MIN;
            case BlendOp::Max: return GL_MAX;
        }
        return GL_FUNC_ADD;
    }

    GLenum ToGl(FilterMode f) { return f == FilterMode::Nearest ? GL_NEAREST : GL_LINEAR; }

    GLenum ToGlTarget(TextureViewDimension d) {
        switch (d) {
            case TextureViewDimension::D2: return GL_TEXTURE_2D;
            case TextureViewDimension::D2Array: return GL_TEXTURE_2D_ARRAY;
            case TextureViewDimension::Cube: return GL_TEXTURE_CUBE_MAP;
            case TextureViewDimension::D3: return GL_TEXTURE_3D;
        }
        return GL_TEXTURE_2D;
    }

    GLenum ToGl(AddressMode m) {
        switch (m) {
            case AddressMode::Repeat: return GL_REPEAT;
            case AddressMode::MirrorRepeat: return GL_MIRRORED_REPEAT;
            case AddressMode::ClampToEdge: return GL_CLAMP_TO_EDGE;
        }
        return GL_REPEAT;
    }

    GLenum ToGlBufferTarget(BufferUsage u, MemoryType) {
        if (HasFlag(u, BufferUsage::Uniform)) return GL_UNIFORM_BUFFER;
        if (HasFlag(u, BufferUsage::Index)) return GL_ELEMENT_ARRAY_BUFFER;
        if (HasFlag(u, BufferUsage::Storage)) return GL_SHADER_STORAGE_BUFFER;
        return GL_ARRAY_BUFFER;
    }

    GLenum DepthTestEnable(Format depthFormat, bool, CompareOp) {
        return depthFormat == Format::Undefined ? 0 : GL_DEPTH_TEST; // the depth-write mask controls writes
    }

    GlBlendState ToGl(const ColorTargetState& c) {
        GlBlendState out;
        out.enable = c.blendEnable;
        out.srcColor = ToGl(c.srcColor);
        out.dstColor = ToGl(c.dstColor);
        out.colorOp = ToGl(c.colorOp);
        out.srcAlpha = ToGl(c.srcAlpha);
        out.dstAlpha = ToGl(c.dstAlpha);
        out.alphaOp = ToGl(c.alphaOp);
        const uint8_t mask = static_cast<uint8_t>(c.writeMask);
        out.red = (mask & 1) ? GL_TRUE : GL_FALSE;
        out.green = (mask & 2) ? GL_TRUE : GL_FALSE;
        out.blue = (mask & 4) ? GL_TRUE : GL_FALSE;
        out.alpha = (mask & 8) ? GL_TRUE : GL_FALSE;
        return out;
    }
}
