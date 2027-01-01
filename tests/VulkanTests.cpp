// SPDX-License-Identifier: Apache-2.0
// Vulkan tests: version matrix, synchronization logic, conversion tables and the live backend.
// Only the backend section needs a Vulkan device.

#include <cstdint>
#include <gtest/gtest.h>
#include "RHI/vulkan/VkVersionPlan.hpp"
#include "RHI/Residency.hpp"
#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/vulkan/VkSyncLogic.hpp"
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include "RHI/Device.hpp"
#include "RHI/Env.hpp"
#if defined(TITAN_ENABLE_VULKAN)
    #include "RHI/vulkan/VulkanContext.hpp" // TakeVulkanValidationErrorCount
#endif

// ---- Version matrix ----
namespace version_matrix {

namespace {
using namespace rhi::VK;

constexpr uint32_t V10 = PackVersion(1, 0);
constexpr uint32_t V11 = PackVersion(1, 1);
constexpr uint32_t V12 = PackVersion(1, 2);
constexpr uint32_t V13 = PackVersion(1, 3);
constexpr uint32_t V14 = PackVersion(1, 4);

// A device that has every modern feature (a 1.3+/1.4 desktop GPU). The KHR spellings are set
// too: a full-featured driver still LISTS the promoted extensions below the promotion level,
// which is exactly how the probe sees a 1.0/1.1 device from a modern driver family.
DeviceProbe FullDevice(uint32_t version) {
    DeviceProbe p;
    p.apiVersion = version;
    p.multiview = true;
    p.storage16 = true;
    p.shaderDrawParameters = true;
    p.timelineSemaphore = true;
    p.bindless = true;
    p.bufferDeviceAddress = true;
    p.drawIndirectCount = true;
    p.hostQueryReset = true;
    p.dynamicRendering = version >= V13; // the core-1.3 struct answers true at 1.3+
    p.synchronization2 = version >= V13;
    p.hostImageCopy = version >= V14;    // the 1.4 feature (headers report it at 1.4)
    p.khrShaderDrawParameters = true;
    p.khrTimelineSemaphore = true;
    p.khrBindless = true;
    p.khrBufferDeviceAddress = true;
    p.khrDrawIndirectCount = true;
    p.khrHostQueryReset = true;
    p.khrDynamicRendering = true;
    p.khrSynchronization2 = true;
    p.khrDepthStencilResolve = true;
    return p;
}

// A bare 1.0 device: none of the modern features, none of the KHR spellings.
DeviceProbe BareDevice(uint32_t version) {
    DeviceProbe p;
    p.apiVersion = version;
    return p;
}
} // namespace

TEST(VulkanVersions, DeviceScoreRewardsGpuDrivenFeatures) {
    DeviceProbe probe = BareDevice(V10);
    const int baseline = ScoreDeviceFeatures(probe);
    probe.khrBindless = true;
    probe.khrDrawIndirectCount = true;
    probe.khrShaderDrawParameters = true;
    EXPECT_EQ(ScoreDeviceFeatures(probe), baseline + 300);
    EXPECT_GT(ScoreDeviceFeatures(FullDevice(V13)), ScoreDeviceFeatures(BareDevice(V10)));
}

// packed versions

TEST(VulkanVersions, PackUnpackRoundTrip) {
    EXPECT_EQ(VersionMajor(PackVersion(1, 2, 3)), 1u);
    EXPECT_EQ(VersionMinor(PackVersion(1, 2, 3)), 2u);
    EXPECT_EQ(VersionPatch(PackVersion(1, 2, 3)), 3u);
    EXPECT_EQ(PackVersion(1, 3, 0), 0x00403000u); // the VK layout (1.3.0)
    EXPECT_LT(V10, V11);
    EXPECT_LT(V11, V12);
    EXPECT_LT(V12, V13);
    EXPECT_LT(V13, V14);
    EXPECT_GE(kMaxHeaderVersion, V13); // this build compiles against at least 1.3 headers
}

TEST(VulkanVersions, FormatVersionInto) {
    char buf[16];
    FormatVersionInto(PackVersion(1, 3, 0), buf);
    EXPECT_STREQ(buf, "1.3.0");
    FormatVersionInto(PackVersion(1, 4, 0), buf);
    EXPECT_STREQ(buf, "1.4.0");
    FormatVersionInto(PackVersion(0, 10, 12), buf);
    EXPECT_STREQ(buf, "0.10.12");
}

// the request clamps to the loader and the headers

TEST(VulkanVersions, ClampRequestedVersion) {
    // 0 = no explicit request: the highest the headers allow (the loader may cap it further).
    EXPECT_EQ(ClampRequestedVersion(0, V13), V13);
    EXPECT_EQ(ClampRequestedVersion(0, 0), kMaxHeaderVersion);
    // An explicit request above the loader clamps to the loader (a 1.0 loader rejects a
    // higher apiVersion outright; a newer one ignores it — we clamp so the achieved level
    // is what the instance actually asked for).
    EXPECT_EQ(ClampRequestedVersion(V14, V12), V12);
    EXPECT_EQ(ClampRequestedVersion(V11, V14), V11); // below the loader: honoured
    EXPECT_EQ(ClampRequestedVersion(V14, V14), V14);
    // The compiled headers are the ceiling.
    EXPECT_LE(ClampRequestedVersion(PackVersion(9, 9, 9), 0), kMaxHeaderVersion);
}

// the version matrix: every request x every device level

TEST(VulkanVersions, MatrixFullDevice) {
    const uint32_t deviceVersions[] = {V10, V11, V12, V13, V14};
    for (uint32_t device : deviceVersions) {
        const DeviceProbe probe = FullDevice(device);
        for (uint32_t request : {V10, V11, V12, V13, V14}) {
            const VersionPlan plan = PlanVersion(request, probe);
            // The achieved level is min(request, device) in every combination.
            EXPECT_EQ(plan.effectiveVersion, std::min(request, device)) << "request " << request;
            EXPECT_EQ(plan.meetsRequest, device >= request) << "request " << request;
            // The core-struct chain follows the ACHIEVED level: a driver is never handed a
            // core-X feature struct for a version it does not have.
            EXPECT_EQ(plan.wantCore11, plan.effectiveVersion >= V11) << "request " << request;
            EXPECT_EQ(plan.wantCore12, plan.effectiveVersion >= V12) << "request " << request;
            EXPECT_EQ(plan.wantCore13, plan.effectiveVersion >= V13) << "request " << request;
            EXPECT_EQ(plan.wantCore14, plan.effectiveVersion >= V14) << "request " << request;
            // Dynamic rendering + sync2 from the core structs at 1.3+, KHR below.
            EXPECT_TRUE(plan.dynamicRendering) << "request " << request;
            EXPECT_TRUE(plan.synchronization2) << "request " << request;
            EXPECT_EQ(plan.extDynamicRendering, plan.effectiveVersion < V13) << "request " << request;
            EXPECT_EQ(plan.extSynchronization2, plan.effectiveVersion < V13) << "request " << request;
            EXPECT_FALSE(plan.renderPassFallback) << "request " << request;
            // Features come from the core struct at/above their promotion, the KHR spelling
            // below it — a full-featured driver gets them at EVERY level (that is the whole
            // point of the matrix); only the SPELLING used changes with the version.
            EXPECT_TRUE(plan.timelineSemaphore) << "request " << request;
            EXPECT_TRUE(plan.bindless) << "request " << request;
            EXPECT_TRUE(plan.bufferDeviceAddress) << "request " << request;
            EXPECT_TRUE(plan.drawIndirectCount) << "request " << request;
            EXPECT_TRUE(plan.hostQueryReset) << "request " << request;
            // multiview / 16-bit storage are the CORE-1.1 spellings only (the RHI does not
            // request their KHR extension variants): true at 1.1+, off below it.
            EXPECT_EQ(plan.multiview, plan.effectiveVersion >= V11) << "request " << request;
            EXPECT_EQ(plan.storage16, plan.effectiveVersion >= V11) << "request " << request;
            EXPECT_TRUE(plan.shaderDrawParameters) << "request " << request;
            // Extensions ride only when the core struct will NOT: never both spellings.
            EXPECT_EQ(plan.extTimelineSemaphore, plan.effectiveVersion < V12) << "request " << request;
            EXPECT_EQ(plan.extBindless, plan.effectiveVersion < V12) << "request " << request;
            EXPECT_EQ(plan.extBufferDeviceAddress, plan.effectiveVersion < V12) << "request " << request;
            EXPECT_EQ(plan.extShaderDrawParameters, plan.effectiveVersion < V11) << "request " << request;
            // Host image copy: 1.4 core, or the EXT spelling below (not probed on FullDevice).
            if (kMaxHeaderVersion >= V14) {
                EXPECT_EQ(plan.hostImageCopy, plan.effectiveVersion >= V14) << "request " << request;
            }
            EXPECT_EQ(plan.canUseProfiles, plan.effectiveVersion >= V13) << "request " << request;
        }
    }
}

TEST(VulkanVersions, MatrixBareDevice) {
    // A 1.0-era device with NONE of the modern features or KHR spellings: everything stays
    // off and the tier is the render-pass fallback instead of refusing to start.
    const DeviceProbe probe = BareDevice(V10);
    const VersionPlan plan = PlanVersion(V13, probe);
    EXPECT_EQ(plan.effectiveVersion, V10);
    EXPECT_FALSE(plan.meetsRequest); // the request degrades gracefully — and is reported
    EXPECT_TRUE(plan.renderPassFallback);
    EXPECT_FALSE(plan.dynamicRendering);
    EXPECT_FALSE(plan.synchronization2);
    EXPECT_FALSE(plan.timelineSemaphore);
    EXPECT_FALSE(plan.bindless);
    EXPECT_FALSE(plan.bufferDeviceAddress);
    EXPECT_FALSE(plan.wantCore11);
    EXPECT_FALSE(plan.wantCore12);
    EXPECT_FALSE(plan.wantCore13);
    EXPECT_FALSE(plan.canUseProfiles);
}

TEST(VulkanVersions, KhrSpellingsFillTheGapsBelowPromotion) {
    // A 1.1 device whose driver has the KHR extensions for everything that promoted at 1.2:
    // the capabilities arrive through the extensions (and the extension list carries them).
    DeviceProbe probe = FullDevice(V11);
    probe.dynamicRendering = false; // the 1.1 feature set has no core dynamic rendering
    probe.synchronization2 = false;
    probe.khrDynamicRendering = true;
    probe.khrSynchronization2 = true;
    probe.khrTimelineSemaphore = true;
    probe.khrBindless = true;
    probe.khrBufferDeviceAddress = true;
    probe.khrDrawIndirectCount = true;
    probe.khrHostQueryReset = true;
    const VersionPlan plan = PlanVersion(V11, probe);
    EXPECT_EQ(plan.effectiveVersion, V11);
    EXPECT_TRUE(plan.wantCore11);
    EXPECT_FALSE(plan.wantCore12);
    // Features through the KHR spellings, extensions requested, core structs not double-enabled.
    EXPECT_TRUE(plan.dynamicRendering);
    EXPECT_TRUE(plan.synchronization2);
    EXPECT_FALSE(plan.renderPassFallback);
    EXPECT_TRUE(plan.timelineSemaphore);
    EXPECT_TRUE(plan.bindless);
    EXPECT_TRUE(plan.bufferDeviceAddress);
    EXPECT_TRUE(plan.extTimelineSemaphore);
    EXPECT_TRUE(plan.extBindless);
    EXPECT_TRUE(plan.extBufferDeviceAddress);
    EXPECT_TRUE(plan.extDynamicRendering);
    EXPECT_TRUE(plan.extSynchronization2);
    EXPECT_TRUE(plan.multiview); // core 1.1 feature
    EXPECT_FALSE(plan.wantCore12);
}

TEST(VulkanVersions, RenderPassTierWithoutKhrExtensions) {
    // A 1.1 device WITHOUT the KHR dynamic-rendering spellings: the render-pass fallback
    // tier (traditional passes + legacy barriers), everything else still at 1.1.
    DeviceProbe probe = FullDevice(V11);
    probe.dynamicRendering = false;
    probe.synchronization2 = false;
    probe.khrDynamicRendering = false;
    probe.khrSynchronization2 = false;
    const VersionPlan plan = PlanVersion(V11, probe);
    EXPECT_TRUE(plan.renderPassFallback);
    EXPECT_FALSE(plan.dynamicRendering);
    EXPECT_FALSE(plan.synchronization2);
    EXPECT_TRUE(plan.timelineSemaphore); // core features unaffected by the pass tier
    EXPECT_TRUE(plan.wantCore11);
}

TEST(VulkanVersions, HostImageCopyRidesCore14OrTheExt) {
    if (kMaxHeaderVersion < V14) GTEST_SKIP() << "headers predate Vulkan 1.4";
    DeviceProbe probe = FullDevice(V14);
    const VersionPlan core = PlanVersion(V14, probe);
    EXPECT_TRUE(core.wantCore14);
    EXPECT_TRUE(core.hostImageCopy);
    EXPECT_FALSE(core.extHostImageCopy);
    // Below 1.4 the EXT spelling carries it (and the extension goes on the device list).
    DeviceProbe older = FullDevice(V13);
    older.hostImageCopy = false;
    older.extHostImageCopy = true;
    const VersionPlan ext = PlanVersion(V13, older);
    EXPECT_FALSE(ext.wantCore14);
    EXPECT_TRUE(ext.hostImageCopy);
    EXPECT_TRUE(ext.extHostImageCopy);
}

TEST(VulkanVersions, CapsMapFromThePlan) {
    // "Caps report correctly": the DeviceCaps the device will fill follow the plan.
    DeviceProbe probe = FullDevice(V13);
    const VersionPlan plan = PlanVersion(V13, probe);
    EXPECT_EQ(plan.effectiveVersion, V13);           // Caps::apiVersion
    EXPECT_TRUE(plan.dynamicRendering);              // Caps::dynamicRendering
    EXPECT_TRUE(plan.synchronization2);              // Caps::synchronization2
    EXPECT_TRUE(plan.timelineSemaphore);             // Caps::timelineSemaphore
    EXPECT_TRUE(plan.bindless);                      // Caps::bindless
    EXPECT_TRUE(plan.bufferDeviceAddress);           // Caps::bufferDeviceAddress
    EXPECT_TRUE(plan.multiview);                     // Caps::multiview
    EXPECT_TRUE(plan.storage16);                     // Caps::storageInputOutput16
}

TEST(VulkanVersions, DefaultRequestFlowsThroughTheClamp) {
    // The no-explicit-request path as the backend runs it: clamp(0, loader) first, then plan.
    // On a 1.3 loader + 1.4 device: the instance asks 1.3, the device plans at 1.3 (the
    // old fixed-1.3 behaviour survives on a 1.3 loader).
    DeviceProbe device14 = FullDevice(V14);
    const uint32_t clamped = ClampRequestedVersion(0, V13);
    const VersionPlan plan = PlanVersion(clamped, device14);
    EXPECT_EQ(clamped, V13);
    EXPECT_EQ(plan.effectiveVersion, V13);
    EXPECT_TRUE(plan.meetsRequest);
    // On a 1.4 loader + 1.4 device the same default reaches the full 1.4 feature set.
    const uint32_t clamped14 = ClampRequestedVersion(0, V14);
    const VersionPlan plan14 = PlanVersion(clamped14, device14);
    if (kMaxHeaderVersion >= V14) {
        EXPECT_EQ(clamped14, V14);
        EXPECT_EQ(plan14.effectiveVersion, V14);
        EXPECT_TRUE(plan14.wantCore14);
    } else {
        EXPECT_EQ(clamped14, kMaxHeaderVersion);
    }
}

TEST(VulkanVersions, RequestAboveTheDeviceDegradesAndReports) {
    // "enabling the highest feature set the physical device and the requested API version
    // allow... missing extensions degrade gracefully via Caps": asking a 1.2 device for 1.4
    // plans at 1.2 and reports every downgraded feature.
    DeviceProbe probe = FullDevice(V12);
    const VersionPlan plan = PlanVersion(V14, probe);
    EXPECT_EQ(plan.effectiveVersion, V12);
    EXPECT_FALSE(plan.meetsRequest);
    EXPECT_TRUE(plan.wantCore12);
    EXPECT_FALSE(plan.wantCore13);
    EXPECT_FALSE(plan.wantCore14);
    EXPECT_FALSE(plan.hostImageCopy);
}

} // namespace version_matrix

