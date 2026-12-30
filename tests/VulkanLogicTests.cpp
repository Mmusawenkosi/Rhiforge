// The Vulkan backend's decisions that need no Vulkan: layouts / barriers, submit and present synchronization,
// mip geometry. (The vk:: calls themselves are covered by VkConvertTests and by running it.)

#include <gtest/gtest.h>

#include "RHI/Residency.hpp"
#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/vulkan/VkSyncLogic.hpp"

using namespace rhi;
using namespace rhi::Vk;

TEST(VkLayouts, EveryUsageHasItsLayout) {
    EXPECT_EQ(LayoutOf(Usage::Undefined), Layout::Undefined);
    EXPECT_EQ(LayoutOf(Usage::TransferSrc), Layout::TransferSrc);
    EXPECT_EQ(LayoutOf(Usage::TransferDst), Layout::TransferDst);
    EXPECT_EQ(LayoutOf(Usage::ShaderRead), Layout::ShaderReadOnly);
    EXPECT_EQ(LayoutOf(Usage::ColorAttachment), Layout::ColorAttachment);
    EXPECT_EQ(LayoutOf(Usage::DepthAttachment), Layout::DepthStencilAttachment);
    EXPECT_EQ(LayoutOf(Usage::Present), Layout::PresentSrc);
}

TEST(VkBarriers, UploadSequence) {
    // fresh image -> copy target
    Barrier toDst = MakeBarrier(Usage::Undefined, Usage::TransferDst);
    EXPECT_EQ(toDst.oldLayout, Layout::Undefined);
    EXPECT_EQ(toDst.newLayout, Layout::TransferDst);
    EXPECT_EQ(toDst.srcStage, Stage::TopOfPipe);
    EXPECT_EQ(toDst.srcAccess, Access::None);
    EXPECT_EQ(toDst.dstStage, Stage::Transfer);
    EXPECT_EQ(toDst.dstAccess, Access::TransferWrite);

    // copy finished -> sampled by fragment shaders
    Barrier toRead = MakeBarrier(Usage::TransferDst, Usage::ShaderRead);
    EXPECT_EQ(toRead.oldLayout, Layout::TransferDst);
    EXPECT_EQ(toRead.newLayout, Layout::ShaderReadOnly);
    EXPECT_EQ(toRead.srcStage, Stage::Transfer);
    EXPECT_EQ(toRead.srcAccess, Access::TransferWrite);   // the writes must be made available...
    EXPECT_EQ(toRead.dstStage, Stage::FragmentShader);
    EXPECT_EQ(toRead.dstAccess, Access::ShaderRead);      // ...to the shader reads
}

TEST(VkBarriers, MipGenerationSteps) {
    // level i-1 was just written (TransferDst) and becomes the blit source
    Barrier b = MakeBarrier(Usage::TransferDst, Usage::TransferSrc);
    EXPECT_EQ(b.srcAccess, Access::TransferWrite);
    EXPECT_EQ(b.dstAccess, Access::TransferRead);
    EXPECT_EQ(b.oldLayout, Layout::TransferDst);
    EXPECT_EQ(b.newLayout, Layout::TransferSrc);
    // level 0 keeps its pixels when it leaves the sampled state to become the first blit source
    Barrier level0 = MakeBarrier(Usage::ShaderRead, Usage::TransferSrc);
    EXPECT_EQ(level0.oldLayout, Layout::ShaderReadOnly);
    EXPECT_EQ(level0.newLayout, Layout::TransferSrc);
    // finished levels go back to sampling
    Barrier done = MakeBarrier(Usage::TransferSrc, Usage::ShaderRead);
    EXPECT_EQ(done.srcAccess, Access::TransferRead);
    EXPECT_EQ(done.dstStage, Stage::FragmentShader);
}

