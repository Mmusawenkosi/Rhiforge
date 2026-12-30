// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI -> OpenGL enum / state translation. Pure functions (no context needed). Where they are
// pure value tables, GLConvertTests pins them; where they name real GL constants, the fake
// GL header (the tests' fake, see RHI_GL_FAKE_HEADER) defines the same tokens so the same source compiles.

#include "RHI/Descriptors.hpp"
#include "RHI/Types.hpp"
#include "RHI/opengl/GLCommon.hpp"

namespace rhi::Gl {
    // Internal formats (what the texture stores). sRGB formats are NOT used: the legacy renderer
    // uploads RGBA8 as-is, the default framebuffer is not sRGB-encoded, and the WebGPU canvas
    // behaves the same way. The RHI's TextureFormatFor() picks RGBA8Unorm for GL targets.
    GLenum ToGlInternal(Format f);
    // The layout used by an upload into that internal format (client-side component type + layout).
    GLenum ToGlUploadType(Format f);   // GL_UNSIGNED_BYTE / GL_FLOAT ...
    GLenum ToGlUploadLayout(Format f); // GL_RGBA / GL_RED ...

    GLenum ToGl(VertexFormat f);
    GLint VertexComponents(VertexFormat f); // how many components that format feeds a shader input
    GLenum ToGl(IndexType t);
    GLenum ToGl(PrimitiveTopology t);
    GLenum ToGl(CullMode c);       // GL_NONE / GL_FRONT / GL_BACK
    GLenum ToGl(FrontFace f);      // GL_CCW / GL_CW
    GLenum ToGl(CompareOp op);     // GL_NEVER ... GL_ALWAYS
    GLenum ToGl(StencilOp op);     // GL_KEEP / GL_ZERO / GL_REPLACE / ... (M0 stencil)
    GLenum ToGl(BlendFactor f);
    GLenum ToGl(BlendOp op);       // GL_FUNC_ADD / SUBTRACT / REVERSE_SUBTRACT / MIN / MAX
    GLenum ToGl(FilterMode f);     // GL_NEAREST / GL_LINEAR
    GLenum ToGl(AddressMode m);    // GL_REPEAT / GL_MIRRORED_REPEAT / GL_CLAMP_TO_EDGE
    // M0: the GL binding target of a texture dimension. Cubes upload face-by-face through
    // GL_TEXTURE_CUBE_MAP_POSITIVE_X + i; arrays and volumes upload through glTex(Sub)Image3D.
    GLenum ToGlTarget(TextureViewDimension d);
    GLenum ToGlBufferTarget(BufferUsage u, MemoryType memory); // the buffer's GL target

    // GL_DEPTH_TEST / GL_STENCIL_TEST by depth format (a Depth24Stencil8 pass needs the stencil
    // cleared too); returns 0 for a colour-only pass.
    GLenum DepthTestEnable(Format depthFormat, bool depthWrite, CompareOp compare);

    // The blend-equation split the RHI's ColorTargetState needs: GL applies one equation per
    // (colour, alpha) pair, which is exactly the RHI model.
    struct GlBlendState {
        bool enable = false;
        GLenum srcColor = GL_ONE, dstColor = GL_ZERO, colorOp = GL_FUNC_ADD;
        GLenum srcAlpha = GL_ONE, dstAlpha = GL_ZERO, alphaOp = GL_FUNC_ADD;
        GLboolean red = GL_TRUE, green = GL_TRUE, blue = GL_TRUE, alpha = GL_TRUE; // write mask
    };
    GlBlendState ToGl(const ColorTargetState& c);

    // Anisotropy needs the extension token (glad only defines it when generated with it).
    constexpr GLenum kMaxTextureMaxAnisotropy = 0x84FF;
}
