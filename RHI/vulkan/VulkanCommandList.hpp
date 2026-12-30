// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <optional>
#include <unordered_map>
#include <vector>

#include "RHI/CommandList.hpp"
#include "RHI/vulkan/VulkanDevice.hpp"

namespace rhi::Vk {
    // One primary command buffer, allocated lazily at the first command. While recording it tracks every texture's
    // image layout (TextureRec::state) and emits the barriers itself, so lists must be submitted in recording order
    // (see CommandList.hpp). Descriptor sets are bound lazily right before a draw, so SetBindGroup may come before
    // SetPipeline (as in WebGPU) and re-binding after a pipeline change is automatic.
    class VulkanCommandList final : public ICommandList {
        public:
        explicit VulkanCommandList(VulkanDevice& device, QueueType queue = QueueType::Graphics)
            : m_dev(device), m_queue(queue) {}
        ~VulkanCommandList() override;

        void BeginRenderPass(const RenderPassDesc& desc) override;
        void EndRenderPass() override;
        void SetPipeline(PipelineHandle pipeline) override;
        void SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) override;
        void SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) override;
        void SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) override;
        void SetViewport(const Viewport& viewport) override;
        void SetScissor(const Rect2D& rect) override;
        void SetStencilReference(uint32_t reference) override;
        void Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) override;
        void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) override;
        void DrawIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void DrawIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                               uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) override;
        void DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                      uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) override;
        void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void BeginComputePass(const char* name) override;
        void EndComputePass() override;
        void SetComputePipeline(ComputePipelineHandle pipeline) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void CopyTextureToTexture(const TextureCopyRegion& region) override;
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) override;
        void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) override;
        void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) override; // golden-image / readback road
        void GenerateMipmaps(TextureHandle texture) override;
        void BlitTexture(const BlitRegion& region) override; // M0: the scaled blit (vkCmdBlitImage)
        // M0: queries — the exact place of the stream (inside passes included); a statistics
        // pool's BeginQuery/EndQuery brackets what the counters measure.
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override;
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override;
        void EndQuery(QueryPoolHandle pool, uint32_t index) override;
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override; // M0: native vkCmdPushConstants
        // Phase 6: debug groups through VK_EXT_debug_utils (enabled with validation / debug
        // builds). Without the extension the calls are skipped — captures are named exactly in
        // the builds that debug, at zero cost in the ones that do not.
        void PushDebugGroup(const char* name) override;
        void PopDebugGroup() override;
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        // Phase 1: parallel recording. BeginSecondary allocates a SECONDARY command buffer from
        // the CALLING thread's pool (per-thread pools make the recording concurrent); the
        // primary executes them with ExecuteSecondaries in the given order. JOIN the recording
        // threads before Finish / ExecuteSecondaries / Submit: a command pool is externally
        // synchronized, so a finished pool must be touched by one thread at a time only.
        uint32_t BeginSecondary() override;
        bool EndSecondary(uint32_t id) override;
        void ExecuteSecondaries(std::span<const uint32_t> ids) override;

        struct Finished {
            vk::raii::CommandBuffer commandBuffer;
            bool touchesPresentable = false; // renders into a swapchain image: waits for the acquire, signals present
            // Phase 1: the executed secondary buffers — alive (in flight) until the frame fence
            // retires them, exactly like the primary. Freed back into their (per-thread) pools.
            std::vector<vk::raii::CommandBuffer> secondaries;
        };
        // Ends the open pass, moves swapchain images to PRESENT_SRC, ends the buffer. nullopt if nothing was recorded.
        std::optional<Finished> Finish();

        private:
        const vk::raii::CommandBuffer& Cb(); // allocates and begins on first use
        void FlushBindGroups();
        // RHI-V3 (render-pass tier): closes the open pass with the tier's spelling.
        void EndOpenPass();

        // RHI-V3 (render-pass tier): the traditional VkRenderPass road. Builds (cached) pass +
        // framebuffer, records it, and queues colour MSAA resolves as post-pass blits.
        void LegacyBeginRenderPass(const RenderPassDesc& d);

        // Phase 0: per-subresource barrier emission. Whole-image transitions keep the legacy
        // one-barrier path (BeginRenderPass etc.); windowed ones (a mip chain, one cascade
        // layer, one copied level) go through these so the rest of the image is untouched.
        void TransitionWindow(VulkanDevice::TextureRec& t, const SubresourceRange& window, Usage to);
        // Phase 0: buffer usage tracking. The last BufferState per buffer, and the barrier
        // between it and the next use (vk::BufferMemoryBarrier2, not a global memory barrier).
        void TransitionBuffer(VulkanDevice::BufferRec& b, BufferState to, vk::DeviceSize offset, vk::DeviceSize size);

        VulkanDevice& m_dev;
        QueueType m_queue = QueueType::Graphics;
        // RHI-V3: the tier is fixed per device (Synchronization2 and dynamic rendering ride
        // together at creation): one bool decides barrier spelling, another the pass spelling.
        const bool m_sync2 = m_dev.Context().HasSynchronization2();
        std::optional<vk::raii::CommandBuffer> m_cb;
        // Phase 1: the open secondary command buffers (allocation slot order). Each slot's raii
        // buffer is moved into Finished::secondaries at Finish so it outlives the submission.
        struct SecondarySlot {
            std::optional<vk::raii::CommandBuffer> cb;
            bool ended = false;
        };
        std::vector<SecondarySlot> m_secondaries;
        bool m_inPass = false;
        bool m_inCompute = false;      // a compute pass is open (bind point / state machine)
        bool m_touchesPresentable = false;
        uint32_t m_debugDepth = 0;     // Phase 6: balanced debug groups even without the extension
        std::vector<TextureHandle> m_presentables; // swapchain images used by this list
        // Phase 0: buffer usage tracking (per list; the device-wide view merges at submit):
        // last usage per bound buffer, for real buffer barriers instead of global ones.
        std::unordered_map<uint32_t, BufferState> m_bufferStates;
        std::vector<TextureHandle> m_passAttachments; // this pass's attachments (Phase 7:
            // EndRenderPass moves the sampled ones to ShaderRead, so a later pass can present the
            // scene target (post) and sample the shadow map (lit) — render-to-texture-then-sample)
        // RHI-V3 (render-pass tier): colour MSAA resolves ride POST-PASS blits (subpass resolve
        // attachments would break pipeline compatibility): msaa source -> single-sample target.
        struct LegacyResolve { TextureHandle source; TextureHandle target; };
        std::vector<LegacyResolve> m_legacyResolves;
        void RecordLegacyResolves();

        vk::PipelineLayout m_layout;
        uint32_t m_layoutSetCount = 0;
        struct BoundGroup {
            BindGroupHandle group;
            std::vector<uint32_t> offsets;
            bool dirty = false;
        };
        std::array<BoundGroup, kMaxBindGroups> m_groups;
    };
}
