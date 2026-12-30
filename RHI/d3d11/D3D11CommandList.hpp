// SPDX-License-Identifier: Apache-2.0
#pragma once

// A D3D11 command list RECORDS a plain-data command vector (any thread) and D3D11Device::Submit
// REPLAYS it on the immediate context. The recording holds only handles and values - never
// resource pointers - so a resource destroyed between record and submit simply skips its commands
// (the same contract as every other backend), and Create* / Write* from worker threads never race
// a recording. The list can be reused after submit.
//
// Replay state (pipeline, bind groups, vertex / index buffers) lives in the Replayer in the .cpp:
// bind groups are resolved to flat D3D11 slots lazily at the next draw / dispatch, because the RHI
// lets a group be set before the pipeline that defines where its resources go.

#include <array>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include "RHI/CommandList.hpp"
#include "RHI/d3d11/D3D11Device.hpp"

namespace rhi::Dx11 {
    constexpr uint32_t kMaxDynamicOffsets = 8;
    constexpr uint32_t kMaxPushBytes = 128;

    namespace Cmd {
        struct BeginPass { RenderPassDesc desc; std::string name; };
        struct EndPass {};
        struct SetPipeline { PipelineHandle pipeline; };
        struct SetBindGroup { uint32_t set = 0; BindGroupHandle group; std::array<uint32_t, kMaxDynamicOffsets> offsets{}; uint32_t offsetCount = 0; };
        struct SetVertexBuffer { uint32_t slot = 0; BufferHandle buffer; uint64_t offset = 0; };
        struct SetIndexBuffer { BufferHandle buffer; IndexType type = IndexType::UInt32; uint64_t offset = 0; };
        struct SetViewport { Viewport viewport; };
        struct SetScissor { Rect2D rect; };
        struct SetStencilRef { uint32_t reference = 0; };
        struct Draw { uint32_t vertexCount = 0, instanceCount = 1, firstVertex = 0, firstInstance = 0; };
        struct DrawIndexed { uint32_t indexCount = 0, instanceCount = 1, firstIndex = 0; int32_t baseVertex = 0; uint32_t firstInstance = 0; };
        struct DrawIndirect { BufferHandle args; uint64_t offset = 0; bool indexed = false; };
        struct BeginCompute { std::string name; };
        struct EndCompute {};
        struct SetComputePipeline { ComputePipelineHandle pipeline; };
        struct Dispatch { uint32_t x = 1, y = 1, z = 1; };
        struct DispatchIndirect { BufferHandle args; uint64_t offset = 0; };
        struct CopyTextureToTexture { TextureCopyRegion region; };
        struct CopyBuffer { BufferHandle src, dst; uint64_t size = 0, srcOffset = 0, dstOffset = 0; };
        struct CopyBufferToTexture { BufferHandle src; TextureHandle dst; TextureCopy copy; };
        struct CopyTextureToBuffer { TextureHandle src; BufferHandle dst; TextureCopy copy; };
        struct GenerateMipmaps { TextureHandle texture; };
        struct Blit { BlitRegion region; };
        struct PushConstants { ShaderStage stages = ShaderStage::Vertex; uint32_t size = 0; std::array<std::byte, kMaxPushBytes> data{}; };
        struct WriteTimestamp { QueryPoolHandle pool; uint32_t index = 0; };
        struct PushGroup { std::string name; };
        struct PopGroup {};
        struct Native { std::function<void(const NativeCommandContext&)> fn; };
    }

    using Command = std::variant<Cmd::BeginPass, Cmd::EndPass, Cmd::SetPipeline, Cmd::SetBindGroup, Cmd::SetVertexBuffer, Cmd::SetIndexBuffer,
                                 Cmd::SetViewport, Cmd::SetScissor, Cmd::SetStencilRef, Cmd::Draw, Cmd::DrawIndexed, Cmd::DrawIndirect,
                                 Cmd::BeginCompute, Cmd::EndCompute, Cmd::SetComputePipeline, Cmd::Dispatch, Cmd::DispatchIndirect,
                                 Cmd::CopyTextureToTexture, Cmd::CopyBuffer, Cmd::CopyBufferToTexture, Cmd::CopyTextureToBuffer,
                                 Cmd::GenerateMipmaps, Cmd::Blit, Cmd::PushConstants, Cmd::WriteTimestamp, Cmd::PushGroup, Cmd::PopGroup, Cmd::Native>;

    class D3D11CommandList final : public ICommandList {
        public:
        explicit D3D11CommandList(D3D11Device& device) : m_dev(device) {}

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
        void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) override;
        void BeginComputePass(const char* name) override;
        void EndComputePass() override;
        void SetComputePipeline(ComputePipelineHandle pipeline) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void CopyTextureToTexture(const TextureCopyRegion& region) override;
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) override;
        void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) override;
        void CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) override;
        void GenerateMipmaps(TextureHandle texture) override;
        void BlitTexture(const BlitRegion& region) override;
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override;
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override;
        void BeginQuery(QueryPoolHandle, uint32_t) override {}  // statistics queries are not offered on D3D11
        void EndQuery(QueryPoolHandle, uint32_t) override {}
        void PushDebugGroup(const char* name) override;
        void PopDebugGroup() override;
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        // Replays everything recorded on the immediate context (D3D11Device::Submit, ctxMutex held) and
        // empties the list.
        void Replay();

        private:
        D3D11Device& m_dev;
        std::vector<Command> m_commands;
    };
}