TEST(VkBarriers, FrameAttachmentsAndPresent) {
    Barrier color = MakeBarrier(Usage::Undefined, Usage::ColorAttachment); // swapchain image, contents discarded (Clear)
    EXPECT_EQ(color.newLayout, Layout::ColorAttachment);
    EXPECT_EQ(color.dstStage, Stage::ColorOutput);
    EXPECT_TRUE(HasFlag(color.dstAccess, Access::ColorWrite));
    EXPECT_TRUE(HasFlag(color.dstAccess, Access::ColorRead));              // alpha blending reads the target

    Barrier depth = MakeBarrier(Usage::Undefined, Usage::DepthAttachment);
    EXPECT_EQ(depth.newLayout, Layout::DepthStencilAttachment);
    EXPECT_EQ(depth.dstStage, Stage::FragmentTests);
    EXPECT_TRUE(HasFlag(depth.dstAccess, Access::DepthRead) && HasFlag(depth.dstAccess, Access::DepthWrite));

    Barrier present = MakeBarrier(Usage::ColorAttachment, Usage::Present); // the legacy renderer's final transition
    EXPECT_EQ(present.oldLayout, Layout::ColorAttachment);
    EXPECT_EQ(present.newLayout, Layout::PresentSrc);
    EXPECT_EQ(present.srcStage, Stage::ColorOutput);
    EXPECT_EQ(present.srcAccess, Access::ColorWrite);
    EXPECT_EQ(present.dstStage, Stage::BottomOfPipe);
    EXPECT_EQ(present.dstAccess, Access::None);

    Barrier reacquired = MakeBarrier(Usage::Present, Usage::ColorAttachment); // LoadOp::Load on a presented image
    EXPECT_EQ(reacquired.oldLayout, Layout::PresentSrc);
    EXPECT_EQ(reacquired.srcAccess, Access::None);
}

TEST(VkBarriers, WhenIsABarrierNeeded) {
    EXPECT_FALSE(NeedsBarrier(Usage::ShaderRead, Usage::ShaderRead));       // read-only twice: nothing to order
    EXPECT_FALSE(NeedsBarrier(Usage::TransferSrc, Usage::TransferSrc));
    EXPECT_FALSE(NeedsBarrier(Usage::Present, Usage::Present));
    EXPECT_TRUE(NeedsBarrier(Usage::ColorAttachment, Usage::ColorAttachment)); // frame N+1 clears what frame N drew
    EXPECT_TRUE(NeedsBarrier(Usage::DepthAttachment, Usage::DepthAttachment)); // the depth buffer is reused every frame
    EXPECT_TRUE(NeedsBarrier(Usage::TransferDst, Usage::TransferDst));         // back-to-back copies into one image
    EXPECT_TRUE(NeedsBarrier(Usage::Undefined, Usage::ShaderRead));
    EXPECT_TRUE(NeedsBarrier(Usage::ShaderRead, Usage::TransferDst));
}

TEST(VkBarriers, EveryTransitionHasValidMasks) {
    const Usage all[] = {Usage::Undefined, Usage::TransferSrc, Usage::TransferDst, Usage::ShaderRead, Usage::ColorAttachment, Usage::DepthAttachment, Usage::Present};
    for (Usage from : all) {
        for (Usage to : all) {
            if (to == Usage::Undefined) continue; // an image never goes BACK to undefined
            const Barrier b = MakeBarrier(from, to);
            EXPECT_TRUE(Any(b.srcStage)); // a barrier with an empty stage mask is invalid
            EXPECT_TRUE(Any(b.dstStage));
            EXPECT_EQ(b.oldLayout, LayoutOf(from));
            EXPECT_EQ(b.newLayout, LayoutOf(to));
            EXPECT_TRUE(b.newLayout != Layout::Undefined);
        }
    }
}

TEST(VkSubmit, FrameListWaitsForTheAcquireAndSignalsPresent) {
    SubmitPlan p = PlanSubmit({/*touchesPresentable=*/true, /*acquirePending=*/true});
    EXPECT_TRUE(p.waitAcquire);
    EXPECT_TRUE(p.signalRenderFinished);
    EXPECT_TRUE(p.useFrameFence);
    EXPECT_FALSE(p.blocking);
}

