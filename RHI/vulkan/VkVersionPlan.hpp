// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <vulkan/vulkan.h>

// One Vulkan backend that targets devices from API 1.0 up to 1.4, enabling the highest feature set the physical device
// and the requested API version allow. Feature chains are built dynamically; missing extensions
// degrade gracefully via Caps.
//
// Everything in this header is a PURE function of (requested version, loader version, what the
// physical device reports): no Vulkan calls, no device, no window. That is what makes the
// version matrix testable headless (tests/VulkanTests.cpp runs every requested
// version against every device level, and checks the reported Caps — the mock half of the CI matrix; lavapipe is the real half).

namespace rhi::VK {

    // packed VK-style versions (major << 22 | minor << 12 | patch)
    constexpr uint32_t PackVersion(uint32_t major, uint32_t minor, uint32_t patch = 0) {
        return (major << 22u) | (minor << 12u) | patch;
    }
    constexpr uint32_t VersionMajor(uint32_t v) { return (v >> 22u) & 0x3FFu; }
    constexpr uint32_t VersionMinor(uint32_t v) { return (v >> 12u) & 0x3FFu; }
    constexpr uint32_t VersionPatch(uint32_t v) { return v & 0xFFFu; }

    // The highest API version this BUILD can request (the compiled headers). Grows with the SDK;
    // a build against 1.3 headers keeps working against 1.3 devices only.
#if defined(VK_API_VERSION_1_4)
    constexpr uint32_t kMaxHeaderVersion = VK_API_VERSION_1_4;
#else
    constexpr uint32_t kMaxHeaderVersion = VK_API_VERSION_1_3;
#endif

    // The version requested when the caller does not name one: the highest the headers allow.
    constexpr uint32_t kDefaultRequestedVersion = 0;

    // Clamp a request to what the loader (instance) and the compiled headers can answer. Old
    // (1.0) loaders reject an apiVersion above their own with VK_ERROR_INCOMPATIBLE_DRIVER, so
    // the instance request is min(requested, loader, headers). `requested` 0 = no explicit
    // request: ask for the highest the build can.
    constexpr uint32_t ClampRequestedVersion(uint32_t requested, uint32_t loaderVersion) {
        const uint32_t wanted = requested != 0 ? requested : kMaxHeaderVersion;
        uint32_t clamped = wanted;
        if (loaderVersion != 0 && clamped > loaderVersion) clamped = loaderVersion;
        if (clamped > kMaxHeaderVersion) clamped = kMaxHeaderVersion;
        return clamped;
    }

    // what the physical device reports (queried once, before any decision)
    struct DeviceProbe {
        uint32_t apiVersion = 0;              // VkPhysicalDeviceProperties::apiVersion
        bool hasSamplerAnisotropy = false;
        // core / extension feature bits, flattened: the core 1.1/1.2 structs and their KHR
        // extension counterparts (pre-promotion devices) are queried into the same fields,
        // keeping the KHR spellings in separate khr* flags.
        bool multiview = false;               // Vulkan11Features.multiview
        bool storage16 = false;               // Vulkan11Features.storageInputOutput16
        bool shaderDrawParameters = false;    // Vulkan11Features.shaderDrawParameters
        bool timelineSemaphore = false;       // Vulkan12Features.timelineSemaphore
        bool bindless = false;                // the descriptorIndexing group the global tables need
        bool bufferDeviceAddress = false;     // Vulkan12Features.bufferDeviceAddress
        bool drawIndirectCount = false;       // Vulkan12Features.drawIndirectCount
        bool hostQueryReset = false;          // Vulkan12Features.hostQueryReset
        bool dynamicRendering = false;        // Vulkan13Features.dynamicRendering
        bool synchronization2 = false;        // Vulkan13Features.synchronization2
        bool hostImageCopy = false;           // Vulkan14Features.hostImageCopy (1.4 headers only)
        bool extHostImageCopy = false;        // VK_EXT_host_image_copy on devices below 1.4
        // KHR-extension spellings on devices below the promotion level (the probe queries the
        // KHR feature struct only when the extension exists, else the flag stays false).
        bool khrShaderDrawParameters = false;
        bool khrTimelineSemaphore = false;
        bool khrBindless = false;
        bool khrBufferDeviceAddress = false;
        bool khrDrawIndirectCount = false;
        bool khrHostQueryReset = false;
        bool khrDynamicRendering = false;
        bool khrSynchronization2 = false;
        bool khrDepthStencilResolve = false;  // render-pass-tier depth resolve (VK_KHR_depth_stencil_resolve)
        bool khrFormatFeatureFlags2 = false;  // VK_KHR_format_feature_flags2 (a VK_KHR_dynamic_rendering dependency below core 1.2)
        bool extendedDynamicState = false;    // core 1.3 or VK_EXT_extended_dynamic_state (dynamic stencil reference)
        bool hasSwapchain = false;
        bool requireSwapchain = true;
    };

