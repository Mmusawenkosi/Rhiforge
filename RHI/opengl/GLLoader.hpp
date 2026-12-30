// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    #define RHI_GLES 1
    #include <GLES3/gl3.h>
    #include <GLES2/gl2ext.h>
#else
    #if defined(RHI_GLAD2)
        #include <glad/gl.h>
    #else
        #include <glad/glad.h>
    #endif
#endif

namespace rhi::GL {
#if defined(RHI_GLES)
    // On Android the symbols come from libGLESv3.so, in the browser from Emscripten's GL library:
    // no runtime loader needed.
    inline bool LoadGLFunctions(void* (*)(const char*)) { return true; }
#else
    // glad1 declares gladLoadGLLoader(GLADloadproc); glad2 replaced it with
    // gladLoadGL(GLADloadfunc) — same signature shape, different names. GLAD_API_CALL exists
    // only in glad2's header, which picks the branch; either generation loads.
    inline bool LoadGLFunctions(void* (*getProc)(const char*)) {
#if defined(GLAD_API_CALL)
        return gladLoadGL(reinterpret_cast<GLADloadfunc>(getProc)) != 0;
#else
        return gladLoadGLLoader(reinterpret_cast<GLADloadproc>(getProc)) != 0;
#endif
    }
#endif
}
