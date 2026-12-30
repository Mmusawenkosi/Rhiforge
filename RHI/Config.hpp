// SPDX-License-Identifier: Apache-2.0
// RhiForge - which backends this build contains.
//
// Every RHI_HAS_<API> is always defined, to 1 or 0, so it is safe in `#if RHI_HAS_VULKAN`. The build defines the ones
// it wants. Two spellings are honoured, in this order:
//   * RHI_HAS_<API>     - defined by the standalone RhiForge CMake for every API (1 or 0): the library is the source
//                         of truth, so a consumer of the headers sees the same set of backends the library was built with.
//   * RHI_ENABLE_<API>  - the standalone switch spelling (RHI_BACKEND_VULKAN=ON -> RHI_HAS_VULKAN=1 via the target;
//                         an embedding build may define RHI_ENABLE_<API> directly). The engine historically used
//                         TITAN_ENABLE_<API>; its CMake now defines RHI_ENABLE_<API> alongside, so the library carries
//                         no engine macros.
// The Null backend is part of every build.
#pragma once

#ifndef RHI_HAS_NULL
    #define RHI_HAS_NULL 1
#endif

#ifndef RHI_HAS_VULKAN
    #if defined(RHI_ENABLE_VULKAN)
        #define RHI_HAS_VULKAN 1
    #else
        #define RHI_HAS_VULKAN 0
    #endif
#endif
#ifndef RHI_HAS_OPENGL
    #if defined(RHI_ENABLE_OPENGL)
        #define RHI_HAS_OPENGL 1
    #else
        #define RHI_HAS_OPENGL 0
    #endif
#endif
#ifndef RHI_HAS_WEBGL1
    #if defined(RHI_ENABLE_WEBGL1)
        #define RHI_HAS_WEBGL1 1
    #else
        #define RHI_HAS_WEBGL1 0
    #endif
#endif
#ifndef RHI_HAS_WEBGPU
    #if defined(RHI_ENABLE_WEBGPU)
        #define RHI_HAS_WEBGPU 1
    #else
        #define RHI_HAS_WEBGPU 0
    #endif
#endif
#ifndef RHI_HAS_D3D12
    #if defined(RHI_ENABLE_D3D12)
        #define RHI_HAS_D3D12 1
    #else
        #define RHI_HAS_D3D12 0
    #endif
#endif
#ifndef RHI_HAS_D3D11
    #if defined(RHI_ENABLE_D3D11)
        #define RHI_HAS_D3D11 1
    #else
        #define RHI_HAS_D3D11 0
    #endif
#endif
// The Software (CPU rasterizer) backend has no dependencies, so unlike the GPU backends it is ON unless a build says no.
#ifndef RHI_HAS_SOFTWARE
    #if defined(RHI_ENABLE_SOFTWARE)
        #define RHI_HAS_SOFTWARE 1
    #else
        #define RHI_HAS_SOFTWARE 0
    #endif
#endif