TEST(VkSubmit, UploadListsDoNotTouchTheSwapchainSync) {
    // mip generation submitted in the middle of a frame, between Acquire and the frame's own submit
    SubmitPlan p = PlanSubmit({false, /*acquirePending=*/true});
    EXPECT_FALSE(p.waitAcquire);          // the acquire semaphore must stay for the frame list
    EXPECT_FALSE(p.signalRenderFinished);
    EXPECT_FALSE(p.useFrameFence);
    EXPECT_TRUE(p.blocking);
    EXPECT_TRUE(PlanSubmit({false, false}).blocking); // outside a frame too
}

TEST(VkSubmit, SecondPresentableListNeitherWaitsNorSignalsAgain) {
    // the acquire semaphore was consumed and render-finished already signalled by an earlier list of this frame
    SubmitPlan p = PlanSubmit({true, /*acquirePending=*/false, /*renderFinishedSignalled=*/true});
    EXPECT_FALSE(p.waitAcquire);
    EXPECT_FALSE(p.signalRenderFinished); // signalling a binary semaphore twice is invalid
    EXPECT_TRUE(p.useFrameFence);
    // ...but if nothing signalled it yet, the list must
    EXPECT_TRUE(PlanSubmit({true, false, false}).signalRenderFinished);
}

// ---- Phase 2/3: HDR10 surface-format pick (pure) ------------------------------------------------
TEST(VkSwapchainPick, Hdr10PreferredWhenOffered) {
    const std::vector<vk::SurfaceFormatKHR> available = {
        {vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear},
        {vk::Format::eA2B10G10R10UnormPack32, vk::ColorSpaceKHR::eHdr10St2084EXT},
    };
    const vk::SurfaceFormatKHR picked = PickSwapchainColorFormat(available, /*requestHdr10=*/true);
    EXPECT_EQ(picked.format, vk::Format::eA2B10G10R10UnormPack32);
    EXPECT_EQ(picked.colorSpace, vk::ColorSpaceKHR::eHdr10St2084EXT);
}

TEST(VkSwapchainPick, Hdr10RequestFallsBackToSrgbWhenAbsent) {
    const std::vector<vk::SurfaceFormatKHR> available = {
        {vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear},
    };
    const vk::SurfaceFormatKHR picked = PickSwapchainColorFormat(available, /*requestHdr10=*/true);
    EXPECT_EQ(picked.format, vk::Format::eB8G8R8A8Srgb); // silent degradation
    EXPECT_EQ(picked.colorSpace, vk::ColorSpaceKHR::eSrgbNonlinear);
}

TEST(VkSwapchainPick, SrgbOrderUnchangedWithoutHdr) {
    const std::vector<vk::SurfaceFormatKHR> available = {
        {vk::Format::eA2B10G10R10UnormPack32, vk::ColorSpaceKHR::eHdr10St2084EXT},
        {vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear},
    };
    const vk::SurfaceFormatKHR picked = PickSwapchainColorFormat(available, /*requestHdr10=*/false);
    EXPECT_EQ(picked.format, vk::Format::eB8G8R8A8Srgb); // the classic pick ignores HDR formats
}

// ---- Phase 3: residency planning (pure) ---------------------------------------------------------
namespace {
    rhi::ResidencyTexture MakeTexture(uint64_t id, const std::vector<uint64_t>& mipBytes, uint64_t usedFrame, uint32_t resident) {
        rhi::ResidencyTexture t;
        t.id = id;
        t.mipCount = static_cast<uint32_t>(mipBytes.size());
        for (size_t i = 0; i < mipBytes.size() && i < 16; ++i) t.mipBytes[i] = mipBytes[i];
        t.lastUsedFrame = usedFrame;
        t.residentMips = resident;
        return t;
    }
}

TEST(Residency, NeverDemotesBelowOneLevel) {
    std::vector<rhi::ResidencyTexture> tracked = {
        MakeTexture(7, {1000}, /*usedFrame=*/1, /*resident=*/1),
    };
    (void)rhi::PlanResidency(tracked, /*budget=*/0, /*currentFrame=*/9, /*maxSteps=*/8);
    EXPECT_EQ(tracked[0].residentMips, 1u); // a streamed texture with zero mips is useless
}