// ---- Synchronization and planning logic ----
namespace logic {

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

// HDR10 surface-format pick (pure)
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

// Residency planning (pure)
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

// the staging-ring carve decision (the Windows validation-report regression)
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

// Batch submit planning (parallel recording, deterministic order)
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

// The new usage states, buffer barriers, ownership transfers, staging ring

TEST(VkUsageStates, NewStatesHaveLayoutsAndScopes) {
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

TEST(VkBufferBarriers, ScopedNotGlobal) {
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

TEST(VkBufferBarriers, WhenNeeded) {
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

TEST(VkQueueTransfer, FamilyPairs) {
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

TEST(VkSubresourceState, UniformFastPathAndWindowedSets) {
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

TEST(VkStagingRing, CarveAndRetireMath) {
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

TEST(VkStagingRing, OversizedWriteGetsItsOwnBlock) {
    StagingRingPlan plan;
    plan.Allocate(StagingRingPlan::kDefaultBlockSize - 8); // nearly one block
    const uint64_t big = plan.Allocate(64);                  // crosses into a second block
    EXPECT_EQ(plan.BlockOf(big), 1u);
    EXPECT_EQ(plan.BlocksNeeded(), 2u);
}

} // namespace logic

// ---- Conversion tables ----
namespace convert {

using namespace rhi;
using namespace rhi::Vk;

TEST(VkConvert, TextureFormatsAreNotMixedUp) {
    EXPECT_EQ(ToVk(Format::RGBA8Unorm), vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(ToVk(Format::RGBA8Srgb), vk::Format::eR8G8B8A8Srgb);
    EXPECT_EQ(ToVk(Format::BGRA8Unorm), vk::Format::eB8G8R8A8Unorm);
    EXPECT_EQ(ToVk(Format::BGRA8Srgb), vk::Format::eB8G8R8A8Srgb);
    EXPECT_EQ(ToVk(Format::Depth32Float), vk::Format::eD32Sfloat);
    EXPECT_EQ(ToVk(Format::Depth24Stencil8), vk::Format::eD24UnormS8Uint);
    EXPECT_EQ(ToVk(Format::R8Unorm), vk::Format::eR8Unorm);
    EXPECT_EQ(ToVk(Format::RG8Unorm), vk::Format::eR8G8Unorm);
    EXPECT_EQ(ToVk(Format::RGBA16Float), vk::Format::eR16G16B16A16Sfloat);
    EXPECT_EQ(ToVk(Format::RGBA32Float), vk::Format::eR32G32B32A32Sfloat);
    EXPECT_EQ(ToVk(Format::Undefined), vk::Format::eUndefined);
}

TEST(VkConvert, EveryFormatRoundTrips) {
    for (Format f : {Format::R8Unorm, Format::RG8Unorm, Format::RGBA8Unorm, Format::RGBA8Srgb, Format::BGRA8Unorm, Format::BGRA8Srgb,
                     Format::RGBA16Float, Format::RGBA32Float, Format::Depth32Float, Format::Depth24Stencil8, Format::RGB10A2Unorm}) {
        EXPECT_EQ(FromVk(ToVk(f)), f);
    }
    EXPECT_EQ(FromVk(vk::Format::eUndefined), Format::Undefined);
    EXPECT_EQ(FromVk(vk::Format::eR5G6B5UnormPack16), Format::Undefined); // not nameable: the swapchain refuses it
}

TEST(VkConvert, DepthHelpers) {
    EXPECT_TRUE(IsDepthFormatVk(vk::Format::eD32Sfloat));
    EXPECT_TRUE(IsDepthFormatVk(vk::Format::eD32SfloatS8Uint));
    EXPECT_FALSE(IsDepthFormatVk(vk::Format::eR8G8B8A8Unorm));
    EXPECT_TRUE(HasStencilVk(vk::Format::eD24UnormS8Uint));
    EXPECT_FALSE(HasStencilVk(vk::Format::eD32Sfloat));
}

TEST(VkConvert, VertexAndIndexFormats) {
    EXPECT_EQ(ToVk(VertexFormat::Float32), vk::Format::eR32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x2), vk::Format::eR32G32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x3), vk::Format::eR32G32B32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::Float32x4), vk::Format::eR32G32B32A32Sfloat);
    EXPECT_EQ(ToVk(VertexFormat::UInt32), vk::Format::eR32Uint);
    EXPECT_EQ(ToVk(VertexFormat::Unorm8x4), vk::Format::eR8G8B8A8Unorm);
    EXPECT_EQ(ToVk(VertexStep::PerVertex), vk::VertexInputRate::eVertex);
    EXPECT_EQ(ToVk(VertexStep::PerInstance), vk::VertexInputRate::eInstance);
    EXPECT_EQ(ToVk(IndexType::UInt16), vk::IndexType::eUint16);
    EXPECT_EQ(ToVk(IndexType::UInt32), vk::IndexType::eUint32);
}

TEST(VkConvert, PipelineState) {
    EXPECT_EQ(ToVk(PrimitiveTopology::TriangleList), vk::PrimitiveTopology::eTriangleList);
    EXPECT_EQ(ToVk(PrimitiveTopology::TriangleStrip), vk::PrimitiveTopology::eTriangleStrip);
    EXPECT_EQ(ToVk(PrimitiveTopology::LineList), vk::PrimitiveTopology::eLineList);
    EXPECT_EQ(ToVk(PrimitiveTopology::PointList), vk::PrimitiveTopology::ePointList);
    EXPECT_TRUE(ToVk(CullMode::None) == vk::CullModeFlags(vk::CullModeFlagBits::eNone));
    EXPECT_TRUE(ToVk(CullMode::Front) == vk::CullModeFlags(vk::CullModeFlagBits::eFront));
    EXPECT_TRUE(ToVk(CullMode::Back) == vk::CullModeFlags(vk::CullModeFlagBits::eBack));
    // direct: the projection already flips Y for Vulkan
    EXPECT_EQ(ToVk(FrontFace::CCW), vk::FrontFace::eCounterClockwise);
    EXPECT_EQ(ToVk(FrontFace::CW), vk::FrontFace::eClockwise);
}

TEST(VkConvert, CompareBlendAndOps) {
    EXPECT_EQ(ToVk(CompareOp::Less), vk::CompareOp::eLess);
    EXPECT_EQ(ToVk(CompareOp::LessEqual), vk::CompareOp::eLessOrEqual);
    EXPECT_EQ(ToVk(CompareOp::GreaterEqual), vk::CompareOp::eGreaterOrEqual);
    EXPECT_EQ(ToVk(CompareOp::Always), vk::CompareOp::eAlways);
    EXPECT_EQ(ToVk(CompareOp::Never), vk::CompareOp::eNever);
    EXPECT_EQ(ToVk(CompareOp::Equal), vk::CompareOp::eEqual);
    EXPECT_EQ(ToVk(CompareOp::NotEqual), vk::CompareOp::eNotEqual);
    EXPECT_EQ(ToVk(CompareOp::Greater), vk::CompareOp::eGreater);

    EXPECT_EQ(ToVk(BlendFactor::SrcAlpha), vk::BlendFactor::eSrcAlpha);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusSrcAlpha), vk::BlendFactor::eOneMinusSrcAlpha);
    EXPECT_EQ(ToVk(BlendFactor::One), vk::BlendFactor::eOne);
    EXPECT_EQ(ToVk(BlendFactor::Zero), vk::BlendFactor::eZero);
    EXPECT_EQ(ToVk(BlendFactor::SrcColor), vk::BlendFactor::eSrcColor);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusSrcColor), vk::BlendFactor::eOneMinusSrcColor);
    EXPECT_EQ(ToVk(BlendFactor::DstColor), vk::BlendFactor::eDstColor);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusDstColor), vk::BlendFactor::eOneMinusDstColor);
    EXPECT_EQ(ToVk(BlendFactor::DstAlpha), vk::BlendFactor::eDstAlpha);
    EXPECT_EQ(ToVk(BlendFactor::OneMinusDstAlpha), vk::BlendFactor::eOneMinusDstAlpha);
    EXPECT_EQ(ToVk(BlendOp::Add), vk::BlendOp::eAdd);
    EXPECT_EQ(ToVk(BlendOp::Subtract), vk::BlendOp::eSubtract);
    EXPECT_EQ(ToVk(BlendOp::ReverseSubtract), vk::BlendOp::eReverseSubtract);
    EXPECT_EQ(ToVk(BlendOp::Min), vk::BlendOp::eMin);
    EXPECT_EQ(ToVk(BlendOp::Max), vk::BlendOp::eMax);
}

