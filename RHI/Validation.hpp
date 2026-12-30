// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mutex>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "RHI/Export.hpp"
#include "RHI/Device.hpp"

namespace rhi {
    class ValidationCommandList;
    class ValidationSwapchain;

    // Decorator that checks every call against the RHI's rules before it reaches the real backend,
    // so Vulkan, WebGPU, OpenGL and Null all get the same checks for free. A bad call is reported,
    // NOT forwarded (the backend never sees it) and returns a null handle / does nothing, so a
    // mistake surfaces as a readable message instead of a driver crash.
    //
    // Catches: bad descriptors, stale / destroyed / wrong-kind handles, missing usage flags,
    // out-of-range writes, bind groups that do not match their layout, dynamic offsets that are
    // misaligned or run past the buffer, draws with missing pipeline / bind groups / buffers,
    // pipelines whose formats do not match the render pass, and frame / pass lifecycle misuse.
    class RHI_API ValidationDevice final : public IDevice {
        public:
        using MessageHandler = std::function<void(const std::string&)>;

        explicit ValidationDevice(std::unique_ptr<IDevice> inner, bool throwOnError = false);
        ~ValidationDevice() override;

        const std::vector<std::string>& Errors() const { return m_errors; }
        void ClearErrors() { m_errors.clear(); }
        void SetMessageHandler(MessageHandler handler) { m_handler = std::move(handler); }
        void SetThrowOnError(bool enable) { m_throw = enable; }

        // ---- IDevice -----------------------------------------------------------------------
        GraphicsAPI GetAPI() const override { return m_inner->GetAPI(); }
        const DeviceCaps& GetCaps() const override { return m_inner->GetCaps(); }
        GpuInfo GetGpuInfo() const override { return m_inner->GetGpuInfo(); }
        NativeDeviceHandles GetNativeHandles() const override { return m_inner->GetNativeHandles(); }
        // R4: the per-texture native escape hatch must FORWARD like the others - the
        // base IDevice default returns empty handles, which made every UI glyph-page
        // upload through the validation wrapper refuse at the native-view stage
        // (the Intel HD 620 report: "texture-source upload refused at 'native-view'",
        // six retries then the permanent UI-atlas fallback). The UI backend's Init
        // resolves the real VulkanDevice through Unwrap(), but its UploadRgba holds
        // the WRAPPED device, so this is the path its CreateTexture/GetTextureNative
        // pair actually takes.
        NativeTextureHandles GetTextureNative(TextureHandle texture) const override { return m_inner->GetTextureNative(texture); }

