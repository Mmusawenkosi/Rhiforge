// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI OpenGL / OpenGL ES backend: shared includes and the call indirection.
// Built for desktop GL 3.3 core (glad in external/glad), Android GLES 3.x (system
// libGLESv3) and the browser's WebGL2 (Emscripten's GLES3-on-WebGL2 library), exactly
// desktop: glad, the same RHI_GLES switch the engine has always used.

#include <cstddef>
#include <cstdint>
#include <string>

    #if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
        #define RHI_GLES 1
        #include <GLES3/gl3.h>
        #include <GLES2/gl2ext.h>
        // ES 3.0's gl3.h predates SSBOs (added in ES 3.1); the enum value 0x90D2 is spec-stable.
        // Nothing in the engine requests BufferUsage::Storage on GLES (tests only), but the
        // conversion layer names the token, so give the 3.0 headers the value.
        #ifndef GL_SHADER_STORAGE_BUFFER
            #define GL_SHADER_STORAGE_BUFFER 0x90D2
        #endif
        // EXT_disjoint_timer_query uses the same timestamp target value as desktop GL. The
        // GLES headers may omit it when that extension is not declared by the headers.
        #ifndef GL_TIMESTAMP
            #define GL_TIMESTAMP 0x8E28
        #endif
        // ES 3.0 has no compute / indirect / SSBO entry points: the RHI reports
        // caps.compute == caps.storageBuffers == caps.indirectDraw == false there, so the
        // backend never calls the functions below. Tokens only.
        #ifndef GL_SHADER_STORAGE_BARRIER_BIT
            #define GL_SHADER_STORAGE_BARRIER_BIT 0x2000
        #endif
        #ifndef GL_COMMAND_BARRIER_BIT
            #define GL_COMMAND_BARRIER_BIT 0x0040
        #endif
        #ifndef GL_COMPUTE_SHADER
            #define GL_COMPUTE_SHADER 0x91B9
        #endif
        #ifndef GL_MAX_COMPUTE_WORK_GROUP_COUNT
            #define GL_MAX_COMPUTE_WORK_GROUP_COUNT 0x91BE
        #endif
        #ifndef GL_DRAW_INDIRECT_BUFFER
            #define GL_DRAW_INDIRECT_BUFFER 0x8F3F
        #endif
        #ifndef GL_DISPATCH_INDIRECT_BUFFER
            #define GL_DISPATCH_INDIRECT_BUFFER 0x90EE
        #endif
        #ifndef GL_SHADER_STORAGE_BLOCK
            #define GL_SHADER_STORAGE_BLOCK 0x92E0
        #endif
        // block-compressed internal formats. GLES 3.0's headers predate the ASTC / BPTC
        // tokens (gl2ext.h carries S3TC only via vendor extensions); the values are spec-stable,
        // and every use is gated on the caps flags the backend fills from the extension strings.
        #ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
            #define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
        #endif
        #ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
            #define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
        #endif
        #ifndef GL_COMPRESSED_RG_RGTC2
            #define GL_COMPRESSED_RG_RGTC2 0x8DBD
        #endif
        #ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
            #define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
        #endif
        #ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
            #define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
        #endif
        #define RHI_GL_CLEAR_DEPTH(d) glClearDepthf(d)
    #else
        // Both glad generations work: glad2's header is glad/gl.h (CMake sets RHI_GLAD2 for it),
        // glad1's is glad/glad.h. GLLoader.hpp branches the load call the same way.
        #if defined(RHI_GLAD2)
            #include <glad/gl.h>
        #else
            #include <glad/glad.h>
        #endif
        // Tokens the RHI names that some older glad generations may not have (the backend guards
        // every use behind the matching caps flag, so a driver below the version never sees them).
        #ifndef GL_COMPUTE_SHADER
            #define GL_COMPUTE_SHADER 0x91B9
        #endif
        #ifndef GL_MAX_COMPUTE_WORK_GROUP_COUNT
            #define GL_MAX_COMPUTE_WORK_GROUP_COUNT 0x91BE
        #endif
        #ifndef GL_DRAW_INDIRECT_BUFFER
            #define GL_DRAW_INDIRECT_BUFFER 0x8F3F
        #endif
        #ifndef GL_DISPATCH_INDIRECT_BUFFER
            #define GL_DISPATCH_INDIRECT_BUFFER 0x90EE
        #endif
        #ifndef GL_SHADER_STORAGE_BLOCK
            #define GL_SHADER_STORAGE_BLOCK 0x92E0
        #endif
        #ifndef GL_SHADER_STORAGE_BARRIER_BIT
            #define GL_SHADER_STORAGE_BARRIER_BIT 0x2000
        #endif
        #ifndef GL_COMMAND_BARRIER_BIT
            #define GL_COMMAND_BARRIER_BIT 0x0040
        #endif
        // block-compressed internal formats (glad generated without the compression
        // extensions does not declare them; spec values, gated by the caps flags).
        #ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
            #define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
        #endif
        #ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
            #define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
        #endif
        #ifndef GL_COMPRESSED_RG_RGTC2
            #define GL_COMPRESSED_RG_RGTC2 0x8DBD
        #endif
        #ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
            #define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
        #endif
        #ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
            #define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
        #endif
        // Desktop depth clears go through glClearDepth — CORE GL 3.3. glClearDepthf (what the
        // backend called before) is ARB_ES2_compatibility (GL 4.1 core / GLES): on a 3.3 core
        // context whose driver hides that extension glad leaves the entry point NULL, and the
        // first depth clear jumps to 0 — an instant, silent crash with no GL error, exactly the
        // "--rhi crashes on startup" report. Every glad generation that can compile this file
        // declares the core glClearDepth (it compiles glClearDepthf only via extensions, so the
        // header predates a generation without the core name); prefer it, fall back if absent.
        #if defined(glClearDepth)
            #define RHI_GL_CLEAR_DEPTH(d) glClearDepth(static_cast<double>(d))
        #else
            #define RHI_GL_CLEAR_DEPTH(d) glClearDepthf(static_cast<float>(d))
        #endif
    #endif
    #define RHI_GL_CALL(fn, ...) fn(__VA_ARGS__)

