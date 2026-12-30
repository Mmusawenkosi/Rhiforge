// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RHI/CommandList.hpp"
#include "RHI/webgpu/WgpuDevice.hpp"

namespace rhi::Wgpu {
    // One WGPUCommandEncoder, plus the render pass encoder while a pass is open. Handles are looked up in the
    // device's pools; an unknown handle (only possible without the validation layer) is logged and skipped.
    class WgpuCommandList final : public ICommandList {
        public:
        explicit WgpuCommandList(WgpuDevice& device) : m_dev(device) {}
        ~WgpuCommandList() override;

        void BeginRenderPass(const RenderPassDesc& desc) override;
        void EndRenderPass() override;
        void SetPipeline(PipelineHandle pipeline) override;
        void SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) override;
        void SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) override;
        void SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) override;
        void SetViewport(const Viewport& viewport) override;
        void SetScissor(const Rect2D& rect) override;
        void SetStencilReference(uint32_t reference) override; // M0: both faces, as in WebGPU's single reference
        void Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) override;
        void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) override;
        void DrawIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void BeginComputePass(const char* name) override;
        void EndComputePass() override;
        void SetComputePipeline(ComputePipelineHandle pipeline) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void CopyTextureToTexture(const TextureCopyRegion& region) override;
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) override;
        void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) override;
        void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) override;
        void GenerateMipmaps(TextureHandle texture) override;
        void BlitTexture(const BlitRegion& region) override; // M0: the scaled blit (internal render path)
        // M0: queries. Timestamps hit the encoder at their exact place of the stream; pipeline
        // statistics have no WebGPU equivalent (validation refuses such pools; the raw path logs it).
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override;
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override;
        void EndQuery(QueryPoolHandle pool, uint32_t index) override;
        // M0: push constants through the reserved dynamic-offset uniform group (the WGSL block
        // TitanPush at group index sets.size()); the values flush at the next draw / dispatch.
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override;
        // Phase 6: encoder-level debug groups (Dawn / wgpu-native / browser devtools show them).
        // Inside a pass the pass encoder takes its own group pair, so the calls land on whichever
        // encoder is live; the RHI keeps them balanced.
        void PushDebugGroup(const char* name) override;
        void PopDebugGroup() override;
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        // Ends the open pass (if any) and returns the finished buffer (the caller releases it), or nullptr if
        // nothing was recorded. The list can be reused afterwards.
        WGPUCommandBuffer Finish();

        private:
        WGPUCommandEncoder Encoder();
        void FlushPush(); // M0: rebind the reserved push-constants group with the pending slot
        void FlushPendingTimestamps(); // M0: wgpu-native flavor - in-pass timestamp writes, buffered to the pass end

        WgpuDevice& m_dev;
        WGPUCommandEncoder m_encoder = nullptr;
        WGPURenderPassEncoder m_pass = nullptr;
        TextureHandle m_depthSource, m_depthTarget; // the open pass's depth resolve, run when it ends
        void ResolveDepth();
        WGPUComputePassEncoder m_computePass = nullptr;
        // M0 push constants: the bound pipeline's reserved group (UINT32_MAX = none) and the
        // pending ring slot (rebound at the next draw / dispatch, as WebGPU requires).
        uint32_t m_pushGroupIndex = UINT32_MAX;
        uint64_t m_pushOffset = 0;
        bool m_pushDirty = false;
        // M0 timestamps: wgpu-native's writeTimestamp exists only on the command encoder (the
        // WebGPU spec shape), so in-pass requests wait here and land when the pass closes.
        // Always empty on Dawn (its pass encoders write in place, at the exact stream position).
        std::vector<std::pair<QueryPoolHandle, uint32_t>> m_pendingTimestamps;
    };
}
