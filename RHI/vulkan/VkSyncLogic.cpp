// SPDX-License-Identifier: Apache-2.0
#include "RHI/vulkan/VkSyncLogic.hpp"

#include <algorithm>

namespace rhi::Vk {
    namespace {
        struct Scope { Stage stage; Access access; };

        // The work that last touched an image that is in this usage (what a barrier must wait for).
        // Phase 0 additions: DepthRead / StorageRead / StorageWrite / VertexShaderRead /
        // ComputeShaderRead scope the source side of the new states.
        Scope SourceScope(Usage u) {
            switch (u) {
                case Usage::TransferSrc: return {Stage::Transfer, Access::TransferRead};
                case Usage::TransferDst: return {Stage::Transfer, Access::TransferWrite};
                case Usage::ShaderRead: return {Stage::FragmentShader, Access::ShaderRead};
                case Usage::ColorAttachment: return {Stage::ColorOutput, Access::ColorWrite};
                case Usage::DepthAttachment: return {Stage::FragmentTests, Access::DepthWrite};
                case Usage::DepthRead: return {Stage::FragmentTests, Access::DepthRead};
                case Usage::StorageRead: return {Stage::FragmentShader | Stage::ComputeShader, Access::ShaderRead};
                case Usage::StorageWrite: return {Stage::ComputeShader, Access::ShaderWrite};
                case Usage::VertexShaderRead: return {Stage::VertexShader, Access::ShaderRead};
                case Usage::ComputeShaderRead: return {Stage::ComputeShader, Access::ShaderRead};
                case Usage::Present: return {Stage::BottomOfPipe, Access::None};
                case Usage::Undefined: break;
            }
            return {Stage::TopOfPipe, Access::None}; // nothing to wait for
        }

        // The work that will use the image next (what must wait for the barrier).
        Scope DestScope(Usage u) {
            switch (u) {
                case Usage::TransferSrc: return {Stage::Transfer, Access::TransferRead};
                case Usage::TransferDst: return {Stage::Transfer, Access::TransferWrite};
                case Usage::ShaderRead: return {Stage::FragmentShader, Access::ShaderRead};
                case Usage::ColorAttachment: return {Stage::ColorOutput, Access::ColorRead | Access::ColorWrite}; // blending reads the target
                case Usage::DepthAttachment: return {Stage::FragmentTests, Access::DepthRead | Access::DepthWrite};
                case Usage::DepthRead: return {Stage::FragmentTests, Access::DepthRead};
                case Usage::StorageRead: return {Stage::FragmentShader | Stage::ComputeShader, Access::ShaderRead};
                case Usage::StorageWrite: return {Stage::ComputeShader, Access::ShaderWrite};
                case Usage::VertexShaderRead: return {Stage::VertexShader, Access::ShaderRead};
                case Usage::ComputeShaderRead: return {Stage::ComputeShader, Access::ShaderRead};
                case Usage::Present: return {Stage::BottomOfPipe, Access::None};
                case Usage::Undefined: break;
            }
            return {Stage::BottomOfPipe, Access::None};
        }

        bool IsWriting(Usage u) {
            return u == Usage::TransferDst || u == Usage::ColorAttachment || u == Usage::DepthAttachment
                || u == Usage::StorageWrite;
        }
    }

    Layout LayoutOf(Usage u) {
        switch (u) {
            case Usage::TransferSrc: return Layout::TransferSrc;
            case Usage::TransferDst: return Layout::TransferDst;
            case Usage::ShaderRead: return Layout::ShaderReadOnly;
            case Usage::ColorAttachment: return Layout::ColorAttachment;
            case Usage::DepthAttachment: return Layout::DepthStencilAttachment; // valid for pure depth AND depth/stencil formats
            case Usage::DepthRead: return Layout::DepthStencilReadOnly;         // Phase 0: read-only depth
            case Usage::StorageRead: return Layout::General;                     // storage images live in GENERAL
            case Usage::StorageWrite: return Layout::General;
            case Usage::VertexShaderRead: return Layout::ShaderReadOnly;
            case Usage::ComputeShaderRead: return Layout::ShaderReadOnly;
            case Usage::Present: return Layout::PresentSrc;
            case Usage::Undefined: break;
        }
        return Layout::Undefined;
    }

