// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan_raii.hpp>

#include "RHI/DeferredDeletion.hpp"
#include "RHI/DescriptorPoolPolicy.hpp"
#include "RHI/Device.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/PipelineCacheBlob.hpp"
#include "RHI/vulkan/VkSyncLogic.hpp"
#include "RHI/vulkan/VulkanContext.hpp"

#include "RHI/NativeWindow.hpp"

namespace rhi::Vk {
    class VulkanCommandList;
    class VulkanSwapchainImpl;

    // Throws std::runtime_error if Vulkan is missing, or the device lacks dynamic rendering / synchronization2
    // (the legacy "Basic" render-pass tier): RendererFactory then keeps using the legacy Vulkan renderer.
    // window may be null: a surfaceless (headless) device for tests and CI — every IDevice call
    // works, CreateSwapchain does not (there is no surface to present to).
    std::unique_ptr<IDevice> CreateVulkanDevice(const DeviceConfig& config, NativeWindow* window);

    // The Vulkan RHI device. Instance / physical device / device / queues / surface / memory helpers are the legacy
    // VK::VulkanContext, reused as it is; this class adds the RHI object model on top:
    //   * resources live in generational pools; Destroy() hands the Vulkan objects to a deferred queue that frees them
    //     after the frames that may still use them (FramesInFlight() == 2);
    //   * image layouts are tracked per texture while recording (automatic barriers);
    //   * Upload buffers are persistently mapped host memory, GpuOnly buffers are device-local (staging copy);
    //   * one-off submits (uploads, mip generation) block until the queue is idle, frame submits do not.
    class VulkanDevice final : public IDevice {
        public:
        static constexpr uint32_t kFramesInFlight = 2;
        static constexpr uint32_t kSetsPerPool = 64; // descriptor sets per VkDescriptorPool (persistent and transient)

        VulkanDevice(const DeviceConfig& config, NativeWindow* window);
        ~VulkanDevice() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::Vulkan; }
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

        void Destroy(BufferHandle h) override { RetireVma(m_buffers, h); }
        void Destroy(TextureHandle h) override { RetireVma(m_textures, h); }
        void Destroy(SamplerHandle h) override { Retire(m_samplers, h); }
        void Destroy(ShaderHandle h) override { Retire(m_shaders, h); }
        void Destroy(BindLayoutHandle h) override { Retire(m_bindLayouts, h); }
        void Destroy(PipelineLayoutHandle h) override { Retire(m_pipelineLayouts, h); }
        void Destroy(BindGroupHandle h) override { RetireBindGroup(h); }
        void Destroy(PipelineHandle h) override { Retire(m_pipelines, h); }
        void Destroy(ComputePipelineHandle h) override { Retire(m_computePipelines, h); }
        void Destroy(QueryPoolHandle h) override { Retire(m_queryPools, h); }

