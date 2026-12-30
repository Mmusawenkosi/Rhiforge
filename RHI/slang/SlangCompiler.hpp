// SPDX-License-Identifier: Apache-2.0
#pragma once

// Compiles one .slang file into an .rshader pack through the Slang API, with Slang's reflection.
// SPIR-V is the reference layout. HLSL, WGSL, GLSL and (optionally) DXIL are added when they can be
// made to match it; otherwise the target is left out with a warning (an error with `strict`).
// Text is never rewritten: D3D needs `: register(xB, spaceS)` and `: TEXCOORDn` in the source.

#include <string>
#include <vector>

namespace rhi::slangc {
    struct Request {
        std::string sourcePath;
        std::string vertex, fragment; // both, for a graphics pack
        std::string compute;          // or this alone
        std::vector<std::string> includes;
        std::vector<std::string> defines; // NAME or NAME=VALUE
        bool dxil = false;                // also precompile DXIL for D3D12 (needs dxcompiler and dxil)
        bool strict = false;              // a target that cannot be produced fails the compile
    };
    struct Result {
        bool ok = false;
        std::string error; // Slang's diagnostics, or what this compiler does not support yet
        std::string pack;
        std::vector<std::string> warnings;
    };
    Result Compile(const Request& request);
}
