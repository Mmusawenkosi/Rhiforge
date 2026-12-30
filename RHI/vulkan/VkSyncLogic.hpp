// SPDX-License-Identifier: Apache-2.0
#pragma once

// Vulkan-backend decisions that do NOT need Vulkan: image layout / barrier rules, which semaphores a submit waits
// on and signals, mip chain geometry. Plain C++ (no vulkan.h), so it is unit-tested everywhere
// (tests/VulkanLogicTests.cpp). VkConvert.cpp translates the abstract values below to vk:: flags; the device and
// command list only call these functions.

#include <cstdint>
#include <utility>
#include <vector>

#include "RHI/Types.hpp"

namespace rhi::Vk {
    // How an image is being used. The command list tracks one Usage per SUBRESOURCE (mip x layer) —
    // Phase 0 made the granularity per-mip/per-layer, so a blit barrier on level 3 no longer
    // re-orders the whole mip chain, and an upload to layer 2 of a 6-layer array leaves the rest alone.
    enum class Usage : uint8_t {
        Undefined,
        TransferSrc,      // copy / blit source
        TransferDst,      // copy / blit destination
        ShaderRead,       // sampled in a fragment/compute shader (layout: shader-read-only)
        ColorAttachment,  // written by a raster pass
        DepthAttachment,  // depth/stencil read+write by a raster pass
        Present,
        // ---- Phase 0: the missing states (the plan's list) -----------------------------------------
        DepthRead,        // read-only depth: bound as a depth attachment with write off, or sampled as
                          // a depth-compare texture while a pass depth-writes elsewhere; layout stays
                          // DepthStencilReadOnly (a layout the old table had no entry for).
        StorageRead,      // storage image READ in a compute/fragment shader (raster pipeline: general layout)
        StorageWrite,     // storage image WRITTEN by a compute shader
        VertexShaderRead, // sampled/ StorageRead by the VERTEX stage only: barrier scope must include the
                          // vertex input side of the pipeline, not just fragment/compute
        ComputeShaderRead // read by compute ONLY (no fragment side): the async-compute barrier scope
    };

    enum class Layout : uint8_t {
        Undefined,
        TransferSrc,
        TransferDst,
        ShaderReadOnly,
        ColorAttachment,
        DepthStencilAttachment,
        PresentSrc,
        // ---- Phase 0 layouts for the new states -----------------------------------------------------
        DepthStencilReadOnly, // read-only depth/stencil (a depth texture sampled post-pass, CSM reads)
        General                // storage read/write image access
    };

    enum class Stage : uint16_t {
        None = 0, TopOfPipe = 1, Transfer = 2, FragmentShader = 4, ColorOutput = 8, FragmentTests = 16,
        BottomOfPipe = 32, ComputeShader = 64,
        // ---- Phase 0 stages: vertex/indirect/uniform scopes ---------------------------------------
        DrawIndirect = 128,  // vkCmdDrawIndirect reads the args buffer (pre-raster, own stage)
        VertexInput = 256,   // vertex fetch reads VERTEX/INDEX buffers
        VertexShader = 512,  // vertex-stage reads: storage images / sampled textures in VS
        Host = 1024,         // host writes (WriteBuffer to host-visible memory)
        AllCommands = 2048   // everything (cross-queue waits where the consumer is unknown)
    };
    RHI_FLAGS(Stage)

    enum class Access : uint16_t {
        None = 0, TransferRead = 1, TransferWrite = 2, ShaderRead = 4, ColorRead = 8, ColorWrite = 16,
        DepthRead = 32, DepthWrite = 64, ShaderWrite = 128, IndirectCommandRead = 256,
        // ---- Phase 0 accesses: the buffer-side scopes real buffer barriers need --------------------
        VertexAttributeRead = 512, // vkCmdDraw vertex fetch
        IndexRead = 1024,         // vkCmdDrawIndexed index fetch
        UniformRead = 2048,      // UBO reads (every shader stage that follows the barrier)
        MemoryRead = 4096,        // host-side reads (readback: CPU may read the range now)
        MemoryWrite = 8192        // host-side writes (WriteBuffer to host-visible memory)
    };
    RHI_FLAGS(Access)

