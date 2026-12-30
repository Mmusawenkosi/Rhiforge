// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vulkan/vulkan_raii.hpp>

// windows.h (pulled in on Windows by VK_USE_PLATFORM_WIN32_KHR for the direct-surface road,
// RHI-V4) defines the min / max macros, which break std::min / std::max calls in this header's
// consumers. Define NOMINMAX before the Vulkan include chain reaches windows.h (a harmless
// no-op when the build already defined it).
#if defined(VK_USE_PLATFORM_WIN32_KHR) && !defined(NOMINMAX)
#define NOMINMAX
#endif

// Xlib's platform headers (pulled in by VK_USE_PLATFORM_XLIB_KHR for the direct-surface road,
// RHI-V4) define colliding macros: "#define Bool int" breaks vk::Bool32, "#define None 0L" and
// "#define Status int" break the RHI's own enum spellings elsewhere. The RHI never reads the
// Xlib macro spellings (it passes the Display / Window handles through void*), so drop them
// right after the Vulkan include block; every backend header below is then macro-clean.
#if defined(VK_USE_PLATFORM_XLIB_KHR)
#undef Bool
#undef None
#undef Status
#endif

// Optional: Vulkan Profiles (header ships with the Vulkan SDK next to vulkan.hpp).
#if defined(RHI_USE_VULKAN_PROFILES)
#  include <vulkan/vulkan_profiles.hpp>
#endif

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "RHI/vulkan/VmaUsage.hpp"
#include "RHI/vulkan/VkVersionPlan.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::VK {

    // Which capability tier the device was created with.
    //
    // Modern   = official Khronos roadmap profile (preferred)
    // Standard = core Vulkan 1.3 features (dynamicRendering + synchronization2)
    // Legacy   = VK_KHR_dynamic_rendering + VK_KHR_synchronization2 extensions
    //            (for drivers that have the extensions but not full 1.3 promotion)
    // Basic    = render-pass fallback (RHI-V3): traditional VkRenderPass + 1.0 barriers. Reachable
    //            from any API level whose device lacks dynamic rendering in every spelling.
    enum class ProfileTier : uint8_t {
        None,
        Modern,     // roadmap profile
        Standard,   // core Vulkan 1.3 dynamic rendering + sync2
        Legacy,     // VK_KHR_dynamic_rendering + VK_KHR_synchronization2
        Basic       // render-pass fallback – traditional render passes + legacy barriers
    };

    inline const char* ToString(ProfileTier t) {
        switch (t) {
            case ProfileTier::Modern:   return "Modern (roadmap profile)";
            case ProfileTier::Standard: return "Standard (core Vulkan 1.3)";
            case ProfileTier::Legacy:   return "Legacy (KHR dynamic rendering + sync2)";
            case ProfileTier::Basic:    return "Basic (traditional render passes)";
            default:                    return "None";
        }
    }

