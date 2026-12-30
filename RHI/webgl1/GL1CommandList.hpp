// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "RHI/CommandList.hpp"
#include "RHI/webgl1/GL1Device.hpp"

namespace rhi::Gl1 {
    // Records into a std::variant stream, replays it on Submit (like the OpenGL backend): the GL calls
    // only ever happen on the thread that owns the context. Compute / indirect / query commands are
    // refused at record time with a clear error - the caps say these do not exist.
    class GL1CommandList final : public ICommandList {
        public:
        explicit GL1CommandList(GL1Device& device) : m_dev(device) {}
        ~GL1CommandList() override = default;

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
        void DrawIndirect(BufferHandle, uint64_t) override { Refuse("DrawIndirect"); }
        void DrawIndexedIndirect(BufferHandle, uint64_t) override { Refuse("DrawIndexedIndirect"); }
        void BeginComputePass(const char*) override { Refuse("BeginComputePass"); }
        void EndComputePass() override {}
        void SetComputePipeline(ComputePipelineHandle) override {}
        void Dispatch(uint32_t, uint32_t, uint32_t) override { Refuse("Dispatch"); }
        void CopyTextureToTexture(const TextureCopyRegion& region) override;
        void BlitTexture(const BlitRegion& region) override;
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) override;
        void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) override;
        void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) override;
        void GenerateMipmaps(TextureHandle texture) override;
        void WriteTimestamp(QueryPoolHandle, uint32_t) override {}
        void BeginQuery(QueryPoolHandle, uint32_t) override {}
        void EndQuery(QueryPoolHandle, uint32_t) override {}
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override;
        void PushDebugGroup(const char*) override {}
        void PopDebugGroup() override {}
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        void Replay();
        size_t CommandCount() const { return m_cmds.size(); }

        private:
        struct CmdBegin { RenderPassDesc desc; };
        struct CmdEnd {};
        struct CmdPipeline { PipelineHandle pipeline; };
        struct CmdGroup { uint32_t set; BindGroupHandle group; std::array<uint32_t, 4> dynamicOffsets; uint32_t dynamicCount; };
        struct CmdVertex { uint32_t slot; BufferHandle buffer; uint64_t offset; };
        struct CmdIndex { BufferHandle buffer; IndexType type; uint64_t offset; };
        struct CmdViewport { Viewport viewport; };
        struct CmdScissor { Rect2D rect; };
        struct CmdStencilRef { uint32_t reference; };
        struct CmdDraw { uint32_t vertexCount, instanceCount, firstVertex, firstInstance; };
        struct CmdDrawIndexed { uint32_t indexCount, instanceCount, firstIndex; int32_t baseVertex; uint32_t firstInstance; };
        struct CmdCopyBuffer { BufferHandle src, dst; uint64_t size, srcOffset, dstOffset; };
        struct CmdCopyBufToTex { BufferHandle src; TextureHandle dst; TextureCopy copy; };
        struct CmdCopyTexToBuf { TextureHandle src; BufferHandle dst; TextureCopy copy; };
        struct CmdCopyTexTex { TextureCopyRegion region; };
        struct CmdBlit { BlitRegion region; };
        struct CmdPushConstants { std::vector<std::byte> data; };
        struct CmdMipmaps { TextureHandle texture; };
        struct CmdNativeFn { std::function<void(const NativeCommandContext&)> fn; };
        using Cmd = std::variant<CmdBegin, CmdEnd, CmdPipeline, CmdGroup, CmdVertex, CmdIndex, CmdViewport, CmdScissor, CmdStencilRef,
                                 CmdDraw, CmdDrawIndexed, CmdCopyBuffer, CmdCopyBufToTex, CmdCopyTexToBuf, CmdCopyTexTex, CmdBlit,
                                 CmdPushConstants, CmdMipmaps, CmdNativeFn>;

        void Refuse(const char* what);
        void DoBegin(const CmdBegin& c);
        void DoEnd();
        void DoPipeline(const CmdPipeline& c);
        void DoGroup(const CmdGroup& c);
        void DoDraw(const CmdDraw& c);
        void DoDrawIndexed(const CmdDrawIndexed& c);
        void DoCopyBuffer(const CmdCopyBuffer& c);
        void DoCopyBufToTex(const CmdCopyBufToTex& c);
        void DoCopyTexToBuf(const CmdCopyTexToBuf& c);
        void DoCopyTexTex(const CmdCopyTexTex& c);
        void DoBlit(const CmdBlit& c);
        void DoMipmaps(const CmdMipmaps& c);
        void DoNative(const CmdNativeFn& c);

        void ApplyBindGroup(uint32_t set);
        // Stages uniforms, textures, push block and attribute pointers for a draw. False: skip the draw.
        bool PrepareDraw(int64_t baseVertex, uint32_t firstInstance, uint32_t vertexIdCount);
        GLuint BindReadFramebuffer(TextureHandle texture); // FBO (or the default framebuffer) to read `texture` from

        GL1Device& m_dev;
        std::vector<Cmd> m_cmds;

        bool m_inPass = false;
        PipelineHandle m_pipeline;
        GL1Device::PipelineRec* m_pipeRec = nullptr;
        std::array<BufferHandle, kMaxVertexBuffers> m_vertexBuffers{};
        std::array<uint64_t, kMaxVertexBuffers> m_vertexOffsets{};
        BufferHandle m_indexBuffer;
        IndexType m_indexType = IndexType::UInt32;
        uint64_t m_indexOffset = 0;
        struct AppliedGroup { BindGroupHandle group; std::array<uint32_t, 4> offsets{}; uint32_t count = 0; };
        std::array<AppliedGroup, kMaxBindGroups> m_applied{};
        std::array<std::byte, 128> m_pushData{};
        uint64_t m_pushVersion = 0;
        bool m_pushActive = false;
        bool m_warnedNoShadow = false;
    };
}