    struct Barrier {
        Stage srcStage = Stage::None, dstStage = Stage::None;
        Access srcAccess = Access::None, dstAccess = Access::None;
        Layout oldLayout = Layout::Undefined, newLayout = Layout::Undefined;
    };

    // ---- Phase 0: BUFFER barriers (the plan: "Add real buffer barriers instead of global ones") ----------
    // Which pipeline work reads/writes a buffer, in the same abstract Stage/Access vocabulary the image
    // barriers use. BufferState maps to these; the command list records the last usage per buffer and
    // emits a vk::BufferMemoryBarrier2 exactly when NeedsBufferBarrier says so (same read-only rule).
    enum class BufferState : uint8_t {
        None,
        HostWrite,          // WriteBuffer memcpy into host-visible memory
        TransferSrc,        // copy source
        TransferDst,        // copy destination
        VertexRead,        // SetVertexBuffer slot
        IndexRead,         // SetIndexBuffer
        UniformRead,       // bound through a UBO bind group
        StorageRead,       // SSBO read (vertex/compute/fragment)
        StorageWrite,      // SSBO written (compute or fragment writes back)
        IndirectRead,      // DrawIndirect / DispatchIndirect args
        ReadbackRead,      // copied into a Readback buffer (transfer dst + host read soon after)
        HostRead           // the CPU reads the range (ReadBufferSync)
    };

    // Stage/Access pair for one buffer usage — the SourceScope/DestScope of the image path.
    struct BufferScope { Stage stage; Access access; };
    BufferScope ScopeOf(BufferState u);

    // Read-only -> same read-only needs no barrier; anything involving a write (or crossing the
    // host/CPU boundary, either direction) does. Same shape as NeedsBarrier, one vocabulary for buffers.
    bool NeedsBufferBarrier(BufferState from, BufferState to);

    // The buffer barrier for that transition (layouts stay Undefined: buffers have none).
    Barrier MakeBufferBarrier(BufferState from, BufferState to);

    // ---- Phase 0: per-subresource tracking -------------------------------------------------------------------------
    // One Usage per (mip, layer). SubresourceState is the dense table the device keeps per texture;
    // it compresses back to the old single-Usage view for barriers that really want the whole image,
    // and BarrierRange turns a (baseMip, mipCount, baseLayer, layerCount) window into a barrier.
    struct SubresourceKey {
        uint32_t mip = 0, layer = 0;
        constexpr bool operator==(const SubresourceKey&) const = default;
    };

    // The tracked state of one subresource window (a pass touches [baseMip..baseMip+mipCount) x
    // [baseLayer..baseLayer+layerCount)); the device stores one Usage per subresource and computes
    // these windows at submit time — "resolve it at submit time instead of record time" (the plan).
    struct SubresourceRange {
        uint32_t baseMip = 0, mipCount = 1, baseLayer = 0, layerCount = 1;
        constexpr bool Whole() const { return mipCount == ~0u && layerCount == ~0u; }
        static constexpr SubresourceRange Whole2D() { return {0, ~0u, 0, ~0u}; }
    };

    // The dense per-texture table: [mip * layerCount + layer] Usage cells, or an empty vector
    // meaning "every subresource is in `uniform`" (the compressed whole-image state). Expand()
    // materializes the table; Get/Set/ResolveWindow translate window <-> cells. All pure
    // container logic: unit-tested without Vulkan (tests/VulkanLogicTests.cpp).
    class SubresourceState {
        public:
        void Init(uint32_t mipLevels, uint32_t layerCount_, Usage uniform = Usage::Undefined) {
            m_mipLevels = mipLevels;
            m_layerCount = layerCount_ ? layerCount_ : 1;
            m_cells.clear();
            m_uniform = uniform;
        }
        uint32_t MipLevels() const { return m_mipLevels; }
        uint32_t LayerCount() const { return m_layerCount; }
        bool Uniform() const { return m_cells.empty(); }
        Usage UniformValue() const { return m_uniform; }

