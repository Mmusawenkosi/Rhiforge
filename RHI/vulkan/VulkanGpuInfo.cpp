// SPDX-License-Identifier: Apache-2.0
#include "VulkanGpuInfo.hpp"

#include <algorithm>
#include <cstdio>
#include <set>
#include <sstream>
#include <string>

namespace rhi::VK {
    namespace {
        std::string VendorName(uint32_t id) {
            switch (id) {
                case 0x10DE: return "NVIDIA";
                case 0x1002: return "AMD";
                case 0x8086: return "Intel";
                case 0x13B5: return "ARM (Mali)";
                case 0x5143: return "Qualcomm (Adreno)";
                case 0x106B: return "Apple";
                case 0x1010: return "Imagination (PowerVR)";
                case 0x10005: return "Mesa";
                default: {
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "Unknown (0x%04X)", id);
                    return buf;
                }
            }
        }

        std::string ApiVersionString(uint32_t v) {
            return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." + std::to_string(VK_API_VERSION_PATCH(v));
        }

        // Driver versions are vendor-specific bit packings.
        std::string DriverVersionString(uint32_t vendor, uint32_t v) {
            char buf[64];
            if (vendor == 0x10DE) { // NVIDIA: 10.8.8.6
                std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (v >> 22) & 0x3FF, (v >> 14) & 0xFF, (v >> 6) & 0xFF, v & 0x3F);
            } else if (vendor == 0x8086) { // Intel (Windows): 18.14
                std::snprintf(buf, sizeof(buf), "%u.%u", v >> 14, v & 0x3FFF);
            } else {
                return ApiVersionString(v);
            }
            return buf;
        }

        std::string Mib(vk::DeviceSize bytes) { return std::to_string(bytes / (1024ull * 1024ull)) + " MiB"; }

        template <typename T>
        std::string Str(const T& v) { std::ostringstream os; os << v; return os.str(); }

        // Curated extensions people ask "does my GPU have X?" about.
        const char* const kNotableExtensions[] = {
            "VK_KHR_swapchain", "VK_KHR_portability_subset", "VK_KHR_dynamic_rendering_local_read", "VK_KHR_maintenance5",
            "VK_KHR_push_descriptor", "VK_KHR_fragment_shading_rate", "VK_KHR_present_wait", "VK_KHR_present_id",
            "VK_KHR_acceleration_structure", "VK_KHR_ray_tracing_pipeline", "VK_KHR_ray_query", "VK_KHR_deferred_host_operations",
            "VK_EXT_mesh_shader", "VK_EXT_descriptor_buffer", "VK_EXT_shader_object", "VK_EXT_extended_dynamic_state3",
            "VK_EXT_memory_budget", "VK_EXT_memory_priority", "VK_EXT_conditional_rendering", "VK_EXT_swapchain_maintenance1",
            "VK_EXT_hdr_metadata", "VK_EXT_calibrated_timestamps", "VK_EXT_device_fault", "VK_EXT_robustness2",
            "VK_EXT_fragment_density_map", "VK_EXT_line_rasterization", "VK_EXT_mutable_descriptor_type", "VK_EXT_pageable_device_local_memory",
            "VK_NV_mesh_shader", "VK_NV_device_generated_commands", "VK_AMD_shader_core_properties", "VK_KHR_video_decode_queue",
        };
    }

    GpuInfo BuildGpuInfo(const VulkanContext& ctx) {
        const vk::raii::PhysicalDevice& pd = ctx.GetPhysicalDevice();
        GpuInfo info;
        info.api = GraphicsAPI::Vulkan;

        // ---- identity ------------------------------------------------------------------
        auto propsChain = pd.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceVulkan11Properties, vk::PhysicalDeviceVulkan12Properties>();
        const vk::PhysicalDeviceProperties& props = propsChain.get<vk::PhysicalDeviceProperties2>().properties;
        const auto& p11 = propsChain.get<vk::PhysicalDeviceVulkan11Properties>();
        const auto& p12 = propsChain.get<vk::PhysicalDeviceVulkan12Properties>();
        const vk::PhysicalDeviceLimits& lim = props.limits;

        info.deviceName = props.deviceName.data();
        info.vendor = VendorName(props.vendorID);
        info.deviceType = vk::to_string(props.deviceType);
        info.apiVersion = "Vulkan " + ApiVersionString(props.apiVersion);
        info.driver = DriverVersionString(props.vendorID, props.driverVersion);
        if (p12.driverName[0] != '\0') {
            info.driver += std::string(" (") + p12.driverName.data();
            if (p12.driverInfo[0] != '\0') info.driver += std::string(" ") + p12.driverInfo.data();
            info.driver += ")";
        }

        // ---- properties / limits ---------------------------------------------------------
        {
            GpuPropertyGroup g{"Device", {}};
            auto add = [&](const char* k, const std::string& v) { g.items.emplace_back(k, v); };
            add("vendorID / deviceID", Str(props.vendorID) + " / " + Str(props.deviceID));
            add("conformance", Str(int(p12.conformanceVersion.major)) + "." + Str(int(p12.conformanceVersion.minor)) + "." +
                               Str(int(p12.conformanceVersion.subminor)) + "." + Str(int(p12.conformanceVersion.patch)));
            add("subgroupSize", Str(p11.subgroupSize));
            add("enabled instance extensions", [&] { std::string s; for (const auto& e : ctx.GetEnabledInstanceExtensions()) s += (s.empty() ? "" : ", ") + e; return s; }());
            add("validation layers", ctx.ValidationEnabled() ? "enabled" : "disabled");
            info.propertyGroups.push_back(std::move(g));
        }
        {
            GpuPropertyGroup g{"Limits", {}};
            auto add = [&](const char* k, const auto& v) { g.items.emplace_back(k, Str(v)); };
            add("maxImageDimension2D", lim.maxImageDimension2D);
            add("maxImageDimension3D", lim.maxImageDimension3D);
            add("maxImageDimensionCube", lim.maxImageDimensionCube);
            add("maxImageArrayLayers", lim.maxImageArrayLayers);
            add("maxFramebufferWidth x Height", Str(lim.maxFramebufferWidth) + " x " + Str(lim.maxFramebufferHeight));
            add("maxColorAttachments", lim.maxColorAttachments);
            add("maxFragmentOutputAttachments", lim.maxFragmentOutputAttachments);
            add("maxVertexInputAttributes", lim.maxVertexInputAttributes);
            add("maxBoundDescriptorSets", lim.maxBoundDescriptorSets);
            add("maxPushConstantsSize", lim.maxPushConstantsSize);
            add("maxUniformBufferRange", lim.maxUniformBufferRange);
            add("maxStorageBufferRange", lim.maxStorageBufferRange);
            add("minUniformBufferOffsetAlignment", lim.minUniformBufferOffsetAlignment);
            add("maxSamplerAnisotropy", lim.maxSamplerAnisotropy);
            add("maxViewports", lim.maxViewports);
            add("maxComputeSharedMemorySize", lim.maxComputeSharedMemorySize);
            add("maxComputeWorkGroupInvocations", lim.maxComputeWorkGroupInvocations);
            add("maxComputeWorkGroupCount", Str(lim.maxComputeWorkGroupCount[0]) + " x " + Str(lim.maxComputeWorkGroupCount[1]) + " x " + Str(lim.maxComputeWorkGroupCount[2]));
            add("maxComputeWorkGroupSize", Str(lim.maxComputeWorkGroupSize[0]) + " x " + Str(lim.maxComputeWorkGroupSize[1]) + " x " + Str(lim.maxComputeWorkGroupSize[2]));
            add("timestampPeriod (ns)", lim.timestampPeriod);
            info.propertyGroups.push_back(std::move(g));
        }
        {
            GpuPropertyGroup g{"Memory", {}};
            const vk::PhysicalDeviceMemoryProperties mem = pd.getMemoryProperties();
            for (uint32_t i = 0; i < mem.memoryHeapCount; ++i) {
                const bool local = static_cast<bool>(mem.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal);
                g.items.emplace_back("heap " + Str(i), Mib(mem.memoryHeaps[i].size) + (local ? "  (device local)" : "  (host)"));
            }
            g.items.emplace_back("memory types", Str(mem.memoryTypeCount));
            info.propertyGroups.push_back(std::move(g));
        }

        const bool haveSurface = ctx.HasSurface();
        {
            GpuPropertyGroup g{"Queue families", {}};
            const auto families = pd.getQueueFamilyProperties();
            for (uint32_t i = 0; i < families.size(); ++i) {
                std::string v = vk::to_string(families[i].queueFlags) + " x" + Str(families[i].queueCount);
                if (haveSurface) v += pd.getSurfaceSupportKHR(i, *ctx.GetSurface()) ? "  (can present)" : "";
                if (i == ctx.GetGraphicsQueueIndex()) v += "  <- used";
                g.items.emplace_back("family " + Str(i), v);
            }
            info.propertyGroups.push_back(std::move(g));
        }

        // ---- features: every flag, supported or not --------------------------------------------
        const std::set<std::string> enabled(ctx.GetEnabledFeatures().begin(), ctx.GetEnabledFeatures().end());
        auto chain = pd.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan11Features, vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features>();
        const vk::PhysicalDeviceFeatures& f10 = chain.get<vk::PhysicalDeviceFeatures2>().features;
        const auto& f11 = chain.get<vk::PhysicalDeviceVulkan11Features>();
        const auto& f12 = chain.get<vk::PhysicalDeviceVulkan12Features>();
        const auto& f13 = chain.get<vk::PhysicalDeviceVulkan13Features>();

#define RHI_VKF(obj, member) g->features.push_back({#member, (obj).member != 0, enabled.count(#member) != 0})
        auto newGroup = [&](const char* title) { info.featureGroups.push_back({title, {}}); return &info.featureGroups.back(); };

        {
            auto* g = newGroup("Vulkan 1.0 core features");
            RHI_VKF(f10, robustBufferAccess); RHI_VKF(f10, fullDrawIndexUint32); RHI_VKF(f10, imageCubeArray);
            RHI_VKF(f10, independentBlend); RHI_VKF(f10, geometryShader); RHI_VKF(f10, tessellationShader);
            RHI_VKF(f10, sampleRateShading); RHI_VKF(f10, dualSrcBlend); RHI_VKF(f10, logicOp);
            RHI_VKF(f10, multiDrawIndirect); RHI_VKF(f10, drawIndirectFirstInstance); RHI_VKF(f10, depthClamp);
            RHI_VKF(f10, depthBiasClamp); RHI_VKF(f10, fillModeNonSolid); RHI_VKF(f10, depthBounds);
            RHI_VKF(f10, wideLines); RHI_VKF(f10, largePoints); RHI_VKF(f10, alphaToOne);
            RHI_VKF(f10, multiViewport); RHI_VKF(f10, samplerAnisotropy); RHI_VKF(f10, textureCompressionETC2);
            RHI_VKF(f10, textureCompressionASTC_LDR); RHI_VKF(f10, textureCompressionBC); RHI_VKF(f10, occlusionQueryPrecise);
            RHI_VKF(f10, pipelineStatisticsQuery); RHI_VKF(f10, vertexPipelineStoresAndAtomics); RHI_VKF(f10, fragmentStoresAndAtomics);
            RHI_VKF(f10, shaderTessellationAndGeometryPointSize); RHI_VKF(f10, shaderImageGatherExtended);
            RHI_VKF(f10, shaderStorageImageExtendedFormats); RHI_VKF(f10, shaderStorageImageMultisample);
            RHI_VKF(f10, shaderStorageImageReadWithoutFormat); RHI_VKF(f10, shaderStorageImageWriteWithoutFormat);
            RHI_VKF(f10, shaderUniformBufferArrayDynamicIndexing); RHI_VKF(f10, shaderSampledImageArrayDynamicIndexing);
            RHI_VKF(f10, shaderStorageBufferArrayDynamicIndexing); RHI_VKF(f10, shaderStorageImageArrayDynamicIndexing);
            RHI_VKF(f10, shaderClipDistance); RHI_VKF(f10, shaderCullDistance); RHI_VKF(f10, shaderFloat64);
            RHI_VKF(f10, shaderInt64); RHI_VKF(f10, shaderInt16); RHI_VKF(f10, shaderResourceResidency);
            RHI_VKF(f10, shaderResourceMinLod); RHI_VKF(f10, sparseBinding); RHI_VKF(f10, sparseResidencyBuffer);
            RHI_VKF(f10, sparseResidencyImage2D); RHI_VKF(f10, sparseResidencyImage3D); RHI_VKF(f10, sparseResidency2Samples);
            RHI_VKF(f10, sparseResidency4Samples); RHI_VKF(f10, sparseResidency8Samples); RHI_VKF(f10, sparseResidency16Samples);
            RHI_VKF(f10, sparseResidencyAliased); RHI_VKF(f10, variableMultisampleRate); RHI_VKF(f10, inheritedQueries);
        }
        {
            auto* g = newGroup("Vulkan 1.1 features");
            RHI_VKF(f11, storageBuffer16BitAccess); RHI_VKF(f11, uniformAndStorageBuffer16BitAccess); RHI_VKF(f11, storagePushConstant16);
            RHI_VKF(f11, storageInputOutput16); RHI_VKF(f11, multiview); RHI_VKF(f11, multiviewGeometryShader);
            RHI_VKF(f11, multiviewTessellationShader); RHI_VKF(f11, variablePointersStorageBuffer); RHI_VKF(f11, variablePointers);
            RHI_VKF(f11, protectedMemory); RHI_VKF(f11, samplerYcbcrConversion); RHI_VKF(f11, shaderDrawParameters);
        }
        {
            auto* g = newGroup("Vulkan 1.2 features");
            RHI_VKF(f12, samplerMirrorClampToEdge); RHI_VKF(f12, drawIndirectCount); RHI_VKF(f12, storageBuffer8BitAccess);
            RHI_VKF(f12, uniformAndStorageBuffer8BitAccess); RHI_VKF(f12, storagePushConstant8); RHI_VKF(f12, shaderBufferInt64Atomics);
            RHI_VKF(f12, shaderSharedInt64Atomics); RHI_VKF(f12, shaderFloat16); RHI_VKF(f12, shaderInt8);
            RHI_VKF(f12, descriptorIndexing); RHI_VKF(f12, shaderInputAttachmentArrayDynamicIndexing);
            RHI_VKF(f12, shaderUniformTexelBufferArrayDynamicIndexing); RHI_VKF(f12, shaderStorageTexelBufferArrayDynamicIndexing);
            RHI_VKF(f12, shaderUniformBufferArrayNonUniformIndexing); RHI_VKF(f12, shaderSampledImageArrayNonUniformIndexing);
            RHI_VKF(f12, shaderStorageBufferArrayNonUniformIndexing); RHI_VKF(f12, shaderStorageImageArrayNonUniformIndexing);
            RHI_VKF(f12, shaderInputAttachmentArrayNonUniformIndexing); RHI_VKF(f12, shaderUniformTexelBufferArrayNonUniformIndexing);
            RHI_VKF(f12, shaderStorageTexelBufferArrayNonUniformIndexing); RHI_VKF(f12, descriptorBindingUniformBufferUpdateAfterBind);
            RHI_VKF(f12, descriptorBindingSampledImageUpdateAfterBind); RHI_VKF(f12, descriptorBindingStorageImageUpdateAfterBind);
            RHI_VKF(f12, descriptorBindingStorageBufferUpdateAfterBind); RHI_VKF(f12, descriptorBindingUniformTexelBufferUpdateAfterBind);
            RHI_VKF(f12, descriptorBindingStorageTexelBufferUpdateAfterBind); RHI_VKF(f12, descriptorBindingUpdateUnusedWhilePending);
            RHI_VKF(f12, descriptorBindingPartiallyBound); RHI_VKF(f12, descriptorBindingVariableDescriptorCount);
            RHI_VKF(f12, runtimeDescriptorArray); RHI_VKF(f12, samplerFilterMinmax); RHI_VKF(f12, scalarBlockLayout);
            RHI_VKF(f12, imagelessFramebuffer); RHI_VKF(f12, uniformBufferStandardLayout); RHI_VKF(f12, shaderSubgroupExtendedTypes);
            RHI_VKF(f12, separateDepthStencilLayouts); RHI_VKF(f12, hostQueryReset); RHI_VKF(f12, timelineSemaphore);
            RHI_VKF(f12, bufferDeviceAddress); RHI_VKF(f12, bufferDeviceAddressCaptureReplay); RHI_VKF(f12, bufferDeviceAddressMultiDevice);
            RHI_VKF(f12, vulkanMemoryModel); RHI_VKF(f12, vulkanMemoryModelDeviceScope); RHI_VKF(f12, vulkanMemoryModelAvailabilityVisibilityChains);
            RHI_VKF(f12, shaderOutputViewportIndex); RHI_VKF(f12, shaderOutputLayer); RHI_VKF(f12, subgroupBroadcastDynamicId);
        }
        {
            auto* g = newGroup("Vulkan 1.3 features");
            RHI_VKF(f13, robustImageAccess); RHI_VKF(f13, inlineUniformBlock); RHI_VKF(f13, descriptorBindingInlineUniformBlockUpdateAfterBind);
            RHI_VKF(f13, pipelineCreationCacheControl); RHI_VKF(f13, privateData); RHI_VKF(f13, shaderDemoteToHelperInvocation);
            RHI_VKF(f13, shaderTerminateInvocation); RHI_VKF(f13, subgroupSizeControl); RHI_VKF(f13, computeFullSubgroups);
            RHI_VKF(f13, synchronization2); RHI_VKF(f13, textureCompressionASTC_HDR); RHI_VKF(f13, shaderZeroInitializeWorkgroupMemory);
            RHI_VKF(f13, dynamicRendering); RHI_VKF(f13, shaderIntegerDotProduct); RHI_VKF(f13, maintenance4);
        }
#if defined(VK_API_VERSION_1_4)
        {
            // Queried on 1.4 devices only; older ones list every flag as unsupported.
            vk::PhysicalDeviceVulkan14Features f14{};
            if (pd.getProperties().apiVersion >= VK_API_VERSION_1_4) {
                f14 = pd.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan14Features>()
                          .get<vk::PhysicalDeviceVulkan14Features>();
            }
            auto* g = newGroup("Vulkan 1.4 features");
            RHI_VKF(f14, globalPriorityQuery); RHI_VKF(f14, shaderSubgroupRotate); RHI_VKF(f14, shaderSubgroupRotateClustered);
            RHI_VKF(f14, shaderFloatControls2); RHI_VKF(f14, shaderExpectAssume); RHI_VKF(f14, rectangularLines);
            RHI_VKF(f14, bresenhamLines); RHI_VKF(f14, smoothLines); RHI_VKF(f14, stippledRectangularLines);
            RHI_VKF(f14, stippledBresenhamLines); RHI_VKF(f14, stippledSmoothLines); RHI_VKF(f14, vertexAttributeInstanceRateDivisor);
            RHI_VKF(f14, vertexAttributeInstanceRateZeroDivisor); RHI_VKF(f14, indexTypeUint8); RHI_VKF(f14, dynamicRenderingLocalRead);
            RHI_VKF(f14, maintenance5); RHI_VKF(f14, maintenance6); RHI_VKF(f14, pipelineProtectedAccess);
            RHI_VKF(f14, pipelineRobustness); RHI_VKF(f14, hostImageCopy); RHI_VKF(f14, pushDescriptor);
        }
#endif
#undef RHI_VKF

        // ---- MSAA: which sample counts work for colour AND depth framebuffers --------------------
        {
            auto* g = newGroup("Framebuffer sample counts (MSAA)");
            const vk::SampleCountFlags both = lim.framebufferColorSampleCounts & lim.framebufferDepthSampleCounts;
            const std::pair<vk::SampleCountFlagBits, const char*> counts[] = {
                {vk::SampleCountFlagBits::e1, "1x (no MSAA)"}, {vk::SampleCountFlagBits::e2, "2x"}, {vk::SampleCountFlagBits::e4, "4x"},
                {vk::SampleCountFlagBits::e8, "8x"}, {vk::SampleCountFlagBits::e16, "16x"}, {vk::SampleCountFlagBits::e32, "32x"},
                {vk::SampleCountFlagBits::e64, "64x"}};
            for (const auto& [flag, name] : counts) {
                g->features.push_back({name, static_cast<bool>(both & flag), flag == ctx.GetSampleCount()});
            }
        }

        // ---- presentation ------------------------------------------------------------------------
        if (haveSurface) {
            auto* g = newGroup("Present modes (this surface)");
            const auto modes = pd.getSurfacePresentModesKHR(*ctx.GetSurface());
            auto has = [&](vk::PresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
            const std::pair<vk::PresentModeKHR, const char*> all[] = {
                {vk::PresentModeKHR::eFifo, "FIFO (vsync, always available)"}, {vk::PresentModeKHR::eMailbox, "MAILBOX (low-latency vsync)"},
                {vk::PresentModeKHR::eImmediate, "IMMEDIATE (no vsync, may tear)"}, {vk::PresentModeKHR::eFifoRelaxed, "FIFO_RELAXED"},
                {vk::PresentModeKHR::eSharedDemandRefresh, "SHARED_DEMAND_REFRESH"}, {vk::PresentModeKHR::eSharedContinuousRefresh, "SHARED_CONTINUOUS_REFRESH"}};
            for (const auto& [mode, name] : all) g->features.push_back({name, has(mode), false});

            GpuPropertyGroup sg{"Surface", {}};
            const auto formats = pd.getSurfaceFormatsKHR(*ctx.GetSurface());
            const auto caps = pd.getSurfaceCapabilitiesKHR(*ctx.GetSurface());
            sg.items.emplace_back("formats", Str(formats.size()));
            sg.items.emplace_back("image count (min / max)", Str(caps.minImageCount) + " / " + (caps.maxImageCount ? Str(caps.maxImageCount) : std::string("unlimited")));
            sg.items.emplace_back("current extent", Str(caps.currentExtent.width) + " x " + Str(caps.currentExtent.height));
            sg.items.emplace_back("current transform", vk::to_string(caps.currentTransform));
            sg.items.emplace_back("supported transforms", vk::to_string(caps.supportedTransforms));
            info.propertyGroups.push_back(std::move(sg));
        }

        // ---- extensions ---------------------------------------------------------------------------
        std::set<std::string> available;
        for (const auto& e : pd.enumerateDeviceExtensionProperties()) available.insert(e.extensionName.data());
        const std::set<std::string> enabledExt(ctx.GetEnabledDeviceExtensions().begin(), ctx.GetEnabledDeviceExtensions().end());

        std::set<std::string> notableNames;
        for (const char* name : kNotableExtensions) {
            notableNames.insert(name);
            info.notableExtensions.push_back({name, available.count(name) != 0, enabledExt.count(name) != 0});
        }
        for (const auto& name : available) {
            if (!notableNames.count(name)) info.otherExtensions.push_back(name);
        }
        return info;
    }
}
