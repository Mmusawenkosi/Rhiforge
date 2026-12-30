// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <memory>
#include <string>

#include "RHI/Device.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/webgpu/WgpuCommon.hpp"

#include "RHI/NativeWindow.hpp"

namespace rhi::Wgpu {
    class WgpuCommandList;
    class WgpuSwapchain;

    // Blocks (Asyncify / JSPI in the browser, event pumping on Dawn) until an adapter and a device exist.
    // Throws std::runtime_error if WebGPU is missing, so Application can report it or fall back.
    std::unique_ptr<IDevice> CreateWgpuDevice(const DeviceConfig& config, NativeWindow& window);

    // The WebGPU RHI device. WebGPU reference-counts every object and keeps the ones submitted commands
    // use alive, so Destroy() can release immediately (no deferred deletion) and one frame is "in flight"
    // as far as the renderer's per-frame buffers are concerned (writes are queue-ordered).
    class WgpuDevice final : public IDevice {
        public:
        WgpuDevice(const DeviceConfig& config, NativeWindow& window);
        ~WgpuDevice() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::WebGPU; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;
        NativeDeviceHandles GetNativeHandles() const override;
    NativeTextureHandles GetTextureNative(TextureHandle texture) const override;

        BufferHandle CreateBuffer(const BufferDesc&, std::span<const std::byte> initialData = {}) override;
        TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initialData = {}) override;
        SamplerHandle CreateSampler(const SamplerDesc&) override;
        ShaderHandle CreateShader(const ShaderDesc&) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc&) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc&) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc&) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc&) override;

        void Destroy(BufferHandle h) override { m_buffers.Free(h); }
        void Destroy(TextureHandle h) override { m_textures.Free(h); }
        void Destroy(SamplerHandle h) override { m_samplers.Free(h); }
        void Destroy(ShaderHandle h) override { m_shaders.Free(h); }
        void Destroy(BindLayoutHandle h) override { m_bindLayouts.Free(h); }
        void Destroy(PipelineLayoutHandle h) override { m_pipelineLayouts.Free(h); }
        void Destroy(BindGroupHandle h) override { m_bindGroups.Free(h); }
        void Destroy(PipelineHandle h) override { m_pipelines.Free(h); }
        void Destroy(ComputePipelineHandle h) override { m_computePipelines.Free(h); }
        void Destroy(QueryPoolHandle h) override { m_queryPools.Free(h); }

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        // R1: native builds (wgpu-native / Dawn) block here: copy into a MapRead staging
        // buffer, then pump wgpuInstanceProcessEvents until the mapAsync callback lands (the
        // same cooperative wait the query resolve uses). The browser keeps the async-only
        // road (ReadBufferAsync + Pump): caps.readback is false there.
        std::vector<std::byte> ReadBufferSync(BufferHandle h, uint64_t offset = 0, uint64_t size = 0) override;
        // M0: the async readback road — mapAsync with a MapRead buffer, delivered by Pump(). The
        // caller keeps Pumping (once a frame at least) until onReady has run.
        void ReadBufferAsync(BufferHandle buffer, uint64_t offset, uint64_t size,
                              std::function<void(std::vector<std::byte>)> onReady) override;
        // Pumps the instance's event loop: the only place pending mapAsync / request callbacks
        // can run on a native build (the browser's page loop does it between frames).
        void Pump() override;

        // ---- M0: query pools (the timestamp-query feature; pipeline statistics have no
        // WebGPU equivalent — caps.pipelineStatistics stays false, validation refuses such a pool).
        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery = 0, uint32_t count = 0) override;
        void ResetQueryPool(QueryPoolHandle h) override;
        DeviceStats GetStats() const override;

        // ---- Phase 4: loss / leak diagnostics --------------------------------------------------------
        bool IsDeviceLost() const override { return m_deviceLost; }
        void InjectDeviceLossForTesting() override; // flips m_deviceLost + logs, like the real callback
        std::vector<std::string> DescribeLiveResources() const override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override { ++m_frameIndex; }
        void Submit(ICommandList& commands) override;
        void EndFrame() override;
        void WaitIdle() override;

        uint32_t FramesInFlight() const override { return 1; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // ---- used by WgpuSwapchain --------------------------------------------------------------
        WGPUInstance Instance() const { return m_instance.get(); }
        WGPUAdapter Adapter() const { return m_adapter.get(); }
        WGPUDevice Device() const { return m_device.get(); }
        WGPUQueue Queue() const { return m_queue.get(); }
        WGPUSurface Surface() const { return m_surface.get(); }
        bool IsLost() const { return m_deviceLost; }
        bool Vsync() const { return m_vsync; }
        uint32_t MaxTextureDimension() const { return m_caps.maxTexture2D; }
        void CreateSurface();   // (re)creates the surface from the window (Android: after the OS handed the window back)
        void ReleaseSurface();
        void SetSurfaceInfo(WGPUTextureFormat format, WGPUPresentMode presentMode) { m_surfaceFormat = format; m_presentMode = presentMode; }
        // The swapchain's per-frame texture as an RHI texture. Takes over the caller's reference.
        TextureHandle RegisterExternalTexture(WGPUTexture texture, const TextureDesc& desc);
        void UnregisterExternalTexture(TextureHandle handle) { m_textures.Free(handle); }

        private:
        friend class WgpuCommandList;

        struct BufferRec { BufferRef buffer; uint64_t size = 0; bool readback = false; }; // readback: MapRead | CopyDst
        struct TextureRec {
            TextureRef texture; TextureViewRef view; TextureDesc desc; bool external = false;
            // UploadTexture already wrote a complete CPU-built mip chain (RGBA8, not a render target):
            // the first GenerateMipmaps call on it is redundant and is skipped. `mutable`: the command
            // list only sees const records.
            mutable bool cpuMipChain = false;
        };
        struct SamplerRec { SamplerRef sampler; };
        struct ShaderRec { ShaderModuleRef module; std::string entryPoint; };
        struct BindLayoutRec { BindGroupLayoutRef layout; BindLayoutDesc desc; };
        struct PipelineLayoutRec {
            PipelineLayoutRef layout;
            // M0 push constants: when the layout declares ranges, the backend appends ONE extra
            // bind group (the shared dynamic-offset uniform at index sets.size()); the WGSL
            // convention names the block TitanPush at that group.
            uint32_t pushGroupIndex = UINT32_MAX;
        };
        struct BindGroupRec { BindGroupRef group; };
        struct PipelineRec {
            RenderPipelineRef pipeline; uint32_t stencilReference = 0; // M0: applied to the pass encoder at bind time
            PipelineLayoutHandle layout; // M0: the push-constants group index comes from its rec
        };
        struct ComputePipelineRec { ComputePipelineRef pipeline; PipelineLayoutHandle layout; };
        // M0: one timestamp query set per pool (the timestamp-query feature).
        struct QueryPoolRec { QuerySetRef querySet; QueryPoolDesc desc; };

        void RequestAdapterAndDevice();
        void FillCaps();
        void WriteBufferPadded(WGPUBuffer buffer, uint64_t offset, const std::byte* data, size_t size);
        // Level 0 from `data` (tightly packed); for 8-bit RGBA textures also the whole mip chain, built on the CPU.
        void UploadTexture(WGPUTexture texture, const TextureDesc& desc, std::span<const std::byte> data);

        // Phase 3 task 1: the internal GPU downsample pipeline GenerateMipmaps renders each mip
        // level from (built lazily once per device, released with the device). One pipeline per
        // filterable 8-bit format: the pipeline's colour-target format must EQUAL the texture's.
        static uint32_t MipFormatIndex(Format f); // RGBA8Unorm/RGBA8Srgb/BGRA8Unorm/BGRA8Srgb -> 0..3, else UINT32_MAX
        bool EnsureMipPipeline(Format format);
        WGPURenderPipeline MipPipeline(Format format) const { return m_mipPipelines[MipFormatIndex(format)].get(); }
        WGPUBindGroupLayout MipBindLayout() const { return m_mipBindLayout.get(); }
        WGPUSampler MipSampler() const { return m_mipSampler.get(); }
        // Depth resolve (core WebGPU has none): a fullscreen pass that copies sample 0 of the
        // multisampled depth into the single-sample target, like Vulkan's SAMPLE_ZERO mode.
        bool EnsureDepthResolvePipeline();
        WGPURenderPipeline DepthResolvePipeline() const { return m_depthResolvePipeline.get(); }
        WGPUBindGroupLayout DepthResolveBindLayout() const { return m_depthResolveLayout.get(); }

        // M0: the internal scaled-blit path. WebGPU has no blit API, so a blit is a
        // sample-and-draw through a dedicated pipeline; the rects are carried by a 32-byte
        // params uniform (dst NDC scale/offset, src UV scale/offset) written into a
        // dynamic-offset ring buffer. Same per-format pipeline pattern as the mip path.
        bool EnsureBlitPipeline(Format format);
        uint64_t WriteBlitParams(const float params[8]); // one ring slot, returns the bind's dynamic offset
        WGPUBindGroupLayout BlitBindLayout() const { return m_blitBindLayout.get(); }
        WGPURenderPipeline BlitPipeline(Format format) const { return m_blitPipelines[MipFormatIndex(format)].get(); }
        WGPUSampler BlitSampler(bool nearest) const { return m_blitSamplers[nearest ? 1 : 0].get(); }
        WGPUBuffer BlitUniforms() const { return m_blitUniforms.get(); }
        static constexpr uint32_t kBlitSlots = 64; // ring size; queue-ordered writes make reuse safe

        // M0: the shared push-constants bindings (built once, used by every layout that declares
        // ranges): a dynamic-offset uniform wrapping the same internal ring the blit params use
        // (a separate slot counter — no aliasing), and ONE shared bind group for every layout.
        bool EnsurePushBindings();
        uint64_t WritePushSlot(std::span<const std::byte> data); // zero-padded slot, returns the offset
        WGPUBindGroup PushBindGroup() const { return m_pushBindGroup.get(); }
        static constexpr uint32_t kPushBlockSize = 128; // 8 vec4s: the portable budget

        NativeWindow& m_window;
        bool m_vsync = true;
        bool m_deviceLost = false;
        uint64_t m_frameIndex = 0;
        DeviceCaps m_caps;
        WGPUTextureFormat m_surfaceFormat = WGPUTextureFormat_BGRA8Unorm;
        WGPUPresentMode m_presentMode = WGPUPresentMode_Fifo;

        // Declaration order == creation order; destroyed in reverse: resources, then queue, device, adapter, surface, instance.
        InstanceRef m_instance;
        SurfaceRef m_surface;
        AdapterRef m_adapter;
        DeviceRef m_device;
        QueueRef m_queue;

        HandlePool<BufferTag, BufferRec> m_buffers;
        HandlePool<TextureTag, TextureRec> m_textures;
        HandlePool<SamplerTag, SamplerRec> m_samplers;
        HandlePool<ShaderTag, ShaderRec> m_shaders;
        HandlePool<BindLayoutTag, BindLayoutRec> m_bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRec> m_pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRec> m_bindGroups;
        HandlePool<PipelineTag, PipelineRec> m_pipelines;
        HandlePool<ComputePipelineTag, ComputePipelineRec> m_computePipelines;
        HandlePool<QueryPoolTag, QueryPoolRec> m_queryPools;
        // M0: the pending ReadBufferAsync requests (mapAsync in flight; Pump delivers them).
        struct PendingRead {
            uint32_t buffer = 0;            // the handle value (liveness check at delivery time)
            WGPUBuffer rawBuffer = nullptr; // keeps the mapping's object alive while it is open
            uint64_t offset = 0, size = 0;
            std::vector<std::byte> bytes;   // filled by the map callback
            std::function<void(std::vector<std::byte>)> onReady;
            bool done = false;
        };
        std::vector<std::unique_ptr<PendingRead>> m_pendingReads;

        // The internal mipmap downsample pipeline (EnsureMipPipeline): a linear-sampled fullscreen
        // triangle. The bind group layout carries the per-level source view (binding 0) AND the
        // shared linear sampler (binding 1) — the SAME layout backs the pipeline and the bind
        // groups, so they are compatible at draw time. One pipeline per 8-bit format.
        BindGroupLayoutRef m_mipBindLayout;
        SamplerRef m_mipSampler;
        ShaderModuleRef m_mipModule;
        ShaderModuleRef m_mipFragmentModule; // set only when the stages are built separately (Slang)
        std::array<RenderPipelineRef, 4> m_mipPipelines;
        BindGroupLayoutRef m_depthResolveLayout;
        ShaderModuleRef m_depthResolveModule;
        RenderPipelineRef m_depthResolvePipeline; // Depth32Float only (see EnsureDepthResolvePipeline)

        // The internal scaled-blit path (EnsureBlitPipeline): the shared params ring, its
        // dynamic-offset bind layout, the two filter samplers, the module and the per-format
        // pipelines. m_blitSlot cycles the kBlitSlots ring slots.
        BufferRef m_blitUniforms;
        BindGroupLayoutRef m_blitBindLayout;
        std::array<SamplerRef, 2> m_blitSamplers; // linear [0], nearest [1]
        ShaderModuleRef m_blitModule;
        ShaderModuleRef m_blitFragmentModule; // set only when the stages are built separately (Slang)
        std::array<RenderPipelineRef, 4> m_blitPipelines;
        uint32_t m_blitSlot = 0;

        // The shared push-constants bindings (EnsurePushBindings): the dynamic-offset bind layout,
        // the one shared bind group, and the ring's own slot counter.
        BindGroupLayoutRef m_pushBindLayout;
        BindGroupRef m_pushBindGroup;
        uint32_t m_pushSlot = 0;
    };
}
