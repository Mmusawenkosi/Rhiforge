// SPDX-License-Identifier: Apache-2.0
#pragma once

// Writes the .rshader image ShaderPack::Parse reads. Needs no Slang, so it is testable everywhere.

#include <string>

#include "RHI/ShaderPack.hpp"

namespace rhi::slangc {
    inline std::string WritePack(const ShaderPack& pack) {
        const char* kinds[] = {"uniform", "storage", "texture", "depth", "sampler", "image"}; // ShaderPack::Kind order
        std::string head = "RSHADER 2\n", body;
        const auto num = [](uint64_t v) { return std::to_string(v); };
        for (const auto& r : pack.resources) {
            std::string stages;
            if ((r.stages & ShaderStage::Vertex) != ShaderStage::None) stages += 'v';
            if ((r.stages & ShaderStage::Fragment) != ShaderStage::None) stages += 'f';
            if ((r.stages & ShaderStage::Compute) != ShaderStage::None) stages += 'c';
            head += "res " + num(r.set) + " " + num(r.binding) + " " + kinds[static_cast<int>(r.kind)] + " " + stages + " " + r.name + "\n";
            if (r.viewDimension != TextureViewDimension::D2) {
                const char* dim = r.viewDimension == TextureViewDimension::D2Array ? "2darray" : r.viewDimension == TextureViewDimension::Cube ? "cube" : "3d";
                head += "dim " + num(r.set) + " " + num(r.binding) + " " + dim + "\n";
            }
            if (r.count != 1) head += "count " + num(r.set) + " " + num(r.binding) + " " + num(r.count) + "\n";
            if (r.kind == ShaderPack::Kind::StorageTexture) {
                const char* format = r.storageFormat == Format::RGBA16Float ? "rgba16f" : r.storageFormat == Format::RGBA32Float ? "rgba32f" : "rgba8";
                head += "format " + num(r.set) + " " + num(r.binding) + " " + format + "\n";
            }
        }
        for (const auto& v : pack.vertexInputs) {
            const char* format = v.format == VertexFormat::Float32 ? "float1" : v.format == VertexFormat::Float32x2 ? "float2"
                               : v.format == VertexFormat::Float32x3 ? "float3" : v.format == VertexFormat::Float32x4 ? "float4" : "uint1";
            head += "vin " + num(v.location) + " " + format + " " + v.name + "\n";
        }
        if (pack.pushSize) head += "push " + num(pack.pushSize) + "\n";
        if (pack.IsCompute()) head += "threads " + num(pack.threads[0]) + " " + num(pack.threads[1]) + " " + num(pack.threads[2]) + "\n";
        for (const auto& b : pack.blobs) {
            head += "blob " + b.target + " " + b.stage + " " + b.entry + " " + num(body.size()) + " " + num(b.data.size()) + "\n";
            body += b.data;
        }
        return head + "end\n" + body;
    }
}