TEST(VkConvert, StencilOpsAndFaceState) {
    EXPECT_EQ(ToVk(StencilOp::Keep), vk::StencilOp::eKeep);
    EXPECT_EQ(ToVk(StencilOp::Zero), vk::StencilOp::eZero);
    EXPECT_EQ(ToVk(StencilOp::Replace), vk::StencilOp::eReplace);
    EXPECT_EQ(ToVk(StencilOp::IncrementClamp), vk::StencilOp::eIncrementAndClamp);
    EXPECT_EQ(ToVk(StencilOp::DecrementClamp), vk::StencilOp::eDecrementAndClamp);
    EXPECT_EQ(ToVk(StencilOp::Invert), vk::StencilOp::eInvert);
    EXPECT_EQ(ToVk(StencilOp::IncrementWrap), vk::StencilOp::eIncrementAndWrap);
    EXPECT_EQ(ToVk(StencilOp::DecrementWrap), vk::StencilOp::eDecrementAndWrap);

    StencilFaceState face; // default: Always / Keep / Keep / Keep
    const vk::StencilOpState state = ToVk(face, 0xFFu, 0xF0u, 6u);
    EXPECT_EQ(state.compareOp, vk::CompareOp::eAlways);
    EXPECT_EQ(state.failOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.depthFailOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.passOp, vk::StencilOp::eKeep);
    EXPECT_EQ(state.compareMask, 0xFFu);
    EXPECT_EQ(state.writeMask, 0xF0u);
    EXPECT_EQ(state.reference, 6u);
}

