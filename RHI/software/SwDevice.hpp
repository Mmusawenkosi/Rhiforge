// SPDX-License-Identifier: Apache-2.0
// Software backend - a complete IDevice that renders on the CPU. See docs/SOFTWARE_BACKEND.md.
#pragma once

#include <memory>

#include "RHI/Device.hpp"
#include "RHI/software/SwExecutor.hpp"
#include "RHI/software/SwResources.hpp"
#include "RHI/software/SwThreads.hpp"

namespace rhi::Software {
    class SoftwareDevice final : public IDevice {
        public:
        explicit SoftwareDevice(const DeviceConfig& config);
        ~SoftwareDevice() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::Software; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;

        BufferHandle CreateBuffer(const BufferDesc&, std::span<const std::byte> initialData = {}) override;
        TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initialData = {}) override;
        SamplerHandle CreateSampler(const SamplerDesc&) override;
        ShaderHandle CreateShader(const ShaderDesc&) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc&) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc&) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc&) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc&) override;

        void Destroy(BufferHandle h) override { m_pools.buffers.Free(h); }
        void Destroy(TextureHandle h) override { m_pools.textures.Free(h); }
        void Destroy(SamplerHandle h) override { m_pools.samplers.Free(h); }
        void Destroy(ShaderHandle h) override { m_pools.shaders.Free(h); }
        void Destroy(BindLayoutHandle h) override { m_pools.bindLayouts.Free(h); }
        void Destroy(PipelineLayoutHandle h) override { m_pools.pipelineLayouts.Free(h); }
        void Destroy(BindGroupHandle h) override { m_pools.bindGroups.Free(h); }
        void Destroy(PipelineHandle h) override { m_pools.pipelines.Free(h); }
        void Destroy(ComputePipelineHandle h) override { m_pools.computePipelines.Free(h); }
        void Destroy(QueryPoolHandle h) override { m_pools.queryPools.Free(h); }

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        void WriteTextureMip(TextureHandle, uint32_t mip, std::span<const std::byte> data) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle, uint64_t offset = 0, uint64_t size = 0) override;
        void ReadBufferAsync(BufferHandle, uint64_t offset, uint64_t size, std::function<void(std::vector<std::byte>)> onReady) override;
        DeviceStats GetStats() const override;

        QueryPoolHandle CreateQueryPool(const QueryPoolDesc&) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle, uint32_t firstQuery = 0, uint32_t count = 0) override;
        PipelineStats ResolveStats(QueryPoolHandle) override;
        void ResetQueryPool(QueryPoolHandle) override;

        bool IsDeviceLost() const override { return m_lost; }
        void InjectDeviceLossForTesting() override { m_lost = true; }
        std::vector<std::string> DescribeLiveResources() const override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void EndFrame() override {}
        void WaitIdle() override {} // every Submit has finished by the time it returns

        uint32_t FramesInFlight() const override { return 2; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // For the swapchain: CPU time spent executing this frame's command lists, and the worker pool (for the upscale).
        float FrameRenderMs() const { return static_cast<float>(m_frameRenderNs) * 1e-6f; }
        WorkerPool& Workers() { return *m_workers; }

        // For the swapchain / tests: the CPU-side image of a texture (nullptr for a dead handle).
        const SwTexture* TextureRecord(TextureHandle h) const { return m_pools.textures.Get(h); }

        private:
        friend class SoftwareCommandList;
        DeviceConfig m_config;
        DeviceCaps m_caps;
        SwPools m_pools;
        std::unique_ptr<WorkerPool> m_workers;
        std::unique_ptr<Executor> m_executor;
        uint64_t m_frameIndex = 0;
        bool m_lost = false;
        uint64_t m_uploadBytes = 0;
        uint64_t m_frameRenderNs = 0;
        DeviceStats::Counters m_lastCounters;
    };

    std::unique_ptr<IDevice> CreateSoftwareDevice(const DeviceConfig& config, NativeWindow* window);
}