    bool NeedsBarrier(Usage from, Usage to) {
        if (from != to) return true;
        return IsWriting(from);
    }

    Barrier MakeBarrier(Usage from, Usage to) {
        const Scope src = SourceScope(from);
        const Scope dst = DestScope(to);
        Barrier b;
        b.srcStage = src.stage;
        b.srcAccess = src.access;
        b.dstStage = dst.stage;
        b.dstAccess = dst.access;
        b.oldLayout = LayoutOf(from);
        b.newLayout = LayoutOf(to);
        return b;
    }

    SubmitBatchPlan PlanSubmitBatch(const SubmitBatchInput& in) {
        SubmitBatchPlan plan;
        if (in.listCount == 0) { plan.empty = true; return plan; }
        if (in.anyTouchesPresentable) {
            plan.waitAcquire = in.acquirePending;
            // the binary render-finished semaphore must not be signalled twice before a wait:
            // exactly one submit of the frame signals it (the batch does, once).
            plan.signalRenderFinished = !in.renderFinishedSignalled;
        }
        // the batch is frame work: ONE fence covers every list of the batch (the frame slot's),
        // so BeginFrame's slot wait retires the whole batch at once — no per-list fences.
        plan.useFrameFence = true;
        return plan;
    }

    StagingCarve PlanStagingCarve(std::vector<StagingBlockState>& blocks, uint64_t size, uint64_t kBlock) {
        constexpr uint64_t kAlign = 4; // BufferImageCopy/bufferOffset must be 4-aligned
        StagingCarve out;
        if (size > kBlock) {
            // oversized: a dedicated exact-size block — reuse a FREE one (used == 0), else append
            for (size_t i = 0; i < blocks.size(); ++i) {
                if (blocks[i].dedicated && blocks[i].used == 0 && blocks[i].capacity >= size) {
                    out.blockIndex = static_cast<uint32_t>(i);
                    blocks[i].used = size; // occupied this cycle (Reset clears it)
                    return out;
                }
            }
            out.appended = true;
            out.newCapacity = size;
            out.blockIndex = static_cast<uint32_t>(blocks.size()); // the index the new block gets
            return out;
        }
        // standard ring: first standard block with room; a write never spans two blocks
        for (size_t i = 0; i < blocks.size(); ++i) {
            StagingBlockState& b = blocks[i];
            if (b.dedicated) continue;
            const uint64_t aligned = (b.used + kAlign - 1) / kAlign * kAlign;
            if (aligned + size <= b.capacity) {
                out.blockIndex = static_cast<uint32_t>(i);
                out.inBlockOffset = aligned;
                b.used = aligned + size;
                return out;
            }
        }
        out.appended = true;
        out.newCapacity = kBlock;
        out.blockIndex = static_cast<uint32_t>(blocks.size());
        return out;
    }

    // ---- Phase 0: buffer barriers ------------------------------------------------------------------------------
    BufferScope ScopeOf(BufferState u) {
        switch (u) {
            case BufferState::HostWrite: return {Stage::Host, Access::MemoryWrite};
            case BufferState::TransferSrc: return {Stage::Transfer, Access::TransferRead};
            case BufferState::TransferDst: return {Stage::Transfer, Access::TransferWrite};
            case BufferState::VertexRead: return {Stage::VertexInput, Access::VertexAttributeRead};
            case BufferState::IndexRead: return {Stage::VertexInput, Access::IndexRead};
            case BufferState::UniformRead: return {Stage::VertexShader | Stage::FragmentShader | Stage::ComputeShader, Access::UniformRead};
            case BufferState::StorageRead: return {Stage::VertexShader | Stage::FragmentShader | Stage::ComputeShader, Access::ShaderRead};
            case BufferState::StorageWrite: return {Stage::ComputeShader, Access::ShaderWrite};
            case BufferState::IndirectRead: return {Stage::DrawIndirect, Access::IndirectCommandRead};
            case BufferState::ReadbackRead: return {Stage::Transfer, Access::TransferWrite}; // copied into by the GPU first
            case BufferState::HostRead: return {Stage::Host, Access::MemoryRead};
            case BufferState::None: break;
        }
        return {Stage::None, Access::None};
    }

