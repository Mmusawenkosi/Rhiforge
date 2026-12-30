// SPDX-License-Identifier: Apache-2.0
// RHI-V1..V4 (TitanForge_RHI_Standalone_Plan.pdf section 4.1): the VERSION MATRIX golden.
//
// "Golden: create device at each version; Caps report correctly" — the mock half of the CI
// matrix. Every requested version (1.0 - 1.4, plus the default request) is planned against
// every device level (1.0 - 1.4) and both KHR-extension availability variants, and the plan
// (feature chain, extensions, tier, achieved version) is asserted exactly. Pure decisions:
// VkVersionPlan.hpp has no Vulkan calls, so this runs on SDK-less machines and CI alike; the
// REAL half of the matrix is VulkanBackendTests (lavapipe / lab GPUs).

#include <cstdint>

#include <gtest/gtest.h>

#include "RHI/vulkan/VkVersionPlan.hpp"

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

// ---- packed versions --------------------------------------------------------------------------------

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

// ---- the request clamps to the loader and the headers -----------------------------------------------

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

// ---- the version matrix: every request x every device level -----------------------------------------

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
    // off and the tier is the render-pass fallback (RHI-V3) instead of refusing to start.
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
