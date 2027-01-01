// SPDX-License-Identifier: Apache-2.0
#pragma once

// ONE entry point that takes Slang source + the
// target list + entry points and returns bytecode + reflection, for every backend language the
// RHI speaks. It drives the offline compiler (rhi_slangc) and hands the result back as a parsed ShaderPack: the SAME resource list serves
// every target in the pack — that single-source-of-truth layout is what the golden tests pin.
//
//     rhi::shaderc::CompileRequest request;
//     request.sourcePath = "shaders/tint.slang";
//     auto result = rhi::shaderc::Compile(request);
//     for (const auto& blob : result.pack.blobs) use(blob.target, blob.stage, blob.data);
//     // result.pack.resources: (set, binding, kind, stages, name) — identical across targets
//
// The compiler is found in this order: request.compilerPath, the TITAN_RHI_SLANGC environment variable,
// then the PATH. A missing compiler fails the compile with a message (never silently).

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "RHI/ShaderPack.hpp"

namespace rhi::shaderc {

    // Which blob flavors rhi_slangc may emit (it always emits SPIR-V: the reference layout).
    enum class Target : uint8_t { Spirv, Hlsl, Wgsl, Glsl330, Glsl300es };

    [[nodiscard]] const char* TargetName(Target target) noexcept;

    struct CompileRequest {
        std::string sourcePath;                 // the .slang file (the compiler reads it from disk)
        std::string vertEntry = "vertMain";
        std::string fragEntry = "fragMain";
        std::vector<std::string> defines;       // -D flags, verbatim
        std::vector<std::string> includes;      // -I flags, verbatim
        std::string compilerPath;               // rhi_slangc; empty = see the header comment
    };

    struct CompileOutput {
        bool ok = false;
        std::string error;                      // the compiler's own text on ok=false (file + line)
        ShaderPack pack;                        // parsed reflection + every target's blobs
        std::vector<std::byte> packBytes;       // the .rshader image as written (ready for disk)
    };

    // Compiles once for every target rhi_slangc can produce from the source. A target it
    // cannot produce is left out of the pack and logged as a warning.
    [[nodiscard]] CompileOutput Compile(const CompileRequest& request);

    // The tool invocation, factored out so tests can drive it without a .slang file on disk
    // (they pass a pre-written output path through `packBytesOut`).
    namespace detail {
        // Quoting for one CreateProcess argument (Windows). Portable so it is tested everywhere.
        [[nodiscard]] std::string QuoteWindowsArg(const std::string& arg);
        [[nodiscard]] bool RunCompiler(const CompileRequest& request, const std::string& outputTempPath,
                                          std::string& error);
    }
}