TEST(VkConvert, LoadStoreSamplerAndAddress) {
    EXPECT_EQ(ToVk(LoadOp::Load), vk::AttachmentLoadOp::eLoad);
    EXPECT_EQ(ToVk(LoadOp::Clear), vk::AttachmentLoadOp::eClear);
    EXPECT_EQ(ToVk(LoadOp::DontCare), vk::AttachmentLoadOp::eDontCare);
    EXPECT_EQ(ToVk(StoreOp::Store), vk::AttachmentStoreOp::eStore);
    EXPECT_EQ(ToVk(StoreOp::DontCare), vk::AttachmentStoreOp::eDontCare);
    EXPECT_EQ(ToVk(FilterMode::Nearest), vk::Filter::eNearest);
    EXPECT_EQ(ToVk(FilterMode::Linear), vk::Filter::eLinear);
    EXPECT_EQ(ToVkMip(FilterMode::Nearest), vk::SamplerMipmapMode::eNearest);
    EXPECT_EQ(ToVkMip(FilterMode::Linear), vk::SamplerMipmapMode::eLinear);
    EXPECT_EQ(ToVk(AddressMode::Repeat), vk::SamplerAddressMode::eRepeat);
    EXPECT_EQ(ToVk(AddressMode::MirrorRepeat), vk::SamplerAddressMode::eMirroredRepeat);
    EXPECT_EQ(ToVk(AddressMode::ClampToEdge), vk::SamplerAddressMode::eClampToEdge);
}

