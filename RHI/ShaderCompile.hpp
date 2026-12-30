// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI-S1 (the plan's section 5 sub-milestone): ONE entry point that takes Slang source + the
// target list + entry points and returns bytecode + reflection, for every backend language the
// RHI speaks. It drives the offline compiler (tools/rhi_shaderc.py, which wraps slangc +
// spirv-cross) and hands the result back as a parsed ShaderPack: the SAME resource list serves
// every target in the pack — that single-source-of-truth layout is what S2's golden tests pin.
//
//     rhi::shaderc::CompileRequest request;
//     request.sourcePath = "shaders/tint.slang";
//     auto result = rhi::shaderc::Compile(request);
//     for (const auto& blob : result.pack.blobs) use(blob.target, blob.stage, blob.data);
//     // result.pack.resources: (set, binding, kind, stages, name) — identical across targets
//
// Tools are discovered in this order: the explicit path in the request, the TITAN_RHI_SHADERC_PY
// / TITAN_SLANGC / TITAN_SPIRV_CROSS environment variables, then the PATH. A machine without the
// Vulkan SDK fails the compile with the compiler's own message (never silently).

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "RHI/ShaderPack.hpp"

namespace rhi::shaderc {

    // Which blob flavors rhi_shaderc.py may emit (it always emits SPIR-V: the reference layout).
    enum class Target : uint8_t { Spirv, Hlsl, Wgsl, Glsl330, Glsl300es };

    [[nodiscard]] const char* TargetName(Target target) noexcept;

    struct CompileRequest {
        std::string sourcePath;                 // the .slang file (the compiler reads it from disk)
        std::string vertEntry = "vertMain";
        std::string fragEntry = "fragMain";
        std::vector<std::string> defines;       // -D flags, verbatim
        std::vector<std::string> includes;      // -I flags, verbatim
        // Optional explicit tool paths (see the header comment for the full discovery order).
        std::string pythonPath;                 // default: "python3" (POSIX) / "python" (Windows)
        std::string shadercPyPath;              // the rhi_shaderc.py tool
        std::string slangcPath;
        std::string spirvCrossPath;
        // Compile-time guard: the portable push-constant limit the tool enforces (128 bytes).
        bool failOnMissingTools = true;         // false: return ok=false with the tool error text
    };

    struct CompileOutput {
        bool ok = false;
        std::string error;                      // the compiler's own text on ok=false (file + line)
        ShaderPack pack;                        // parsed reflection + every target's blobs
        std::vector<std::byte> packBytes;       // the .rshader image as written (ready for disk)
    };

    // Compiles once for every target rhi_shaderc.py supports (the tool decides what the sources
    // can produce — storage-buffer shaders emit no GLSL, exactly like the engine's packs).
    [[nodiscard]] CompileOutput Compile(const CompileRequest& request);

    // The tool invocation, factored out so tests can drive it without a .slang file on disk
    // (they pass a pre-written output path through `packBytesOut`).
    namespace detail {
        // Quoting for one CreateProcess argument (Windows). Portable so it is tested everywhere.
        [[nodiscard]] std::string QuoteWindowsArg(const std::string& arg);
        [[nodiscard]] bool RunShadercTool(const CompileRequest& request, const std::string& outputTempPath,
                                          std::string& error);
    }
}
