// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "RHI/Descriptors.hpp"
#include "RHI/GraphicsAPI.hpp"
#include "RHI/Log.hpp"

namespace rhi {
    // What the escape hatch hands out. Only the fields of the running backend are set:
    //   Vulkan: commandBuffer = VkCommandBuffer          WebGPU: encoder = WGPURenderPassEncoder
    //   OpenGL: nothing (the callback runs on the GL thread at the right point of the stream)
    //   WebGPU: encoder = the open WGPURenderPassEncoder when inRenderPass, else the WGPUCommandEncoder
    struct NativeCommandContext {
        GraphicsAPI api = GraphicsAPI::None;
        void* commandBuffer = nullptr;
        void* encoder = nullptr;
        bool inRenderPass = false;
    };

    // Records GPU work. Created by IDevice, consumed by IDevice::Submit. State (pipeline, bind
    // groups, vertex/index buffers) is reset at every BeginRenderPass, as in WebGPU.
    // Command lists must be SUBMITTED in the order they were RECORDED: the Vulkan backend tracks image layouts
    // while recording. A texture that has been a render target cannot be sampled yet (render-to-texture arrives
    // with the render graph). Exactly ONE list per frame may render into the swapchain's back buffer.
    //
    // The MT recording contract: a command list may be RECORDED on any thread. IDevice::
    // CreateCommandList is thread-safe (Vulkan keeps one command pool per recording thread; GL
    // records a replayable stream; WebGPU's wgpu-native objects are internally synchronized, its
    // Dawn / browser flavors record on the render thread), and one list belongs to one thread at
    // a time. Submission stays on the render thread, in recording order — which also guarantees
    // another thread's recording is finished before its buffers are freed back into its pool.
    class ICommandList {
        public:
        virtual ~ICommandList() = default;

        virtual void BeginRenderPass(const RenderPassDesc& desc) = 0;
        virtual void EndRenderPass() = 0;

