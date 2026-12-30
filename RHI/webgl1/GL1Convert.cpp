// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgl1/GL1Convert.hpp"

#include <cstring>

namespace rhi::Gl1 {
    Gl1TexFormat ToGl1TexFormat(Format f, const Gl1Features& x) {
        Gl1TexFormat t;
        switch (f) {
            case Format::R8Unorm:
                // ES 2.0 has no R8: LUMINANCE replicates the value into rgb (shaders read .r).
                t = {true, GL_LUMINANCE, GL_UNSIGNED_BYTE, false, false, false, true};
                break;
            case Format::RG8Unorm:
                // LUMINANCE_ALPHA: first channel -> rgb, second channel -> .a (documented in docs/WEBGL1.md).
                t = {true, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, false, false, false, true};
                break;
            case Format::RGBA8Unorm: case Format::RGBA8Srgb:
            case Format::BGRA8Unorm: case Format::BGRA8Srgb:
                // sRGB / BGRA variants are stored as plain RGBA8 exactly like the OpenGL backend
                // (display-space values end to end; no BGRA upload swizzle on GLES).
                t = {true, GL_RGBA, GL_UNSIGNED_BYTE, false, false, false, true};
                break;
            case Format::RGBA16Float:
                t = {x.halfFloatTexture, GL_RGBA, GL_HALF_FLOAT_OES, false, false, false, x.halfFloatLinear};
                break;
            case Format::RGBA32Float:
                t = {x.floatTexture, GL_RGBA, GL_FLOAT, false, false, false, x.floatLinear};
                break;
            case Format::Depth32Float:
                t = {x.depthTexture, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, false, true, false, false};
                break;
            case Format::Depth24Stencil8:
                t = {x.depthTexture, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8_WEBGL, false, true, true, false};
                break;
            case Format::BC1RGBAUnorm:
                t = {x.s3tc, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, true, false, false, true};
                break;
            case Format::BC3RGBAUnorm:
                t = {x.s3tc, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, true, false, false, true};
                break;
            case Format::ASTC4x4Unorm:
                t = {x.astc, GL_COMPRESSED_RGBA_ASTC_4x4_KHR, 0, true, false, false, true};
                break;
            // RG16Float / R11G11B10Float / BC5 / BC7: no WebGL 1.0 equivalent.
            default: break;
        }
        return t;
    }

    GLenum ToGl1(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: case VertexFormat::Float32x2:
            case VertexFormat::Float32x3: case VertexFormat::Float32x4: return GL_FLOAT;
            case VertexFormat::Unorm8x4: return GL_UNSIGNED_BYTE;
            case VertexFormat::UInt32: return GL_NONE; // integer attributes do not exist in ES 2.0
        }
        return GL_NONE;
    }

    GLint VertexComponents1(VertexFormat f) {
        switch (f) {
            case VertexFormat::Float32: case VertexFormat::UInt32: return 1;
            case VertexFormat::Float32x2: return 2;
            case VertexFormat::Float32x3: return 3;
            case VertexFormat::Float32x4: case VertexFormat::Unorm8x4: return 4;
        }
        return 4;
    }

    GLenum ToGl1(IndexType t) { return t == IndexType::UInt16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT; }

    GLenum ToGl1(PrimitiveTopology t) {
        switch (t) {
            case PrimitiveTopology::TriangleList: return GL_TRIANGLES;
            case PrimitiveTopology::TriangleStrip: return GL_TRIANGLE_STRIP;
            case PrimitiveTopology::LineList: return GL_LINES;
            case PrimitiveTopology::PointList: return GL_POINTS;
        }
        return GL_TRIANGLES;
    }

    GLenum ToGl1(CullMode c) {
        switch (c) {
            case CullMode::None: return GL_NONE;
            case CullMode::Front: return GL_FRONT;
            case CullMode::Back: return GL_BACK;
        }
        return GL_NONE;
    }

    GLenum ToGl1(FrontFace f) { return f == FrontFace::CW ? GL_CW : GL_CCW; }

    GLenum ToGl1(CompareOp op) {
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

    GLenum ToGl1(StencilOp op) {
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

    GLenum ToGl1(BlendFactor f) {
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

    GLenum ToGl1(BlendOp op, bool blendMinMax) {
        switch (op) {
            case BlendOp::Add: return GL_FUNC_ADD;
            case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
            case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
            case BlendOp::Min: return blendMinMax ? GL_MIN : GL_FUNC_ADD;
            case BlendOp::Max: return blendMinMax ? GL_MAX : GL_FUNC_ADD;
        }
        return GL_FUNC_ADD;
    }

    GLenum ToGl1(AddressMode m) {
        switch (m) {
            case AddressMode::Repeat: return GL_REPEAT;
            case AddressMode::MirrorRepeat: return GL_MIRRORED_REPEAT;
            case AddressMode::ClampToEdge: return GL_CLAMP_TO_EDGE;
        }
        return GL_REPEAT;
    }

    GLenum EffectiveMinFilter(FilterMode min, FilterMode mip, bool hasMips) {
        if (min == FilterMode::Nearest) return GL_NEAREST;
        if (!hasMips || mip == FilterMode::Nearest) return GL_LINEAR; // matches the OpenGL backend: no LINEAR_MIPMAP_NEAREST
        return GL_LINEAR_MIPMAP_LINEAR;
    }

    UniformKind ParseUniformKind(const char* t, size_t n) {
        const auto is = [&](const char* s) { return std::strlen(s) == n && std::strncmp(t, s, n) == 0; };
        if (is("float")) return UniformKind::Float;
        if (is("vec2")) return UniformKind::Vec2;
        if (is("vec3")) return UniformKind::Vec3;
        if (is("vec4")) return UniformKind::Vec4;
        if (is("int")) return UniformKind::Int;
        if (is("ivec2")) return UniformKind::IVec2;
        if (is("ivec3")) return UniformKind::IVec3;
        if (is("ivec4")) return UniformKind::IVec4;
        if (is("mat2")) return UniformKind::Mat2;
        if (is("mat3")) return UniformKind::Mat3;
        if (is("mat4")) return UniformKind::Mat4;
        return UniformKind::Unsupported;
    }

    UniformLayoutInfo Std140Info(UniformKind k) {
        switch (k) {
            case UniformKind::Float: case UniformKind::Int: return {4, 4, 16, 1};
            case UniformKind::Vec2: case UniformKind::IVec2: return {8, 8, 16, 2};
            case UniformKind::Vec3: case UniformKind::IVec3: return {12, 16, 16, 3};
            case UniformKind::Vec4: case UniformKind::IVec4: return {16, 16, 16, 4};
            case UniformKind::Mat2: return {32, 16, 32, 4};  // two vec4-padded columns
            case UniformKind::Mat3: return {48, 16, 48, 9};  // three vec4-padded columns
            case UniformKind::Mat4: return {64, 16, 64, 16};
            case UniformKind::Unsupported: break;
        }
        return {};
    }
}
