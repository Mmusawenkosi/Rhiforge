// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI WebGPU backend: shared includes. Built for the browser (emdawnwebgpu), Windows (Dawn / wgpu-native)
// and Android (Dawn). Every WebGPU call in this backend that the
// legacy renderer does not already make is listed in docs/RHI_ARCHITECTURE.md (section 13, Phase 4).

#include <string>

#include <webgpu/webgpu.h>

#include "RHI/webgpu/WebGPUHandles.hpp" // the RAII Ref<> wrappers (moved out of the deleted legacy renderer)

namespace rhi::Wgpu {
    template <typename T, void (*Release)(T)>
    using Ref = rhi::WebGPU::Ref<T, Release>;

    using InstanceRef = rhi::WebGPU::InstanceRef;
    using SurfaceRef = rhi::WebGPU::SurfaceRef;
    using AdapterRef = rhi::WebGPU::AdapterRef;
    using DeviceRef = rhi::WebGPU::DeviceRef;
    using QueueRef = rhi::WebGPU::QueueRef;
    using BufferRef = rhi::WebGPU::BufferRef;
    using TextureRef = rhi::WebGPU::TextureRef;
    using TextureViewRef = rhi::WebGPU::TextureViewRef;
    using SamplerRef = rhi::WebGPU::SamplerRef;
    using ShaderModuleRef = rhi::WebGPU::ShaderModuleRef;
    using BindGroupRef = rhi::WebGPU::BindGroupRef;
    using BindGroupLayoutRef = rhi::WebGPU::BindGroupLayoutRef;
    using PipelineLayoutRef = rhi::WebGPU::PipelineLayoutRef;
    using RenderPipelineRef = rhi::WebGPU::RenderPipelineRef;
    using ComputePipelineRef = rhi::WebGPU::ComputePipelineRef;
    using ComputePassEncoderRef = rhi::WebGPU::ComputePassEncoderRef;
    using QuerySetRef = rhi::WebGPU::QuerySetRef; // M0: the timestamp query sets

    inline WGPUStringView View(const char* text) { return WGPUStringView{text, WGPU_STRLEN}; }
    inline WGPUStringView View(const std::string& text) { return WGPUStringView{text.data(), text.size()}; }
    inline std::string FromView(WGPUStringView v) {
        if (!v.data) return {};
        return v.length == WGPU_STRLEN ? std::string(v.data) : std::string(v.data, v.length);
    }
}