// Production-Readiness plan Phase 0 ("validation as errors"): the debug messenger counts
// validation ERROR messages. Tests and CI call TakeVulkanValidationErrorCount() after exercising
// the backend and fail on a non-zero count, so a validation regression is a red job, not a
// quiet log line. Warnings keep logging (reported and trended, not failing).
uint32_t TakeVulkanValidationErrorCount();

    // Owns instance / surface / device / queue / command pool, plus the small
    // helpers (buffers, images, one-shot command buffers) every GPU resource needs.
    // `window` may be null: the context then creates a SURFACELESS device (no swapchain, no
    // present queue) for tests and CI — real GPU work without a window system.
    // `requestedApiVersion` (RHI-V1): the explicit Vulkan API request, packed VK-style
    // (VkVersionPlan::PackVersion); 0 = the highest the headers and the loader agree on. The
    // context clamps it to the loader, prefers physical devices that satisfy it and builds the
    // device's feature chain at the achieved level (see GetVersionPlan()).
    class VulkanContext {
    public:
        VulkanContext(bool enableValidations, NativeWindow* window, uint32_t requestedApiVersion = 0);
        ~VulkanContext();

        VulkanContext(const VulkanContext&) = delete;
        VulkanContext& operator=(const VulkanContext&) = delete;

        void WaitIdle() const { m_device.waitIdle(); }

        // Surface lifetime is separate from the device so a platform whose native
        // window disappears (Android background) can drop and recreate only it.
        // Callers must destroy every swapchain created from the surface first.
        void DestroySurface();
        void RecreateSurface();

        // VMA (Vulkan Memory Allocator): every buffer / image allocation goes through one
        // allocator per device. Allocations are sub-allocated out of larger memory blocks,
        // staging buffers come back persistently mapped, and vmaDestroyBuffer / vmaDestroyImage
        // free the Vulkan object and its memory together (no raii + DeviceMemory pairing).
        [[nodiscard]] VmaAllocator GetVmaAllocator() const { return m_allocator; }

        vk::raii::ImageView CreateImageView(vk::Image image, vk::Format format, vk::ImageAspectFlags aspect, uint32_t mipLevels,
                                            vk::ImageViewType viewType = vk::ImageViewType::e2D, uint32_t layerCount = 1) const;

        // Blocking one-shot command submission (uploads at load time only).
        vk::raii::CommandBuffer BeginSingleTimeCommands() const;
        void EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer) const;
        void CopyBuffer(vk::Buffer src, vk::Buffer dst, vk::DeviceSize size) const;

        [[nodiscard]] NativeWindow* GetWindow() const { return m_window; }
        [[nodiscard]] const vk::raii::Instance& GetInstance() const { return m_instance; }
        [[nodiscard]] const vk::raii::SurfaceKHR& GetSurface() const { return m_surface; }
        [[nodiscard]] const vk::raii::Device& GetDevice() const { return m_device; }
        [[nodiscard]] const vk::raii::PhysicalDevice& GetPhysicalDevice() const { return m_physicalDevice; }
        [[nodiscard]] const vk::raii::Queue& GetGraphicsQueue() const { return m_graphicsQueue; }
        // M0 MT recording: pools are externally synchronized in Vulkan, so every recording thread
        // gets its OWN pool (created on first use under a mutex; the creating thread keeps the
        // eagerly-built one). The contract: a list is recorded on one thread, submitted on the
        // render thread after that thread's recording is done — so freeing its buffers back into
        // its pool from the render thread is safe.
        [[nodiscard]] const vk::raii::CommandPool& GetCommandPool();
        [[nodiscard]] const vk::raii::CommandPool& GetCreatorPool() const { return m_commandPool; }
        vk::SampleCountFlagBits GetSampleCount() const { return m_msaaSamples; }
        uint32_t GetGraphicsQueueIndex() const { return m_graphicsQueueIndex; }
        // R1 async compute: a family with COMPUTE and without GRAPHICS (a dedicated async-
        // compute queue). ~0u = the device has none and SubmitToQueue serializes instead.
        [[nodiscard]] bool HasComputeQueue() const { return m_computeQueueIndex != ~0u; }
        [[nodiscard]] uint32_t GetComputeQueueIndex() const { return m_computeQueueIndex; }
        [[nodiscard]] const vk::raii::Queue& GetComputeQueue() const { return m_computeQueue; }
        [[nodiscard]] const vk::raii::CommandPool& GetComputePool() { return m_computePool; }
        std::array<vk::DeviceQueueCreateInfo, 3> BuildQueueCreateInfosVk(); // graphics + compute + transfer (Phase 0)
        uint32_t ComputeQueueCount() const;

        // ---- Phase 0: the dedicated transfer queue ------------------------------------------------
        // A family with TRANSFER and neither GRAPHICS nor COMPUTE (the pure-DMA family desktop
        // GPUs expose). ~0u = none exists: uploads share the graphics queue (the common case on
        // mobile). When it exists, device uploads go to it and the ownership-transfer barriers
        // bridge the queue-family boundary (VulkanDevice::SubmitTransfer).
        [[nodiscard]] bool HasTransferQueue() const { return m_transferQueueIndex != ~0u; }
        [[nodiscard]] uint32_t GetTransferQueueIndex() const { return m_transferQueueIndex; }
        [[nodiscard]] const vk::raii::Queue& GetTransferQueue() const { return m_transferQueue; }
        [[nodiscard]] const vk::raii::CommandPool& GetTransferPool() const { return m_transferPool; }

        // ---- Phase 0: timeline semaphore ------------------------------------------------------------
        // ONE timeline semaphore shared by every queue ("Add timeline semaphores and expose fence
        // and semaphore handles in the RHI, so cross-queue sync is explicit"). The host advances
        // the timeline every frame (ReleaseTimeline); frame submits signal the current value, and
        // cross-queue work waits on specific past values instead of an ever-growing binary chain.
        // The payload is readable through GetNativeSyncHandles so external integrations can join it.
        [[nodiscard]] const vk::raii::Semaphore& GetTimelineSemaphore() const { return m_timelineSemaphore; }
        // True only when the feature was granted AND the semaphore object actually exists —
        // the Windows validation report ("pSignalSemaphoreInfos[1].semaphore is
        // VK_NULL_HANDLE") came from the flag being set while the object was not created
        // (CreateTimelineSemaphore ran before the flag assignment on the Standard path).
        [[nodiscard]] bool HasTimelineSemaphore() const {
            return m_hasTimelineSemaphore && static_cast<VkSemaphore>(*m_timelineSemaphore) != VK_NULL_HANDLE;
        }
        // Phase 2 / 3: what the FillCaps reader and the swapchain's HDR pick need to know.
        [[nodiscard]] bool HasBindless() const { return m_hasBindless; }
        [[nodiscard]] bool HasDrawIndirectCount() const { return m_hasDrawIndirectCount; }
        [[nodiscard]] bool HasHostQueryReset() const { return m_hasHostQueryReset; }
        [[nodiscard]] bool HasPipelineStatistics() const { return m_hasPipelineStatistics; }
        [[nodiscard]] bool HasMemoryBudget() const { return m_hasMemoryBudget; }
        [[nodiscard]] bool HasColorspaceExtension() const { return m_hasColorspaceExt; }
        [[nodiscard]] uint64_t TimelineValue() const { return m_timelineValue; }
        // Advances the timeline value; the frame's submits signal it. Called once per BeginFrame.
        uint64_t ReleaseTimeline() { return ++m_timelineValue; }
        // Host-side wait for the timeline to reach `value` (teardown / WaitIdle without waitIdle).
        void WaitTimeline(uint64_t value) const;

        // What was actually switched on at creation time (used by the GPU report).
        [[nodiscard]] bool HasSurface() const { return *m_surface != vk::SurfaceKHR{}; }
        [[nodiscard]] bool ValidationEnabled() const { return m_enable_validations; }
        [[nodiscard]] const std::vector<std::string>& GetEnabledInstanceExtensions() const { return m_enabledInstanceExtensions; }
        [[nodiscard]] const std::vector<std::string>& GetEnabledDeviceExtensions() const { return m_enabledDeviceExtensions; }
        [[nodiscard]] const std::vector<std::string>& GetEnabledFeatures() const { return m_enabledFeatures; }

        // Profile / capability tier that was selected for this device.
        [[nodiscard]] ProfileTier GetProfileTier() const { return m_profileTier; }
        [[nodiscard]] const std::string& GetProfileName() const { return m_profileName; }

        // True when we are on the KHR-extension path instead of core 1.3.
        [[nodiscard]] bool UsingLegacyExtensions() const { return m_profileTier == ProfileTier::Legacy; }

        // True when dynamic rendering is available (core 1.3 or KHR extension path).
        // When false the renderer must use a traditional VkRenderPass.
        [[nodiscard]] bool HasDynamicRendering() const {
            return m_profileTier == ProfileTier::Modern
                || m_profileTier == ProfileTier::Standard
                || m_profileTier == ProfileTier::Legacy;
        }
        // True when Synchronization2 is available (core or KHR). False on the Basic tier, where
        // the same tracked state emits legacy 1.0 barriers instead.
        [[nodiscard]] bool HasSynchronization2() const { return m_hasSynchronization2; }

        // ---- RHI-V1..V4: the version matrix ---------------------------------------------------
        [[nodiscard]] uint32_t RequestedApiVersion() const { return m_requestedApiVersion; }
        // The version actually in effect: min(requested, device) — Caps::apiVersion reports this.
        [[nodiscard]] uint32_t DeviceApiVersion() const { return m_versionPlan.effectiveVersion; }
        [[nodiscard]] const VersionPlan& GetVersionPlan() const { return m_versionPlan; }
        [[nodiscard]] bool HasMultiview() const { return m_hasMultiview; }
        [[nodiscard]] bool HasStorage16() const { return m_hasStorage16; }
        // RHI-V2: buffer device address (core 1.2, VK_KHR_buffer_device_address below it).
        [[nodiscard]] bool HasBufferDeviceAddress() const { return m_hasBufferDeviceAddress; }
        // RHI-V4: host image copy (1.4 core / VK_EXT_host_image_copy). Probed + enabled when present.
        [[nodiscard]] bool HasHostImageCopy() const { return m_hasHostImageCopy; }
        // Render-pass-tier MSAA depth resolve (VK_KHR_depth_stencil_resolve below core 1.2).
        [[nodiscard]] bool HasDepthStencilResolve() const { return m_hasDepthStencilResolve; }
        // RHI-V3: extended dynamic state (dynamic stencil reference; core 1.3 or the EXT spelling).
        [[nodiscard]] bool HasExtendedDynamicState() const { return m_hasExtendedDynamicState; }

        // shaderDrawParameters was enabled at device creation (what indirect args' firstInstance needs).
        [[nodiscard]] bool HasShaderDrawParameters() const { return m_hasShaderDrawParameters; }

        private:
        void CreateInstance();
        void SetupDebugMessenger();
        void CreateSurface();
        // RHI-V4: direct vkCreateWin32/Xlib/Wayland/Android/MetalSurfaceKHR from NativeWindow's
        // handles (guarded per platform by the VK_USE_PLATFORM_* defines from CMake). Returns
        // VK_NULL_HANDLE when no platform path matches: the callback stays the escape hatch.
        VkSurfaceKHR TryCreateSurfaceFromNativeHandles();
        void PickPhysicalDevice();
        void CreateLogicalDevice();
        void CreateVmaAllocator();
        void CreateCommandPool();

        std::vector<const char*> GetRequiredInstanceExtensions() const;
        uint32_t FindGraphicsPresentQueue(const vk::raii::PhysicalDevice& device) const; // ~0u if none
        // Phase 0: pure-DMA transfer family (TRANSFER only). ~0u if the device has none.
        static uint32_t FindTransferOnlyQueue(const vk::PhysicalDevice& physicalDevice);
        // Phase 0: the timeline semaphore (feature: timelineSemaphore, core 1.2). No-op when the
        // device creation path could not enable the feature; the frame path then keeps fences.
        // `granted` is passed explicitly from the caps query at each creation path — the flag
        // member is assigned AFTER device creation, so it can never gate the creation itself.
        void CreateTimelineSemaphore(bool granted);

        // RHI-V1..V4: what the physical device offers, queried once (features flattened onto the
        // core/KHR spellings; see VkVersionPlan::DeviceProbe). Single source of truth for
        // suitability AND creation.
        DeviceProbe QueryDeviceProbe(const vk::raii::PhysicalDevice& physicalDevice) const;
        bool IsDeviceSuitable(const vk::raii::PhysicalDevice& physicalDevice) const;

        // RHI-V1: the version-driven creation path. Profile devices first (Modern tier), then
        // this: ONE chain covering 1.0 -> 1.4, with the render-pass tier (Basic) as the fallback
        // when dynamic rendering is not available in any spelling.
        bool TryCreateDeviceWithProfiles();
        bool TryCreateDeviceVersioned();
        bool TryCreateDeviceBasic();

        // Two overloads, one per Vulkan-Hpp generation — function pointer assignment needs an
        // EXACT signature match, and the pfnUserCallback PFN shape differs across them:
        // - plain Vulkan-Hpp (3.x and earlier) keeps the member as the raw C PFN, so every
        //   parameter is the raw C type;
        // - Vulkan-Hpp 4.x (Vulkan SDK 1.4.36x) declares it as PFN_DebugUtilsMessengerCallbackEXT,
        //   one of the "function pointer types from the vk-namespace": the severity enum and the
        //   message-type flags are the vk:: wrappers, the callback data stays the raw C struct.
        // The assignment in SetupDebugMessenger picks whichever exactly matches the headers in
        // use; exactly one is ever viable (parameter conversion is not allowed in function
        // pointer initialization), so resolution cannot be ambiguous. No cast is involved — a
        // reinterpret_cast would fire -Wcast-function-type-mismatch / -Wcast-function-type.
        static VKAPI_ATTR vk::Bool32 VKAPI_CALL DebugCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT severity, vk::DebugUtilsMessageTypeFlagsEXT type, const vk::DebugUtilsMessengerCallbackDataEXT* pCallData, void* pUserData);
        static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT* pCallData, void* pUserData);

        NativeWindow* m_window = nullptr;          // null = surfaceless / headless (tests, CI)
        bool m_hasSurface = false;
        bool m_enable_validations = false;

        // ---- RHI-V1..V4: the version request and its outcome -------------------------------------
        uint32_t m_requestedApiVersion = 0;   // the caller's request (0 = highest available), clamped to the loader at CreateInstance
        uint32_t m_loaderVersion = 0;         // vkEnumerateInstanceVersion: the loader's ceiling
        VersionPlan m_versionPlan;            // the decision the device was created with

        // Destruction runs bottom-to-top: queue/pool/device first, instance last.
        vk::raii::Context m_context;
        vk::raii::Instance m_instance = nullptr;
        vk::raii::DebugUtilsMessengerEXT m_debugMessenger = nullptr;
        vk::raii::SurfaceKHR m_surface = nullptr;
        vk::raii::PhysicalDevice m_physicalDevice = nullptr;
        vk::raii::Device m_device = nullptr;
        vk::raii::CommandPool m_commandPool = nullptr;
        // M0 MT recording: one pool per recording thread besides the creator's (see GetCommandPool).
        std::thread::id m_creatorThread; // set when the eager pool is built
        std::mutex m_poolMutex;
        std::unordered_map<std::thread::id, std::unique_ptr<vk::raii::CommandPool>> m_threadPools;
        vk::raii::Queue m_graphicsQueue = nullptr;
        // Declared AFTER the device it allocates from: members are destroyed in reverse order,
        // so the allocator (raw handle, freed by ~VulkanContext) goes before m_device.
        VmaAllocator m_allocator = VK_NULL_HANDLE;
        vk::SampleCountFlagBits m_msaaSamples = vk::SampleCountFlagBits::e1;

        uint32_t m_graphicsQueueIndex = ~0u;
        uint32_t m_computeQueueIndex = ~0u;
        vk::raii::Queue m_computeQueue = nullptr;
        vk::raii::CommandPool m_computePool = nullptr;
        // Phase 0: the dedicated transfer family + its pool, and the shared timeline semaphore.
        uint32_t m_transferQueueIndex = ~0u;
        vk::raii::Queue m_transferQueue = nullptr;
        vk::raii::CommandPool m_transferPool = nullptr;
        vk::raii::Semaphore m_timelineSemaphore = nullptr; // created in CreateLogicalDevice
        uint64_t m_timelineValue = 0;                       // the last value handed out (current frame's)
        std::array<float, 3> m_queuePriorities{1.0f, 1.0f, 1.0f}; // graphics, compute, transfer
        bool m_portabilitySubset = false; // MoltenVK & friends require enabling this device extension
        bool m_hasShaderDrawParameters = false;
        bool m_hasTimelineSemaphore = false; // timelineSemaphore core 1.2 feature was enabled
        // Phase 2 / 3 capability flags (filled at device creation; the FillCaps readers).
        bool m_hasBindless = false;
        bool m_hasDrawIndirectCount = false;
        bool m_hasHostQueryReset = false;
        bool m_hasPipelineStatistics = false; // pipelineStatisticsQuery enabled on the device
        bool m_hasMemoryBudget = false;  // VK_EXT_memory_budget on the device
        bool m_hasColorspaceExt = false; // VK_EXT_swapchain_colorspace on the instance (HDR10 output)
        // RHI-V1..V4: the granted feature flags (from the VersionPlan the device was built with).
        bool m_hasSynchronization2 = false;
        bool m_hasMultiview = false;
        bool m_hasStorage16 = false;
        bool m_hasBufferDeviceAddress = false;
        bool m_hasHostImageCopy = false;
        bool m_hasDepthStencilResolve = false;
        bool m_hasExtendedDynamicState = false;

        std::vector<std::string> m_enabledInstanceExtensions;
        std::vector<std::string> m_enabledDeviceExtensions;
        std::vector<std::string> m_enabledFeatures;

        ProfileTier m_profileTier = ProfileTier::None;
        std::string m_profileName = "none";

        const std::vector<const char*> m_validationLayers = {"VK_LAYER_KHRONOS_validation"};
        // Always required. Dynamic-rendering / sync2 are added conditionally. VK_KHR_swapchain is
        // requested only when the context owns a surface (a headless device never presents).
        std::vector<const char*> m_requiredDeviceExtensions;
    };

} // namespace rhi::VK