    inline int ScoreDeviceFeatures(const DeviceProbe& p) noexcept {
        int score = 0;
        score += (p.bindless || p.khrBindless) ? 120 : 0;
        score += (p.drawIndirectCount || p.khrDrawIndirectCount) ? 100 : 0;
        score += (p.shaderDrawParameters || p.khrShaderDrawParameters) ? 80 : 0;
        score += (p.dynamicRendering || p.khrDynamicRendering) ? 40 : 0;
        score += (p.synchronization2 || p.khrSynchronization2) ? 30 : 0;
        score += (p.timelineSemaphore || p.khrTimelineSemaphore) ? 25 : 0;
        score += (p.bufferDeviceAddress || p.khrBufferDeviceAddress) ? 15 : 0;
        score += (p.hasSamplerAnisotropy ? 10 : 0);
        score += (p.hostImageCopy || p.extHostImageCopy) ? 10 : 0;
        score += (p.hostQueryReset || p.khrHostQueryReset) ? 5 : 0;
        score += (p.multiview ? 5 : 0);
        score += (p.storage16 ? 5 : 0);
        score += (p.extendedDynamicState ? 5 : 0);
        score += (p.khrDepthStencilResolve ? 5 : 0);
        score += (p.khrFormatFeatureFlags2 ? 5 : 0);
        return score;
    }

    // the decision
    struct VersionPlan {
        uint32_t effectiveVersion = 0;     // min(requested, device): what Caps.apiVersion reports
        bool meetsRequest = false;         // the device provides at least the requested version

        // Which feature structs ride the vkCreateDevice pNext chain (a driver must never be
        // handed a core-X struct for a version it does not have: 1.0/1.1 drivers may validate
        // them instead of ignoring the unknown sType).
        bool wantCore11 = false;
        bool wantCore12 = false;
        bool wantCore13 = false;
        bool wantCore14 = false;           // also requires 1.4 headers (kMaxHeaderVersion)

        // Device extensions to enable beyond the required set (swapchain / portability).
        bool extDynamicRendering = false;  // VK_KHR_dynamic_rendering (below core 1.3)
        bool extSynchronization2 = false;
        bool extShaderDrawParameters = false;
        bool extTimelineSemaphore = false;
        bool extBindless = false;          // the descriptor-indexing extension set
        bool extBufferDeviceAddress = false;
        bool extDrawIndirectCount = false;
        bool extHostQueryReset = false;
        bool extDepthStencilResolve = false; // render-pass-tier MSAA depth resolve
        bool extFormatFeatureFlags2 = false; // VK_KHR_format_feature_flags2 (the dynamic-rendering dependency)

        // What the backend/Caps get after the chain is granted (the request succeeded):
        bool multiview = false;
        bool storage16 = false;
        bool shaderDrawParameters = false;
        bool timelineSemaphore = false;
        bool bindless = false;
        bool bufferDeviceAddress = false;
        bool drawIndirectCount = false;
        bool hostQueryReset = false;
        bool dynamicRendering = false;
        bool synchronization2 = false;
        bool hostImageCopy = false;
        bool renderPassFallback = false;   // tier Basic: no dynamic rendering anywhere

        // Host image copy below core 1.4 arrives through VK_EXT_host_image_copy (which then
        // needs its extension enabled; the core-1.4 spelling needs no extension).
        bool extHostImageCopy = false;

        bool canUseProfiles = false;       // Khronos roadmap profiles need 1.3+ devices
    };