#include "RHI/NativeWindow.hpp"

#ifndef GL_DEBUG_OUTPUT
#define GL_DEBUG_OUTPUT 0x92E0
#endif
#ifndef GL_DEBUG_OUTPUT_SYNCHRONOUS
#define GL_DEBUG_OUTPUT_SYNCHRONOUS 0x8242
#endif
#ifndef GL_DEBUG_TYPE_ERROR
#define GL_DEBUG_TYPE_ERROR 0x824C
#endif
#ifndef GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR
#define GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR 0x824E
#endif
#ifndef GL_DEBUG_SEVERITY_HIGH
#define GL_DEBUG_SEVERITY_HIGH 0x9146
#endif
#ifndef GL_DEBUG_SEVERITY_MEDIUM
#define GL_DEBUG_SEVERITY_MEDIUM 0x9147
#endif

namespace rhi::Gl {
    // Creates the GL context on the window and loads the entry points, exactly as the legacy
    // renderer does (the best profile this platform offers; ES 3.2 -> 3.0 on mobile / browser,
    // 3.3 core on desktop). Throws std::runtime_error if no usable context can be made.
    bool LoadGL(NativeWindow& window, bool vsync);

    // Entry points the RHI uses that sit above the GL 3.3 / ES 3.0 baseline, loaded dynamically
    // (a glad generation for exactly 3.3 does not declare them, and calling a null pointer is an
    // instant crash). Distinct typedef names: glad may define its own for the same functions.
    using Fn_DrawArraysIndirect   = void (*)(GLenum mode, const void* indirect);
    using Fn_DrawElementsIndirect = void (*)(GLenum mode, GLenum type, const void* indirect);
    using Fn_MultiDrawElementsIndirect = void (*)(GLenum mode, GLenum type, const void* indirect, GLsizei drawcount, GLsizei stride);
    using Fn_DispatchCompute      = void (*)(GLuint numGroupsX, GLuint numGroupsY, GLuint numGroupsZ);
    using Fn_DispatchComputeIndirect = void (*)(GLintptr indirect);
    using Fn_MemoryBarrier        = void (*)(GLbitfield barriers);
    using Fn_GetProgramResourceIndex = GLuint (*)(GLuint program, GLenum programInterface, const char* name);
    using Fn_ShaderStorageBlockBinding = void (*)(GLuint program, GLuint storageBlockIndex, GLuint storageBlockBinding);
    using Fn_DebugProc = void (
#if defined(RHI_GLES)
        GL_APIENTRY
#else
        GLAD_API_PTR
#endif
        *)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
           const GLchar* message, const void* userParam);
    using Fn_DebugMessageCallback = void (
#if defined(RHI_GLES)
        GL_APIENTRY
#else
        GLAD_API_PTR
#endif
        *)(Fn_DebugProc callback, const void* userParam);
    // KHR_debug (desktop GL 4.3 core, GLES 3.2, WebGL2 through the extension) — debug
    // groups in the command stream and object labels for RenderDoc / apitrace captures.
    using Fn_PushDebugGroup       = void (*)(GLenum source, GLuint id, GLsizei length, const char* message);
    using Fn_PopDebugGroup        = void (*)();
    using Fn_ObjectLabel          = void (*)(GLenum identifier, GLuint name, GLsizei length, const char* label);
    // context-loss polling (ARB_robustness on desktop, core in GLES 3.x).
    using Fn_GetGraphicsResetStatus = GLenum (*)();
    // Query objects (GL 3.3 core / ES 3.0 — glQueryCounter with GL_TIMESTAMP is the exact
    // point-write WriteTimestamp means; the loader keeps the option of a driver hiding them open,
    // as it does for every entry point above the baseline).
    using Fn_GenQueries            = void (*)(GLsizei n, GLuint* ids);
    using Fn_DeleteQueries         = void (*)(GLsizei n, const GLuint* ids);
    using Fn_QueryCounter          = void (*)(GLuint id, GLenum target);
    using Fn_GetQueryObjectui64v   = void (*)(GLuint id, GLenum pname, GLuint64* params);
    // The barrier bits a compute dispatch needs (storage writes -> later draws reading them, and
    // args buffers an indirect draw consumes).
    constexpr GLbitfield kComputeBarrierBits = GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT;

    // Push constants: the RESERVED uniform-block binding point the emulated TitanPush block
    // binds at (GL 3.3 guarantees 36 UBO binding points; the user layouts' blocks take 0..N-1 and
    // the state cache tracks 0..15, so 15 is inside both and far above any real layout's count).
    constexpr GLuint kPushBindingGL = 15;
}