        virtual void SetPipeline(PipelineHandle pipeline) = 0;
        virtual void SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets = {}) = 0;
        virtual void SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset = 0) = 0;
        virtual void SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset = 0) = 0;
        // Every render pass starts with a viewport and scissor covering the whole attachment
        // (WebGPU semantics). Set them only to narrow that.
        virtual void SetViewport(const Viewport& viewport) = 0;
        virtual void SetScissor(const Rect2D& rect) = 0;

        // Stencil: the reference value the stencil test compares against (both faces).
        // Inside a render pass only; takes effect for the current pipeline's stencil state.
        // Validation refuses it when the pass has no depth attachment with stencil bits.
        virtual void SetStencilReference(uint32_t reference) = 0;

        virtual void Draw(uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t firstVertex = 0, uint32_t firstInstance = 0) = 0;
        virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0,
                                 int32_t baseVertex = 0, uint32_t firstInstance = 0) = 0;

        // GPU-driven / indirect draws (inside a render pass; caps.indirectDraw must be true). The args
        // live in a BufferUsage::Indirect buffer at `offset` (multiple of 4); one draw consumes
        // sizeof(rhi::DrawIndirectArgs) / sizeof(rhi::DrawIndexedIndirectArgs) bytes. Everything the
        // draw needs is what is currently bound: pipeline, bind groups, vertex / index buffers, and —
        // for batched instanced draws — vertex buffer slot 1 with the per-instance stream plus
        // args.firstInstance pointing at the batch's first instance (needs caps.indirectFirstInstance
        // on Vulkan / WebGPU; plain DrawIndexed has no such constraint).
        virtual void DrawIndirect(BufferHandle argsBuffer, uint64_t offset = 0) = 0;
        virtual void DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset = 0) = 0;
        // `drawCount` tightly packed DrawIndexedIndirectArgs sharing the bound state. Native
        // multi-draw where the backend overrides this; otherwise one indirect draw per record.
        virtual void MultiDrawIndexedIndirect(BufferHandle argsBuffer, uint32_t drawCount, uint64_t offset = 0) {
            for (uint32_t i = 0; i < drawCount; ++i)
                DrawIndexedIndirect(argsBuffer, offset + uint64_t(i) * sizeof(DrawIndexedIndirectArgs));
        }
        // Indirect with a DEVICE-side count (caps.indirectCount). maxDraws is the args
        // array's capacity; countBuffer/countOffset names one uint32 the GPU reads at draw time
        // (a compute cull pass writes it — no host round trip, no overdraw beyond maxDraws).
        // Backends without the feature no-op (the renderer must gate on caps).
        virtual void DrawIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                       uint32_t maxDraws, uint64_t argsOffset = 0, uint64_t countOffset = 0) {
            (void)argsBuffer; (void)countBuffer; (void)maxDraws; (void)argsOffset; (void)countOffset;
            RHI_LOG_ERROR("RHI: {} is not implemented on this backend", "DrawIndirectCount");
        }
        virtual void DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                              uint32_t maxDraws, uint64_t argsOffset = 0, uint64_t countOffset = 0) {
            (void)argsBuffer; (void)countBuffer; (void)maxDraws; (void)argsOffset; (void)countOffset;
            RHI_LOG_ERROR("RHI: {} is not implemented on this backend", "DrawIndexedIndirectCount");
        }
        // device-side DISPATCH args (caps.dispatchIndirect): argsBuffer holds a
        // DispatchIndirectCommand (three uint32s: x, y, z group counts). A compute pass can
        // spawn the next compute pass (compaction, scan, cull).
        virtual void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset = 0) {
            (void)argsBuffer; (void)offset;
            RHI_LOG_ERROR("RHI: {} is not implemented on this backend", "DispatchIndirect");
        }

        // compute (caps.compute)
        // A compute pass replaces the render pass while it is open: SetComputePipeline, SetBindGroup
        // and Dispatch are the legal commands. Pass state (pipeline, bind groups) is reset at
        // BeginComputePass, as in WebGPU. Storage buffers a dispatch WRITES are made visible to
        // everything that follows automatically (the backend inserts the barrier after each dispatch).
        virtual void BeginComputePass(const char* name = nullptr) = 0;
        virtual void EndComputePass() = 0;
        virtual void SetComputePipeline(ComputePipelineHandle pipeline) = 0;
        // Workgroup count per dimension, all >= 1 and <= caps.maxComputeWorkGroupCount.
        virtual void Dispatch(uint32_t x, uint32_t y = 1, uint32_t z = 1) = 0;

        // Outside a render / compute pass only. Same format and sample count on both sides (validation
        // enforces it); width / height 0 = the full source mip level.
        virtual void CopyTextureToTexture(const TextureCopyRegion& region) = 0;

        // Outside a render pass only.
        virtual void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset = 0, uint64_t dstOffset = 0) = 0;
        virtual void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) = 0;
        // Texture -> buffer (the golden-image / screenshot road: render target -> readback buffer).
        // Outside a render pass only. The source needs TextureUsage::CopySrc, the buffer
        // BufferUsage::CopyDst; `copy` addresses the mip level and the region exactly like
        // CopyBufferToTexture (bytesPerRow 0 = tightly packed). The buffer's memory type decides
        // where the bytes land: MemoryType::Readback gives the CPU a mapping through
        // IDevice::ReadBufferSync. Depth/stencil formats are refused (validation) — depth
        // readback goes through a sampled depth pass like the scene renderer's shadow blur.
        virtual void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) = 0;
        // Fills mip levels 1..N-1 from level 0 (box / linear downsample). Needs Sampled | CopySrc | CopyDst
        // usage and mipLevels > 1; outside a render pass only. Vulkan: blit chain, GL: glGenerateMipmap,
        // WebGPU: an internal downsample pass (the backend adds the usage it needs itself).
        virtual void GenerateMipmaps(TextureHandle texture) = 0;

        // Texture-to-texture BLIT with scaling: the source rect is stretched / shrunk into
        // the destination rect (BlitRegion: same format, single sample, 2D, outside a render
        // pass). Vulkan: vkCmdBlitImage; GL: glBlitFramebuffer; WebGPU: an internal
        // sample-and-draw pass (the RGBA8 family, as its GenerateMipmaps).
        virtual void BlitTexture(const BlitRegion& region) = 0;

        // queries (caps.timestampQueries / caps.pipelineStatistics)
        // Push constants / root constants (PipelineLayoutDesc::pushConstants declares the
        // ranges; caps.maxPushConstantsSize bounds the block). Writes `data` at the block's
        // offset 0 for the ranges whose stages include `stages`; the values apply from the next
        // draw / dispatch and stay until the next SetPushConstants or pipeline change. Allowed
        // anywhere in the stream.
        virtual void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) = 0;

        // Writes the GPU clock into pool[index]. Allowed anywhere, at the exact point of the
        // stream it was recorded (inside passes too). Timestamps pools only.
        virtual void WriteTimestamp(QueryPoolHandle pool, uint32_t index) = 0;
        // A pipeline-statistics query pool only: everything between Begin and End (inside
        // passes too) counts into pool[index]; ResolveQueryPool reads the counters after
        // WaitIdle. Begin again (on another slot) re-arms the counting from zero.
        virtual void BeginQuery(QueryPoolHandle pool, uint32_t index) = 0;
        virtual void EndQuery(QueryPoolHandle pool, uint32_t index) = 0;

        virtual void PushDebugGroup(const char* name) = 0;
        virtual void PopDebugGroup() = 0;

        // Escape hatch for third-party renderers that need the real encoder (the ImGui backends).
        // Runs immediately on Vulkan / WebGPU, at its place in the stream on OpenGL. Use sparingly.
        virtual void RecordNative(std::function<void(const NativeCommandContext&)> fn) = 0;

        // Parallel recording (secondary command buffers)
        // Vulkan: BeginSecondary allocates a SECONDARY command buffer from the CALLING thread's
        // pool, so worker threads record concurrently into independent buffers; the primary
        // executes them all with ExecuteSecondaries in the GIVEN order (the deterministic
        // submit order, now inside one render pass too). JOIN BEFORE SUBMITTING: Finish /
        // ExecuteSecondaries / the device's Submit must run after every recording thread is
        // joined — a command pool must not be touched from two threads at once.
        // Backends with a single stream implement this by recording into the main stream
        // between markers: BeginSecondary/EndSecondary sections replay exactly where
        // ExecuteSecondaries puts them, order preserved (semantically identical, just serial).
        // The id returned by BeginSecondary must be passed to EndSecondary ONCE and is valid
        // until Finish(). kNoSecondary is the "this backend has no secondary support" sentinel.
        static constexpr uint32_t kNoSecondary = 0xFFFFFFFFu;
        virtual uint32_t BeginSecondary() { return kNoSecondary; }
        virtual bool EndSecondary(uint32_t /*id*/) { return false; }
        virtual void ExecuteSecondaries(std::span<const uint32_t> /*ids*/) {} // no-op: nothing recorded
    };
}
