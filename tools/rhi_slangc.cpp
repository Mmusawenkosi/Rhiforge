// SPDX-License-Identifier: Apache-2.0
// rhi_slangc in.slang -o out.rshader (--vert E --frag E | --comp E) [-I dir] [-D NAME[=V]]
#include <cstdio>
#include <fstream>

#include "RHI/slang/SlangCompiler.hpp"

int main(int argc, char** argv) {
    rhi::slangc::Request request;
    std::string output;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "-o" && more) output = argv[++i];
        else if (a == "--vert" && more) request.vertex = argv[++i];
        else if (a == "--frag" && more) request.fragment = argv[++i];
        else if (a == "--comp" && more) request.compute = argv[++i];
        else if (a == "-I" && more) request.includes.push_back(argv[++i]);
        else if (a == "-D" && more) request.defines.push_back(argv[++i]);
        else if (a == "--dxil") request.dxil = true;
        else if (a == "--strict") request.strict = true;
        else request.sourcePath = a;
    }
    if (request.sourcePath.empty() || output.empty()) {
        std::fputs("usage: rhi_slangc in.slang -o out.rshader (--vert E --frag E | --comp E) [-I dir] [-D NAME[=V]] [--dxil] [--strict]\n", stderr);
        return 2;
    }
    const auto result = rhi::slangc::Compile(request);
    for (const auto& warning : result.warnings) std::fprintf(stderr, "%s: warning: %s\n", request.sourcePath.c_str(), warning.c_str());
    if (!result.ok) {
        std::fprintf(stderr, "%s: error: %s\n", request.sourcePath.c_str(), result.error.c_str());
        return 1;
    }
    std::ofstream file(output, std::ios::binary);
    file.write(result.pack.data(), static_cast<std::streamsize>(result.pack.size()));
    return file.good() ? 0 : 1;
}