        Usage Get(uint32_t mip, uint32_t layer) const {
            if (m_cells.empty()) return m_uniform;
            const uint32_t index = mip * m_layerCount + layer;
            return index < m_cells.size() ? m_cells[index] : m_uniform;
        }
        // Set a WHOLE window to `to`. The table collapses back to uniform when every cell agrees.
        void Set(const SubresourceRange& window, Usage to) {
            if (m_cells.empty()) {
                if (m_uniform == to) return;             // nothing to do
                Expand();
            }
            for (uint32_t mip = window.baseMip; mip < window.baseMip + window.mipCount && mip < m_mipLevels; ++mip)
                for (uint32_t layer = window.baseLayer; layer < window.baseLayer + window.layerCount && layer < m_layerCount; ++layer)
                    m_cells[mip * m_layerCount + layer] = to;
            TryCollapse(to);
        }
        // The windows that differ from `to` after a whole-image transition: the barrier batches
        // a transition must emit. A whole-image transition to `to` needs one barrier per RANGE of
        // cells whose old state differs (adjacent same-state runs merge into ranges).
        std::vector<SubresourceRange> WindowsNeedingBarrier(Usage to) const {
            std::vector<SubresourceRange> out;
            const auto cellAt = [&](uint32_t mip, uint32_t layer) {
                return m_cells.empty() ? m_uniform : m_cells[mip * m_layerCount + layer];
            };
            for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
                uint32_t runStart = 0; Usage runState = cellAt(0, layer);
                for (uint32_t mip = 0; mip <= m_mipLevels; ++mip) {
                    const Usage here = mip < m_mipLevels ? cellAt(mip, layer) : Usage::Undefined;
                    if (mip == m_mipLevels || here != runState) {
                        if (runState != to && runState != Usage::Undefined)
                            out.push_back({runStart, mip - runStart, layer, 1});
                        runStart = mip;
                        runState = here;
                    }
                }
            }
            return out;
        }
        void ForceUniform(Usage u) { m_uniform = u; m_cells.clear(); }

