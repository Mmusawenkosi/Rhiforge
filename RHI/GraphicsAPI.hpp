// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstdint>

namespace rhi {
    // WebGL1 is appended (never inserted): the numeric values of the older entries are stable.
    // It is the browser-only OpenGL ES 2.0 / WebGL 1.0 fallback (RHI/webgl1). D3D11 is appended after it
    // (Windows-only, RHI/d3d11): the Direct3D 11 backend for GPUs / drivers / VMs without D3D12 or Vulkan.
    // Software (appended last, like the others) is the pure-CPU rasterizer backend (RHI/software): no GPU, driver or
    // window API needed; shaders are C++ programs looked up by name (RHI/software/SoftwareShader.hpp).
    enum class GraphicsAPI : uint8_t { None, Vulkan, OpenGL, WebGPU, D3D12, WebGL1, D3D11, Software };

    inline const char* ToString(GraphicsAPI api) {
        switch (api) {
            case GraphicsAPI::Vulkan: return "Vulkan";
            case GraphicsAPI::OpenGL: return "OpenGL";
            case GraphicsAPI::WebGPU: return "WebGPU";
            case GraphicsAPI::D3D12: return "D3D12";
            case GraphicsAPI::WebGL1: return "WebGL1";
            case GraphicsAPI::D3D11: return "D3D11";
            case GraphicsAPI::Software: return "Software";
            default:                  return "None";
        }
    }
}