TEST(Residency, PromotesUsedThisFrameCheapestLevelFirst) {
    // Pinned texture at 1 resident mip (256 B resident). +512 makes 768 <= 1024; the next
    // level (1024) would exceed it: stops at 2 levels - cheapest next level first.
    std::vector<rhi::ResidencyTexture> tracked = {
        MakeTexture(5, {4096, 1024, 512, 256}, /*usedFrame=*/7, /*resident=*/1),
    };
    const auto decisions = rhi::PlanResidency(tracked, /*budget=*/1024, /*currentFrame=*/7, /*maxSteps=*/8);
    ASSERT_EQ(tracked[0].residentMips, 2u);
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].targetMips, 2u);
}

TEST(Residency, MaxStepsBoundsTheTransfers) {
    std::vector<rhi::ResidencyTexture> tracked = {
        MakeTexture(1, {1000, 1000, 1000, 1000, 1000, 1000}, 1, 6),
        MakeTexture(2, {1000, 1000, 1000, 1000, 1000, 1000}, 2, 6),
    };
    (void)rhi::PlanResidency(tracked, /*budget=*/1000, /*currentFrame=*/99, /*maxSteps=*/3);
    const uint32_t total = tracked[0].residentMips + tracked[1].residentMips;
    EXPECT_EQ(total, 9u); // at most 3 demotions across both textures
}

TEST(Residency, BytesMathIsTheContiguousTail) {
    const rhi::ResidencyTexture t = MakeTexture(1, {8000, 2000, 500, 100}, 1, 3);
    EXPECT_EQ(rhi::ResidencyBytes(t), 2600u); // the three SMALLEST levels
    EXPECT_EQ(rhi::ResidencyFullBytes(t), 10600u);
    EXPECT_EQ(rhi::ResidencyBytesFor(0, t), 0u);
    EXPECT_EQ(rhi::ResidencyBytesFor(99, t), 10600u); // clamped to the chain
}

// ---- the staging-ring carve decision (the Windows validation-report regression) -----------------
namespace {
    // replays a write sequence and checks THE invariant every step: the chosen block holds the
    // whole write (inBlockOffset + size <= capacity) and dedicated blocks are never shared
    uint64_t CarveSequence(std::vector<uint64_t> sizes, uint64_t kBlock) {
        std::vector<rhi::Vk::StagingBlockState> blocks;
        uint64_t worstInBlockPlusSize = 0;
        for (uint64_t size : sizes) {
            const auto carve = rhi::Vk::PlanStagingCarve(blocks, size, kBlock);
            if (carve.appended) {
                blocks.push_back({0, carve.newCapacity, size > kBlock});
                blocks.back().used = size; // the device records the dedicated block as occupied
            }
            const auto& b = blocks[carve.blockIndex];
            EXPECT_LE(carve.inBlockOffset + size, b.capacity) << "write exceeds its block";
            EXPECT_FALSE(b.dedicated && size <= kBlock) << "standard write carved into a dedicated block";
            worstInBlockPlusSize = std::max(worstInBlockPlusSize, carve.inBlockOffset + size);
        }
        return worstInBlockPlusSize;
    }
}

TEST(StagingCarve, OversizedBlockNeverBreaksTheFollowingStandardWrites) {
    // THE regression: a 4 MiB dedicated upload, then 1 MiB standard writes. The old
    // cursor/kBlockSize derivation produced in-block offsets of 2-3 MiB in 1 MiB buffers
    // (the exact Windows validation errors); the planner keeps every write inside its block.
    const uint64_t kBlock = 1 << 20;
    std::vector<uint64_t> sizes = {4u << 20};
    for (int i = 0; i < 6; ++i) sizes.push_back(kBlock);      // full-block writes
    sizes.push_back(262144);                                  // the 256x256 atlas page
    sizes.push_back(64);                                      // the 4x4 fallback texture
    const uint64_t worst = CarveSequence(sizes, kBlock);
    EXPECT_LE(worst, 4u << 20); // nothing ever exceeds the largest (dedicated) block
}