        BufferHandle CreateBuffer(const BufferDesc&, std::span<const std::byte> initialData = {}) override;
        TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initialData = {}) override;
        SamplerHandle CreateSampler(const SamplerDesc&) override;
        ShaderHandle CreateShader(const ShaderDesc&) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc&) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc&) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc&) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc&) override;

        // M0: query pools (GPU timestamps / pipeline statistics). Refused with a message when
        // the caps say the device has no such queries.
        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;

        void Destroy(BufferHandle h) override;
        void Destroy(TextureHandle h) override;
        void Destroy(SamplerHandle h) override;
        void Destroy(ShaderHandle h) override;
        void Destroy(BindLayoutHandle h) override;
        void Destroy(PipelineLayoutHandle h) override;
        void Destroy(BindGroupHandle h) override;
        void Destroy(PipelineHandle h) override;
        void Destroy(ComputePipelineHandle h) override;
        void Destroy(QueryPoolHandle h) override;

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        // Phase 3: the mip-level stream (size rule = the mip's own extent) and the transient
        // texture pool (frame-stamped: an attachment from an older frame is refused).
        void WriteTextureMip(TextureHandle, uint32_t mip, std::span<const std::byte> data) override;
        TextureHandle CreateTransientTexture(const TextureDesc&) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;
        // The callback road: checks the buffer and the caps, then forwards (onReady always runs).
        void ReadBufferAsync(BufferHandle buffer, uint64_t offset, uint64_t size,
                              std::function<void(std::vector<std::byte>)> onReady) override;
        void Pump() override { m_inner->Pump(); }
        DeviceStats GetStats() const override { return m_inner->GetStats(); }
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery = 0, uint32_t count = 0) override;
        PipelineStats ResolveStats(QueryPoolHandle h) override;
        uint64_t BufferDeviceAddress(BufferHandle h) const override { return m_inner->BufferDeviceAddress(h); }
        MemoryBudget GetMemoryBudget() const override { return m_inner->GetMemoryBudget(); }
        bool IsEsClass() const override { return m_inner->IsEsClass(); }
        uint64_t TimelineValue() const override { return m_inner->TimelineValue(); }
        void WaitTimeline(uint64_t value) override { m_inner->WaitTimeline(value); }
        void ResetQueryPool(QueryPoolHandle h) override;

        // ---- Phase 4 / 6: forwarded; the wrapper adds no rules of its own here ---------------------------
        // DescribeLiveResources prefers the VALIDATION tables (they know the descriptor names
        // even when the backend below only stores handles), so the shutdown leak report reads
        // the same on every backend.
        bool IsDeviceLost() const override { return m_inner->IsDeviceLost(); }
        void InjectDeviceLossForTesting() override { m_inner->InjectDeviceLossForTesting(); }
        std::vector<std::string> DescribeLiveResources() const override;
        std::vector<std::string> RecentFrameTraces() const override { return m_inner->RecentFrameTraces(); }

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void EndFrame() override;
        void WaitIdle() override { m_inner->WaitIdle(); }

        uint32_t FramesInFlight() const override { return m_inner->FramesInFlight(); }
        uint64_t FrameIndex() const override { return m_inner->FrameIndex(); }
        IDevice& Unwrap() override { return m_inner->Unwrap(); }

        private:
        friend class ValidationCommandList;
        friend class ValidationSwapchain;

        struct BufferInfo { uint64_t size; BufferUsage usage; };
        struct TextureInfo { TextureDesc desc; bool external = false; }; // external: owned by a swapchain
        struct ShaderInfo { ShaderStage stage; };
        struct LayoutInfo { BindLayoutDesc desc; uint32_t dynamicCount; };
        struct PipelineLayoutInfo {
            std::vector<BindLayoutHandle> sets;
            std::vector<PipelineLayoutDesc::PushConstantRange> pushConstants; // M0: SetPushConstants checks against these
        };
        struct DynamicRange { BufferHandle buffer; uint64_t baseOffset; uint64_t size; }; // size 0 = to end of buffer
        struct BindGroupInfo { BindLayoutHandle layout; std::vector<DynamicRange> dynamics; }; // ordered by binding index
        // Transient bind groups (Vulkan reclaims them kFramesInFlight frames after creation): mirrored so the
        // shadow map and the leak report do not keep groups the backend already freed.
        struct TransientGroup { uint32_t value; uint64_t frame; };
        std::vector<TransientGroup> m_transientGroups;
        struct PipelineInfo { RenderPipelineDesc desc; };
        struct ComputePipelineInfo { PipelineLayoutHandle layout; };
        struct QueryPoolInfo { QueryPoolDesc desc; };

        template <typename Handle_>
        Handle_ Fail(const std::string& message) { Report(message); return Handle_{}; }
        void Report(const std::string& message);

        std::unique_ptr<IDevice> m_inner;
        bool m_throw;
        bool m_inFrame = false;
        MessageHandler m_handler;
        std::vector<std::string> m_errors;
        std::recursive_mutex m_reportMutex;

        std::unordered_map<uint32_t, BufferInfo> m_buffers;
        std::unordered_map<uint32_t, TextureInfo> m_textures;
        // Phase 3: transient texture handle -> the frame it was created in (cross-frame use refused)
        std::unordered_map<uint32_t, uint64_t> m_transientTextures;
        std::unordered_map<uint32_t, bool> m_samplers;
        std::unordered_map<uint32_t, ShaderInfo> m_shaders;
        std::unordered_map<uint32_t, LayoutInfo> m_layouts;
        std::unordered_map<uint32_t, PipelineLayoutInfo> m_pipelineLayouts;
        std::unordered_map<uint32_t, BindGroupInfo> m_bindGroups;
        std::unordered_map<uint32_t, PipelineInfo> m_pipelines;
        std::unordered_map<uint32_t, ComputePipelineInfo> m_computePipelines;
        std::unordered_map<uint32_t, QueryPoolInfo> m_queryPools;
    };
}
