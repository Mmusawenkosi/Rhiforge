// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/Env.hpp"
#include "VulkanContext.hpp"

#include <algorithm>
#include <string>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "RHI/Log.hpp"

namespace rhi::VK {
    // Forward declaration - the device-creation paths consult the dedicated compute
    // family before the helper's definition appears near the pool code.
    uint32_t FindComputeOnlyQueue(const vk::PhysicalDevice& physicalDevice);

    namespace {
        bool HasExtension(const std::vector<vk::ExtensionProperties>& props, const char* name) {
            return std::ranges::any_of(props, [name](const auto& p) { return std::strcmp(p.extensionName, name) == 0; });
        }

        // Counts validation ERROR messages (DebugCallback). "Validation as errors": tests and the
        // CI job read this after exercising the backend and fail on non-zero.
        std::atomic<uint32_t> g_validationErrors{0};

        // Shared body of the two DebugCallback overloads (their parameter shapes differ across
        // Vulkan-Hpp generations, see VulkanContext.hpp). Each overload converts its own shape and
        // hands the message text over; the helper only counts and logs.
        vk::Bool32 LogValidationMessage(vk::DebugUtilsMessageSeverityFlagBitsEXT severity, vk::DebugUtilsMessageTypeFlagsEXT type, const char* message) {
            if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eError)
                g_validationErrors.fetch_add(1, std::memory_order_relaxed); // counted every time
            // ONE log line per UNIQUE message: the layers report the same problem for every
            // draw/pass it appears in (a broken pipeline spammed the same VUID ten times per
            // frame on the user's run), which drowned everything else. Repeats are counted and
            // summarized once per distinct message the first time it repeats.
            static std::mutex s_mutex;
            static std::unordered_map<std::size_t, uint32_t> s_seen;
            const std::size_t hash = std::hash<std::string_view>{}(message ? std::string_view(message) : std::string_view{});
            uint32_t repeat = 0;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                repeat = s_seen[hash]++;
            }
            const bool error = severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
            if (repeat == 0) {
                if (error)
                    RHI_LOG_ERROR("Validation [{}]: {}", vk::to_string(type), message);
                else if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning)
                    RHI_LOG_WARN("Validation [{}]: {}", vk::to_string(type), message);
            } else if (repeat == 1) {
                // one heads-up line instead of the same message ten times over
                if (error)
                    RHI_LOG_ERROR("Validation [{}]: the same message repeats on later draws/calls - logged once, "
                                     "each occurrence still counts", vk::to_string(type));
                else if (severity == vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning)
                    RHI_LOG_WARN("Validation [{}]: the same message repeats on later draws/calls - logged once, "
                                    "each occurrence still counts", vk::to_string(type));
            }
            return vk::False;
        }

        template <typename Handle>
        Handle FromU64(uint64_t handle) {
            if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Handle>(static_cast<uintptr_t>(handle));
            else return static_cast<Handle>(handle);
        }

#if defined(RHI_USE_VULKAN_PROFILES)
        const VpProfileProperties kPreferredProfiles[] = {
#if defined(VP_KHR_ROADMAP_2024_NAME)
            { VP_KHR_ROADMAP_2024_NAME, VP_KHR_ROADMAP_2024_SPEC_VERSION },
#endif
            { VP_KHR_ROADMAP_2022_NAME, VP_KHR_ROADMAP_2022_SPEC_VERSION },
#if defined(VP_ANDROID_BASELINE_2022_NAME)
            { VP_ANDROID_BASELINE_2022_NAME, VP_ANDROID_BASELINE_2022_SPEC_VERSION },
#endif
        };