TEST(StagingCarve, StandardWritesFillBlocksInOrderWithoutSpanning) {
    const uint64_t kBlock = 1 << 20;
    std::vector<uint64_t> sizes = {kBlock - 8, 8, kBlock, 4, kBlock}; // exact fills + fresh blocks
    const uint64_t worst = CarveSequence(sizes, kBlock);
    EXPECT_LE(worst, kBlock); // standard blocks only: never more than one block
}

TEST(StagingCarve, DedicatedBlocksAreReusedAfterResetAndNeverShared) {
    const uint64_t kBlock = 1 << 20;
    std::vector<rhi::Vk::StagingBlockState> blocks;
    auto carve1 = rhi::Vk::PlanStagingCarve(blocks, 3u << 20, kBlock);
    ASSERT_TRUE(carve1.appended);
    blocks.push_back({0, carve1.newCapacity, true});
    blocks.back().used = 3u << 20;
    auto carve2 = rhi::Vk::PlanStagingCarve(blocks, 2u << 20, kBlock);
    EXPECT_TRUE(carve2.appended); // the 3 MiB block is OCCUPIED: a second oversized write appends
    // Reset (quiescent ring): every block re-carves from 0, the 3 MiB block is reusable
    for (auto& b : blocks) b.used = 0;
    auto carve3 = rhi::Vk::PlanStagingCarve(blocks, 2u << 20, kBlock);
    EXPECT_FALSE(carve3.appended);       // reused, no new allocation
    EXPECT_EQ(carve3.blockIndex, 0u);    // the 3 MiB dedicated block
    EXPECT_EQ(carve3.inBlockOffset, 0u); // at its start
}

TEST(StagingCarve, OffsetsStayFourByteAligned) {
    const uint64_t kBlock = 1 << 20;
    std::vector<rhi::Vk::StagingBlockState> blocks;
    for (uint64_t size : {3u, 5u, 7u, 1u}) {
        const auto carve = rhi::Vk::PlanStagingCarve(blocks, size, kBlock);
        if (carve.appended) {
            blocks.push_back({0, carve.newCapacity, false});
            continue;
        }
        EXPECT_EQ(carve.inBlockOffset % 4, 0u) << "bufferOffset must stay 4-aligned";
    }
}

// ---- Phase 1: batch submit planning (parallel recording, deterministic order) ------------------
TEST(VkSubmitBatch, EmptyBatchPlansNothing) {
    SubmitBatchPlan p = PlanSubmitBatch({/*listCount=*/0, /*anyTouchesPresentable=*/true, true, false});
    EXPECT_TRUE(p.empty);
    EXPECT_FALSE(p.waitAcquire);
    EXPECT_FALSE(p.signalRenderFinished);
    EXPECT_FALSE(p.useFrameFence);
}

TEST(VkSubmitBatch, PresentableBatchWaitsAcquireAndSignalsOnce) {
    SubmitBatchPlan p = PlanSubmitBatch({/*listCount=*/3, /*anyTouchesPresentable=*/true, /*acquirePending=*/true, false});
    EXPECT_TRUE(p.waitAcquire);
    EXPECT_TRUE(p.signalRenderFinished);
    EXPECT_TRUE(p.useFrameFence);
    // a second presentable batch of the same frame must not signal the binary semaphore again
    SubmitBatchPlan again = PlanSubmitBatch({2, true, /*acquirePending=*/false, /*renderFinishedSignalled=*/true});
    EXPECT_FALSE(again.waitAcquire);
    EXPECT_FALSE(again.signalRenderFinished);
}

TEST(VkSubmitBatch, OffscreenBatchRidesTheFrameFence) {
    SubmitBatchPlan p = PlanSubmitBatch({/*listCount=*/4, /*anyTouchesPresentable=*/false, false, false});
    EXPECT_TRUE(p.useFrameFence); // the frame slot's fence retires the whole batch
    EXPECT_FALSE(p.waitAcquire);
    EXPECT_FALSE(p.signalRenderFinished);
    EXPECT_FALSE(p.empty);
}