        // ---- M0: query pools (timestamps + pipeline statistics) -------------------------------------
        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery = 0, uint32_t count = 0) override;
        PipelineStats ResolveStats(QueryPoolHandle h) override;
        void ResetQueryPool(QueryPoolHandle h) override;

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        // Phase 3: one mip level into an already-created texture (streaming); the VRAM budget
        // query; a texture carved from the current frame slot's transient memory pool.
        void WriteTextureMip(TextureHandle, uint32_t mip, std::span<const std::byte> data) override;
        IDevice::MemoryBudget GetMemoryBudget() const override;
        TextureHandle CreateTransientTexture(const TextureDesc&) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;
        DeviceStats GetStats() const override;

        // ---- Phase 1.1: persistent pipeline cache ------------------------------------------------------
        // Writes the driver's pipeline cache to DeviceConfig::pipelineCachePath (atomic replace). Called
        // automatically from the destructor; call it earlier (after warm-up, on suspend) to survive a crash.
        // Returns false when there is no path, the device is lost, or the write failed.
        bool SavePipelineCache();

        // ---- Phase 4: robustness ----------------------------------------------------------------------
        // Set when a submit / present / fence wait returned VK_ERROR_DEVICE_LOST (or the surface
        // is lost beyond recovery). Frames are then skipped (the swapchain's Acquire consults
        // this); the application rebuilds the renderer.
        bool IsDeviceLost() const override { return m_deviceLost; }
        void InjectDeviceLossForTesting() override { MarkDeviceLost("injected for testing"); }
        // Phase 4: the one entry point that flips the sticky loss flag (real losses AND fault
        // injection). Logs once per loss. Frames are skipped until the renderer is rebuilt.
        // Public: the swapchain implementation reports real acquire / present losses here too.
        // Defined in the .cpp: the header stays free of the logger include.
        void MarkDeviceLost(const char* where = nullptr);
        std::vector<std::string> DescribeLiveResources() const override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ICommandList> CreateCommandList(QueueType queue) override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void SubmitToQueue(ICommandList& commands, QueueType queue) override;
        // Phase 1: N lists as ONE queue submission in the vector's order (deterministic submit
        // order). See Device.hpp for the contract.
        bool SubmitBatch(std::vector<ICommandList*>& lists) override;
        // Phase 1: pipeline compilation on the dedicated worker thread (the ONE thread that
        // touches the pipeline cache beside the main thread's own guarded creation).
        void CreateRenderPipelineAsync(const RenderPipelineDesc& desc, std::function<void(PipelineHandle)> done) override;
        void EndFrame() override { m_inFrame = false; }
        void WaitIdle() override;
        // Phase 3: frame fences only (swapchain resize without the device-wide idle).
        void WaitFramesIdle();

        uint32_t FramesInFlight() const override { return kFramesInFlight; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // ---- RHI-V2: the device timeline, exposed (base IDevice declarations live in Device.hpp)
        // The context owns the ONE timeline semaphore; the host advances it once per frame.
        uint64_t TimelineValue() const override { return m_context ? m_context->TimelineValue() : 0; }
        void WaitTimeline(uint64_t value) override { if (m_context) m_context->WaitTimeline(value); }
        // RHI-V2: buffer device address (Caps::bufferDeviceAddress). 0 for buffers without the
        // ShaderDeviceAddress usage or when the feature is off (the caps said so first).
        uint64_t BufferDeviceAddress(BufferHandle buffer) const override;

        // ---- RHI-V3: the render-pass tier -------------------------------------------------------------
        struct RenderPassKey {
            VkFormat color[kMaxColorAttachments] = {};
            uint8_t colorLoad[kMaxColorAttachments] = {};  // vk::AttachmentLoadOp as 0/1/2
            uint8_t colorStore[kMaxColorAttachments] = {}; // vk::AttachmentStoreOp as 0/1/2
            uint32_t colorCount = 0;
            VkFormat depth = VK_FORMAT_UNDEFINED;
            uint8_t depthLoad = 0, depthStore = 0;
            uint32_t samples = 1;
            bool hasStencil = false;
            bool operator==(const RenderPassKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
        };
        struct RenderPassKeyHash {
            size_t operator()(const RenderPassKey& k) const {
                size_t h = 14695981039346656037ull;
                for (const unsigned char byte : std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(&k), sizeof(k))) {
                    h ^= byte; h *= 1099511628211ull;
                }
                return h;
            }
        };
        struct FramebufferKey {
            VkRenderPass pass = VK_NULL_HANDLE; // an integer, not a pointer, on 32-bit
            VkImageView views[kMaxColorAttachments + 1] = {}; // colors in order, then depth (null = none)
            uint32_t viewCount = 0;
            uint32_t width = 0, height = 0;
            bool operator==(const FramebufferKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
        };
        struct FramebufferKeyHash {
            size_t operator()(const FramebufferKey& k) const {
                size_t h = 14695981039346656037ull;
                for (const unsigned char byte : std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(&k), sizeof(k))) {
                    h ^= byte; h *= 1099511628211ull;
                }
                return h;
            }
        };
        // True when the primary dynamic-rendering path is active. False = traditional
        // VkRenderPass + VkFramebuffer + legacy barriers (caps.dynamicRendering says so too).
        bool DynamicRendering() const { return m_dynamicRendering; }
        bool Sync2() const { return m_sync2; }
        // The (cached) VkRenderPass for one attachment configuration. Load/store ops ride the
        // key but do not affect pipeline compatibility, so pipelines created against the
        // canonical Clear/Store spelling of the same key draw legally inside any of them.
        vk::RenderPass GetRenderPassFor(const RenderPassKey& key);
        // The (cached) VkFramebuffer for one pass + view set (colors, then the depth view).
        vk::Framebuffer GetFramebufferFor(const FramebufferKey& key);
        // The swapchain's image views die on every rebuild: cached framebuffers referencing
        // them are dropped (the render passes stay — keyed by formats, not views).
        void PurgeFramebuffers();
        // Extended dynamic state (VK_EXT_extended_dynamic_state / core 1.3): the dynamic
        // stencil reference. Without it SetStencilReference keeps the pipeline's static value.
        bool HasExtendedDynamicState() const { return m_hasExtendedDynamicState; }

        // ---- backend-internal API (command list, swapchain, UI backend) ---------------------------------------------
        rhi::VK::VulkanContext& Context() { return *m_context; }
        const rhi::VK::VulkanContext& Context() const { return *m_context; }

        // Depth32Float maps to the first depth format the device supports as an attachment (D32, D32S8, D24S8).
        vk::Format ResolveFormat(Format f) const;

        struct BufferRec {
            vk::Buffer buffer = nullptr;                // created through VMA (vmaDestroyBuffer frees buffer + allocation)
            VmaAllocation allocation = VK_NULL_HANDLE;
            uint64_t size = 0;
            BufferUsage usage = BufferUsage::None;
            MemoryType memoryType = MemoryType::GpuOnly;
            void* mapped = nullptr; // Upload / Readback buffers stay mapped (VMA_ALLOCATION_CREATE_MAPPED_BIT)
        };
        struct TextureRec {
            vk::Image image = nullptr;   // raw: the VMA-owned image below, or a swapchain image
            vk::ImageView view = nullptr; // raw: null when the texture cannot be used as an attachment / sampled
            // R4 (CSM): per-layer depth views of a D2Array shadow map, built on demand
            // (BeginRenderPass baseLayer). vk::raii types have no default ctor, so the map
            // holds unique_ptr owners; both die with the rec.
            std::map<uint32_t, std::unique_ptr<vk::raii::ImageView>> layerViews;
            vk::Image ownedImage = nullptr;              // created through VMA (vmaDestroyImage frees image + allocation)
            VmaAllocation allocation = VK_NULL_HANDLE;
            vk::raii::ImageView ownedView = nullptr;
            TextureDesc desc;      // desc.mipLevels is the ACTUAL count (1 if the format cannot blit)
            vk::Format format = vk::Format::eUndefined;
            vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eColor; // barrier aspect (depth | stencil for depth/stencil formats)
            // Phase 0: per-subresource state (mip x layer) — "track image and buffer state per
            // subresource (mip and layer)". One Usage per subresource, resolved into barrier
            // windows at record/submit time. The legacy single `state` view stays as the whole-
            // image default (Undefined-fill is the same semantic); GetSubresource / SetSubresource
            // are the dense-table accessors the command list uses.
            Usage state = Usage::Undefined;                                // whole-image tracked state (legacy view)
            // Dense per-subresource state (mip x layer, VkSyncLogic::SubresourceState): empty =
            // the whole image is in `state` (the compressed common case); a divergent window
            // (a mip blit, a single cascade layer) expands the table lazily.
            SubresourceState subresources;
            bool external = false;
            bool presentable = false;
        };
        struct SamplerRec { vk::raii::Sampler sampler = nullptr; };
        struct ShaderRec {
            vk::raii::ShaderModule module = nullptr;
            std::string entryPoint;
            bool inputsKnown = false;            // vertex stage: inputLocations is trustworthy
            std::vector<uint32_t> inputLocations; // vertex stage: Locations the entry point actually reads
            // Phase 1: specialization constants. specInfo points into specEntries/specData,
            // which live as long as this record; pSpecializationInfo is attached at pipeline
            // creation (vk::SpecializationInfo is copied by value into the create info).
            std::vector<vk::SpecializationMapEntry> specEntries;
            std::vector<uint32_t> specData;
            vk::SpecializationInfo specInfo;
        };
        struct BindLayoutRec {
            vk::raii::DescriptorSetLayout layout = nullptr;
            BindLayoutDesc desc;
            // Phase 2 (bindless): what set allocation + pool selection need to know.
            bool updateAfterBind = false;    // sets of this layout must come from an UPDATE_AFTER_BIND pool
            uint32_t variableBinding = ~0u;  // the variableCount binding's slot (~0u = none)
            uint32_t variableMax = 0;        // its declared maximum
        };
        struct PipelineLayoutRec { vk::raii::PipelineLayout layout = nullptr; uint32_t setCount = 0; };
        struct BindGroupRec {
            vk::raii::DescriptorSet set = nullptr; // persistent groups: owns the set (freed back into `pool`)
            vk::DescriptorSet transientSet;        // transient groups: raw, reclaimed by the slot's pool reset
            uint32_t pool = 0;                     // persistent: index into m_descriptorPools (for the accounting)
            bool transient = false;
            vk::DescriptorSet Raw() const { return transient ? transientSet : *set; }
        };
        struct PipelineRec { vk::raii::Pipeline pipeline = nullptr; vk::PipelineLayout layout; uint32_t setCount = 0; uint32_t stencilReference = 0; };
        // Compute pipelines reuse the same fields as graphics ones (the bind point differs at bind time).
        struct ComputePipelineRec { vk::raii::Pipeline pipeline = nullptr; vk::PipelineLayout layout; uint32_t setCount = 0; };
        // M0: one VkQueryPool per RHI pool; timestampValidBits is the graphics queue family's
        // counter width (results are masked to it — the upper bits are undefined on some drivers).
        struct QueryPoolRec {
            vk::raii::QueryPool pool = nullptr;
            QueryPoolDesc desc;
            uint32_t timestampValidBits = 0;
        };

        BufferRec* GetBuffer(BufferHandle h) { return m_buffers.Get(h); }
        TextureRec* GetTexture(TextureHandle h) { return m_textures.Get(h); }
        // R4 (CSM): a depth view addressing ONE array layer of a D2Array texture (the view the
        // pass's depth attachment needs when DepthAttachment::baseLayer > 0). Cached per
        // (texture, layer) in the rec; null when the texture is not layered or the layer is
        // out of range.
        vk::ImageView LayerDepthView(TextureHandle h, uint32_t layer) {
            TextureRec* t = m_textures.Get(h);
            if (!t || !t->view || t->desc.dimension != TextureViewDimension::D2Array) return nullptr;
            if (layer >= t->desc.arrayLayers) return nullptr;
            const auto it = t->layerViews.find(layer);
            if (it != t->layerViews.end()) return **it->second;
            // CreateImageView has no baseLayer param: the per-layer view is built here.
            vk::ImageViewCreateInfo info{};
            info.image = t->image;
            info.viewType = vk::ImageViewType::e2D;
            info.format = t->format;
            info.subresourceRange = vk::ImageSubresourceRange{t->aspect, 0, t->desc.mipLevels, layer, 1};
            auto view = std::make_unique<vk::raii::ImageView>(m_context->GetDevice(), info);
            vk::ImageView raw = **view;
            t->layerViews[layer] = std::move(view);
            return raw;
        }
        PipelineRec* GetPipeline(PipelineHandle h) { return m_pipelines.Get(h); }
        ComputePipelineRec* GetComputePipeline(ComputePipelineHandle h) { return m_computePipelines.Get(h); }
        BindGroupRec* GetBindGroup(BindGroupHandle h) { return m_bindGroups.Get(h); }
        QueryPoolRec* GetQueryPool(QueryPoolHandle h) { return m_queryPools.Get(h); }

        // ---- swapchain sync ---------------------------------------------------------------------------------------
        struct AcquireState {
            bool pending = false;               // an image was acquired and no submit has waited on its semaphore yet
            bool renderFinishedSignalled = false;
            uint32_t imageIndex = 0;
        };
        AcquireState& Acquire() { return m_acquire; }
        uint32_t Slot() const { return FrameSlot(m_frameIndex, kFramesInFlight); }
        const vk::raii::Semaphore& AcquireSemaphore() const { return m_acquireSemaphores[Slot()]; }
        const vk::raii::Semaphore& RenderFinishedSemaphore(uint32_t imageIndex) const { return m_renderFinished[imageIndex]; }
        void ResetRenderFinished(size_t imageCount);   // after a swapchain (re)creation; any semaphore signalled by a failed present is poisoned
        void SetImageCount(uint32_t count) { m_imageCount = count; }
        // Waits on the acquire semaphore (if still pending) and signals render-finished: lets Present proceed
        // when nothing was drawn into the acquired image.
        void SubmitEmpty();

        TextureHandle RegisterExternalTexture(vk::Image image, vk::ImageView view, const TextureDesc& desc, vk::Format format, bool presentable);
        void UnregisterExternalTexture(TextureHandle h) { m_textures.Free(h); }

        private:
        friend class VulkanCommandList;

        template <typename Tag, typename T>
        void Retire(HandlePool<Tag, T>& pool, Handle<Tag> h) {
            std::optional<T> rec = pool.Take(h);
            if (!rec) return;
            // the GPU may still read it for up to kFramesInFlight frames: free it then (WebGPU-style handle, Vulkan-style lifetime)
            auto keep = std::make_shared<T>(std::move(*rec));
            m_deferred.Defer([keep]() mutable { keep.reset(); });
        }

        // VMA-owned resources cannot be freed by dropping the record: vmaDestroyBuffer /
        // vmaDestroyImage need the allocator, and free the Vulkan object and its allocation
        // together. External (swapchain) textures own nothing — null handles are no-ops.
        template <typename Tag>
        void RetireVma(HandlePool<Tag, BufferRec>& pool, Handle<Tag> h) {
            std::optional<BufferRec> rec = pool.Take(h);
            if (!rec) return;
            auto keep = std::make_shared<BufferRec>(std::move(*rec));
            m_deferred.Defer([keep, this]() mutable {
                vmaDestroyBuffer(m_context->GetVmaAllocator(), static_cast<VkBuffer>(keep->buffer), keep->allocation);
            });
        }
        template <typename Tag>
        void RetireVma(HandlePool<Tag, TextureRec>& pool, Handle<Tag> h) {
            std::optional<TextureRec> rec = pool.Take(h);
            if (!rec) return;
            auto keep = std::make_shared<TextureRec>(std::move(*rec));
            m_deferred.Defer([keep, this]() mutable {
                vmaDestroyImage(m_context->GetVmaAllocator(), static_cast<VkImage>(keep->ownedImage), keep->allocation);
            });
        }

        void FreeVmaTeardown(); // ~VulkanDevice: vmaDestroy* for staging blocks + still-live pool records

        void FillCaps();
        vk::DescriptorSet AllocateSet(vk::DescriptorSetLayout layout, BindGroupRec& rec);          // persistent
        vk::DescriptorSet AllocateTransientSet(vk::DescriptorSetLayout layout, BindGroupRec& rec); // per-frame, bulk-reclaimed
        void ReleaseSetAccounting(uint32_t pool);   // a persistent set was freed: pool bookkeeping (may destroy the pool)
        void RetireBindGroup(BindGroupHandle h);
        void RecycleTransientGroups(uint32_t slot); // frame slot came around: drop its groups, reset its pools
        void LoadPipelineCache();
        vk::raii::DescriptorPool MakeDescriptorPool(bool freeable);
        vk::raii::DescriptorPool MakeDescriptorPool(bool freeable, bool updateAfterBind); // Phase 2: bindless
        uint64_t HandleGenerationWraps() const; // sum over every pool (diagnostics)
        // Runs `fn`; a vk::DeviceLostError is turned into MarkDeviceLost() instead of unwinding into the
        // renderer. False when the device was already lost (fn not run) or was lost by this call.
        template <typename Fn>
        bool GuardLoss(const char* where, Fn&& fn);
        void UploadTextureLevel0(TextureRec& rec, std::span<const std::byte> data);

        // ---- Phase 0: the persistent, fence-tracked staging ring + batched upload submits --------------------
        // StagingRing (below) owns 1 MiB host-mapped blocks carved per upload. The upload batch is
        // the "one submit per frame" the plan asks for: every StageWrite/carved copy is recorded
        // into ONE command buffer, submitted at the NEXT BeginFrame (or when the batch fills),
        // never vkQueueWaitIdle'd per upload. Fences retire ring space after frames-in-flight.
        struct UploadBatch {
            std::optional<vk::raii::CommandBuffer> cb; // allocated on the first carve of the batch
            uint64_t submittedFrame = 0;               // frame the batch was submitted in (fence tracking)
            uint64_t stagedCursor = 0;                 // ring cursor when the batch closed (retirement math)
            bool open = false;
        };
        // Carves `size` bytes off the staging ring; records nothing (the caller records the copy
        // into the batch's command buffer through `Record`).
        std::tuple<void*, vk::Buffer, vk::DeviceSize> StageWrite(const void* data, vk::DeviceSize size);
        // The batch's command buffer, begun on the transfer pool when the family exists (the
        // dedicated transfer queue: uploads leave the graphics queue alone), else the graphics pool.
        const vk::raii::CommandBuffer& UploadCommand();
        // Flushes the open upload batch: submit + fence, stamp it into the retired list. Called by
        // BeginFrame and by any readback/copy path that must see its own writes.
        void FlushUploadBatch(bool blockUntilDone = false);
        // Retire the staging ring: drops every batch the waited-on fences covered.
        void RetireStaging(uint64_t completedFrame);
        // One-off path (shutdown / the first frame before any pool exists): the legacy blocking
        // one-shot submit. Kept ONLY for teardown & WaitIdle; the upload paths never call it.
        void BlockingOneShot(const std::function<void(const vk::raii::CommandBuffer&)>& record);

        // R1 async compute: semaphores the compute queue signals and the next graphics submit
        // waits on. The raiii pool owns them; free/pending hold borrowed handles only.
        std::vector<vk::raii::Semaphore> m_computeDonePool;
        std::vector<vk::Semaphore> m_computeDoneFree;
        std::vector<vk::Semaphore> m_computeDonePending;
        // Phase 5/Phase 0: a persistent staging ring for the GpuOnly upload path — one set of
        // host-mapped VMA blocks, carved per write, retired by FRAME FENCES (never waitIdle).
        // The "fresh block when the ring is out of space" fallback of the old Phase-5 sketch
        // stays: a burst bigger than the ring still never blocks the caller.
        struct StagingRing {
            static constexpr size_t kBlockSize = 1 << 20; // 1 MiB blocks; large writes get their own
            struct Block {
                VkBuffer buffer = VK_NULL_HANDLE;
                VmaAllocation allocation = VK_NULL_HANDLE;
                void* mapped = nullptr;
                uint64_t capacity = 0;
                // Carve state (the FIX for the Windows validation report "pRegions[0] is trying
                // to copy N bytes ... exceeds the VkBuffer total size"): the (block, in-block
                // offset) pair is decided EXPLICITLY here and never re-derived from the global
                // cursor — a dedicated oversized block spans several 1-MiB slots, so
                // cursor / kBlockSize does NOT identify a block.
                uint64_t used = 0;      // bytes carved this cycle (4-aligned before each carve)
                bool dedicated = false; // an oversized block: standard writes never carve into it
            };
            std::vector<Block> blocks;
            uint64_t cursor = 0;   // monotonic retirement bookkeeping ONLY (never mapped to a block)
            void Reset() {
                cursor = 0;
                for (Block& b : blocks) b.used = 0; // the ring is quiescent here: every block re-carves from 0
            }
        };
        StagingRing m_staging;
        // The open upload batch (one command buffer + its staging range), plus the retired ones
        // awaiting their frame fence. Phase 0: this replaces the per-upload waitIdle submit.
        UploadBatch m_uploadBatch;
        // Cross-queue handoff (see FlushUploadBatch): when a batch rode the DEDICATED transfer
        // queue, the next frame submit waits this timeline value (0 = nothing pending) so the
        // images the batch wrote are transitioned before any draw samples them.
        uint64_t m_pendingUploadTimeline = 0;
        struct RetiredBatch {
            uint64_t frame = 0;      // frame the batch was submitted in
            uint64_t cursor = 0;     // ring cursor when it closed (free everything below it)
            vk::raii::Fence fence = nullptr; // the fence its submit signalled
            // The batch's command buffer lives WITH its fence and dies only after that fence is
            // WAITED (the fix for the Windows validation report "vkFreeCommandBuffers:
            // pCommandBuffers[0] is in use"): the batch submits to the TRANSFER queue, so the
            // graphics frame-slot fence says nothing about it — parking the CB in a list that a
            // later BeginFrame cleared freed pending command buffers under load.
            vk::raii::CommandBuffer cb = nullptr;
        };
        std::deque<RetiredBatch> m_retiredUploads;
        // Phase 1: resource creation may run on WORKER threads (the JobSystem hands out
        // CreateBuffer/CreateTexture with initial data). VMA, vk object creation and the
        // handle pools are thread-safe; the upload BATCH is not — StageWrite carves ring space
        // and records into the shared batch command buffer, so those three operations serialize
        // on this mutex. Recording COMMANDS (VulkanCommandList) stays per-thread via pools.
        std::mutex m_uploadMutex;

        // ---- Phase 1: the async compile worker ------------------------------------------------
        // vkCreateGraphicsPipelines is thread-safe; the PIPELINE CACHE is host-external-sync, so
        // exactly ONE worker thread (plus the mutex-guarded main-thread creations) touches it.
        struct AsyncPipelineJob {
            RenderPipelineDesc desc;
            std::function<void(PipelineHandle)> done;
        };
        void StartPipelineWorker();
        void StopPipelineWorker();
        void PipelineWorkerLoop();
        std::vector<AsyncPipelineJob> m_pipelineJobs;
        std::mutex m_pipelineJobsMutex;
        std::condition_variable m_pipelineJobsCv;
        std::thread m_pipelineWorker;
        bool m_pipelineWorkerRunning = false;
        // Guards the pipeline cache between the main thread's CreateRenderPipeline /
        // CreateComputePipeline and the async worker's.
        std::mutex m_pipelineCacheMutex;

        // Phase 2 (bindless): sets whose layout has update-after-bind bindings come from THIS
        // pool (the flag is per-pool; such sets cannot be freed individually, which matches the
        // tables' lifetime: created once, rewritten every frame, live until the device dies).
        std::optional<vk::raii::DescriptorPool> m_bindlessPool; // created on the first bindless set
        vk::DescriptorSet AllocateBindlessSet(vk::DescriptorSetLayout layout, BindGroupRec& rec,
                                              const BindLayoutRec& layoutRec, uint32_t variableEntries);
        // Phase 3 (transient aliasing): one bump-allocated VMA pool per frame slot. Every
        // CreateTransientTexture of a frame is carved from its slot's pool (LINEAR algorithm =
        // in-order sub-allocation); when the slot's fence is waited on, the textures die and the
        // pool resets in one call — the same memory serves the next cycle (aliasing by reuse).
        struct TransientMemoryPool {
            VmaPool pool = VK_NULL_HANDLE;
            uint64_t bytes = 0; // carve cursor for diagnostics
        };
        std::array<TransientMemoryPool, kFramesInFlight> m_transientMemory{};
        VmaPool TransientMemoryPoolFor(uint32_t slotIndex);
        void ResetTransientMemoryPool(uint32_t slotIndex);
        // handle index -> {handle, slot}: transient textures die with their slot's fence
        std::unordered_map<uint32_t, std::pair<TextureHandle, uint32_t>> m_transientTextures;

        // ---- Phase 1: async compute through the TIMELINE semaphore ----------------------------
        // The compute submit signals the device timeline at a unique value; the next graphics
        // submit waits those pending values via SubmitInfo2 (all-commands stage). The frame
        // value the frame submit signals is ReleaseTimeline()'s, so the host can join a frame
        // with VulkanContext::WaitTimeline(frameValue). Without the timeline feature the R1
        // binary-semaphore path stays (m_computeDone* below).
        uint64_t m_computeTimelineCounter = 0;
        std::vector<uint64_t> m_computeTimelinePending;
        uint64_t NextComputeTimelineValue() { return m_context->TimelineValue() + ++m_computeTimelineCounter; }

        NativeWindow* m_window = nullptr; // null when the device was created headless
        bool m_inFrame = false;
        bool m_deviceLost = false;     // Phase 4: sticky, only a renderer rebuild clears it
        uint64_t m_frameIndex = 0;
        uint32_t m_imageCount = 0;
        DeviceCaps m_caps;
        vk::Format m_depthFormat = vk::Format::eD32Sfloat;
        AcquireState m_acquire;
        uint32_t m_timestampValidBits = 0; // M0: the graphics queue family's timestamp counter width

        // Declaration order == creation order; members are destroyed in reverse: deferred queue and resources first,
        // then pools / sync objects, the context (device, instance) last.
        std::unique_ptr<rhi::VK::VulkanContext> m_context;
        // RHI-V3: the render-pass tier's caches. Declared AFTER the context (reverse member
        // destruction frees them before ~unique_ptr<VulkanContext> destroys the device they
        // allocate from).
        std::unordered_map<RenderPassKey, vk::raii::RenderPass, RenderPassKeyHash> m_renderPasses;
        std::unordered_map<FramebufferKey, vk::raii::Framebuffer, FramebufferKeyHash> m_framebuffers;
        bool m_dynamicRendering = false;
        bool m_sync2 = false;
        bool m_hasExtendedDynamicState = false;
        std::vector<vk::raii::Semaphore> m_acquireSemaphores; // per frame slot
        std::vector<vk::raii::Semaphore> m_renderFinished;    // per swapchain image
        std::vector<vk::raii::Fence> m_frameFences;           // per frame slot
        // Phase 1.1: created right after the device, saved + destroyed before it. Pipelines are created
        // through it, so a warm file makes the first launch's pipeline creation near-free.
        vk::raii::PipelineCache m_pipelineCache = nullptr;
        std::string m_pipelineCachePath;
        uint64_t m_loggedHandleWraps = 0; // last wrap count that was reported to the log
        // Phase 1.3: persistent bind groups draw from a pool chain that grows AND shrinks (the book
        // decides); transient ones from one resettable pool set per frame slot.
        std::vector<vk::raii::DescriptorPool> m_descriptorPools; // holes (destroyed pools) are null
        DescriptorPoolBook m_descriptorBook{kSetsPerPool, 1};
        struct TransientSlot {
            TransientPoolPlan plan{kSetsPerPool};
            std::vector<vk::raii::DescriptorPool> pools;
            std::vector<BindGroupHandle> groups; // handles to drop when the slot is recycled
        };
        TransientSlot m_transient[kFramesInFlight];
        std::vector<vk::raii::CommandBuffer> m_inflight[kFramesInFlight]; // submitted frame buffers, freed once their slot's fence is waited on

        // Phase 5: per-frame barrier counters (mutable: GetStats is const, the command list is not)
        mutable uint32_t m_barriersEmitted = 0;
        mutable uint32_t m_barriersSkipped = 0;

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

        DeferredDeletion m_deferred{kFramesInFlight}; // last: destroyed first, its callbacks free objects of the members above
    };
}
