// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "RHI/CommandList.hpp"
#include "RHI/opengl/GLDevice.hpp"

namespace rhi::Gl {
    // Records a small command vector, replayed on Submit (GL itself is a giant state machine on
    // one thread; recording makes the semantics the same as the other backends and keeps
    // off-thread recording open for later, as docs/RHI_ARCHITECTURE.md describes).
    //
    // At replay: BeginRenderPass clears + binds the FBO (or the default framebuffer for the
    // swapchain's back buffer), SetPipeline diffs the pipeline block through the state cache,
    // SetBindGroup stores {slot -> UBO range / texture + sampler} state, draws feed the
    // cached VAO + topology.
    class GLCommandList final : public ICommandList {
        public:
        explicit GLCommandList(GLDevice& device) : m_dev(device) {}
        ~GLCommandList() override;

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
        void MultiDrawIndexedIndirect(BufferHandle argsBuffer, uint32_t drawCount, uint64_t offset) override;
        void BeginComputePass(const char* name) override;
        void EndComputePass() override;
        void SetComputePipeline(ComputePipelineHandle pipeline) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void CopyTextureToTexture(const TextureCopyRegion& region) override;
        void BlitTexture(const BlitRegion& region) override;
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) override;
        void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) override;
        void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) override;
        void GenerateMipmaps(TextureHandle texture) override;
        // queries. Timestamps replay glQueryCounter(GL_TIMESTAMP); pipeline statistics have
        // no GL equivalent (validation refuses such pools' creation; the raw path logs it).
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override;
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override;
        void EndQuery(QueryPoolHandle pool, uint32_t index) override;
        // Push constants through the emulated TitanPush block: the values stream into a
        // 256-byte ring slot at replay, and the draw binds it at the reserved kPushBindingGL point.
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override;
        void PushDebugGroup(const char* name) override;
        void PopDebugGroup() override;
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        // Replays every recorded command on the GL context (GLDevice::Submit). The list can be reused.
        void Replay();
        size_t CommandCount() const { return m_cmds.size(); }

        private:
        // recorded command data (small: everything else is resolved at replay)
        struct CmdBegin { RenderPassDesc desc; };
        struct CmdEnd {};
        struct CmdPipeline { PipelineHandle pipeline; };
        struct CmdGroup { uint32_t set; BindGroupHandle group; uint32_t dynamicOffset; };
        struct CmdVertex { uint32_t slot; BufferHandle buffer; uint64_t offset; };
        struct CmdIndex { BufferHandle buffer; IndexType type; uint64_t offset; };
        struct CmdViewport { Viewport viewport; };
        struct CmdScissor { Rect2D rect; };
        struct CmdStencilRef { uint32_t reference; };
        struct CmdDraw { uint32_t vertexCount, instanceCount, firstVertex, firstInstance; };
        struct CmdDrawIndexed { uint32_t indexCount, instanceCount, firstIndex; int32_t baseVertex; uint32_t firstInstance; };
        struct CmdDrawIndirect { BufferHandle args; uint64_t offset; bool indexed; uint32_t count = 1; };
        struct CmdComputeBegin { std::string name; };
        struct CmdComputeEnd {};
        struct CmdComputePipeline { ComputePipelineHandle pipeline; };
        struct CmdDispatch { uint32_t x, y, z; };
        struct CmdDispatchIndirect { BufferHandle argsBuffer; uint64_t offset = 0; };
        struct CmdCopyBuffer { BufferHandle src, dst; uint64_t size, srcOffset, dstOffset; };
        struct CmdCopyTexture { BufferHandle src; TextureHandle dst; TextureCopy copy; };
        struct CmdCopyTextureToBuf { TextureHandle src; BufferHandle dst; TextureCopy copy; };
        struct CmdCopyTexTex { TextureCopyRegion region; };
        struct CmdBlit { BlitRegion region; };
        struct CmdWriteTimestamp { QueryPoolHandle pool; uint32_t index = 0; };
        struct CmdPushConstants { std::vector<std::byte> data; };
        struct CmdMipmaps { TextureHandle texture; };
        struct CmdDebug { std::string name; bool push; };
        struct CmdNativeFn { std::function<void(const NativeCommandContext&)> fn; };
        using Cmd = std::variant<CmdBegin, CmdEnd, CmdPipeline, CmdGroup, CmdVertex, CmdIndex, CmdViewport, CmdScissor,
                                 CmdStencilRef, CmdDraw, CmdDrawIndexed, CmdDrawIndirect, CmdComputeBegin, CmdComputeEnd,
                                 CmdComputePipeline, CmdDispatch, CmdDispatchIndirect, CmdCopyBuffer, CmdCopyTexture, CmdCopyTextureToBuf,
                                 CmdCopyTexTex, CmdBlit, CmdWriteTimestamp, CmdPushConstants, CmdMipmaps, CmdDebug, CmdNativeFn>;

        // replay: one Do* per command, in stream order
        void DoBegin(const CmdBegin& c);
        void DoEnd();
        void DoPipeline(const CmdPipeline& c);
        void DoGroup(const CmdGroup& c);
        void DoVertex(const CmdVertex& c);
        void DoIndex(const CmdIndex& c);
        void DoViewport(const CmdViewport& c);
        void DoScissor(const CmdScissor& c);
        void DoStencilRef(const CmdStencilRef& c);
        void DoDraw(const CmdDraw& c);
        void DoDrawIndexed(const CmdDrawIndexed& c);
        void DoDrawIndirect(const CmdDrawIndirect& c);
        void DoComputeBegin(const CmdComputeBegin& c);
        void DoComputeEnd(const CmdComputeEnd& c);
        void DoComputePipeline(const CmdComputePipeline& c);
        void DoDispatch(const CmdDispatch& c);
        void DoDispatchIndirect(const CmdDispatchIndirect& c);
        void DoCopyBuffer(const CmdCopyBuffer& c);
        void DoCopyTexture(const CmdCopyTexture& c);
        void DoCopyTextureToBuf(const CmdCopyTextureToBuf& c);
        void DoCopyTexTex(const CmdCopyTexTex& c);
        void DoBlit(const CmdBlit& c);
        void DoWriteTimestamp(const CmdWriteTimestamp& c);
        void DoPushConstants(const CmdPushConstants& c);
        void DoMipmaps(const CmdMipmaps& c);
        void DoDebug(const CmdDebug& c); // KHR_debug groups when the extension is present
        void DoNative(const CmdNativeFn& c);
        void ApplyBindGroup(uint32_t set, const std::vector<GLDevice::SlotEntry>& slots);
        void DrawCommon(uint32_t instanceCount);

        GLDevice& m_dev;
        std::vector<Cmd> m_cmds;

        // replay state
        bool m_inPass = false;
        bool m_inCompute = false;
        PipelineHandle m_pipeline;
        ComputePipelineHandle m_computePipeline;
        std::vector<BufferHandle> m_vertexBuffers{std::vector<BufferHandle>(kMaxVertexBuffers)};
        std::vector<uint64_t> m_vertexOffsets{std::vector<uint64_t>(kMaxVertexBuffers)};
        BufferHandle m_indexBuffer;
        uint64_t m_indexOffset = 0;
        IndexType m_indexType = IndexType::UInt32;
        // Per-set applied group and dynamic offset (re-applied at every draw: that is what a
        // dynamic-offset UBO slice means on GL, emulated with glBindBufferRange).
        struct AppliedGroup { BindGroupHandle group; uint32_t dynamicOffset = 0; };
        std::vector<AppliedGroup> m_applied{std::vector<AppliedGroup>(kMaxBindGroups)};
        const GLDevice::PipelineRec* m_pipeRec = nullptr;
        const GLDevice::ComputePipelineRec* m_computeRec = nullptr;
        // MSAA resolve: the pass's resolve targets and size, saved at DoBegin for the DoEnd blit
        std::vector<TextureHandle> m_resolveColors;
        TextureHandle m_resolveDepth;
        GLuint m_passFbo = 0;         // the FBO the pass rendered into (read side of the resolve blit)
        uint32_t m_passW = 0, m_passH = 0;
        // Push constants: the ring slot the last SetPushConstants wrote and whether the bound
        // pipeline should read it (reset on every pipeline change, as the RHI contract says).
        uint32_t m_pushSlot = 0;
        uint64_t m_pushOffset = 0;
        bool m_pushActive = false;
    };
}