TEST(VkSubmitBatch, DeterministicOrderIsTheCallerVectorOrder) {
    // The PLANNING layer encodes "one submit, one fence, one signal"; the ORDER guarantee lives
    // in the implementation (vkCmdExecuteCommands / one SubmitInfo2 with N buffers). This test
    // pins the contract the planner promises to the renderer: N lists -> one non-empty plan.
    for (uint32_t n : {1u, 2u, 8u, 64u}) {
        SubmitBatchPlan p = PlanSubmitBatch({n, false, false, false});
        EXPECT_TRUE(p.useFrameFence);
        EXPECT_FALSE(p.empty);
    }
}

TEST(VkPresent, EmptySubmitWhenNothingSignalledRenderFinished) {
    EXPECT_FALSE(PresentNeedsEmptySubmit(/*acquirePending=*/false, /*renderFinishedSignalled=*/true));  // normal frame
    EXPECT_TRUE(PresentNeedsEmptySubmit(true, false));   // acquired, nothing drawn: consume the semaphore and signal
    EXPECT_TRUE(PresentNeedsEmptySubmit(false, false));  // submit did not signal: present would wait forever
    EXPECT_TRUE(PresentNeedsEmptySubmit(true, true));    // never consumed the acquire semaphore
}

TEST(VkFrames, SlotRotation) {
    EXPECT_EQ(FrameSlot(1, 2), 1u);
    EXPECT_EQ(FrameSlot(2, 2), 0u);
    EXPECT_EQ(FrameSlot(3, 2), 1u);
    EXPECT_EQ(FrameSlot(7, 1), 0u);
    EXPECT_EQ(FrameSlot(5, 0), 0u); // no division by zero
}

TEST(VkMips, SizesHalveAndNeverReachZero) {
    EXPECT_EQ(MipSize(64, 64, 0).width, 64u);
    EXPECT_EQ(MipSize(64, 64, 3).width, 8u);
    EXPECT_EQ(MipSize(64, 64, 6).width, 1u);
    // non-square: the short side stops at 1 while the long one keeps halving
    EXPECT_EQ(MipSize(100, 30, 1).width, 50u);  EXPECT_EQ(MipSize(100, 30, 1).height, 15u);
    EXPECT_EQ(MipSize(100, 30, 4).width, 6u);   EXPECT_EQ(MipSize(100, 30, 4).height, 1u);
    EXPECT_EQ(MipSize(100, 30, 6).width, 1u);   EXPECT_EQ(MipSize(100, 30, 6).height, 1u);
    // the last level of a full chain is always 1x1
    for (auto dims : {std::pair<uint32_t, uint32_t>{64, 64}, {100, 30}, {1024, 512}, {1, 1}, {3, 777}}) {
        const uint32_t levels = MipLevelCount(dims.first, dims.second);
        EXPECT_EQ(MipSize(dims.first, dims.second, levels - 1).width, 1u);
        EXPECT_EQ(MipSize(dims.first, dims.second, levels - 1).height, 1u);
    }
}

// ---- Phase 0: the new usage states, buffer barriers, ownership transfers, staging ring ----------

TEST(VkPhase0UsageStates, NewStatesHaveLayoutsAndScopes) {
    EXPECT_EQ(LayoutOf(Usage::DepthRead), Layout::DepthStencilReadOnly);
    EXPECT_EQ(LayoutOf(Usage::StorageRead), Layout::General);
    EXPECT_EQ(LayoutOf(Usage::StorageWrite), Layout::General);
    EXPECT_EQ(LayoutOf(Usage::VertexShaderRead), Layout::ShaderReadOnly);
    EXPECT_EQ(LayoutOf(Usage::ComputeShaderRead), Layout::ShaderReadOnly);

    // storage write is a writing state: write-after-write always needs a barrier
    EXPECT_TRUE(NeedsBarrier(Usage::StorageWrite, Usage::StorageWrite));
    // read-only new states re-read need nothing
    EXPECT_FALSE(NeedsBarrier(Usage::DepthRead, Usage::DepthRead));
    EXPECT_FALSE(NeedsBarrier(Usage::StorageRead, Usage::StorageRead));

    // a compute storage write -> compute read carries the shader-write scope on the source side
    Barrier storageToRead = MakeBarrier(Usage::StorageWrite, Usage::StorageRead);
    EXPECT_TRUE(HasFlag(storageToRead.srcAccess, Access::ShaderWrite));
    EXPECT_TRUE(HasFlag(storageToRead.srcStage, Stage::ComputeShader));
    // a depth attachment -> read-only depth changes the layout to the read-only one
    Barrier toDepthRead = MakeBarrier(Usage::DepthAttachment, Usage::DepthRead);
    EXPECT_EQ(toDepthRead.newLayout, Layout::DepthStencilReadOnly);
    EXPECT_EQ(toDepthRead.dstAccess, Access::DepthRead); // read-only: no DepthWrite on the destination
}

