// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "RHI/Export.hpp"
#include "RHI/CommandStream.hpp"
#include "RHI/Device.hpp"
#include "RHI/DeferredDeletion.hpp"
#include "RHI/HandlePool.hpp"

namespace rhi::Null {
    // The simulated query-pool record (defined here so the test accessor below can name it).
    struct QueryPoolRecord {
        QueryPoolDesc desc;
        std::vector<uint64_t> timestamps; // nanoseconds since the process start (the simulated GPU clock)
        std::vector<PipelineStats> stats; // one PipelineStats per query slot
        std::vector<uint8_t> written;      // 1 after the slot was written / queried
    };

    // A device with no GPU. It keeps real resource tables (generational handles, deferred
    // destruction, frame counting) and records what was submitted, so the renderer layer can be
    // tested and run in CI with no window, driver or GPU. It does NOT validate: wrap it in a
    // ValidationDevice (DeviceConfig::enableValidation) to get checks.
    class RHI_API NullDevice final : public IDevice {
        public:
        explicit NullDevice(const DeviceConfig& config = {}, uint32_t framesInFlight = 2);
        ~NullDevice() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::None; }
        // R4: the Null device answers the native-texture query with a self-identifying sentinel
        // (the raw handle value in both slots): the conformance suite proves the validation
        // wrapper FORWARDS this call; API-specific consumers still refuse it (api stays None).
        NativeTextureHandles GetTextureNative(TextureHandle texture) const override {
            NativeTextureHandles out;
            if (!m_textures.Contains(texture)) return out; // a dead handle refuses like every backend
            out.api = GraphicsAPI::None;
            out.resource = out.view = static_cast<uint64_t>(texture.value);
            return out;
        }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        DeviceCaps& MutableCaps() { return m_caps; } // tests: pretend to be a stricter device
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

        void Destroy(BufferHandle h) override { Release(m_buffers, h); }
        void Destroy(TextureHandle h) override { Release(m_textures, h); }
        void Destroy(SamplerHandle h) override { Release(m_samplers, h); }
        void Destroy(ShaderHandle h) override { Release(m_shaders, h); }
        void Destroy(BindLayoutHandle h) override { Release(m_bindLayouts, h); }
        void Destroy(PipelineLayoutHandle h) override { Release(m_pipelineLayouts, h); }
        void Destroy(BindGroupHandle h) override { Release(m_bindGroups, h); }
        void Destroy(PipelineHandle h) override { Release(m_pipelines, h); }
        void Destroy(ComputePipelineHandle h) override { Release(m_computePipelines, h); }
        void Destroy(QueryPoolHandle h) override { Release(m_queryPools, h); }

