// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <utility>

#include <webgpu/webgpu.h>

namespace rhi::WebGPU {
    template <typename T, void (*Release)(T)>
    class Ref {
        public:
        Ref() = default;
        explicit Ref(T handle) : m_handle(handle) {}
        ~Ref() { reset(); }
        Ref(const Ref&) = delete;
        Ref& operator=(const Ref&) = delete;
        Ref(Ref&& other) noexcept : m_handle(std::exchange(other.m_handle, nullptr)) {}
        Ref& operator=(Ref&& other) noexcept {
            if (this != &other) { reset(); m_handle = std::exchange(other.m_handle, nullptr); }
            return *this;
        }
        void reset(T handle = nullptr) { if (m_handle) Release(m_handle); m_handle = handle; }
        T get() const { return m_handle; }
        explicit operator bool() const { return m_handle != nullptr; }

        private:
        T m_handle = nullptr;
    };

    using InstanceRef = Ref<WGPUInstance, wgpuInstanceRelease>;
    using SurfaceRef = Ref<WGPUSurface, wgpuSurfaceRelease>;
    using AdapterRef = Ref<WGPUAdapter, wgpuAdapterRelease>;
    using DeviceRef = Ref<WGPUDevice, wgpuDeviceRelease>;
    using QueueRef = Ref<WGPUQueue, wgpuQueueRelease>;
    using BufferRef = Ref<WGPUBuffer, wgpuBufferRelease>;
    using TextureRef = Ref<WGPUTexture, wgpuTextureRelease>;
    using TextureViewRef = Ref<WGPUTextureView, wgpuTextureViewRelease>;
    using SamplerRef = Ref<WGPUSampler, wgpuSamplerRelease>;
    using ShaderModuleRef = Ref<WGPUShaderModule, wgpuShaderModuleRelease>;
    using BindGroupRef = Ref<WGPUBindGroup, wgpuBindGroupRelease>;
    using BindGroupLayoutRef = Ref<WGPUBindGroupLayout, wgpuBindGroupLayoutRelease>;
    using PipelineLayoutRef = Ref<WGPUPipelineLayout, wgpuPipelineLayoutRelease>;
    using RenderPipelineRef = Ref<WGPURenderPipeline, wgpuRenderPipelineRelease>;
    using ComputePipelineRef = Ref<WGPUComputePipeline, wgpuComputePipelineRelease>;
    using ComputePassEncoderRef = Ref<WGPUComputePassEncoder, wgpuComputePassEncoderRelease>;
    // M0: query sets (the timestamp-query feature).
    using QuerySetRef = Ref<WGPUQuerySet, wgpuQuerySetRelease>;
}