        private:
        void Expand() {
            m_cells.assign(static_cast<size_t>(m_mipLevels) * m_layerCount, m_uniform);
        }
        void TryCollapse(Usage to) {
            for (Usage u : m_cells) if (u != to) return;
            m_uniform = to;
            m_cells.clear();
        }
        uint32_t m_mipLevels = 1, m_layerCount = 1;
        Usage m_uniform = Usage::Undefined;
        std::vector<Usage> m_cells;
    };

    Layout LayoutOf(Usage u);

    // Does going from `from` to `to` need a barrier? Read-only to read-only does not (same layout, no hazard).
    // Writing states (transfer dst, attachments) always do: write-after-write needs an execution dependency
    // even when the layout does not change (frame N+1 clears what frame N drew).
    bool NeedsBarrier(Usage from, Usage to);

    // The barrier for that transition. `from == Undefined` discards the contents (the layout becomes defined).
    Barrier MakeBarrier(Usage from, Usage to);

    // ---- submit / present -----------------------------------------------------------------------------------------
    struct SubmitInput {
        bool touchesPresentable = false; // the list renders into a swapchain image
        bool acquirePending = false;     // an image was acquired and no submit has waited on its semaphore yet
        bool renderFinishedSignalled = false; // a submit already signalled this frame's render-finished semaphore
    };
    struct SubmitPlan {
        bool waitAcquire = false;          // wait on the acquire semaphore of this frame slot
        bool signalRenderFinished = false; // signal the render-finished semaphore of the acquired image (Present waits on it)
        bool useFrameFence = false;        // signal this frame slot's fence (BeginFrame waits on it)
        bool blocking = false;             // one-off work (uploads, mip generation): wait for the queue to finish
    };
    SubmitPlan PlanSubmit(const SubmitInput& in);

    // ---- Phase 1: BATCH submit planning (parallel recording, deterministic order) ----------------
    // N lists recorded in parallel (worker threads, per-thread pools / secondary command
    // buffers) arrive as ONE queue submission whose command-buffer order is exactly the
    // caller's order — the deterministic submit order. The sync rules match PlanSubmit, but a
    // batch never falls into the blocking one-off path (the plan's "deterministic submit
    // order" is a frame-path property): the whole batch retires on ONE fence (useFrameFence).
    struct SubmitBatchInput {
        uint32_t listCount = 0;              // lists in the batch (0 = nothing to do)
        bool anyTouchesPresentable = false;  // at most ONE list of the batch may render into the swapchain image
        bool acquirePending = false;         // an image was acquired, no submit waited on it yet
        bool renderFinishedSignalled = false; // an earlier submit already signalled render-finished this frame
    };
    struct SubmitBatchPlan {
        bool waitAcquire = false;          // the batch's submit waits the frame slot's acquire semaphore
        bool signalRenderFinished = false; // exactly ONE signal per acquired image across the frame
        bool useFrameFence = false;        // ONE fence signals when the WHOLE batch finished
        bool empty = false;                // nothing submitted (empty batch / device lost)
    };
    SubmitBatchPlan PlanSubmitBatch(const SubmitBatchInput& in);

    // ---- the staging-ring carve decision (pure, unit-tested) ------------------------------------
    // WHERE does a `size`-byte upload go? The Windows validation report ("pRegions[0] is trying
    // to copy N bytes ... exceeds the VkBuffer total size of 1 MiB") came from deriving the
    // block index as cursor / kBlockSize: after a dedicated oversized block the cursor spans
    // several 1-MiB slots and the division no longer identifies a block. The decision is now
    // EXPLICIT first-fit over the block states, and the invariant it must keep —
    // inBlockOffset + size <= the chosen block's capacity, a write never spans two blocks —
    // is pinned by unit tests.
    struct StagingBlockState {
        uint64_t used = 0;      // bytes carved this cycle (kept 4-aligned between carves)
        uint64_t capacity = 0;
        bool dedicated = false; // an oversized block: standard writes never carve into it
    };
    struct StagingCarve {
        uint32_t blockIndex = 0;    // the block the write targets (valid when !appended)
        uint64_t inBlockOffset = 0; // the copy's bufferOffset (4-aligned)
        bool appended = false;      // the caller must create a block first...
        uint64_t newCapacity = 0;   // ...with this capacity (size for dedicated, kBlock for standard)
    };
    StagingCarve PlanStagingCarve(std::vector<StagingBlockState>& blocks, uint64_t size, uint64_t kBlock);


    // ---- Phase 0: queue ownership transfers ("dedicated transfer queue with queue-family ownership transfers") ---
    // A queue-family change on an exclusive image/buffer needs a special barrier: the object is
    // released on the source family and acquired on the destination family inside the SAME
    // pipeline barrier (or a pair of them, one per family's submit). The plan below covers the
    // three transfer shapes the engine uses; SharingMode tells MakeBarrier2 which side to fill.
    enum class QueueTransfer : uint8_t { None, ReleaseToTransfer, AcquireFromTransfer, ReleaseToGraphics, AcquireToGraphics };

    // Fills the src/dst queue family fields of a barrier for the given transfer: RELEASE barriers
    // (executed on the source queue) set src = own family, dst = the other family; ACQUIRE barriers
    // (executed on the destination queue) set src = the other family, dst = own family. Returns
    // {srcFamily, dstFamily} with QueueFamilyIgnored for the untouched side.
    struct QueueFamilyPair { uint32_t src = ~0u; uint32_t dst = ~0u; };
    QueueFamilyPair FamiliesOf(QueueTransfer transfer, uint32_t graphicsFamily, uint32_t transferFamily);

    // Does the usage change need the ownership-transfer pair at all? Only when the object crossed
    // queue families between the previous use and this one.
    bool IsQueueTransfer(QueueTransfer t);

    // Present waits on render-finished. If no submit signalled it (nothing was drawn, or the acquire semaphore was
    // never consumed) an empty submit must do it first, otherwise Present waits forever / the next acquire reuses a
    // signalled semaphore.
    bool PresentNeedsEmptySubmit(bool acquirePending, bool renderFinishedSignalled);

    constexpr uint32_t FrameSlot(uint64_t frameIndex, uint32_t framesInFlight) {
        return framesInFlight ? static_cast<uint32_t>(frameIndex % framesInFlight) : 0u;
    }

    // ---- mips -------------------------------------------------------------------------------------------------------
    struct MipExtent { uint32_t width, height; };
    // Size of mip `level` (0 = the full image); every dimension halves, never below 1.
    MipExtent MipSize(uint32_t width, uint32_t height, uint32_t level);

    // ---- Phase 0: the staging ring (persistent, fence-tracked, never waitIdle) ---------------------------
    // A ring of N blocks of B bytes. Writes carve the ring cursor-aligned space; each write is
    // stamped with the frame index it was submitted in. A block is REUSABLE once the frames-in-
    // flight fence for the frame that consumed it has been waited on — tracked by frame number,
    // not by blocking: RetireAt(frame) reports which ring positions the frame `frame` may free.
    // Pure arithmetic, no Vulkan: unit-tested on every machine (tests/VulkanLogicTests.cpp).
    struct StagingRingPlan {
        static constexpr uint64_t kDefaultBlockSize = 1 << 20; // 1 MiB

        uint64_t blockSize = kDefaultBlockSize; // bytes per block
        uint32_t blockCount = 0;                  // blocks allocated so far
        uint64_t cursor = 0;                      // absolute write cursor (bytes across all blocks)

        // Carve `size` bytes at the cursor, honouring `alignment` (a VkBufferImageCopy offset must
        // be a multiple of 4; VMA staging blocks give us 256-aligned starts for free).
        // Returns the aligned offset IN BYTES FROM THE RING START; bumps the cursor.
        uint64_t Allocate(uint64_t size, uint64_t alignment = 4) {
            uint64_t start = (cursor + alignment - 1) / alignment * alignment;
            // A copy is recorded against ONE block buffer (vkCmdCopyBuffer's srcOffset is
            // in-block), so a write may never span two blocks:
            //   * crossing a boundary -> the write starts at the NEXT block instead,
            //   * bigger than a whole block -> a dedicated block takes the next block index.
            const uint64_t inBlock = blockSize ? start % blockSize : start;
            if (blockSize && size > blockSize) start = static_cast<uint64_t>(blockCount) * blockSize;
            else if (blockSize && inBlock + size > blockSize) start = (start / blockSize + 1) * blockSize;
            cursor = start + size;
            return start;
        }
        // Which block does a ring offset live in, and where inside it?
        uint64_t BlockOf(uint64_t offset) const { return blockSize ? offset / blockSize : 0; }
        // Total bytes the ring spans (drives "how many blocks must exist" after a burst).
        uint64_t Span() const { return cursor; }
        // Minimum blocks to cover the current cursor.
        uint32_t BlocksNeeded() const { return static_cast<uint32_t>((cursor + blockSize - 1) / blockSize); }
        void Reset() { cursor = 0; blockCount = 0; }
    };

    // Retire math: after the fence of frame `completedFrame` is waited on, every write stamped
    // completedFrame or earlier is done. Returns the ring cursor up to which the space is
    // reusable (the highest stamped write of that generation, 0 when nothing is tracked).
    uint64_t RetireStagingCursor(const std::vector<std::pair<uint64_t, uint64_t>>& inFlight,
                                 uint64_t completedFrame);
}