TEST(VkPhase0BufferBarriers, ScopedNotGlobal) {
    // vertex fetch: the exact VertexInput stage + VertexAttributeRead access
    Barrier toVertex = MakeBufferBarrier(BufferState::TransferDst, BufferState::VertexRead);
    EXPECT_EQ(toVertex.dstStage, Stage::VertexInput);
    EXPECT_TRUE(HasFlag(toVertex.dstAccess, Access::VertexAttributeRead));
    EXPECT_EQ(toVertex.oldLayout, Layout::Undefined); // buffers have no layouts
    EXPECT_EQ(toVertex.newLayout, Layout::Undefined);

    // index fetch
    Barrier toIndex = MakeBufferBarrier(BufferState::HostWrite, BufferState::IndexRead);
    EXPECT_EQ(toIndex.dstStage, Stage::VertexInput);
    EXPECT_TRUE(HasFlag(toIndex.dstAccess, Access::IndexRead));

    // uniform read spans the shader stages
    Barrier toUniform = MakeBufferBarrier(BufferState::TransferDst, BufferState::UniformRead);
    EXPECT_TRUE(HasFlag(toUniform.dstStage, Stage::VertexShader));
    EXPECT_TRUE(HasFlag(toUniform.dstStage, Stage::FragmentShader));
    EXPECT_TRUE(HasFlag(toUniform.dstAccess, Access::UniformRead));

    // indirect args: the DrawIndirect stage + IndirectCommandRead
    Barrier toIndirect = MakeBufferBarrier(BufferState::StorageWrite, BufferState::IndirectRead);
    EXPECT_EQ(toIndirect.dstStage, Stage::DrawIndirect);
    EXPECT_TRUE(HasFlag(toIndirect.dstAccess, Access::IndirectCommandRead));
    EXPECT_TRUE(HasFlag(toIndirect.srcAccess, Access::ShaderWrite)); // the compute pass that built the args
}

TEST(VkPhase0BufferBarriers, WhenNeeded) {
    // first use needs no barrier
    EXPECT_FALSE(NeedsBufferBarrier(BufferState::None, BufferState::VertexRead));
    // read-only re-read does not
    EXPECT_FALSE(NeedsBufferBarrier(BufferState::UniformRead, BufferState::UniformRead));
    EXPECT_FALSE(NeedsBufferBarrier(BufferState::VertexRead, BufferState::VertexRead));
    // writes order against themselves and transitions order
    EXPECT_TRUE(NeedsBufferBarrier(BufferState::TransferDst, BufferState::TransferDst));
    EXPECT_TRUE(NeedsBufferBarrier(BufferState::StorageWrite, BufferState::StorageWrite));
    EXPECT_TRUE(NeedsBufferBarrier(BufferState::HostWrite, BufferState::VertexRead));
    EXPECT_TRUE(NeedsBufferBarrier(BufferState::StorageWrite, BufferState::IndirectRead));
    // host crossings fence either way
    EXPECT_TRUE(NeedsBufferBarrier(BufferState::ReadbackRead, BufferState::HostRead));
}

TEST(VkPhase0QueueTransfer, FamilyPairs) {
    constexpr uint32_t gfx = 0, xfer = 2;
    // release on graphics: src = graphics, dst = transfer
    QueueFamilyPair release = FamiliesOf(QueueTransfer::ReleaseToTransfer, gfx, xfer);
    EXPECT_EQ(release.src, gfx);
    EXPECT_EQ(release.dst, xfer);
    // acquire on graphics: src = transfer, dst = graphics
    QueueFamilyPair acquire = FamiliesOf(QueueTransfer::AcquireFromTransfer, gfx, xfer);
    EXPECT_EQ(acquire.src, xfer);
    EXPECT_EQ(acquire.dst, gfx);
    EXPECT_TRUE(IsQueueTransfer(QueueTransfer::ReleaseToTransfer));
    EXPECT_FALSE(IsQueueTransfer(QueueTransfer::None));
}

