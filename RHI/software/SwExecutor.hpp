// SPDX-License-Identifier: Apache-2.0
// Software backend - the "GPU": executes a recorded CommandStream against the device's resource pools. Submit() on the
// render thread is the only caller, so the executor needs no locking of its own; the rasterizer fans a draw out over the
// WorkerPool in screen bands (each band replays the draw's triangles in order, so blending / depth results are identical
// to a serial run).
#pragma once

#include <array>
#include <atomic>
#include <vector>

#include "RHI/Caps.hpp"
#include "RHI/CommandStream.hpp"
#include "RHI/Device.hpp"
#include "RHI/software/SwResources.hpp"
#include "RHI/software/SwThreads.hpp"

namespace rhi::Software {
    // The simulated GPU clock: steady nanoseconds since the process started.
    uint64_t NowNs();

    // What a program sees of the bound sets, with every handle resolved to a pointer up front: shading threads never touch
    // the (mutex-guarded) pools.
    class BoundResources final : public ResourceAccess {
        public:
        struct SetBinding {
            BindGroupHandle group;
            std::vector<uint32_t> dynamicOffsets;
        };
        // Resolves `sets[0..kMaxBindGroups)` and the push-constant block. Dead handles simply leave their slots unbound.
        void Build(SwPools& pools, const std::array<SetBinding, kMaxBindGroups>& sets, const std::vector<std::byte>* push);

        std::byte* Buffer(uint32_t set, uint32_t binding, uint64_t* size, uint32_t arrayElement) const override;
        Vec4 Sample(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding, const SampleParams& params,
                    uint32_t arrayElement) const override;
        float SampleDepthCompare(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding, Vec2 uv, float layer,
                                 float reference, uint32_t arrayElement) const override;
        Vec4 Fetch(uint32_t set, uint32_t textureBinding, int32_t x, int32_t y, uint32_t mip, uint32_t layer, uint32_t arrayElement) const override;
        bool TextureSize(uint32_t set, uint32_t textureBinding, uint32_t mip, uint32_t* width, uint32_t* height, uint32_t arrayElement) const override;
        const std::byte* PushConstants(uint32_t* size) const override;

        private:
        struct Slot {
            uint32_t set = 0, binding = 0, element = 0;
            SwBuffer* buffer = nullptr;
            uint64_t offset = 0, size = 0;
            SwTexture* texture = nullptr;
            const SamplerDesc* sampler = nullptr;
        };
        const Slot* Find(uint32_t set, uint32_t binding, uint32_t element) const;
        std::vector<Slot> m_slots;
        static constexpr uint32_t kDirectBindings = 16;
        const Slot* m_direct[kMaxBindGroups][kDirectBindings] = {}; // (set, binding, element 0) -> slot, O(1) for the shading threads
        const std::byte* m_push = nullptr;
        uint32_t m_pushSize = 0;
    };

    class Executor {
        public:
        Executor(SwPools& pools, const DeviceCaps& caps, WorkerPool& workers) : m_pools(pools), m_caps(caps), m_workers(workers) {}

        void Run(const CommandStream& commands);

        // Per-frame counters (the device resets them at BeginFrame and reports them through GetStats()).
        DeviceStats::Counters counters;

        private:
        friend struct DrawJob;
        struct ColorAttachmentState {
            SwSubresource* sub = nullptr;
            Format format = Format::Undefined;
            uint32_t bytesPerPixel = 0;
        };
        struct PassState {
            bool active = false;
            ColorAttachmentState colors[kMaxColorAttachments];
            uint32_t colorCount = 0;
            SwSubresource* depth = nullptr;
            Format depthFormat = Format::Undefined;
            uint32_t width = 0, height = 0;
            Viewport viewport;
            Rect2D scissor;
            RenderPassDesc desc;
        };
        struct VertexBufferBinding { BufferHandle buffer; uint64_t offset = 0; };
        struct IndexBufferBinding { BufferHandle buffer; IndexType type = IndexType::UInt32; uint64_t offset = 0; };
        struct ActiveStatQuery { QueryPoolHandle pool; uint32_t index = 0; };
        struct DrawParams {
            bool indexed = false;
            uint32_t count = 0, instanceCount = 1, first = 0, firstInstance = 0;
            int32_t baseVertex = 0;
        };

        // ---- command handlers (SwExecutor.cpp) ----
        void Handle(const CmdBeginRenderPass&);
        void Handle(const CmdEndRenderPass&);
        void Handle(const CmdSetPipeline&);
        void Handle(const CmdSetBindGroup&);
        void Handle(const CmdSetVertexBuffer&);
        void Handle(const CmdSetIndexBuffer&);
        void Handle(const CmdSetViewport&);
        void Handle(const CmdSetScissor&);
        void Handle(const CmdSetStencilReference&);
        void Handle(const CmdDraw&);
        void Handle(const CmdDrawIndexed&);
        void Handle(const CmdDrawIndirect&);
        void Handle(const CmdDrawIndexedIndirect&);
        void Handle(const CmdDrawIndirectCount&);
        void Handle(const CmdDrawIndexedIndirectCount&);
        void Handle(const CmdBeginComputePass&);
        void Handle(const CmdEndComputePass&);
        void Handle(const CmdSetComputePipeline&);
        void Handle(const CmdDispatch&);
        void Handle(const CmdDispatchIndirect&);
        void Handle(const CmdCopyBuffer&);
        void Handle(const CmdCopyBufferToTexture&);
        void Handle(const CmdCopyTextureToBuffer&);
        void Handle(const CmdCopyTextureToTexture&);
        void Handle(const CmdBlitTexture&);
        void Handle(const CmdGenerateMipmaps&);
        void Handle(const CmdWriteTimestamp&);
        void Handle(const CmdBeginQuery&);
        void Handle(const CmdEndQuery&);
        void Handle(const CmdSetPushConstants&);
        void Handle(const CmdPushDebugGroup&);
        void Handle(const CmdPopDebugGroup&);
        void Handle(const CmdNative&) {}

        void ResetBindings();
        void RefreshResources();
        void RunDispatch(uint32_t x, uint32_t y, uint32_t z);
        void AddQueryStats(const PipelineStats& add);

        // ---- draws (SwDraw.cpp) ----
        void DoDraw(const DrawParams& params);

        SwPools& m_pools;
        const DeviceCaps& m_caps;
        WorkerPool& m_workers;

        PassState m_pass;
        PipelineHandle m_pipeline;
        ComputePipelineHandle m_computePipeline;
        std::array<BoundResources::SetBinding, kMaxBindGroups> m_sets;
        std::array<VertexBufferBinding, kMaxVertexBuffers> m_vertexBuffers;
        IndexBufferBinding m_indexBuffer;
        std::vector<std::byte> m_push;
        uint32_t m_stencilRef = 0;
        bool m_resourcesDirty = true;
        BoundResources m_resources;
        std::vector<ActiveStatQuery> m_activeStats;
    };
}