TEST(VkConvert, FlagsAreTranslatedBitByBit) {
    EXPECT_TRUE(ToVk(ShaderStage::Vertex | ShaderStage::Fragment) == (vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment));
    EXPECT_TRUE(ToVk(ShaderStage::Compute) == vk::ShaderStageFlags(vk::ShaderStageFlagBits::eCompute));

    EXPECT_TRUE(ToVk(BufferUsage::Vertex | BufferUsage::CopyDst) == (vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eTransferDst));
    EXPECT_TRUE(ToVk(BufferUsage::Index) == vk::BufferUsageFlags(vk::BufferUsageFlagBits::eIndexBuffer));
    EXPECT_TRUE(ToVk(BufferUsage::Uniform) == vk::BufferUsageFlags(vk::BufferUsageFlagBits::eUniformBuffer));
    EXPECT_TRUE(ToVk(BufferUsage::Storage | BufferUsage::CopySrc) == (vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferSrc));

    EXPECT_TRUE(ToVk(TextureUsage::Sampled | TextureUsage::CopyDst) == (vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst));
    EXPECT_TRUE(ToVk(TextureUsage::RenderTarget) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eColorAttachment));
    EXPECT_TRUE(ToVk(TextureUsage::DepthStencil) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eDepthStencilAttachment));
    EXPECT_TRUE(ToVk(TextureUsage::Storage) == vk::ImageUsageFlags(vk::ImageUsageFlagBits::eStorage));
    EXPECT_TRUE(ToVk(TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst) ==
                (vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst));

    EXPECT_TRUE(ToVk(ColorWriteMask::All) == (vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA));
    EXPECT_TRUE(ToVk(ColorWriteMask::R | ColorWriteMask::A) == (vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eA));
}

TEST(VkConvert, DescriptorTypesAndSamples) {
    EXPECT_EQ(ToVk(BindingType::UniformBuffer, false), vk::DescriptorType::eUniformBuffer);
    EXPECT_EQ(ToVk(BindingType::UniformBuffer, true), vk::DescriptorType::eUniformBufferDynamic);
    EXPECT_EQ(ToVk(BindingType::StorageBuffer, false), vk::DescriptorType::eStorageBuffer);
    EXPECT_EQ(ToVk(BindingType::StorageBuffer, true), vk::DescriptorType::eStorageBufferDynamic);
    EXPECT_EQ(ToVk(BindingType::SampledTexture, false), vk::DescriptorType::eSampledImage);   // separate image + sampler, like WGSL
    EXPECT_EQ(ToVk(BindingType::Sampler, false), vk::DescriptorType::eSampler);
    EXPECT_EQ(ToVkSamples(1), vk::SampleCountFlagBits::e1);
    EXPECT_EQ(ToVkSamples(2), vk::SampleCountFlagBits::e2);
    EXPECT_EQ(ToVkSamples(4), vk::SampleCountFlagBits::e4);
    EXPECT_EQ(ToVkSamples(8), vk::SampleCountFlagBits::e8);
}

TEST(VkConvert, BarrierValuesReachTheRightVulkanFlags) {
    EXPECT_EQ(ToVk(Layout::Undefined), vk::ImageLayout::eUndefined);
    EXPECT_EQ(ToVk(Layout::TransferSrc), vk::ImageLayout::eTransferSrcOptimal);
    EXPECT_EQ(ToVk(Layout::TransferDst), vk::ImageLayout::eTransferDstOptimal);
    EXPECT_EQ(ToVk(Layout::ShaderReadOnly), vk::ImageLayout::eShaderReadOnlyOptimal);
    EXPECT_EQ(ToVk(Layout::ColorAttachment), vk::ImageLayout::eColorAttachmentOptimal);
    EXPECT_EQ(ToVk(Layout::DepthStencilAttachment), vk::ImageLayout::eDepthStencilAttachmentOptimal);
    EXPECT_EQ(ToVk(Layout::PresentSrc), vk::ImageLayout::ePresentSrcKHR);

    EXPECT_TRUE(ToVk(Stage::ColorOutput) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eColorAttachmentOutput));
    EXPECT_TRUE(ToVk(Stage::FragmentTests) == (vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests));
    EXPECT_TRUE(ToVk(Stage::BottomOfPipe) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eBottomOfPipe));
    EXPECT_TRUE(ToVk(Stage::TopOfPipe) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eTopOfPipe));
    EXPECT_TRUE(ToVk(Stage::Transfer) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eAllTransfer));
    EXPECT_TRUE(ToVk(Stage::FragmentShader) == vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eFragmentShader));
    EXPECT_TRUE(ToVk(Stage::None) == vk::PipelineStageFlags2{});

    EXPECT_TRUE(ToVk(Access::ColorRead | Access::ColorWrite) == (vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite));
    EXPECT_TRUE(ToVk(Access::DepthRead | Access::DepthWrite) == (vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite));
    EXPECT_TRUE(ToVk(Access::TransferRead) == vk::AccessFlags2(vk::AccessFlagBits2::eTransferRead));
    EXPECT_TRUE(ToVk(Access::TransferWrite) == vk::AccessFlags2(vk::AccessFlagBits2::eTransferWrite));
    EXPECT_TRUE(ToVk(Access::ShaderRead) == vk::AccessFlags2(vk::AccessFlagBits2::eShaderRead));
    EXPECT_TRUE(ToVk(Access::None) == vk::AccessFlags2{});
}

} // namespace convert