    bool NeedsBufferBarrier(BufferState from, BufferState to) {
        if (from == to) {
            // writes need ordering against themselves too (write-after-write), host crossings
            // fence the CPU/GPU boundary; plain read-only re-reads do not
            switch (to) {
                case BufferState::StorageWrite:
                case BufferState::TransferDst:
                case BufferState::HostWrite:
                case BufferState::ReadbackRead:
                case BufferState::HostRead:
                    return true;
                default: return false;
            }
        }
        // to/from None (first use) needs no barrier: nothing to order against
        if (from == BufferState::None || to == BufferState::None) return false;
        // UniformRead twice in different draws is read-only -> no barrier; anything else transitions
        return true;
    }

    Barrier MakeBufferBarrier(BufferState from, BufferState to) {
        const BufferScope src = ScopeOf(from);
        const BufferScope dst = ScopeOf(to);
        Barrier b;
        b.srcStage = src.stage;
        b.srcAccess = src.access;
        b.dstStage = dst.stage;
        b.dstAccess = dst.access;
        b.oldLayout = Layout::Undefined; // buffers have no layouts
        b.newLayout = Layout::Undefined;
        return b;
    }

    // ---- Phase 0: queue ownership transfers ----------------------------------------------------------------------
    QueueFamilyPair FamiliesOf(QueueTransfer transfer, uint32_t graphicsFamily, uint32_t transferFamily) {
        QueueFamilyPair out; // {QueueFamilyIgnored, QueueFamilyIgnored} by construction (~0u)
        switch (transfer) {
            case QueueTransfer::ReleaseToTransfer: out.src = graphicsFamily; out.dst = transferFamily; break;
            case QueueTransfer::AcquireFromTransfer: out.src = transferFamily; out.dst = graphicsFamily; break;
            case QueueTransfer::ReleaseToGraphics: out.src = transferFamily; out.dst = graphicsFamily; break;
            case QueueTransfer::AcquireToGraphics: out.src = graphicsFamily; out.dst = transferFamily; break;
            case QueueTransfer::None: break;
        }
        return out;
    }

    bool IsQueueTransfer(QueueTransfer t) { return t != QueueTransfer::None; }

    // ---- Phase 0: the staging ring's fence-tracked retirement ----------------------------------------------------
    uint64_t RetireStagingCursor(const std::vector<std::pair<uint64_t, uint64_t>>& inFlight,
                                 uint64_t completedFrame) {
        uint64_t highest = 0;
        for (const auto& [frame, cursor] : inFlight)
            if (frame <= completedFrame) highest = std::max(highest, cursor);
        return highest;
    }

    SubmitPlan PlanSubmit(const SubmitInput& in) {
        SubmitPlan plan;
        if (in.touchesPresentable) {
            plan.waitAcquire = in.acquirePending;
            // A binary semaphore must not be signalled twice before it is waited on. One list per frame draws into the
            // swapchain image (documented in CommandList.hpp); a second one would race Present, so it does not signal.
            plan.signalRenderFinished = !in.renderFinishedSignalled;
            plan.useFrameFence = true;
        } else {
            plan.blocking = true; // uploads and mip generation: simple and safe, like the legacy single-time commands
        }
        return plan;
    }

    bool PresentNeedsEmptySubmit(bool acquirePending, bool renderFinishedSignalled) {
        return acquirePending || !renderFinishedSignalled;
    }

    MipExtent MipSize(uint32_t width, uint32_t height, uint32_t level) {
        return {std::max(1u, width >> level), std::max(1u, height >> level)};
    }
}
