// SPDX-License-Identifier: Apache-2.0
#pragma once

// Creates a vertex and a fragment shader from a graphics .rshader pack. The caller owns both.

#include <span>
#include <string>

#include "RHI/Device.hpp"
#include "RHI/ShaderPack.hpp"

namespace examples {
    inline bool CreateShaders(rhi::IDevice& device, rhi::GraphicsAPI api, std::span<const unsigned char> image,
                              const char* name, rhi::ShaderHandle& vertex, rhi::ShaderHandle& fragment,
                              bool openglES = false) {
        const rhi::ShaderPack pack = rhi::ShaderPack::Parse(std::as_bytes(image));
        const char* target = "spirv"; // Vulkan; Software and Null ignore the bytes
        rhi::ShaderLanguage language = rhi::ShaderLanguage::SPIRV;
        switch (api) {
            case rhi::GraphicsAPI::D3D11:
            case rhi::GraphicsAPI::D3D12: target = "hlsl"; language = rhi::ShaderLanguage::HLSL; break;
            case rhi::GraphicsAPI::WebGPU: target = "wgsl"; language = rhi::ShaderLanguage::WGSL; break;
            case rhi::GraphicsAPI::OpenGL:
                target = openglES ? "glsl300es" : "glsl330";
                language = openglES ? rhi::ShaderLanguage::GLSL_ES : rhi::ShaderLanguage::GLSL;
                break;
            case rhi::GraphicsAPI::WebGL1: target = "glsl100es"; language = rhi::ShaderLanguage::GLSL_ES; break;
            default: break;
        }
        const auto create = [&](rhi::ShaderStage stage, const char* stageName) {
            const rhi::ShaderPack::Blob* blob = pack.Find(target, stageName);
            if (!blob) return rhi::ShaderHandle{};
            std::string entry = blob->entry; // "vertex,fragment" when one module holds both
            if (const size_t comma = entry.find(','); comma != std::string::npos)
                entry = stage == rhi::ShaderStage::Vertex ? entry.substr(0, comma) : entry.substr(comma + 1);
            rhi::ShaderDesc desc;
            desc.stage = stage;
            desc.language = language;
            desc.code = std::as_bytes(std::span(blob->data.data(), blob->data.size()));
            desc.entryPoint = entry.c_str();
            desc.name = name;
            return device.CreateShader(desc);
        };
        vertex = create(rhi::ShaderStage::Vertex, "vert");
        fragment = create(rhi::ShaderStage::Fragment, "frag");
        return vertex && fragment;
    }
}