#endif
    }

    VulkanContext::VulkanContext(bool enableValidations, NativeWindow* window, uint32_t requestedApiVersion)
        : m_window(window), m_enable_validations(enableValidations), m_requestedApiVersion(requestedApiVersion) {
        m_hasSurface = m_window != nullptr;
        // A surfaceless (headless) device never presents, so it does not need VK_KHR_swapchain;
        // requesting it anyway would reject minimal headless loaders and software devices.
        if (m_hasSurface) m_requiredDeviceExtensions.push_back(vk::KHRSwapchainExtensionName);

        CreateInstance();
        SetupDebugMessenger();
        if (m_hasSurface) CreateSurface();
        PickPhysicalDevice();
        CreateLogicalDevice();
        CreateVmaAllocator();
        CreateCommandPool();
    }

    VulkanContext::~VulkanContext() {
        // The allocator must be destroyed before the device it allocates from: the dtor body
        // runs before member destruction, so this ordering is guaranteed.
        if (m_allocator != VK_NULL_HANDLE) vmaDestroyAllocator(m_allocator);
    }

    void VulkanContext::CreateInstance() {
        // The explicit API-version request, clamped to what the loader and the compiled
        // headers can answer (a 1.0 loader rejects an apiVersion above its own; a newer loader
        // ignores one above its own anyway). The request is honoured at device level afterwards.
        m_loaderVersion = VK_API_VERSION_1_0;
        if (const auto enumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"))) {
            enumerateInstanceVersion(&m_loaderVersion);
        }
        m_requestedApiVersion = ClampRequestedVersion(m_requestedApiVersion, m_loaderVersion);

        vk::ApplicationInfo appInfo{};
        appInfo.pApplicationName = "TitanForge";
        appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.pEngineName = "Titan";
        appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        // Request the (clamped) version so core features are available when the driver supports
        // them. Devices that only have the KHR extensions still work (they report a lower
        // effective version but the extensions are enabled at device creation).
        appInfo.apiVersion = m_requestedApiVersion;

        std::vector<const char*> requiredLayers;
        if (m_enable_validations) {
            auto layerProperties = m_context.enumerateInstanceLayerProperties();
            for (const char* layer : m_validationLayers) {
                const bool found = std::ranges::any_of(layerProperties, [layer](const auto& lp) {
                    return std::strcmp(lp.layerName, layer) == 0;
                });
                if (found) requiredLayers.push_back(layer);
                else RHI_LOG_WARN("Validation layer '{}' not available - continuing without it", layer);
            }
            if (requiredLayers.empty()) m_enable_validations = false;
        }

        auto requiredExtensions = GetRequiredInstanceExtensions();
        auto extensionProperties = m_context.enumerateInstanceExtensionProperties();

        for (const char* ext : requiredExtensions) {
            if (!HasExtension(extensionProperties, ext)) {
                throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, std::string("Required Vulkan instance extension not supported: ") + ext);
            }
        }

        if (HasExtension(extensionProperties, vk::KHRPortabilityEnumerationExtensionName)) {
            requiredExtensions.push_back(vk::KHRPortabilityEnumerationExtensionName);
        }

        // HDR10 output (SwapchainDesc::colorSpace = Hdr10) needs the colorspace
        // extension on the instance so the swapchain may pick an HDR10_2084 surface format.
        // Optional: absent -> caps.hdr10Output stays false and the swapchain falls back to Srgb.
        if (HasExtension(extensionProperties, "VK_EXT_swapchain_colorspace")) {
            requiredExtensions.push_back("VK_EXT_swapchain_colorspace");
            m_hasColorspaceExt = true;
        }

        // Below 1.1 this is an extension, and device extensions such as VK_KHR_multiview require it.
        if (m_requestedApiVersion < VK_API_VERSION_1_1
            && HasExtension(extensionProperties, "VK_KHR_get_physical_device_properties2")) {
            requiredExtensions.push_back("VK_KHR_get_physical_device_properties2");
        }

        // VUID-vkCreateInstance-ppEnabledExtensionNames-01387: the surface-dependent instance
        // extensions (every platform surface spelling + VK_EXT_swapchain_colorspace) all have
        // VK_KHR_surface as their spec requirement. Headless runs (no window) and the direct
        // surface road add the platform extension themselves, so the base list may lack
        // VK_KHR_surface — validation would reject the list the moment the first dependent
        // extension rides along. Add it here, once, when anything surface-ish is enabled.
        const auto hasExt = [&requiredExtensions](const char* name) {
            return std::find(requiredExtensions.begin(), requiredExtensions.end(), name) != requiredExtensions.end();
        };
        static const char* const kSurfaceDependents[] = {
            "VK_KHR_win32_surface", "VK_KHR_xlib_surface", "VK_KHR_xcb_surface", "VK_KHR_wayland_surface",
            "VK_KHR_android_surface", "VK_EXT_metal_surface", "VK_EXT_swapchain_colorspace",
        };
        bool needsSurface = false;
        for (const char* dependent : kSurfaceDependents) {
            if (hasExt(dependent)) { needsSurface = true; break; }
        }
        if (needsSurface && HasExtension(extensionProperties, vk::KHRSurfaceExtensionName) && !hasExt(vk::KHRSurfaceExtensionName)) {
            requiredExtensions.push_back(vk::KHRSurfaceExtensionName);
        }

        // Synchronization validation:
        // opt-in through TITAN_VK_SYNC_VALIDATION=1 so the CI job turns it on without changing
        // every other run. Skipped with a warning when the loader lacks VK_EXT_validation_features.
        vk::ValidationFeaturesEXT validationFeatures{};
        bool chainValidationFeatures = false;
        static const std::array<vk::ValidationFeatureEnableEXT, 1> kValidationEnables = {
            vk::ValidationFeatureEnableEXT::eSynchronizationValidation};
        if (m_enable_validations && rhi::detail::EnvValue("TITAN_VK_SYNC_VALIDATION").has_value()) {
            // VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME (the raw macro, not the vk:: constant,
            // which newer Vulkan-Hpp headers mark deprecated in favour of VK_EXT_layer_settings).
            // The validation LAYER provides this extension, so the loader's own list does not show it.
            bool available = HasExtension(extensionProperties, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
            for (const char* layer : requiredLayers) {
                const std::string layerName = layer;
                available = available || HasExtension(m_context.enumerateInstanceExtensionProperties(layerName),
                                                      VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
            }
            if (available) {
                requiredExtensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
                validationFeatures.enabledValidationFeatureCount =
                    static_cast<uint32_t>(kValidationEnables.size());
                validationFeatures.pEnabledValidationFeatures = kValidationEnables.data();
                chainValidationFeatures = true;
                RHI_LOG_INFO("Vulkan: synchronization validation enabled"); // the lavapipe run checks for this line
            } else {
                RHI_LOG_WARN("TITAN_VK_SYNC_VALIDATION is set but VK_EXT_validation_features is not available (is the validation layer installed?)");
            }
        }

        vk::InstanceCreateInfo createInfo{};
        createInfo.pApplicationInfo = &appInfo;
        createInfo.enabledLayerCount = static_cast<uint32_t>(requiredLayers.size());
        createInfo.ppEnabledLayerNames = requiredLayers.data();
        createInfo.enabledExtensionCount = static_cast<uint32_t>(requiredExtensions.size());
        createInfo.ppEnabledExtensionNames = requiredExtensions.data();
        if (chainValidationFeatures) createInfo.pNext = &validationFeatures;

        if (HasExtension(extensionProperties, vk::KHRPortabilityEnumerationExtensionName)) {
            createInfo.flags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
        }

        try {
            m_instance = vk::raii::Instance(m_context, createInfo);
        } catch (const vk::SystemError& e) {
            // A loader with no driver at all (zero ICDs) fails vkCreateInstance with
            // VK_ERROR_INCOMPATIBLE_DRIVER: surface it as the factory's contract type
            // (rhi::Error with a code the caller can act on), never as a raw vk exception.
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, std::string("Vulkan instance creation failed: ") + e.what());
        }
        m_enabledInstanceExtensions.assign(requiredExtensions.begin(), requiredExtensions.end());
    }

    void VulkanContext::SetupDebugMessenger() {
        if (!m_enable_validations) return;

        const vk::DebugUtilsMessageSeverityFlagsEXT severityFlags =
            vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
            vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;

        const vk::DebugUtilsMessageTypeFlagsEXT messageTypeFlags =
            vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
            vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
            vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;

        // Field assignment instead of the parameterised constructor: Vulkan SDK 1.4.36x (Vulkan-Hpp
        // 4.x) marks that constructor deprecated in favour of one taking the vk-namespace function
        // pointer types; plain field assignment compiles warning-free on every header version.
        // Overload resolution picks the DebugCallback shape that exactly matches the PFN type the
        // headers in use declare for pfnUserCallback (see the header comment).
        vk::DebugUtilsMessengerCreateInfoEXT debugUtilsMessengerCreateInfo{};
        debugUtilsMessengerCreateInfo.messageSeverity = severityFlags;
        debugUtilsMessengerCreateInfo.messageType = messageTypeFlags;
        debugUtilsMessengerCreateInfo.pfnUserCallback = &DebugCallback;
        debugUtilsMessengerCreateInfo.pUserData = nullptr;

        m_debugMessenger = m_instance.createDebugUtilsMessengerEXT(debugUtilsMessengerCreateInfo);
    }

    namespace {
        // Which platform surface spellings this build carries. The matching
        // VK_USE_PLATFORM_<X>_KHR define (and the platform headers) come from CMake, so the
        // RHI creates the VkSurfaceKHR itself from NativeWindow's native handles wherever it
        // can, and the engine's CreateVulkanSurface callback stays as the escape hatch.
        constexpr bool kHaveWin32Surface =
#if defined(VK_USE_PLATFORM_WIN32_KHR)
            true;
#else
            false;
#endif
        constexpr bool kHaveXlibSurface =
#if defined(VK_USE_PLATFORM_XLIB_KHR)
            true;
#else
            false;
#endif
        constexpr bool kHaveWaylandSurface =
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
            true;
#else
            false;
#endif
        constexpr bool kHaveAndroidSurface =
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
            true;
#else
            false;
#endif
        constexpr bool kHaveMetalSurface =
#if defined(VK_USE_PLATFORM_METAL_EXT)
            true;
#else
            false;
#endif
    }

    // The direct road. Returns VK_NULL_HANDLE when no platform path matched (or the
    // window does not expose that platform's handles) — the caller falls back to the
    // NativeWindow::CreateVulkanSurface callback, which remains the supported escape hatch.
    VkSurfaceKHR VulkanContext::TryCreateSurfaceFromNativeHandles() {
        if (!m_window) return VK_NULL_HANDLE;
#if defined(VK_USE_PLATFORM_WIN32_KHR)
        if (kHaveWin32Surface) {
            if (const HWND hwnd = static_cast<HWND>(m_window->GetWin32Window()); hwnd != nullptr) {
                const HINSTANCE hinstance = static_cast<HINSTANCE>(m_window->GetWin32Instance());
                vk::Win32SurfaceCreateInfoKHR info{};
                info.hinstance = hinstance;
                info.hwnd = hwnd;
                return static_cast<VkSurfaceKHR>(m_instance.createWin32SurfaceKHR(info).release());
            }
        }
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
        if (kHaveXlibSurface) {
            // GetX11Display is a void* (const-cast inside: Xlib APIs take Display*), GetX11Window the XID.
            if (Display* display = static_cast<Display*>(m_window->GetX11Display()); display != nullptr && m_window->GetX11Window() != 0) {
                vk::XlibSurfaceCreateInfoKHR info{};
                info.dpy = display;
                info.window = static_cast<Window>(m_window->GetX11Window());
                return static_cast<VkSurfaceKHR>(m_instance.createXlibSurfaceKHR(info).release());
            }
        }
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
        if (kHaveWaylandSurface) {
            if (wl_display* display = static_cast<wl_display*>(m_window->GetWaylandDisplay()); display != nullptr) {
                if (wl_surface* surface = static_cast<wl_surface*>(m_window->GetWaylandSurface()); surface != nullptr) {
                    vk::WaylandSurfaceCreateInfoKHR info{};
                    info.display = display;
                    info.surface = surface;
                    return static_cast<VkSurfaceKHR>(m_instance.createWaylandSurfaceKHR(info).release());
                }
            }
        }
#endif
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
        if (kHaveAndroidSurface) {
            if (ANativeWindow* window = static_cast<ANativeWindow*>(m_window->GetAndroidNativeWindow()); window != nullptr) {
                vk::AndroidSurfaceCreateInfoKHR info{};
                info.window = window;
                return static_cast<VkSurfaceKHR>(m_instance.createAndroidSurfaceKHR(info).release());
            }
        }
#endif
#if defined(VK_USE_PLATFORM_METAL_EXT)
        if (kHaveMetalSurface) {
            if (void* layer = m_window->GetCAMetalLayer(); layer != nullptr) {
                vk::MetalSurfaceCreateInfoEXT info{};
                info.pLayer = layer;
                return static_cast<VkSurfaceKHR>(m_instance.createMetalSurfaceEXT(info).release());
            }
        }
#endif
        return VK_NULL_HANDLE;
    }

    void VulkanContext::CreateSurface() {
        if (!m_hasSurface) return; // headless device: no window, no surface
        // Create the surface DIRECTLY from the native handles when this build carries
        // the platform spelling and the window exposes its handles; the callback remains the
        // escape hatch (it is also what keeps SDL's own surface machinery working everywhere).
        VkSurfaceKHR raw = TryCreateSurfaceFromNativeHandles();
        if (raw == VK_NULL_HANDLE) {
            uint64_t handle = 0;
            if (!m_window->CreateVulkanSurface(static_cast<VkInstance>(*m_instance), &handle)) {
                throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "Failed to create Vulkan surface for the window");
            }
            raw = FromU64<VkSurfaceKHR>(handle);
        }
        m_surface = vk::raii::SurfaceKHR(m_instance, raw);
    }

    void VulkanContext::DestroySurface() {
        m_surface = vk::raii::SurfaceKHR(nullptr);
    }

    void VulkanContext::RecreateSurface() {
        if (!m_hasSurface) {
            throw rhi::Error(rhi::ErrorCode::WindowRequired, "Cannot recreate the Vulkan surface: this device was created headless");
        }
        DestroySurface();
        CreateSurface();
    }

    uint32_t VulkanContext::FindGraphicsPresentQueue(const vk::raii::PhysicalDevice& device) const {
        auto families = device.getQueueFamilyProperties();
        // Surfaceless (headless) context: any graphics family works, present support is not needed.
        for (uint32_t i = 0; i < families.size(); ++i) {
            if (!(families[i].queueFlags & vk::QueueFlagBits::eGraphics)) continue;
            if (!m_hasSurface || device.getSurfaceSupportKHR(i, *m_surface)) return i;
        }
        return ~0u;
    }

    // Capability query – single source of truth for suitability + device creation
    // (flattened onto VkVersionPlan::DeviceProbe, the input of PlanVersion)

    DeviceProbe VulkanContext::QueryDeviceProbe(const vk::raii::PhysicalDevice& physicalDevice) const {
        DeviceProbe probe;
        probe.requireSwapchain = m_hasSurface;
        probe.apiVersion = physicalDevice.getProperties().apiVersion;

        auto availableExts = physicalDevice.enumerateDeviceExtensionProperties();
        // The C macros, not the vk:: constants: the promoted-to-core KHR names are marked
        // [[deprecated]] from Vulkan-Hpp 1.3.2xx on (and -Werror treats that as fatal), while the
        // macros stay available on every header generation.
        const auto has = [&availableExts](const char* name) { return HasExtension(availableExts, name); };
        probe.hasSwapchain = has(vk::KHRSwapchainExtensionName);
        const bool khrDepthStencilResolveExt = has(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);

        // One pNext chain answers every core-struct question at once (safe on 1.0/1.1 devices
        // too — the structs just come back false; 1.0 devices ignore unknown pNext members).
        auto features = physicalDevice.template getFeatures2<
            vk::PhysicalDeviceFeatures2,
            vk::PhysicalDeviceVulkan11Features,
            vk::PhysicalDeviceVulkan12Features,
            vk::PhysicalDeviceVulkan13Features,
            vk::PhysicalDeviceDynamicRenderingFeatures,
            vk::PhysicalDeviceSynchronization2Features,
            vk::PhysicalDeviceTimelineSemaphoreFeatures,
            vk::PhysicalDeviceDescriptorIndexingFeatures,
            vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR,
            vk::PhysicalDeviceHostQueryResetFeatures,
            vk::PhysicalDeviceShaderDrawParametersFeatures,
            vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT>();

        const auto& f10 = features.template get<vk::PhysicalDeviceFeatures2>().features;
        const auto& f11 = features.template get<vk::PhysicalDeviceVulkan11Features>();
        const auto& f12 = features.template get<vk::PhysicalDeviceVulkan12Features>();
        const auto& f13 = features.template get<vk::PhysicalDeviceVulkan13Features>();
        const auto& fDyn = features.template get<vk::PhysicalDeviceDynamicRenderingFeatures>();
        const auto& fSync = features.template get<vk::PhysicalDeviceSynchronization2Features>();
        // The KHR feature structs (below their promotion level these carry the extension's
        // answers; at/above it the core struct already says true, so the KHR read is a no-op).
        const auto& fTimelineKhr = features.template get<vk::PhysicalDeviceTimelineSemaphoreFeatures>();
        const auto& fIndexingKhr = features.template get<vk::PhysicalDeviceDescriptorIndexingFeatures>();
        const auto& fBdaKhr = features.template get<vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR>();
        const auto& fHostResetKhr = features.template get<vk::PhysicalDeviceHostQueryResetFeatures>();
        const auto& fDrawParamsKhr = features.template get<vk::PhysicalDeviceShaderDrawParametersFeatures>();

        probe.hasSamplerAnisotropy = f10.samplerAnisotropy;
        // Core spellings (only true at/above the promotion level).
        probe.multiview = f11.multiview;
        probe.storage16 = f11.storageInputOutput16;
        probe.shaderDrawParameters = f11.shaderDrawParameters;
        probe.timelineSemaphore = f12.timelineSemaphore;
        // Bindless = the whole descriptor-indexing group the global tables need;
        // drawIndirectCount = the device-side draw count for the GPU cull -> multi-draw path.
        probe.bindless = f12.descriptorIndexing && f12.descriptorBindingSampledImageUpdateAfterBind
                       && f12.descriptorBindingPartiallyBound && f12.descriptorBindingVariableDescriptorCount
                       && f12.runtimeDescriptorArray && f12.shaderSampledImageArrayNonUniformIndexing;
        probe.bufferDeviceAddress = f12.bufferDeviceAddress;
        probe.drawIndirectCount = f12.drawIndirectCount;
        probe.hostQueryReset = f12.hostQueryReset;
        probe.dynamicRendering = f13.dynamicRendering;
        probe.synchronization2 = f13.synchronization2;

        // KHR spellings: the extension must exist AND its feature struct must say yes.
        probe.khrShaderDrawParameters = fDrawParamsKhr.shaderDrawParameters;
        probe.khrTimelineSemaphore = fTimelineKhr.timelineSemaphore;
        // The KHR spelling has no umbrella flag (the EXT struct had one; the promoted struct
        // dropped it): the group's four sub-features + runtimeDescriptorArray ARE the feature.
        probe.khrBindless = fIndexingKhr.descriptorBindingSampledImageUpdateAfterBind
                          && fIndexingKhr.descriptorBindingPartiallyBound && fIndexingKhr.descriptorBindingVariableDescriptorCount
                          && fIndexingKhr.runtimeDescriptorArray
                          && fIndexingKhr.shaderSampledImageArrayNonUniformIndexing;
        probe.khrBufferDeviceAddress = fBdaKhr.bufferDeviceAddress;
        probe.khrDrawIndirectCount = true; // enable-only extension: no feature struct to ask
        probe.khrHostQueryReset = fHostResetKhr.hostQueryReset;
        probe.khrDepthStencilResolve = khrDepthStencilResolveExt;
        probe.khrFormatFeatureFlags2 = has(VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME);

        if (has(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) && fDyn.dynamicRendering) {
            probe.khrDynamicRendering = true;
        }
        if (has(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME) && fSync.synchronization2) {
            probe.khrSynchronization2 = true;
        }
        // Host image copy — core 1.4 feature, or the EXT spelling below it.
#if defined(VK_API_VERSION_1_4)
        {
            const auto features14 = physicalDevice.template getFeatures2<
                vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan14Features>();
            probe.hostImageCopy = features14.template get<vk::PhysicalDeviceVulkan14Features>().hostImageCopy;
        }
#endif
        if (has(VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME)) {
            const auto hostCopyExt = physicalDevice.template getFeatures2<
                vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceHostImageCopyFeaturesEXT>();
            probe.extHostImageCopy = hostCopyExt.template get<vk::PhysicalDeviceHostImageCopyFeaturesEXT>().hostImageCopy;
        }

        // The bindless group's KHR spelling needs its extension set (descriptor indexing +
        // maintenance3); gate it so PlanVersion's ext* decision stays honest.
        if (!(has(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME) && has(VK_KHR_MAINTENANCE3_EXTENSION_NAME))) {
            probe.khrBindless = false;
        }
        if (!has(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME)) probe.khrBufferDeviceAddress = false;
        if (!has(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)) probe.khrTimelineSemaphore = false;
        if (!has(VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME)) probe.khrDrawIndirectCount = false;
        if (!has(VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME)) probe.khrHostQueryReset = false;
        if (!has(VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME)) probe.khrShaderDrawParameters = false;

        // The dynamic stencil reference. Core
        // in 1.3; the EXT spelling (extension + feature struct) covers 1.0/1.1/1.2 devices.
        const uint32_t effectiveHere = (std::min)(m_requestedApiVersion != 0 ? m_requestedApiVersion : ~0u, probe.apiVersion);
        probe.extendedDynamicState = effectiveHere >= PackVersion(1, 3)
            || (has(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)
                && features.template get<vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT>().extendedDynamicState);

        return probe;
    }

    bool VulkanContext::IsDeviceSuitable(const vk::raii::PhysicalDevice& physicalDevice) const {
        // Intentionally do NOT call vpGetPhysicalDeviceProfileSupport here.
        // The Profiles library prints "Unsupported extension/feature" messages for every
        // missing roadmap item; querying during suitability (once per physical device)
        // caused the same block of messages to appear twice. Profiles are only consulted
        // later in TryCreateDeviceWithProfiles().
        if (FindGraphicsPresentQueue(physicalDevice) == ~0u) return false;
        const DeviceProbe probe = QueryDeviceProbe(physicalDevice);
        if (probe.requireSwapchain && !probe.hasSwapchain) return false;
        // Any tier is acceptable — dynamic rendering (core or KHR) or the render-pass
        // fallback. A device is only rejected when it cannot even present (checked above).
        return true;
    }

    void VulkanContext::PickPhysicalDevice() {
        std::vector<vk::raii::PhysicalDevice> physicalDevices = m_instance.enumeratePhysicalDevices();
        if (physicalDevices.empty()) {
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "No Vulkan physical devices found on this system.");
        }

        auto deviceTypeScore = [](const vk::raii::PhysicalDevice& d) {
            switch (d.getProperties().deviceType) {
                case vk::PhysicalDeviceType::eDiscreteGpu:   return 1000;
                case vk::PhysicalDeviceType::eIntegratedGpu: return 800;
                case vk::PhysicalDeviceType::eVirtualGpu:    return 400;
                case vk::PhysicalDeviceType::eCpu:           return 100;
                default: return 0;
            }
        };

        const vk::raii::PhysicalDevice* best = nullptr;
        int bestScore = -1;
        for (const auto& d : physicalDevices) {
            const auto props = d.getProperties();
            const std::string name(props.deviceName.data());
            const uint32_t q = FindGraphicsPresentQueue(d);
            const DeviceProbe probe = QueryDeviceProbe(d);
            // The request decides the achieved level (min(request, device)); a device
            // that meets it outright outranks a stronger device that does not.
            const bool meetsRequest = m_requestedApiVersion == 0 || props.apiVersion >= m_requestedApiVersion;

            if (q == ~0u) {
                RHI_LOG_WARN("GPU '{}' rejected: no graphics queue family", name);
                continue;
            }
            if (m_hasSurface && !probe.hasSwapchain) {
                RHI_LOG_WARN("GPU '{}' rejected: VK_KHR_swapchain not supported", name);
                continue;
            }

            // Prefer stronger GPU classes, while rewarding the optional features used by
            // modern rendering paths. A version request is a smaller tie-breaker, not a
            // reason to choose a weaker adapter over a substantially more capable GPU.
            const int typeScore = deviceTypeScore(d);
            const int featureScore = ScoreDeviceFeatures(probe);
            const int apiScore = static_cast<int>(VK_VERSION_MINOR(props.apiVersion)) * 5;
            const int s = typeScore + featureScore + apiScore + (meetsRequest ? 25 : 0);
            RHI_LOG_INFO(
                "GPU '{}' candidate (score={}, type={}, features={}, api={}.{}, meetsRequest={}, DR core/khr={}/{}, sync2 core/khr={}/{}, anisotropy={})",
                name, s, typeScore, featureScore, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), meetsRequest,
                probe.dynamicRendering, probe.khrDynamicRendering,
                probe.synchronization2, probe.khrSynchronization2,
                probe.hasSamplerAnisotropy);
            if (s > bestScore) {
                best = &d;
                bestScore = s;
            }
        }
        if (!best) {
            if (m_hasSurface) {
                throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice,
                    "Failed to find a suitable GPU. Need at least VK_KHR_swapchain and a graphics+present queue.");
            }
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice,
                "Failed to find a suitable GPU. Need a graphics queue family (a surfaceless device renders offscreen).");
        }

        m_physicalDevice = *best;
        RHI_LOG_INFO("GPU: {}", std::string(m_physicalDevice.getProperties().deviceName.data()));

        m_msaaSamples = vk::SampleCountFlagBits::e1;
    }

    // Device creation – profile → core 1.3 → KHR legacy

    bool VulkanContext::TryCreateDeviceWithProfiles() {
#if !defined(RHI_USE_VULKAN_PROFILES)
        return false;
#else
        // The timeline-semaphore grant below reads the same probe the core-1.3 path uses
        // (a 1.3-capable driver always answers it; the profile mandates 1.3).
        const DeviceProbe caps = QueryDeviceProbe(m_physicalDevice);
        // Roadmap-2022 extension pre-check: vpGetPhysicalDeviceProfileSupport prints one
        // "Unsupported extension: ..." line per missing roadmap item straight to stdout (no
        // verbosity knob), which spammed startup on drivers below the target version. A device that
        // misses any of these cannot satisfy the profile anyway — skip the library silently.
        {
            static const char* kRoadmapExtensions[] = {
                "VK_KHR_map_memory2", "VK_KHR_shader_maximal_reconvergence", "VK_KHR_shader_quad_control",
                "VK_KHR_dynamic_rendering_local_read", "VK_KHR_index_type_uint8", "VK_KHR_line_rasterization",
                "VK_KHR_maintenance5", "VK_KHR_shader_expect_assume", "VK_KHR_shader_float_controls2",
                "VK_KHR_shader_subgroup_rotate", "VK_KHR_vertex_attribute_divisor",
            };
            const std::vector<vk::ExtensionProperties> available = m_physicalDevice.enumerateDeviceExtensionProperties();
            bool complete = true;
            for (const char* required : kRoadmapExtensions) {
                bool found = false;
                for (const vk::ExtensionProperties& e : available) {
                    if (std::string_view(e.extensionName) == required) { found = true; break; }
                }
                if (!found) { complete = false; break; }
            }
            if (!complete) return false;
        }

        m_graphicsQueueIndex = FindGraphicsPresentQueue(m_physicalDevice);
        m_computeQueueIndex = FindComputeOnlyQueue(m_physicalDevice);
        m_transferQueueIndex = FindTransferOnlyQueue(m_physicalDevice); // Dedicated transfer family
        if (m_graphicsQueueIndex == ~0u) return false;

        m_portabilitySubset = HasExtension(
            m_physicalDevice.enumerateDeviceExtensionProperties(),
            "VK_KHR_portability_subset");

        float queuePriority[3] = {1.0f, 1.0f, 1.0f};
        VkDeviceQueueCreateInfo queueInfos[3]{};
        queueInfos[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfos[0].queueFamilyIndex = m_graphicsQueueIndex;
        queueInfos[0].queueCount = 1;
        queueInfos[0].pQueuePriorities = &queuePriority[0];
        uint32_t queueCount = 1;
        if (m_computeQueueIndex != ~0u && m_computeQueueIndex != m_graphicsQueueIndex) {
            queueInfos[queueCount] = queueInfos[0];
            queueInfos[queueCount].queueFamilyIndex = m_computeQueueIndex;
            queueInfos[queueCount].pQueuePriorities = &queuePriority[queueCount];
            ++queueCount;
        }
        if (m_transferQueueIndex != ~0u && m_transferQueueIndex != m_graphicsQueueIndex
            && m_transferQueueIndex != m_computeQueueIndex) {
            queueInfos[queueCount] = queueInfos[0];
            queueInfos[queueCount].queueFamilyIndex = m_transferQueueIndex;
            queueInfos[queueCount].pQueuePriorities = &queuePriority[queueCount];
            ++queueCount;
        }

        std::vector<const char*> extraExts = m_requiredDeviceExtensions;
        if (m_portabilitySubset) extraExts.push_back("VK_KHR_portability_subset");

        for (const auto& profile : kPreferredProfiles) {
            VkBool32 supported = VK_FALSE;
            if (vpGetPhysicalDeviceProfileSupport(
                    static_cast<VkInstance>(*m_instance),
                    static_cast<VkPhysicalDevice>(*m_physicalDevice),
                    &profile,
                    &supported) != VK_SUCCESS || !supported) {
                continue;
            }

            VkDeviceCreateInfo deviceCreateInfo{};
            deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
            deviceCreateInfo.queueCreateInfoCount = queueCount;
            deviceCreateInfo.pQueueCreateInfos = queueInfos;
            deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(extraExts.size());
            deviceCreateInfo.ppEnabledExtensionNames = extraExts.data();

            // Features wanted beyond the profile go in pNext; the library merges them with its own.
            const bool statistics = m_physicalDevice.getFeatures().pipelineStatisticsQuery;
            VkPhysicalDeviceFeatures2 extraFeatures{};
            extraFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            extraFeatures.features.pipelineStatisticsQuery = statistics;
            if (statistics) deviceCreateInfo.pNext = &extraFeatures;

            VpDeviceCreateInfo vpCreateInfo{};
            vpCreateInfo.pCreateInfo = &deviceCreateInfo;
            vpCreateInfo.enabledFullProfileCount = 1;
            vpCreateInfo.pEnabledFullProfiles = &profile;

            VkDevice rawDevice = VK_NULL_HANDLE;
            const VkResult res = vpCreateDevice(
                static_cast<VkPhysicalDevice>(*m_physicalDevice),
                &vpCreateInfo,
                nullptr,
                &rawDevice);

            if (res == VK_SUCCESS && rawDevice != VK_NULL_HANDLE) {
                m_device = vk::raii::Device(m_physicalDevice, rawDevice);
                m_graphicsQueue = vk::raii::Queue(m_device, m_graphicsQueueIndex, 0);
                if (m_computeQueueIndex != ~0u) m_computeQueue = vk::raii::Queue(m_device, m_computeQueueIndex, 0);
                // The transfer queue + the shared timeline semaphore (when the feature
                // could be enabled on this path; the 1.3/legacy paths enable it in their chains).
                if (m_transferQueueIndex != ~0u) m_transferQueue = vk::raii::Queue(m_device, m_transferQueueIndex, 0);
                CreateTimelineSemaphore(caps.timelineSemaphore);

                m_enabledDeviceExtensions.assign(extraExts.begin(), extraExts.end());
                m_profileTier = ProfileTier::Modern;
                m_profileName = profile.profileName;
                // The roadmap profile mandates Vulkan 1.3, where shaderDrawParameters is guaranteed
                // and must still be enabled — profiles do that themselves; report the queried truth.
                m_hasShaderDrawParameters = caps.shaderDrawParameters; // = probe.core spelling (1.3+ guarantees it)
                m_hasTimelineSemaphore = caps.timelineSemaphore;
                m_hasBindless = caps.bindless;
                m_hasDrawIndirectCount = caps.drawIndirectCount;
                m_hasHostQueryReset = caps.hostQueryReset;
                m_hasPipelineStatistics = statistics;
                m_hasMultiview = caps.multiview;
                m_hasStorage16 = caps.storage16;
                m_hasBufferDeviceAddress = caps.bufferDeviceAddress;
                m_hasSynchronization2 = true; // the profile mandates core 1.3
                m_hasDepthStencilResolve = false; // dynamic rendering resolves without it
                m_versionPlan = PlanVersion(m_requestedApiVersion, caps);
                m_versionPlan.dynamicRendering = true;
                m_versionPlan.synchronization2 = true;
                m_enabledFeatures = {
                    "samplerAnisotropy",
                    "dynamicRendering",
                    "synchronization2",
                    std::string("profile:") + profile.profileName
                };

                RHI_LOG_INFO("Vulkan profile selected: {} (Modern tier)", profile.profileName);
                return true;
            }
        }
        return false;
#endif
    }

    // The ONE version-driven creation path, covering API 1.0 -> 1.4 (see
    // VkVersionPlan.hpp). The pNext chain carries exactly the feature structs the achieved
    // version can know about — a driver is never handed a core-X struct for a version it does
    // not have — and the KHR extension spellings fill in everything below their promotion
    // level. Dynamic rendering rides core 1.3 or its KHR extension; when neither exists the
    // tier falls back to traditional render passes, with the same tracked barrier
    // state emitted as legacy 1.0 barriers.
    bool VulkanContext::TryCreateDeviceVersioned() {
        const DeviceProbe probe = QueryDeviceProbe(m_physicalDevice);
        if (m_hasSurface && !probe.hasSwapchain) return false;

        m_versionPlan = PlanVersion(m_requestedApiVersion, probe);
        const VersionPlan& plan = m_versionPlan;

        m_graphicsQueueIndex = FindGraphicsPresentQueue(m_physicalDevice);
        m_computeQueueIndex = FindComputeOnlyQueue(m_physicalDevice);
        m_transferQueueIndex = FindTransferOnlyQueue(m_physicalDevice);
        if (m_graphicsQueueIndex == ~0u) return false;

        m_portabilitySubset = HasExtension(
            m_physicalDevice.enumerateDeviceExtensionProperties(),
            "VK_KHR_portability_subset");

        const std::array<vk::DeviceQueueCreateInfo, 3> queueInfos = BuildQueueCreateInfosVk();
        const uint32_t queueCount = ComputeQueueCount();

        vk::PhysicalDeviceFeatures baseFeatures{};
        if (probe.hasSamplerAnisotropy) baseFeatures.samplerAnisotropy = true;
        m_hasPipelineStatistics = m_physicalDevice.getFeatures().pipelineStatisticsQuery;
        baseFeatures.pipelineStatisticsQuery = m_hasPipelineStatistics;
        // GPU-driven draws: many indirect draws per call, each with its own firstInstance.
        baseFeatures.multiDrawIndirect = m_physicalDevice.getFeatures().multiDrawIndirect;
        baseFeatures.drawIndirectFirstInstance = m_physicalDevice.getFeatures().drawIndirectFirstInstance;

        // the feature chain, member by member, linked only when wanted
        vk::PhysicalDeviceFeatures2 f2{baseFeatures};
        vk::PhysicalDeviceVulkan11Features f11{};
        vk::PhysicalDeviceVulkan12Features f12{};
        vk::PhysicalDeviceVulkan13Features f13{};
        vk::PhysicalDeviceDynamicRenderingFeatures fDyn{};
        vk::PhysicalDeviceSynchronization2Features fSync{};
        // KHR spellings for everything below its promotion level (each added only when its
        // extension is enabled — a struct without its extension is a validation error).
        vk::PhysicalDeviceShaderDrawParametersFeatures fDrawParamsKhr{};
        vk::PhysicalDeviceTimelineSemaphoreFeatures fTimelineKhr{};
        vk::PhysicalDeviceDescriptorIndexingFeatures fIndexingKhr{};
        vk::PhysicalDeviceBufferDeviceAddressFeaturesKHR fBdaKhr{};
        vk::PhysicalDeviceHostQueryResetFeatures fHostResetKhr{};
        vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT fExDyn{};
#if defined(VK_API_VERSION_1_4)
        vk::PhysicalDeviceVulkan14Features f14{};
#endif

        void* head = nullptr;
        void* tail = nullptr;
        const auto link = [&](void* s) {
            if (!head) head = s;
            else static_cast<VkBaseOutStructure*>(tail)->pNext = static_cast<VkBaseOutStructure*>(s);
            tail = s;
        };

        link(&f2);
        if (plan.wantCore11) {
            f11.setMultiview(plan.multiview).setStorageInputOutput16(plan.storage16)
               .setShaderDrawParameters(plan.shaderDrawParameters);
            link(&f11);
        }
        if (plan.wantCore12) {
            f12.setTimelineSemaphore(plan.timelineSemaphore)
               .setDescriptorIndexing(plan.bindless)
               .setDescriptorBindingSampledImageUpdateAfterBind(plan.bindless)
               .setDescriptorBindingPartiallyBound(plan.bindless)
               .setDescriptorBindingVariableDescriptorCount(plan.bindless)
               .setRuntimeDescriptorArray(plan.bindless)
               .setShaderSampledImageArrayNonUniformIndexing(plan.bindless)
               .setBufferDeviceAddress(plan.bufferDeviceAddress)
               .setDrawIndirectCount(plan.drawIndirectCount)
               .setHostQueryReset(plan.hostQueryReset);
            link(&f12);
        }
        if (plan.wantCore13) {
            // Dynamic rendering stays the primary path; the KHR spellings only kick in when
            // the core feature is not available at this version.
            f13.setDynamicRendering(plan.dynamicRendering).setSynchronization2(plan.synchronization2);
            link(&f13);
        }
#if defined(VK_API_VERSION_1_4)
        if (plan.wantCore14) {
            // 1.4 features (host image copy; the rest of the 1.4 set stays at its
            // spec defaults). VK_KHR_maintenance5 / 6 ride the extension list below.
            f14.setHostImageCopy(plan.hostImageCopy && !plan.extHostImageCopy);
            link(&f14);
        }
#endif
        if (plan.extShaderDrawParameters) {
            fDrawParamsKhr.setShaderDrawParameters(true);
            link(&fDrawParamsKhr);
        }
        if (plan.extTimelineSemaphore) {
            fTimelineKhr.setTimelineSemaphore(true);
            link(&fTimelineKhr);
        }
        if (plan.extBindless) {
            fIndexingKhr.setDescriptorBindingSampledImageUpdateAfterBind(true)
                         .setDescriptorBindingPartiallyBound(true)
                         .setDescriptorBindingVariableDescriptorCount(true)
                         .setRuntimeDescriptorArray(true)
                         .setShaderSampledImageArrayNonUniformIndexing(true);
            link(&fIndexingKhr);
        }
        if (plan.extBufferDeviceAddress) {
            fBdaKhr.setBufferDeviceAddress(true);
            link(&fBdaKhr);
        }
        if (plan.extHostQueryReset) {
            fHostResetKhr.setHostQueryReset(true);
            link(&fHostResetKhr);
        }
        // Extended dynamic state below core 1.3 rides the EXT spelling (the extension
        // itself + its feature struct; at 1.3+ the dynamic stencil reference is core and the
        // extension stays off).
        if (!plan.wantCore13 && probe.extendedDynamicState) {
            fExDyn.setExtendedDynamicState(true);
            link(&fExDyn);
        }
        if (plan.extDynamicRendering) {
            fDyn.setDynamicRendering(true);
            link(&fDyn);
        }
        if (plan.extSynchronization2) {
            fSync.setSynchronization2(true);
            link(&fSync);
        }

        // device extensions: the required set + their extension spellings
        std::vector<const char*> extensions = m_requiredDeviceExtensions;
        const auto wantExt = [&extensions](bool on, const char* name) {
            if (on) extensions.push_back(name);
        };
        wantExt(plan.extShaderDrawParameters, VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME);
        wantExt(plan.extTimelineSemaphore, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        wantExt(plan.extBindless, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
        wantExt(plan.extBindless, VK_KHR_MAINTENANCE3_EXTENSION_NAME);
        wantExt(plan.extBufferDeviceAddress, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
        wantExt(plan.extDrawIndirectCount, VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME);
        wantExt(plan.extHostQueryReset, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME);
        wantExt(plan.extDynamicRendering, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME); // C macros: see QueryDeviceProbe
        wantExt(plan.extSynchronization2, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
        // MSAA depth resolve on the render-pass tier (VK_KHR_depth_stencil_resolve,
        // core 1.2+ where the dynamic-rendering path resolves without any extension).
        // On the Legacy tier (KHR dynamic rendering below core 1.3) the extension is
        // also a SPEC DEPENDENCY of VK_KHR_dynamic_rendering (with VK_KHR_format_feature_flags2),
        // so both ride along whenever the KHR spelling is enabled — validation rejected the bare
        // enable with VUID-01387 before.
        wantExt((plan.renderPassFallback || plan.extDynamicRendering) && plan.extDepthStencilResolve,
                VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
        wantExt(plan.extFormatFeatureFlags2, VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME);
        // VK_KHR_depth_stencil_resolve has requirements of its own, which must be listed too:
        // create_renderpass2 (core 1.2), and for that multiview and maintenance2 (core 1.1).
        if ((plan.renderPassFallback || plan.extDynamicRendering) && plan.extDepthStencilResolve) {
            const auto available = m_physicalDevice.enumerateDeviceExtensionProperties();
            const auto wantIfListed = [&](const char* name) {
                wantExt(HasExtension(available, name)
                            && std::ranges::none_of(extensions, [name](const char* e) { return std::strcmp(e, name) == 0; }),
                        name);
            };
            wantIfListed("VK_KHR_create_renderpass2");
            if (plan.effectiveVersion < VK_API_VERSION_1_1) {
                wantIfListed("VK_KHR_multiview");
                wantIfListed("VK_KHR_maintenance2");
            }
        }
        // The 1.4 maintenance extensions + the EXT spelling of host image copy (the
        // macros were renamed in the 1.4 headers, so the names ride as literals).
        if (plan.wantCore14) {
            wantExt(true, "VK_KHR_maintenance5");
            wantExt(true, "VK_KHR_maintenance6");
        }
        wantExt(plan.extHostImageCopy, VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME);
        wantExt(!plan.wantCore13 && probe.extendedDynamicState, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
        if (m_portabilitySubset) extensions.push_back("VK_KHR_portability_subset");

        vk::DeviceCreateInfo deviceCreateInfo{};
        deviceCreateInfo.pNext = head;
        deviceCreateInfo.queueCreateInfoCount = queueCount;
        deviceCreateInfo.pQueueCreateInfos = queueInfos.data();
        deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        deviceCreateInfo.ppEnabledExtensionNames = extensions.data();

        m_device = vk::raii::Device(m_physicalDevice, deviceCreateInfo);
        m_enabledDeviceExtensions.assign(extensions.begin(), extensions.end());
        m_graphicsQueue = vk::raii::Queue(m_device, m_graphicsQueueIndex, 0);
        if (m_computeQueueIndex != ~0u) m_computeQueue = vk::raii::Queue(m_device, m_computeQueueIndex, 0);
        // The transfer queue + the shared timeline semaphore (when the feature
        // could be enabled on this path; the fallback path keeps fences + binary semaphores).
        if (m_transferQueueIndex != ~0u) m_transferQueue = vk::raii::Queue(m_device, m_transferQueueIndex, 0);
        CreateTimelineSemaphore(plan.timelineSemaphore);

        // what actually came up (the Caps readers + the GPU report)
        m_profileTier = plan.renderPassFallback ? ProfileTier::Basic
                      : plan.wantCore13 ? ProfileTier::Standard
                      : ProfileTier::Legacy;
        char versionText[16]{};
        FormatVersionInto(plan.effectiveVersion, versionText);
        m_profileName = std::string("vulkan-") + versionText + (plan.renderPassFallback ? "-renderpass-fallback" : "-dynamic-rendering");

        m_enabledFeatures = {std::string("apiVersion ") + versionText};
        if (probe.hasSamplerAnisotropy) m_enabledFeatures.push_back("samplerAnisotropy");
        m_hasShaderDrawParameters = plan.shaderDrawParameters;
        if (m_hasShaderDrawParameters) {
            m_enabledFeatures.push_back(plan.extShaderDrawParameters
                ? "shaderDrawParameters (VK_KHR_shader_draw_parameters: indirect-draw firstInstance)"
                : "shaderDrawParameters (core 1.1: indirect-draw firstInstance)");
        }
        m_hasTimelineSemaphore = plan.timelineSemaphore;
        if (m_hasTimelineSemaphore) m_enabledFeatures.push_back("timelineSemaphore (cross-queue timeline)");
        m_hasBindless = plan.bindless;
        if (m_hasBindless) m_enabledFeatures.push_back("descriptorIndexing (bindless tables)");
        m_hasDrawIndirectCount = plan.drawIndirectCount;
        m_hasHostQueryReset = plan.hostQueryReset;
        if (m_hasDrawIndirectCount) m_enabledFeatures.push_back("drawIndirectCount (device-side draw count)");
        m_hasMultiview = plan.multiview;
        if (m_hasMultiview) m_enabledFeatures.push_back("multiview (core 1.1)");
        m_hasStorage16 = plan.storage16;
        if (m_hasStorage16) m_enabledFeatures.push_back("storageInputOutput16 (core 1.1: 16-bit storage)");
        m_hasBufferDeviceAddress = plan.bufferDeviceAddress;
        if (m_hasBufferDeviceAddress) m_enabledFeatures.push_back("bufferDeviceAddress (optional path)");
        m_hasSynchronization2 = plan.synchronization2;
        m_hasHostImageCopy = plan.hostImageCopy;
        if (m_hasHostImageCopy) m_enabledFeatures.push_back("hostImageCopy (1.4 / EXT)");
        m_hasExtendedDynamicState = probe.extendedDynamicState;
        if (m_hasExtendedDynamicState) {
            m_enabledFeatures.push_back(!plan.wantCore13
                ? "extendedDynamicState (VK_EXT_extended_dynamic_state: dynamic stencil reference)"
                : "extendedDynamicState (core 1.3: dynamic stencil reference)");
        }
        m_hasDepthStencilResolve = plan.extDepthStencilResolve;
        if (plan.renderPassFallback) {
            m_enabledFeatures.push_back("traditional render passes (render-pass fallback tier)");
            RHI_LOG_INFO("Vulkan: Basic tier (API {}.{}; traditional render passes + legacy barriers)",
                         VK_VERSION_MAJOR(plan.effectiveVersion), VK_VERSION_MINOR(plan.effectiveVersion));
        } else if (m_profileTier == ProfileTier::Standard) {
            m_enabledFeatures.push_back("dynamicRendering (core 1.3)");
            m_enabledFeatures.push_back("synchronization2 (core 1.3)");
            RHI_LOG_INFO("Vulkan: Standard tier (core Vulkan {}.{} features)",
                         VK_VERSION_MAJOR(plan.effectiveVersion), VK_VERSION_MINOR(plan.effectiveVersion));
        } else {
            m_enabledFeatures.push_back("dynamicRendering (VK_KHR_dynamic_rendering)");
            m_enabledFeatures.push_back("synchronization2 (VK_KHR_synchronization2)");
            RHI_LOG_INFO("Vulkan: Legacy tier (KHR dynamic rendering + sync2 on API {}.{}); render-pass fallback stays available",
                         VK_VERSION_MAJOR(plan.effectiveVersion), VK_VERSION_MINOR(plan.effectiveVersion));
        }
        return true;
    }


    bool VulkanContext::TryCreateDeviceBasic() {
        const DeviceProbe probe = QueryDeviceProbe(m_physicalDevice);
        if (m_hasSurface && !probe.hasSwapchain) return false;

        m_graphicsQueueIndex = FindGraphicsPresentQueue(m_physicalDevice);
        m_computeQueueIndex = FindComputeOnlyQueue(m_physicalDevice);
        m_transferQueueIndex = FindTransferOnlyQueue(m_physicalDevice);
        if (m_graphicsQueueIndex == ~0u) return false;

        m_portabilitySubset = HasExtension(
            m_physicalDevice.enumerateDeviceExtensionProperties(),
            "VK_KHR_portability_subset");

        const std::array<vk::DeviceQueueCreateInfo, 3> queueInfos = BuildQueueCreateInfosVk();
        const uint32_t queueCount = ComputeQueueCount();

        vk::PhysicalDeviceFeatures features{};
        if (probe.hasSamplerAnisotropy) {
            features.samplerAnisotropy = true;
        }
        m_hasPipelineStatistics = m_physicalDevice.getFeatures().pipelineStatisticsQuery;
        features.pipelineStatisticsQuery = m_hasPipelineStatistics;
        // GPU-driven draws: many indirect draws per call, each with its own firstInstance.
        features.multiDrawIndirect = m_physicalDevice.getFeatures().multiDrawIndirect;
        features.drawIndirectFirstInstance = m_physicalDevice.getFeatures().drawIndirectFirstInstance;

        auto extensions = m_requiredDeviceExtensions;
        if (m_portabilitySubset) extensions.push_back("VK_KHR_portability_subset");

        vk::DeviceCreateInfo deviceCreateInfo{};
        deviceCreateInfo.pEnabledFeatures = &features;
        deviceCreateInfo.queueCreateInfoCount = queueCount;
        deviceCreateInfo.pQueueCreateInfos = queueInfos.data();
        deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        deviceCreateInfo.ppEnabledExtensionNames = extensions.data();

        m_device = vk::raii::Device(m_physicalDevice, deviceCreateInfo);
        m_enabledDeviceExtensions.assign(extensions.begin(), extensions.end());
        m_graphicsQueue = vk::raii::Queue(m_device, m_graphicsQueueIndex, 0);
                if (m_computeQueueIndex != ~0u) m_computeQueue = vk::raii::Queue(m_device, m_computeQueueIndex, 0);
                // The transfer queue + the shared timeline semaphore (when the feature
                // could be enabled on this path; the fallback path keeps fences).
                if (m_transferQueueIndex != ~0u) m_transferQueue = vk::raii::Queue(m_device, m_transferQueueIndex, 0);
                CreateTimelineSemaphore(false);

        // Last resort: record the plain plan (no KHR spellings, no dynamic rendering).
        m_versionPlan = PlanVersion(m_requestedApiVersion, QueryDeviceProbe(m_physicalDevice));
        m_versionPlan.dynamicRendering = false;
        m_versionPlan.synchronization2 = false;
        m_versionPlan.renderPassFallback = true;
        m_profileTier = ProfileTier::Basic;
        m_profileName = "basic-renderpass";
        m_enabledFeatures = {
            "traditional render passes (no dynamic rendering)"
        };
        if (probe.hasSamplerAnisotropy) {
            m_enabledFeatures.insert(m_enabledFeatures.begin(), "samplerAnisotropy");
        }

        RHI_LOG_INFO("Vulkan: Basic tier (traditional render passes – no dynamic rendering)");
        return true;
    }

    void VulkanContext::CreateLogicalDevice() {
        // Roadmap profiles first (Modern tier, 1.3+ only), then the one
        // version-driven path (1.0 -> 1.4, including the render-pass fallback tier), then the
        // bare-minimum Basic path for exotic loaders that answered none of the above.
        if (TryCreateDeviceWithProfiles()) return;
        if (TryCreateDeviceVersioned()) return;
        if (TryCreateDeviceBasic()) return;

        throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed,
            "Failed to create Vulkan device. Need at least swapchain support and sampler anisotropy.");
    }

    void VulkanContext::CreateCommandPool() {
        // "Replace per-buffer allocation with command pools that are per thread and per
        // frame and reset each frame." The graphics pool (and every per-thread pool below) drops
        // eResetCommandBuffer for the cheaper eCreateFlags=0 + vkResetCommandPool per frame slot:
        // buffers are transient to their frame, never reset individually.
        vk::CommandPoolCreateInfo poolInfo{};
        poolInfo.queueFamilyIndex = m_graphicsQueueIndex;
        m_commandPool = vk::raii::CommandPool(m_device, poolInfo);
        // Async compute: a second pool so command lists created for the async-compute
        // queue allocate from a family-compatible pool (vkQueueSubmit requires it). Individual
        // resets stay legal there (the pool keeps eResetCommandBuffer).
        if (m_computeQueueIndex != ~0u) {
            vk::CommandPoolCreateInfo computePoolInfo{};
            computePoolInfo.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
            computePoolInfo.queueFamilyIndex = m_computeQueueIndex;
            m_computePool = vk::raii::CommandPool(m_device, computePoolInfo);
        }
        // The dedicated transfer family's pool (uploads record here).
        if (m_transferQueueIndex != ~0u) {
            vk::CommandPoolCreateInfo transferPoolInfo{};
            transferPoolInfo.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
            transferPoolInfo.queueFamilyIndex = m_transferQueueIndex;
            m_transferPool = vk::raii::CommandPool(m_device, transferPoolInfo);
        }
        m_creatorThread = std::this_thread::get_id();
    }

    // MT recording: the calling thread's pool. The context-creating thread reuses the eagerly
    // built one; every other recording thread gets its own, created once under the mutex. Vulkan
    // requires pools to be externally synchronized — concurrent vkAllocateCommandBuffers on ONE
    // pool is undefined behaviour, which is exactly what per-thread pools avoid.
    // The first family that takes COMPUTE but not GRAPHICS (a dedicated async-compute
    // queue); ~0u when every compute-capable family is also the graphics family.
    uint32_t FindComputeOnlyQueue(const vk::PhysicalDevice& physicalDevice) {
        const std::vector<vk::QueueFamilyProperties> families = physicalDevice.getQueueFamilyProperties();
        for (uint32_t i = 0; i < families.size(); ++i) {
            const auto flags = families[i].queueFlags;
            if ((flags & vk::QueueFlagBits::eCompute) && !(flags & vk::QueueFlagBits::eGraphics)) return i;
        }
        return ~0u;
    }

    // The dedicated transfer family — TRANSFER but neither GRAPHICS nor COMPUTE
    // (the desktop DMA family; NVIDIA exposes one, AMD/Intel usually fold transfer into
    // compute). ~0u when the device has none (uploads then share the graphics queue).
    uint32_t VulkanContext::FindTransferOnlyQueue(const vk::PhysicalDevice& physicalDevice) {
        const std::vector<vk::QueueFamilyProperties> families = physicalDevice.getQueueFamilyProperties();
        for (uint32_t i = 0; i < families.size(); ++i) {
            const auto flags = families[i].queueFlags;
            if ((flags & vk::QueueFlagBits::eTransfer) && !(flags & vk::QueueFlagBits::eGraphics) && !(flags & vk::QueueFlagBits::eCompute)) return i;
        }
        return ~0u;
    }

    // The shared timeline semaphore (feature timelineSemaphore, core 1.2). Created
    // once per device; the host advances the payload once per frame (ReleaseTimeline) and
    // every queue's submits signal the current value. Cross-queue waits become "wait for
    // timeline value N" instead of a binary-semaphore chain.
    void VulkanContext::CreateTimelineSemaphore(bool granted) {
        if (!granted) return;
        vk::SemaphoreTypeCreateInfo timelineInfo{};
        timelineInfo.semaphoreType = vk::SemaphoreType::eTimeline;
        timelineInfo.initialValue = 0;
        vk::SemaphoreCreateInfo info{};
        info.pNext = &timelineInfo;
        m_timelineSemaphore = vk::raii::Semaphore(m_device, info);
        m_timelineValue = 0;
    }

    void VulkanContext::WaitTimeline(uint64_t value) const {
        if (!m_hasTimelineSemaphore || *m_timelineSemaphore == vk::Semaphore{}) return;
        vk::SemaphoreWaitInfo wait{};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &*m_timelineSemaphore;
        wait.pValues = &value;
        (void)m_device.waitSemaphores(wait, UINT64_MAX); // host join: frame `value` fully retired
    }

    std::array<vk::DeviceQueueCreateInfo, 3> VulkanContext::BuildQueueCreateInfosVk() {
        m_queuePriorities = {1.0f, 1.0f, 1.0f};
        std::array<vk::DeviceQueueCreateInfo, 3> infos{};
        infos[0].queueFamilyIndex = m_graphicsQueueIndex;
        infos[0].queueCount = 1;
        infos[0].pQueuePriorities = &m_queuePriorities[0];
        uint32_t filled = 1;
        if (m_computeQueueIndex != ~0u && m_computeQueueIndex != m_graphicsQueueIndex) {
            infos[filled].queueFamilyIndex = m_computeQueueIndex;
            infos[filled].queueCount = 1;
            infos[filled].pQueuePriorities = &m_queuePriorities[filled];
            ++filled;
        }
        // The dedicated transfer family joins the device when one exists.
        if (m_transferQueueIndex != ~0u && m_transferQueueIndex != m_graphicsQueueIndex
            && m_transferQueueIndex != m_computeQueueIndex) {
            infos[filled].queueFamilyIndex = m_transferQueueIndex;
            infos[filled].queueCount = 1;
            infos[filled].pQueuePriorities = &m_queuePriorities[filled];
            ++filled;
        }
        return infos;
    }

    uint32_t VulkanContext::ComputeQueueCount() const {
        uint32_t count = 1;
        if (m_computeQueueIndex != ~0u && m_computeQueueIndex != m_graphicsQueueIndex) ++count;
        if (m_transferQueueIndex != ~0u && m_transferQueueIndex != m_graphicsQueueIndex
            && m_transferQueueIndex != m_computeQueueIndex) ++count;
        return count;
    }

    const vk::raii::CommandPool& VulkanContext::GetCommandPool() {
        if (std::this_thread::get_id() == m_creatorThread) return m_commandPool;
        std::lock_guard<std::mutex> lock(m_poolMutex);
        auto it = m_threadPools.find(std::this_thread::get_id());
        if (it != m_threadPools.end()) return *it->second;
        vk::CommandPoolCreateInfo poolInfo{};
        poolInfo.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
        poolInfo.queueFamilyIndex = m_graphicsQueueIndex;
        auto pool = std::make_unique<vk::raii::CommandPool>(m_device, poolInfo);
        return *m_threadPools.emplace(std::this_thread::get_id(), std::move(pool)).first->second;
    }

    std::vector<const char*> VulkanContext::GetRequiredInstanceExtensions() const {
        std::vector<const char*> exts;
        if (m_window) exts = m_window->GetRequiredVulkanInstanceExtensions();
        if (m_enable_validations) exts.push_back(vk::EXTDebugUtilsExtensionName);

        // When this build carries a platform surface spelling, add its instance
        // extension so the DIRECT surface road (TryCreateSurfaceFromNativeHandles) exists even
        // when the window's callback only knows its own spellings. Added only when the loader
        // offers it (optional): without it the callback stays the only road.
        const std::vector<vk::ExtensionProperties> loaderExts = m_context.enumerateInstanceExtensionProperties();
        const auto loaderHas = [&loaderExts](const char* name) {
            for (const vk::ExtensionProperties& e : loaderExts) {
                if (std::string_view(e.extensionName) == name) return true;
            }
            return false;
        };
        const auto addSurfaceExt = [&](const char* name, bool compiled) {
            if (compiled && loaderHas(name) && std::find(exts.begin(), exts.end(), name) == exts.end())
                exts.push_back(name);
        };
        // The names live in the per-platform headers: spelled only where the platform is
        // compiled in (the kHave* constants carry the same guards).
        addSurfaceExt("VK_KHR_win32_surface", kHaveWin32Surface);
        addSurfaceExt("VK_KHR_xlib_surface", kHaveXlibSurface);
        addSurfaceExt("VK_KHR_wayland_surface", kHaveWaylandSurface);
        addSurfaceExt("VK_KHR_android_surface", kHaveAndroidSurface);
        addSurfaceExt("VK_EXT_metal_surface", kHaveMetalSurface);
        return exts;
    }

    uint32_t TakeVulkanValidationErrorCount() {
        return g_validationErrors.exchange(0, std::memory_order_relaxed);
    }

    // Two overloads, one per Vulkan-Hpp generation (see the header comment); the assignment in
    // SetupDebugMessenger resolves to whichever exactly matches the headers in use.
    // Vulkan-Hpp 4.x (Vulkan SDK 1.4.36x): severity and flags are the vk-namespace wrappers.
    VKAPI_ATTR vk::Bool32 VKAPI_CALL VulkanContext::DebugCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT severity, vk::DebugUtilsMessageTypeFlagsEXT type, const vk::DebugUtilsMessengerCallbackDataEXT* pCallData, void* /*pUserData*/) {
        return LogValidationMessage(severity, type, pCallData->pMessage);
    }

    // Vulkan-Hpp 3.x (every SDK up to 1.3.x): pfnUserCallback stays the raw C PFN, so every
    // parameter is the raw C type. Same body, converted on the way in.
    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanContext::DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT* pCallData, void* /*pUserData*/) {
        return LogValidationMessage(static_cast<vk::DebugUtilsMessageSeverityFlagBitsEXT>(severity), vk::DebugUtilsMessageTypeFlagsEXT(type), pCallData->pMessage);
    }

    // Memory: VMA (Vulkan Memory Allocator). One allocator per device; buffers and images are
    // created through vmaCreateBuffer / vmaCreateImage and destroyed with vmaDestroyBuffer /
    // vmaDestroyImage, which free the allocation together with the Vulkan object.

    void VulkanContext::CreateVmaAllocator() {
        VmaAllocatorCreateInfo info{};
        // Track the driver-reported VRAM budget (GetMemoryBudget / the residency
        // planner) whenever the device exposes VK_EXT_memory_budget.
        if (HasExtension(m_physicalDevice.enumerateDeviceExtensionProperties(), "VK_EXT_memory_budget")) {
            info.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
            m_hasMemoryBudget = true;
        }
        // When the bufferDeviceAddress feature was granted, the allocator must be
        // created with the matching VMA flag — vmaCreateBuffer asserts otherwise the moment a
        // buffer carries VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT (the Intel HD-620 test run
        // hit this in vma_mem_alloc.h). With the flag set, ordinary buffers keep working too.
        if (m_hasBufferDeviceAddress) {
            info.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
        }
        info.instance = static_cast<VkInstance>(*m_instance);
        info.physicalDevice = static_cast<VkPhysicalDevice>(*m_physicalDevice);
        info.device = static_cast<VkDevice>(*m_device);
        // Match the API version the device was created at (VMA knows 1.0..1.4; the
        // effective version is already min(request, device) and never exceeds the headers).
        info.vulkanApiVersion = (std::min)(m_versionPlan.effectiveVersion, kMaxHeaderVersion);
        // VMA_DYNAMIC_VULKAN_FUNCTIONS is set in VmaUsage.hpp (VMA_STATIC_VULKAN_FUNCTIONS is 0:
        // Android's API-26 stub libvulkan.so exports Vulkan 1.0 only, so a static import of the
        // 1.1-core names fails to link). Dynamic mode requires exactly these two loader functions
        // (Vulkan 1.0 core, exported by every loader); VMA fetches the rest through them.
        VmaVulkanFunctions vmaFuncs{};
        vmaFuncs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        vmaFuncs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        info.pVulkanFunctions = &vmaFuncs;
        const VkResult res = vmaCreateAllocator(&info, &m_allocator);
        if (res != VK_SUCCESS || m_allocator == VK_NULL_HANDLE) {
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "Failed to create the VMA allocator");
        }
    }

    vk::raii::ImageView VulkanContext::CreateImageView(
        vk::Image image, vk::Format format, vk::ImageAspectFlags aspect, uint32_t mipLevels,
        vk::ImageViewType viewType, uint32_t layerCount) const {
        vk::ImageViewCreateInfo viewInfo{};
        viewInfo.image = image;
        viewInfo.viewType = viewType;
        viewInfo.format = format;
        viewInfo.subresourceRange = vk::ImageSubresourceRange{aspect, 0, mipLevels, 0, layerCount};
        return vk::raii::ImageView(m_device, viewInfo);
    }

    vk::raii::CommandBuffer VulkanContext::BeginSingleTimeCommands() const {
        vk::CommandBufferAllocateInfo allocInfo{};
        allocInfo.commandPool = *m_commandPool;
        allocInfo.level = vk::CommandBufferLevel::ePrimary;
        allocInfo.commandBufferCount = 1;

        vk::raii::CommandBuffers buffers(m_device, allocInfo);
        vk::raii::CommandBuffer commandBuffer = std::move(buffers.front());

        vk::CommandBufferBeginInfo beginInfo{};
        beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
        commandBuffer.begin(beginInfo);
        return commandBuffer;
    }

    void VulkanContext::EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer) const {
        commandBuffer.end();

        vk::SubmitInfo submitInfo{};
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &*commandBuffer;
        m_graphicsQueue.submit(submitInfo, nullptr);
        m_graphicsQueue.waitIdle();
    }

    void VulkanContext::CopyBuffer(vk::Buffer src, vk::Buffer dst, vk::DeviceSize size) const {
        auto commandBuffer = BeginSingleTimeCommands();
        commandBuffer.copyBuffer(src, dst, vk::BufferCopy{0, 0, size});
        EndSingleTimeCommands(commandBuffer);
    }

} // namespace rhi::VK