    // The one decision: given the (clamped) request and what the device offers, which feature
    // chain, which extensions and which tier. Called by every device-creation path and by the
    // caps query so the request logic exists in exactly one place.
    inline VersionPlan PlanVersion(uint32_t requested, const DeviceProbe& p) {
        VersionPlan plan;
        plan.effectiveVersion = requested != 0 && requested < p.apiVersion ? requested : p.apiVersion;
        plan.meetsRequest = requested == 0 || p.apiVersion >= requested;

        const uint32_t effective = plan.effectiveVersion;
        const bool core11 = effective >= PackVersion(1, 1);
        const bool core12 = effective >= PackVersion(1, 2);
        const bool core13 = effective >= PackVersion(1, 3);
        const bool core14 = effective >= PackVersion(1, 4);

        plan.wantCore11 = core11;
        plan.wantCore12 = core12;
        plan.wantCore13 = core13;
        plan.wantCore14 = core14 && kMaxHeaderVersion >= PackVersion(1, 4);

        // Core-struct features are only asked for at/above their promotion; below it the same
        // capability arrives through its KHR extension spelling (when the device has it).
        plan.multiview = core11 && p.multiview;
        plan.storage16 = core11 && p.storage16;
        plan.shaderDrawParameters = core11 && p.shaderDrawParameters;
        if (!plan.shaderDrawParameters) plan.shaderDrawParameters = p.khrShaderDrawParameters;
        plan.timelineSemaphore = core12 && p.timelineSemaphore;
        if (!plan.timelineSemaphore) plan.timelineSemaphore = p.khrTimelineSemaphore;
        plan.bindless = core12 && p.bindless;
        if (!plan.bindless) plan.bindless = p.khrBindless;
        plan.bufferDeviceAddress = core12 && p.bufferDeviceAddress;
        if (!plan.bufferDeviceAddress) plan.bufferDeviceAddress = p.khrBufferDeviceAddress;
        plan.drawIndirectCount = core12 && p.drawIndirectCount;
        if (!plan.drawIndirectCount) plan.drawIndirectCount = p.khrDrawIndirectCount;
        plan.hostQueryReset = core12 && p.hostQueryReset;
        if (!plan.hostQueryReset) plan.hostQueryReset = p.khrHostQueryReset;
        plan.dynamicRendering = core13 && p.dynamicRendering;
        plan.synchronization2 = core13 && p.synchronization2;
        plan.hostImageCopy = plan.wantCore14 && p.hostImageCopy;
        plan.extHostImageCopy = !plan.wantCore14 && p.extHostImageCopy;
        if (!plan.hostImageCopy && plan.extHostImageCopy) plan.hostImageCopy = true;

        // Extensions for the pre-promotion spellings (only when the core struct will NOT ride
        // the chain, or there is no core struct at all).
        plan.extShaderDrawParameters = !core11 && plan.shaderDrawParameters;
        plan.extTimelineSemaphore = !core12 && plan.timelineSemaphore;
        plan.extBindless = !core12 && plan.bindless;
        plan.extBufferDeviceAddress = !core12 && plan.bufferDeviceAddress;
        plan.extDrawIndirectCount = !core12 && plan.drawIndirectCount;
        plan.extHostQueryReset = !core12 && plan.hostQueryReset;
        // extDepthStencilResolve / extFormatFeatureFlags2 are set below, with the
        // dynamic-rendering dependency handling.

        // Dynamic rendering / sync2: core 1.3, else the KHR extensions.
        if (!plan.dynamicRendering || !plan.synchronization2) {
            plan.extDynamicRendering = !plan.dynamicRendering && p.khrDynamicRendering;
            plan.extSynchronization2 = !plan.synchronization2 && p.khrSynchronization2;
            if (plan.extDynamicRendering) plan.dynamicRendering = true;
            if (plan.extSynchronization2) plan.synchronization2 = true;
        }
        // VUID-vkCreateDevice-ppEnabledExtensionNames-01387: below core 1.2, VK_KHR_dynamic_rendering
        // requires VK_KHR_depth_stencil_resolve AND VK_KHR_format_feature_flags2 in the same enabled
        // list (both are core 1.2, which is exactly why the core-1.3 spelling needs neither). A driver
        // that offers KHR dynamic rendering always offers its dependencies, but the enable list must
        // name them explicitly — validation rejects a bare dynamic-rendering enable (the Intel
        // HD-620 run hit exactly this on its Legacy tier).
        plan.extDepthStencilResolve = !core12 && (p.khrDepthStencilResolve || p.khrDynamicRendering);
        plan.extFormatFeatureFlags2 = !core12 && (p.khrFormatFeatureFlags2 || p.khrDynamicRendering);
        plan.renderPassFallback = !plan.dynamicRendering;

        plan.canUseProfiles = core13;
        return plan;
    }

    // Human-readable version for logs and the GPU report ("1.3.0").
    inline char* FormatVersionInto(uint32_t v, char (&buf)[16]) {
        // snprintf-free: the three parts fit 3+1+3+1+3+1 = 12 chars at most.
        char* out = buf;
        auto put = [&](uint32_t n) {
            char digits[4];
            int i = 0;
            do { digits[i++] = char('0' + (n % 10)); n /= 10; } while (n > 0);
            while (i > 0) *out++ = digits[--i];
        };
        put(VersionMajor(v)); *out++ = '.';
        put(VersionMinor(v)); *out++ = '.';
        put(VersionPatch(v));
        *out = '\0';
        return buf;
    }
}
