// SPDX-License-Identifier: Apache-2.0
#pragma once

// The D3D12 ICommandList (see D3D12Device.hpp for the backend's scope notes). The list
// owns a command allocator (the MT recording contract: any thread may record its own list) and
// wraps one ID3D12GraphicsCommandList; Submit closes and executes it.

#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"
#include "RHI/d3d12/D3D12Convert.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

struct ID3D12GraphicsCommandList;
struct ID3D12CommandAllocator;

namespace rhi::Dx12 {
    struct RootParam; // D3D12Shared.hpp
    // The ABI shapes of D3D12_VERTEX_BUFFER_VIEW / D3D12_INDEX_BUFFER_VIEW, spelled locally so
    // this header stays free of the Windows SDK (the .cpp files use the real types and cast —
    // D3D12Device.cpp's static_asserts pin the ABI). D3D12Abi::kFormat* rides as the format.
    struct VertexViewAbi { uint64_t bufferLocation = 0; uint32_t sizeInBytes = 0; uint32_t strideInBytes = 0; };
    struct IndexViewAbi { uint64_t bufferLocation = 0; uint32_t sizeInBytes = 0; uint32_t format = 0; };
}

#include "RHI/d3d12/D3D12StateTracker.hpp"

namespace rhi::Dx12 {
    class D3D12Device;

    // The D3D12-native shapes the pass emulation needs.
    struct RenderPassState {
        // Bound targets' heap offsets + tracked states, resolved at BeginRenderPass.
        std::array<TextureHandle, kMaxColorAttachments> colors{};
        TextureHandle depth{};
        uint32_t colorCount = 0;
        std::array<float, 4> clearColors[kMaxColorAttachments] = {};
        float clearDepth = 1.0f;
        uint32_t clearStencil = 0;
        uint32_t depthLoad = 1; // LoadOp as the ABI value (1 = LOAD, 2 = CLEAR, 3 = DISCARD)
        uint32_t baseLayer = 0;
        bool open = false;
        bool computeOpen = false;
    };

    class D3D12CommandList final : public ICommandList {
        public:
        D3D12CommandList(D3D12Device& device, QueueType queue);
        ~D3D12CommandList() override;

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
        void DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                      uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) override;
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
        void BlitTexture(const BlitRegion& region) override;
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override;
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override;
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override;
        void EndQuery(QueryPoolHandle pool, uint32_t index) override;
        void PushDebugGroup(const char* name) override;
        void PopDebugGroup() override;
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override;

        // Closes the list for submission. Returns false when nothing was recorded.
        bool CloseForSubmit();
        ID3D12GraphicsCommandList* Native() { return m_list; }
        ListStateTracker& States() { return m_states; }
        BufferStateTracker& BufferStates() { return m_bufferStates; }
        bool IsCompute() const { return m_compute; } // recorded for the async compute queue

        public:
        // The device calls this after executing the list: `fence` reaches `value` when it is done.
        void MarkSubmitted(void* fence, uint64_t value) {
            if (m_current < m_allocators.size()) { m_allocators[m_current].fence = fence; m_allocators[m_current].value = value; }
        }

        private:
        void EnsureOpen();
        void ApplyBindGroup(uint32_t set); // writes the remembered group into the current root signature
        void TransitionTexture(TextureHandle texture, uint32_t targetState); // the ONLY way a list changes state
        // The internal blit / mipmap pass (an embedded fullscreen-triangle HLSL pair, the same
        // road the WebGPU backend takes — D3D12 has no native blit between arbitrary mips).
        void BlitInternal(TextureHandle src, uint32_t srcMip, TextureHandle dst, uint32_t dstMip,
                          const Rect2D& srcRect, const Rect2D& dstRect, FilterMode filter, bool forMips);

        D3D12Device& m_device;
        // An allocator may be reset only after the GPU finished the lists recorded into it, so a list
        // that is re-recorded while still in flight moves on to another one.
        struct PooledAllocator {
            ID3D12CommandAllocator* allocator = nullptr;
            void* fence = nullptr; // ID3D12Fence* of the last submission (null: never submitted)
            uint64_t value = 0;
        };
        std::vector<PooledAllocator> m_allocators;
        size_t m_current = 0;
        ID3D12CommandAllocator* m_allocator = nullptr; // m_allocators[m_current].allocator
        ID3D12GraphicsCommandList* m_list = nullptr;
        RenderPassState m_pass;
        bool m_open = false;
        bool m_hasWork = false;
        ListStateTracker m_states;
        BufferStateTracker m_bufferStates;
        bool m_compute = false;        // a COMPUTE-type list: dispatches, copies and barriers only
        bool m_computeActive = false;  // the last pipeline bound was a compute pipeline
        bool m_usesUav = false;        // a storage buffer was bound: a UAV barrier follows each dispatch
        void TransitionBuffer(BufferHandle buffer, uint32_t state);
        // Root arguments go to the compute or the graphics half of the root signature.
        void RootCbv(uint32_t index, uint64_t address);
        void RootSrv(uint32_t index, uint64_t address);
        void RootUav(uint32_t index, uint64_t address);
        void RootTable(uint32_t index, uint64_t gpuHandle);
        void RootConstants(uint32_t index, uint32_t words, const void* data);
        struct ActiveBinding {
            const std::vector<RootParam>* map = nullptr;
            const std::vector<BindLayoutHandle>* sets = nullptr;
            PipelineLayoutHandle layout;
        };
        ActiveBinding ActiveBindings() const;
        std::array<TextureHandle, 8> m_resolveColors{}; // the open pass's resolve targets
        TextureHandle m_resolveDepth;
        std::vector<std::pair<QueryPoolHandle, uint32_t>> m_timestamps; // resolved at close
        void ResolvePassTargets();

        // Bound state (re-applied on pipeline change where D3D12 needs it).
        PipelineHandle m_pipeline{};
        struct BoundGroup { BindGroupHandle group{}; std::vector<uint32_t> dynamicOffsets; };
        std::array<BoundGroup, 4> m_boundGroups{}; // survives pipeline changes, cleared per recording
        ComputePipelineHandle m_computePipeline{};
        PipelineLayoutHandle m_layout{};
        std::array<VertexViewAbi, kMaxVertexBuffers> m_vertexViews{};
        std::array<bool, kMaxVertexBuffers> m_vertexBound{};
        IndexViewAbi m_indexView{};
        bool m_indexBound = false;
    };
}