// ---- Live backend ----
namespace backend {

namespace {
using namespace rhi;

// TITAN_EXPECT_DEVICE=llvmpipe says which device this run is about. Then another
// device, or none at all, is a FAILURE: a lavapipe run must not pass on the real GPU or by skipping.
std::string ExpectedDevice() { return rhi::detail::EnvValue("TITAN_EXPECT_DEVICE").value_or(""); }

bool IsExpectedDevice(const IDevice& device) {
    const std::string expected = ExpectedDevice();
    return expected.empty() || device.GetGpuInfo().deviceName.find(expected) != std::string::npos;
}

#define EXPECTED_DEVICE_OR_FAIL(device)                                                                  \
    ASSERT_TRUE(IsExpectedDevice(device)) << "TITAN_EXPECT_DEVICE=" << ExpectedDevice() << " but got '" \
                                          << (device).GetGpuInfo().deviceName << "'"

// Skips on a machine without Vulkan, unless a device was expected.
#define NO_DEVICE(why)                                                                        \
    do {                                                                                      \
        if (!ExpectedDevice().empty()) FAIL() << "expected " << ExpectedDevice() << ": " << why; \
        GTEST_SKIP() << why;                                                                  \
    } while (false)

class VulkanBackend : public ::testing::Test {
    protected:
    void SetUp() override {
#if !defined(TITAN_ENABLE_VULKAN)
        GTEST_SKIP() << "this build does not include the Vulkan backend";
#else
        DeviceConfig config;
        config.enableValidation = true;      // RHI decorator + VK_LAYER_KHRONOS_validation
        config.throwOnValidationError = true; // an RHI-rules violation aborts the test
        try {
            device = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr /* headless */);
        } catch (const std::exception& e) {
            NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
        }
        EXPECTED_DEVICE_OR_FAIL(*device);
#endif
    }

    void TearDown() override {
#if defined(TITAN_ENABLE_VULKAN)
        // Destroy first: late messages from device teardown must also be counted.
        device.reset();
        if (rhi::VK::TakeVulkanValidationErrorCount() != 0) {
            ADD_FAILURE() << "Vulkan validation layers reported ERROR messages during this test "
                             "(see the 'Validation [...]' lines above) — validation as errors";
        }
#endif
    }