        // M0: the simulated query pools. Timestamps come from the CPU's steady clock (a device
        // with no GPU measures the submission's execution with the only clock it has); the
        // pipeline statistics count what the recorded stream knows (see Submit).
        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery = 0, uint32_t count = 0) override;
        PipelineStats ResolveStats(QueryPoolHandle h) override;
        void ResetQueryPool(QueryPoolHandle h) override;

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;
        // The Null "GPU" is the CPU: the bytes exist the moment they are asked for, so the
        // callback runs synchronously (caps.asyncReadback stays false — the real async road is
        // the WebGPU mapAsync one; this keeps the callback API itself testable headlessly).
        void ReadBufferAsync(BufferHandle buffer, uint64_t offset, uint64_t size,
                             std::function<void(std::vector<std::byte>)> onReady) override;
        DeviceStats GetStats() const override;

        // ---- Phase 4: loss / leak diagnostics --------------------------------------------------------
        // The same flag a real device loss sets: once lost, BeginFrame / Submit / Acquire keep
        // running (the app's frame loop must not crash) but nothing is recorded or created.
        bool IsDeviceLost() const override { return m_lost; }
        void InjectDeviceLossForTesting() override;
        // Live resources by kind + descriptor name — the shutdown leak report.
        std::vector<std::string> DescribeLiveResources() const override;
        // ---- Phase 6: the last N submitted streams as readable command traces ------------------------
        std::vector<std::string> RecentFrameTraces() const override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void EndFrame() override;
        void WaitIdle() override;

        uint32_t FramesInFlight() const override { return m_framesInFlight; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // ---- inspection (tests) -------------------------------------------------------------
        // Everything handed to Submit(), oldest first. One entry per submitted command list.
        const std::vector<CommandStream>& Submitted() const { return m_submitted; }
        void ClearSubmitted() { m_submitted.clear(); m_passNameStorage.clear(); }

        // Objects the "GPU" still holds: live ones plus destroyed ones whose deferred release has not run yet.
        size_t LiveGpuObjects() const { return m_liveGpuObjects; }
        size_t PendingDestroys() const { return m_deferred.Pending(); }

        size_t BufferCount() const { return m_buffers.Size(); }
        size_t TextureCount() const { return m_textures.Size(); }
        size_t PipelineCount() const { return m_pipelines.Size(); }
        size_t BindGroupCount() const { return m_bindGroups.Size(); }
        size_t ComputePipelineCount() const { return m_computePipelines.Size(); }

        // The bytes the CPU wrote (initial data / WriteBuffer). nullptr for a dead handle.
        const std::vector<std::byte>* BufferContents(BufferHandle h) const;
        // The descriptor a live texture was created with (nullptr for a dead handle).
        const TextureDesc* DescribeTexture(TextureHandle h) const { const TextureRecord* r = m_textures.Get(h); return r ? &r->desc : nullptr; }
        // The description a live buffer was created with (nullptr for a dead handle).
        const BufferDesc* DescribeBuffer(BufferHandle h) const { const BufferRecord* r = m_buffers.Get(h); return r ? &r->desc : nullptr; }
        // The description a live sampler was created with (nullptr for a dead handle).
        const SamplerDesc* DescribeSampler(SamplerHandle h) const { const SamplerRecord* r = m_samplers.Get(h); return r ? &r->desc : nullptr; }
        // The description a live pipeline was created with (nullptr for a dead handle).
        const RenderPipelineDesc* DescribePipeline(PipelineHandle h) const { const PipelineRecord* r = m_pipelines.Get(h); return r ? &r->desc : nullptr; }
        // Bytes uploaded to a texture so far (initial data + WriteTexture).
        size_t TextureBytesWritten(TextureHandle h) const;
        // The simulated query pool a live handle refers to (nullptr for a dead handle); tests
        // read the recorded timestamps / counters through this.
        const QueryPoolRecord* DescribeQueryPool(QueryPoolHandle h) const { return m_queryPools.Get(h); }

        private:

        struct BufferRecord { BufferDesc desc; std::string name; std::vector<std::byte> contents; };
        struct TextureRecord { TextureDesc desc; std::string name; size_t bytesWritten = 0; };
        struct SamplerRecord { SamplerDesc desc; };
        struct ShaderRecord { ShaderStage stage; size_t codeBytes; };
        struct BindLayoutRecord { BindLayoutDesc desc; };
        struct PipelineLayoutRecord { PipelineLayoutDesc desc; };
        struct BindGroupRecord { BindGroupDesc desc; };
        struct PipelineRecord { RenderPipelineDesc desc; };
        struct ComputePipelineRecord { ComputePipelineDesc desc; };
        template <typename Tag, typename T>
        Handle<Tag> Create(HandlePool<Tag, T>& pool, T record) {
            Handle<Tag> h = pool.Allocate(std::move(record));
            if (h) ++m_liveGpuObjects;
            return h;
        }
        template <typename Tag, typename T>
        void Release(HandlePool<Tag, T>& pool, Handle<Tag> h) {
            if (!pool.Free(h)) return;
            m_deferred.Defer([this] { --m_liveGpuObjects; }); // the "GPU object" dies N frames later
        }

        DeviceConfig m_config;
        DeviceCaps m_caps;
        uint32_t m_framesInFlight;
        uint64_t m_frameIndex = 0;
        bool m_inFrame = false;
        bool m_lost = false;           // Phase 4 fault injection / loss simulation
        size_t m_liveGpuObjects = 0;

        HandlePool<BufferTag, BufferRecord> m_buffers;
        HandlePool<TextureTag, TextureRecord> m_textures;
        HandlePool<SamplerTag, SamplerRecord> m_samplers;
        HandlePool<ShaderTag, ShaderRecord> m_shaders;
        HandlePool<BindLayoutTag, BindLayoutRecord> m_bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRecord> m_pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRecord> m_bindGroups;
        HandlePool<PipelineTag, PipelineRecord> m_pipelines;
        HandlePool<ComputePipelineTag, ComputePipelineRecord> m_computePipelines;
        HandlePool<QueryPoolTag, QueryPoolRecord> m_queryPools;

        std::vector<CommandStream> m_submitted;
        std::deque<std::deque<std::string>> m_passNameStorage; // per submitted stream: backings for
            // the recorded pass names (the descs' `name` pointers point into these strings)
        DeferredDeletion m_deferred; // declared last: destroyed first, its callbacks touch the members above
    };

    // Swapchain with a simulated surface: Resize swaps the back-buffer texture, OnSurfaceLost makes
    // Acquire return nullopt until OnSurfaceCreated, a 0x0 size means "minimized".
    class NullSwapchain final : public ISwapchain {
        public:
        NullSwapchain(IDevice& device, const SwapchainDesc& desc);
        ~NullSwapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override;
        void OnSurfaceLost() override { m_surface = false; }
        void OnSurfaceCreated() override { m_surface = true; }
        bool HasSurface() const override { return m_surface; }
        Format GetFormat() const override { return m_format; }
        bool IsSrgbEncoded() const override { return IsSrgbFormat(m_format); }

        uint32_t PresentCount() const { return m_presented; }

        private:
        void Recreate();

        IDevice& m_device;
        Format m_format;
        uint32_t m_width, m_height;
        bool m_surface = true;
        bool m_acquired = false;
        uint32_t m_presented = 0;
        TextureHandle m_backBuffer;
    };
}
