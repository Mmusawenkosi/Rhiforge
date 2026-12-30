// SPDX-License-Identifier: Apache-2.0
// RhiForge - symbol visibility.
//
// RHI_API marks what a SHARED build of the library exports (a DLL / .so built with hidden visibility by default). It is
// empty in a static build, which is the default and what the engine uses.
//
//   building the shared library : define RHI_SHARED and RHI_BUILDING
//   using the shared library    : define RHI_SHARED (the CMake package does this for you)
//   static build                : define nothing
#pragma once

#if defined(RHI_SHARED)
    #if defined(_WIN32) || defined(__CYGWIN__)
        #if defined(RHI_BUILDING)
            #define RHI_API __declspec(dllexport)
        #else
            #define RHI_API __declspec(dllimport)
        #endif
    #elif defined(__GNUC__) || defined(__clang__)
        #define RHI_API __attribute__((visibility("default")))
    #else
        #define RHI_API
    #endif
#else
    #define RHI_API
#endif
