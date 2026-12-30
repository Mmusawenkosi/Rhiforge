// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI -> WebGL 1.0 enum translation. Pure functions; the WebGL1ConvertTests pin the tables.
// The formats are the UNSIZED ES 2.0 ones: internalformat == format, the type carries the width.

#include "RHI/Descriptors.hpp"
#include "RHI/Types.hpp"
#include "RHI/webgl1/GL1Common.hpp"

namespace rhi::Gl1 {
    // What the WebGL 1.0 context offered at device creation (filled from the extension string).
    struct Gl1Features {
        bool instancedArrays = false;      // ANGLE_instanced_arrays
        bool uint32Indices = false;        // OES_element_index_uint
        bool depthTexture = false;         // WEBGL_depth_texture
        bool drawBuffers = false;          // WEBGL_draw_buffers
        bool halfFloatTexture = false;     // OES_texture_half_float
        bool halfFloatLinear = false;      // OES_texture_half_float_linear
        bool colorBufferHalfFloat = false; // EXT_color_buffer_half_float
        bool floatTexture = false;         // OES_texture_float
        bool floatLinear = false;          // OES_texture_float_linear
        bool colorBufferFloat = false;     // WEBGL_color_buffer_float
        bool standardDerivatives = false;  // OES_standard_derivatives
        bool blendMinMax = false;          // EXT_blend_minmax
        bool anisotropy = false;           // EXT_texture_filter_anisotropic
        bool s3tc = false;                 // WEBGL_compressed_texture_s3tc
        bool astc = false;                 // WEBGL_compressed_texture_astc
    };

    // Texture storage description for one RHI format on this context.
    struct Gl1TexFormat {
        bool supported = false;
        GLenum format = GL_RGBA;     // internalformat == format in ES 2.0
        GLenum type = GL_UNSIGNED_BYTE;
        bool compressed = false;
        bool depth = false;          // depth / depth-stencil
        bool stencil = false;
        bool filterable = true;      // linear filtering allowed (float formats without the *_linear extension: false)
    };
    Gl1TexFormat ToGl1TexFormat(Format f, const Gl1Features& features);

    GLenum ToGl1(VertexFormat f);        // GL_FLOAT / GL_UNSIGNED_BYTE (UInt32 has no ES 2.0 equivalent: GL_NONE)
    GLint VertexComponents1(VertexFormat f);
    GLenum ToGl1(IndexType t);
    GLenum ToGl1(PrimitiveTopology t);
    GLenum ToGl1(CullMode c);
    GLenum ToGl1(FrontFace f);
    GLenum ToGl1(CompareOp op);
    GLenum ToGl1(StencilOp op);
    GLenum ToGl1(BlendFactor f);
    GLenum ToGl1(BlendOp op, bool blendMinMax); // Min / Max need EXT_blend_minmax: Add otherwise
    GLenum ToGl1(AddressMode m);

    // The effective minification filter for a texture: mip filters collapse to their base filter
    // when the texture has a single level (or is NPOT, which WebGL 1.0 may not mip-map).
    GLenum EffectiveMinFilter(FilterMode min, FilterMode mip, bool hasMips);

    constexpr bool IsPowerOfTwo(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

    // The std140 layout of a uniform member (see GL1Uniforms): size in bytes, alignment, and how
    // the uploader reads it. `components` are floats per element (float 1, vec2 2, vec3 3, vec4 4).
    enum class UniformKind : uint8_t { Float, Vec2, Vec3, Vec4, Int, IVec2, IVec3, IVec4, Mat2, Mat3, Mat4, Unsupported };
    struct UniformLayoutInfo {
        uint32_t size = 0;       // bytes of ONE element in std140
        uint32_t alignment = 4;  // base alignment
        uint32_t stride = 0;     // array element stride in std140 (vec4-rounded); == size for non-arrays
        uint32_t components = 0; // GL components per element (mat3 = 9, mat2 = 4)
    };
    UniformKind ParseUniformKind(const char* glslType, size_t length);
    UniformLayoutInfo Std140Info(UniformKind kind);
}