    std::unique_ptr<IDevice> device;
};

TEST_F(VulkanBackend, HeadlessDevice) {
    ASSERT_TRUE(device);
    EXPECT_EQ(device->GetAPI(), rhi::GraphicsAPI::Vulkan);

    const DeviceCaps& caps = device->GetCaps();
    EXPECT_TRUE(caps.compute);
    EXPECT_TRUE(caps.storageBuffers);
    EXPECT_TRUE(caps.instancing);
    EXPECT_GT(caps.maxTexture2D, 0u);
    EXPECT_GT(caps.minUniformOffsetAlignment, 0u);
    // The version matrix surfaces in the caps. The default request achieves at
    // least 1.3 (lavapipe and every CI/driver here is 1.3+), and the pass pipeline is the
    // primary dynamic-rendering one with Synchronization2 barriers.
    EXPECT_GE(caps.apiVersion, rhi::MakeApiVersion(1, 3));
    EXPECT_TRUE(caps.dynamicRendering);
    EXPECT_TRUE(caps.synchronization2);
    EXPECT_FALSE(caps.hostImageCopy && caps.apiVersion < rhi::MakeApiVersion(1, 4)); // 1.4 spelling only at 1.4

    const rhi::GpuInfo info = device->GetGpuInfo();
    EXPECT_FALSE(info.IsEmpty());
    EXPECT_FALSE(info.deviceName.empty());

    const NativeDeviceHandles handles = device->GetNativeHandles();
    EXPECT_EQ(handles.api, rhi::GraphicsAPI::Vulkan);
    EXPECT_NE(handles.instance, nullptr);
    EXPECT_NE(handles.device, nullptr);
    EXPECT_NE(handles.queue, nullptr);
    if (caps.timelineSemaphore) {
        // The exposed device timeline (the raw semaphore bits ride the handles).
        EXPECT_NE(handles.timelineSemaphore, 0u);
        EXPECT_EQ(device->TimelineValue(), 0u);
        EXPECT_NO_FATAL_FAILURE(device->WaitTimeline(0)); // 0 is always in the past: returns immediately
    } else {
        EXPECT_EQ(handles.timelineSemaphore, 0u);
        EXPECT_EQ(device->TimelineValue(), 0u);
    }

    EXPECT_EQ(device->FramesInFlight(), 2u);
    EXPECT_EQ(device->FrameIndex(), 0u);
}

TEST_F(VulkanBackend, ComputePassStartsCommandBufferBeforeBindingPipeline) {
    ASSERT_TRUE(device);
    const std::array<uint32_t, 35> spirv = {
        0x07230203, 0x00010000, 0, 5, 0,
        0x00020011, 1,                         // OpCapability Shader
        0x0003000e, 0, 1,                      // OpMemoryModel Logical GLSL450
        0x0005000f, 5, 3, 0x6e69616d, 0,      // OpEntryPoint GLCompute %3 "main"
        0x00060010, 3, 17, 1, 1, 1,           // OpExecutionMode %3 LocalSize 1 1 1
        0x00020013, 1,                         // %1 = OpTypeVoid
        0x00030021, 2, 1,                      // %2 = OpTypeFunction %1
        0x00050036, 1, 3, 0, 2,               // %3 = OpFunction %1 None %2
        0x000200f8, 4,                         // %4 = OpLabel
        0x000100fd,                            // OpReturn
        0x00010038                             // OpFunctionEnd
    };
    ShaderDesc shaderDesc;
    shaderDesc.stage = ShaderStage::Compute;
    shaderDesc.code = std::as_bytes(std::span(spirv));
    shaderDesc.name = "empty-compute";
    const ShaderHandle shader = device->CreateShader(shaderDesc);
    ASSERT_TRUE(shader);
    const PipelineLayoutHandle layout = device->CreatePipelineLayout({});
    ASSERT_TRUE(layout);
    const ComputePipelineHandle pipeline = device->CreateComputePipeline({.shader = shader, .layout = layout});
    ASSERT_TRUE(pipeline);

    auto commands = device->CreateCommandList();
    commands->BeginComputePass("compute command buffer");
    commands->SetComputePipeline(pipeline);
    commands->Dispatch(1, 1, 1);
    commands->EndComputePass();
    device->Submit(*commands);
    device->WaitIdle();
}

TEST_F(VulkanBackend, UpdateAfterBindLayoutUsesUpdateAfterBindPoolFlag) {
    ASSERT_TRUE(device);
    if (!device->GetCaps().bindless) GTEST_SKIP() << "descriptor indexing is not supported";

    BindingDesc binding;
    binding.type = BindingType::SampledTexture;
    binding.count = 4;
    binding.updateAfterBind = true;
    binding.partiallyBound = true;
    binding.variableCount = true;
    BindLayoutDesc desc;
    desc.bindings.push_back(binding);
    const BindLayoutHandle layout = device->CreateBindLayout(desc);
    ASSERT_TRUE(layout);

    const TextureHandle texture = device->CreateTexture(
        {.width = 1, .height = 1, .format = Format::RGBA8Unorm, .usage = TextureUsage::Sampled},
        {});
    ASSERT_TRUE(texture);
    BindGroupDesc groupDesc;
    groupDesc.layout = layout;
    groupDesc.variableCountEntries = 1;
    BindGroupEntry entry;
    entry.binding = 0;
    entry.texture = texture;
    groupDesc.entries.push_back(entry);
    const BindGroupHandle group = device->CreateBindGroup(groupDesc);
    ASSERT_TRUE(group);

    device->Destroy(group);
    device->Destroy(texture);
    device->Destroy(layout);
    device->WaitIdle();
}

// The explicit version request is honoured and REPORTED (the achieved level rides
// Caps::apiVersion; a request above the device degrades to the device and says so).
TEST_F(VulkanBackend, ExplicitVersionRequestIsHonoured) {
    ASSERT_TRUE(device);
    const uint32_t deviceLevel = device->GetCaps().apiVersion;

    DeviceConfig config;
    config.enableValidation = true;
    config.throwOnValidationError = true;
    std::unique_ptr<IDevice> requested;
    try {
        config.requestedApiVersion = rhi::MakeApiVersion(1, 3);
        requested = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
    } catch (const std::exception& e) {
        NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
    }
    EXPECTED_DEVICE_OR_FAIL(*requested);
    EXPECT_EQ(requested->GetCaps().apiVersion,
        rhi::MakeApiVersion(1, 3) < deviceLevel ? rhi::MakeApiVersion(1, 3) : deviceLevel);
    EXPECT_TRUE(requested->GetCaps().dynamicRendering); // 1.3 is the primary path everywhere we test

    // A 1.0 request on a modern device plans at 1.0: the core-1.3 struct must NOT ride the
    // chain — the achieved version (and the pass pipeline) reflect the request.
    try {
        config.requestedApiVersion = rhi::MakeApiVersion(1, 0);
        requested = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
    } catch (const std::exception& e) {
        NO_DEVICE("the 1.0 request could not create a device here (" << e.what() << ")");
    }
    EXPECTED_DEVICE_OR_FAIL(*requested);
    EXPECT_EQ(requested->GetCaps().apiVersion, rhi::MakeApiVersion(1, 0) < deviceLevel ? rhi::MakeApiVersion(1, 0) : deviceLevel);
    // Whether the 1.0-planned device still reports dynamicRendering depends on the KHR
    // spellings its driver lists (promoted extensions usually stay listed): the caps and
    // the pass tier always agree with each other, which is what the renderer keys off.
    EXPECT_EQ(requested->GetCaps().dynamicRendering, requested->GetCaps().synchronization2);
}

// Buffer device address — the optional path, gated by Caps::bufferDeviceAddress.
TEST_F(VulkanBackend, BufferDeviceAddressFollowsTheCaps) {
    ASSERT_TRUE(device);
    const DeviceCaps& caps = device->GetCaps();

    BufferDesc bd;
    bd.size = 64;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::ShaderDeviceAddress;
    bd.memory = MemoryType::GpuOnly;
    bd.name = "test-bda";
    const BufferHandle buffer = device->CreateBuffer(bd);
    ASSERT_TRUE(buffer);
    if (caps.bufferDeviceAddress) {
        EXPECT_NE(device->BufferDeviceAddress(buffer), 0u);
    } else {
        EXPECT_EQ(device->BufferDeviceAddress(buffer), 0u); // no caps: the call says no
    }
    // A buffer WITHOUT the usage reports 0 even when the feature is on.
    BufferDesc plain;
    plain.size = 64;
    plain.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    plain.memory = MemoryType::GpuOnly;
    plain.name = "test-bda-plain";
    const BufferHandle plainBuffer = device->CreateBuffer(plain);
    ASSERT_TRUE(plainBuffer);
    EXPECT_EQ(device->BufferDeviceAddress(plainBuffer), 0u);
}

TEST_F(VulkanBackend, UploadBufferRoundtrip) {
    ASSERT_TRUE(device);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "test-upload";
    const BufferHandle buffer = device->CreateBuffer(bd);
    ASSERT_TRUE(buffer);

    std::array<std::byte, 256> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<std::byte>(i % 251);
    }
    device->WriteBuffer(buffer, 0, pattern);

    const std::vector<std::byte> got = device->ReadBufferSync(buffer, 0);
    ASSERT_EQ(got.size(), pattern.size());
    EXPECT_EQ(std::memcmp(got.data(), pattern.data(), pattern.size()), 0);

    // A partial read in the middle of the buffer.
    const std::vector<std::byte> window = device->ReadBufferSync(buffer, 4, 8);
    ASSERT_EQ(window.size(), 8u);
    EXPECT_EQ(std::memcmp(window.data(), pattern.data() + 4, 8), 0);

    EXPECT_EQ(device->GetStats().buffers, 1u);
    EXPECT_EQ(device->GetStats().bufferBytes, 256u);
}

TEST_F(VulkanBackend, CopyBufferThroughCommandList) {
    ASSERT_TRUE(device);

    BufferDesc srcDesc;
    srcDesc.size = 64;
    srcDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst; // WriteBuffer needs CopyDst
    srcDesc.memory = MemoryType::Upload;
    srcDesc.name = "copy-src";
    const BufferHandle src = device->CreateBuffer(srcDesc);

    BufferDesc dstDesc;
    dstDesc.size = 64;
    dstDesc.usage = BufferUsage::CopyDst;
    dstDesc.memory = MemoryType::Readback;
    dstDesc.name = "copy-dst";
    const BufferHandle dst = device->CreateBuffer(dstDesc);
    ASSERT_TRUE(src && dst);

    std::array<std::byte, 64> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<std::byte>(255 - i);
    }
    device->WriteBuffer(src, 0, pattern);

    // One-off submit outside a frame (Uploads / mip generation): the backend blocks until done.
    auto list = device->CreateCommandList();
    list->CopyBuffer(src, dst, 64);
    device->Submit(*list);

    const std::vector<std::byte> got = device->ReadBufferSync(dst, 0);
    ASSERT_EQ(got.size(), pattern.size());
    EXPECT_EQ(std::memcmp(got.data(), pattern.data(), pattern.size()), 0);
}

