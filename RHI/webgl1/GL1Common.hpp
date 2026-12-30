// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI WebGL 1.0 (OpenGL ES 2.0) backend: shared includes and the call indirection.
//
// The browser build links Emscripten's GL library (MIN_WEBGL_VERSION=1, MAX_WEBGL_VERSION=2), so
// the same GLES3 headers the OpenGL backend uses resolve every symbol; this backend only ever CALLS
// the ES 2.0 subset plus the handful of extension entry points it gates on a probed extension
// string (ANGLE_instanced_arrays / OES_vertex_array_object-style polyfills Emscripten installs
// on the context). RHI_GL_FAKE (the WebGL1BackendTests build) routes everything to
// the fake GL header (RHI_GL_FAKE_HEADER) exactly like the OpenGL backend's tests.
//
// Everything above ES 2.0 that the RHI promises is EMULATED here, see docs/WEBGL1.md:
//   * uniform buffers   -> CPU shadow + per-member glUniform* (std140 offsets, change-diffed)
//   * sampler objects   -> per-texture parameter shadow, applied lazily at bind
//   * vertex arrays     -> none (attribute pointers are diffed per draw)
//   * gl_VertexID       -> a reserved float attribute fed from an internal index ring
//   * baseVertex / firstInstance -> attribute pointer offsets
//   * UNPACK_ROW_LENGTH -> CPU row repack

#include "RHI/opengl/GLCommon.hpp"

#ifndef GL_LUMINANCE
    #define GL_LUMINANCE 0x1909
#endif
#ifndef GL_LUMINANCE_ALPHA
    #define GL_LUMINANCE_ALPHA 0x190A
#endif
#ifndef GL_HALF_FLOAT_OES
    #define GL_HALF_FLOAT_OES 0x8D61
#endif
#ifndef GL_UNSIGNED_INT_24_8_WEBGL
    #define GL_UNSIGNED_INT_24_8_WEBGL 0x84FA
#endif
#ifndef GL_RENDERBUFFER
    #define GL_RENDERBUFFER 0x8D41
#endif
#ifndef GL_DEPTH_COMPONENT16
    #define GL_DEPTH_COMPONENT16 0x81A5
#endif
#ifndef GL_RGBA4
    #define GL_RGBA4 0x8056
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
    #define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_MAX_VERTEX_UNIFORM_VECTORS
    #define GL_MAX_VERTEX_UNIFORM_VECTORS 0x8DFB
#endif
#ifndef GL_MAX_FRAGMENT_UNIFORM_VECTORS
    #define GL_MAX_FRAGMENT_UNIFORM_VECTORS 0x8DFD
#endif
#ifndef GL_HIGH_FLOAT
    #define GL_HIGH_FLOAT 0x8DF2
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
    #define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
    #define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_MAX_DRAW_BUFFERS_WEBGL
    #define GL_MAX_DRAW_BUFFERS_WEBGL 0x8824
#endif
#ifndef GL_MAX_COLOR_ATTACHMENTS_WEBGL
    #define GL_MAX_COLOR_ATTACHMENTS_WEBGL 0x8CDF
#endif
#ifndef GL_ARRAY_BUFFER_BINDING
    #define GL_ARRAY_BUFFER_BINDING 0x8894
#endif

namespace rhi::Gl1 {
    // Reserved attribute used to emulate gl_VertexID (see GL1Device::VertexIdBuffer). A vertex shader
    // that declares `attribute float titan_VertexID;` gets it bound at link time.
    inline constexpr const char* kVertexIdAttribName = "titan_VertexID";
}