TEST(VkPhase0SubresourceState, UniformFastPathAndWindowedSets) {
    SubresourceState st;
    st.Init(4, 2); // 4 mips, 2 layers
    EXPECT_TRUE(st.Uniform());
    EXPECT_EQ(st.Get(2, 1), Usage::Undefined);

    // whole-window set stays uniform
    st.Set({0, ~0u, 0, ~0u}, Usage::ShaderRead);
    EXPECT_TRUE(st.Uniform());
    EXPECT_EQ(st.Get(0, 0), Usage::ShaderRead);
    EXPECT_EQ(st.Get(3, 1), Usage::ShaderRead);

    // a single-mip window diverges the table
    st.Set({3, 1, 1, 1}, Usage::TransferDst);
    EXPECT_FALSE(st.Uniform());
    EXPECT_EQ(st.Get(3, 1), Usage::TransferDst);
    EXPECT_EQ(st.Get(0, 0), Usage::ShaderRead);

    // collapsing back: set the divergent window to the uniform value
    st.Set({3, 1, 1, 1}, Usage::ShaderRead);
    EXPECT_TRUE(st.Uniform()); // table collapsed
    EXPECT_EQ(st.UniformValue(), Usage::ShaderRead);

    // windows needing a barrier to `to`: runs of non-`to` cells
    st.Init(3, 1);
    st.Set({0, ~0u, 0, ~0u}, Usage::ShaderRead);
    st.Set({1, 1, 0, 1}, Usage::TransferDst); // mip 1 differs
    const std::vector<SubresourceRange> runs = st.WindowsNeedingBarrier(Usage::ShaderRead);
    ASSERT_EQ(runs.size(), 1u); // one contiguous run: mip 1
    EXPECT_EQ(runs[0].baseMip, 1u);
    EXPECT_EQ(runs[0].mipCount, 1u);
}

TEST(VkPhase0StagingRing, CarveAndRetireMath) {
    StagingRingPlan plan;
    const uint64_t a = plan.Allocate(100);       // [0, 100)
    const uint64_t b = plan.Allocate(10);        // aligned to 4: [100, 110)
    EXPECT_EQ(a, 0u);
    EXPECT_EQ(b, 100u);
    EXPECT_EQ(plan.Span(), 110u);
    EXPECT_EQ(plan.BlocksNeeded(), 1u);          // 110 B fits one 1 MiB block
    EXPECT_EQ(plan.BlockOf(b), 0u);

    // alignment: 3 bytes -> next carve aligns to 4
    plan.Reset();
    plan.Allocate(3);
    EXPECT_EQ(plan.Allocate(1), 4u);

    // retirement: in-flight (frame, cursor) pairs; everything at/below a completed frame retires
    const std::vector<std::pair<uint64_t, uint64_t>> inFlight{{5, 300}, {6, 200}, {7, 500}};
    EXPECT_EQ(RetireStagingCursor(inFlight, 5), 300u); // frame 5's batch closed at 300
    EXPECT_EQ(RetireStagingCursor(inFlight, 6), 300u); // the highest of {5,6}
    EXPECT_EQ(RetireStagingCursor(inFlight, 7), 500u);
    EXPECT_EQ(RetireStagingCursor(inFlight, 4), 0u);    // nothing retired yet
}

TEST(VkPhase0StagingRing, OversizedWriteGetsItsOwnBlock) {
    StagingRingPlan plan;
    plan.Allocate(StagingRingPlan::kDefaultBlockSize - 8); // nearly one block
    const uint64_t big = plan.Allocate(64);                  // crosses into a second block
    EXPECT_EQ(plan.BlockOf(big), 1u);
    EXPECT_EQ(plan.BlocksNeeded(), 2u);
}