TEST_F(VulkanBackend, TextureUploadAndMipmapGeneration) {
    ASSERT_TRUE(device);

    TextureDesc td;
    td.width = 8;
    td.height = 8;
    td.mipLevels = MipLevelCount(8, 8); // 4 levels: real blit-chain work
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst;
    td.name = "test-texture";

    std::vector<std::byte> texels(8u * 8u * 4u);
    for (size_t i = 0; i < texels.size(); ++i) {
        texels[i] = static_cast<std::byte>((i * 7) & 0xFF);
    }
    const TextureHandle texture = device->CreateTexture(td, texels);
    ASSERT_TRUE(texture);

    auto list = device->CreateCommandList();
    list->GenerateMipmaps(texture);
    device->Submit(*list);
    device->WaitIdle();

    EXPECT_EQ(device->GetStats().textures, 1u);
    EXPECT_GT(device->GetStats().textureBytes, 0u);
}

TEST_F(VulkanBackend, CreateSwapchainHeadlessThrows) {
    ASSERT_TRUE(device);
    // No surface (the device was created without a window): presenting must be refused loudly,
    // not crash the driver. Both the RHI validation layer and the backend enforce this.
    SwapchainDesc desc;
    EXPECT_ANY_THROW(device->CreateSwapchain(nullptr, desc));
}

// Device loss, descriptor pools, pipeline cache

TEST_F(VulkanBackend, InjectedDeviceLossIsReportedAndFramesAreSkipped) {
    ASSERT_TRUE(device);
    EXPECT_FALSE(device->IsDeviceLost());
    device->InjectDeviceLossForTesting();
    // This is what Application::RecoverFromDeviceLoss polls: it never fired on Vulkan before the
    // backend actually set the flag.
    EXPECT_TRUE(device->IsDeviceLost());

    // A dead device must neither hang (fence wait) nor throw: the frame loop just goes quiet.
    EXPECT_NO_THROW(device->BeginFrame());
    EXPECT_NO_THROW(device->EndFrame());
    EXPECT_NO_THROW(device->WaitIdle());
    BufferDesc bd;
    bd.size = 64;
    bd.usage = BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "lost-device-buffer";
    const BufferHandle b = device->CreateBuffer(bd);
    EXPECT_NO_THROW(device->Destroy(b)); // teardown still frees everything
    EXPECT_TRUE(device->IsDeviceLost()); // sticky
}

TEST_F(VulkanBackend, BindGroupChurnKeepsDescriptorPoolsBounded) {
    ASSERT_TRUE(device);
    BindLayoutDesc ld;
    BindingDesc binding;
    binding.binding = 0;
    binding.type = BindingType::UniformBuffer;
    ld.bindings.push_back(binding);
    ld.name = "churn-layout";
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "churn-ubo";
    const BufferHandle ubo = device->CreateBuffer(bd);
    ASSERT_TRUE(ubo);

    BindGroupDesc gd;
    gd.layout = layout;
    BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = ubo;
    gd.entries.push_back(entry);
    gd.name = "churn-group";

    // Far more groups over time than one pool holds, but never many alive at once: the pool chain
    // must reuse freed sets instead of growing without bound.
    for (int frame = 0; frame < 300; ++frame) {
        device->BeginFrame();
        std::vector<BindGroupHandle> live;
        for (int i = 0; i < 20; ++i) {
            const BindGroupHandle g = device->CreateBindGroup(gd);
            ASSERT_TRUE(g);
            live.push_back(g);
        }
        for (const BindGroupHandle g : live) device->Destroy(g);
        device->EndFrame();
    }
    device->WaitIdle();
    EXPECT_EQ(device->GetStats().bindGroups, 0u);

    device->Destroy(ubo);
    device->Destroy(layout);
}

TEST_F(VulkanBackend, TransientBindGroupsAreReclaimedWithTheirFrameSlot) {
    ASSERT_TRUE(device);
    BindLayoutDesc ld;
    BindingDesc binding;
    binding.binding = 0;
    binding.type = BindingType::UniformBuffer;
    ld.bindings.push_back(binding);
    ld.name = "transient-layout";
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "transient-ubo";
    const BufferHandle ubo = device->CreateBuffer(bd);
    ASSERT_TRUE(ubo);

    BindGroupDesc gd;
    gd.layout = layout;
    BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = ubo;
    gd.entries.push_back(entry);
    gd.transient = true;
    gd.name = "transient-group";

    // 500 transient groups per frame is several pools' worth; nobody calls Destroy().
    const uint32_t slots = device->FramesInFlight();
    for (uint32_t frame = 0; frame < 20; ++frame) {
        device->BeginFrame();
        for (int i = 0; i < 500; ++i) {
            const BindGroupHandle g = device->CreateBindGroup(gd);
            ASSERT_TRUE(g);
        }
        device->EndFrame();
    }
    // Only the last `slots` frames can still be alive; older ones were reclaimed in bulk.
    EXPECT_LE(device->GetStats().bindGroups, 500u * slots);
    for (uint32_t i = 0; i < slots; ++i) { device->BeginFrame(); device->EndFrame(); } // let the last frames' slots recycle too
    EXPECT_EQ(device->GetStats().bindGroups, 0u);
    device->WaitIdle();

    device->Destroy(ubo);
    device->Destroy(layout);
}

TEST(VulkanPipelineCacheFile, DeviceCreatesAndReloadsItsCacheFile) {
#if !defined(TITAN_ENABLE_VULKAN)
    GTEST_SKIP() << "this build does not include the Vulkan backend";
#else
    const std::string path = (std::filesystem::temp_directory_path() / "titanforge_vk_cache_test" / "cache.bin").string();
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());

    DeviceConfig config;
    config.pipelineCachePath = path;
    {
        std::unique_ptr<IDevice> first;
        try {
            first = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
        } catch (const std::exception& e) {
            NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
        }
        EXPECTED_DEVICE_OR_FAIL(*first);
    } // destruction saves the cache
    // Some drivers legitimately return an empty cache when no pipeline was built: then no file is written.
    const bool wrote = std::filesystem::exists(path);

    // A second device must start fine either way, and must survive a corrupted file.
    if (wrote) {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(-1, std::ios::end);
        f.put('\x7F'); // damage the last byte: the checksum no longer matches
    }
    EXPECT_NO_THROW({
        std::unique_ptr<IDevice> second = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
        EXPECT_TRUE(second != nullptr);
        if (second) EXPECT_TRUE(IsExpectedDevice(*second));
    });
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
#endif
}
} // namespace

} // namespace backend
