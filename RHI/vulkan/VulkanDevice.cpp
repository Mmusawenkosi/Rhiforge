// SPDX-License-Identifier: Apache-2.0
#include <type_traits>
#include "RHI/Error.hpp"
#include "RHI/vulkan/VulkanDevice.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>

#include "RHI/vulkan/VkBarrierUtil.hpp"
#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/vulkan/VkSpirvSanitize.hpp"
#include "RHI/vulkan/VulkanCommandList.hpp"
#include "RHI/vulkan/VulkanSwapchainImpl.hpp"
#include "RHI/Log.hpp"
#include "RHI/vulkan/VulkanGpuInfo.hpp"

namespace rhi::Vk {
    // A global memory barrier in the upload batch. The 1.0 call, so it works on every tier and queue.
    static void UploadBarrier(const vk::raii::CommandBuffer& cb, vk::PipelineStageFlags srcStage, vk::AccessFlags srcAccess,
                              vk::PipelineStageFlags dstStage, vk::AccessFlags dstAccess) {
        vk::MemoryBarrier barrier{};
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        cb.pipelineBarrier(srcStage, dstStage, {}, vk::ArrayProxy<const vk::MemoryBarrier>(1, &barrier),
            vk::ArrayProxy<const vk::BufferMemoryBarrier>(0, nullptr), vk::ArrayProxy<const vk::ImageMemoryBarrier>(0, nullptr));
    }

    namespace {
        constexpr uint32_t kSpirvMagic = 0x07230203;
    }

    std::unique_ptr<IDevice> CreateVulkanDevice(const DeviceConfig& config, NativeWindow* window) {
        return std::make_unique<VulkanDevice>(config, window);
    }

    // ------------------------------------------------------------------------------------------------- setup
    VulkanDevice::VulkanDevice(const DeviceConfig& config, NativeWindow* window) : m_window(window) {
        // config.enableValidation also switches on the Vulkan validation layers here (debug builds).
        // RHI-V1: the explicit API-version request rides through (0 = highest available).
        m_context = std::make_unique<rhi::VK::VulkanContext>(config.enableValidation, window, config.requestedApiVersion);
        // RHI-V3: dynamic rendering stays the primary path; a device without it (any API level,
        // core and KHR spellings both missing) runs the render-pass fallback tier instead of
        // refusing to start. The tier decides beginRendering vs VkRenderPass and sync2 vs
        // legacy barriers; Caps::dynamicRendering / .synchronization2 tell the renderer which.
        m_dynamicRendering = m_context->HasDynamicRendering();
        m_sync2 = m_context->HasSynchronization2();
        m_hasExtendedDynamicState = m_context->HasExtendedDynamicState();

        // the depth format every Depth32Float request maps to
        const std::array<vk::Format, 3> depthCandidates = {vk::Format::eD32Sfloat, vk::Format::eD32SfloatS8Uint, vk::Format::eD24UnormS8Uint};
        bool found = false;
        for (vk::Format candidate : depthCandidates) {
            const vk::FormatProperties props = m_context->GetPhysicalDevice().getFormatProperties(candidate);
            if (props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eDepthStencilAttachment) { m_depthFormat = candidate; found = true; break; }
        }
        if (!found) throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "The Vulkan device offers no usable depth format");

        for (uint32_t i = 0; i < kFramesInFlight; ++i) {
            m_acquireSemaphores.emplace_back(m_context->GetDevice(), vk::SemaphoreCreateInfo{});
            vk::FenceCreateInfo fenceInfo{};
            fenceInfo.flags = vk::FenceCreateFlagBits::eSignaled; // the first frame must not block
            m_frameFences.emplace_back(m_context->GetDevice(), fenceInfo);
        }
        m_pipelineCachePath = config.pipelineCachePath;
        LoadPipelineCache();
        FillCaps();
    }

    VulkanDevice::~VulkanDevice() {
        try { StopPipelineWorker(); } catch (...) {} // drains the compile queue BEFORE the context goes away
        try { WaitIdle(); } catch (...) {}
        try { SavePipelineCache(); } catch (...) {} // before the members (cache, context) go away
        try { FreeVmaTeardown(); } catch (...) {}   // vmaDestroy* for what only explicit frees release
    }

    // The last defense for VMA's "Some allocations were not freed before destruction of this
    // memory block" assert: the staging ring's blocks and every record still alive in the handle
    // pools hold VMA allocations that ONLY explicit vmaDestroy* calls release — a renderer
    // switch tears the device down while the game's assets are still live (they rebuild on the
    // new backend), and the staging ring is engine-invisible either way. Runs after WaitIdle
    // (nothing is in flight, so freeing is safe) and BEFORE the members die: ~VulkanContext's
    // vmaDestroyAllocator runs last of all.
    void VulkanDevice::FreeVmaTeardown() {
        if (!m_context) return;
        VmaAllocator vma = m_context->GetVmaAllocator();
        for (const StagingRing::Block& b : m_staging.blocks)
            vmaDestroyBuffer(vma, b.buffer, b.allocation);
        m_staging.blocks.clear();
        m_buffers.ForEach([vma](BufferHandle, BufferRec& rec) {
            if (rec.buffer) vmaDestroyBuffer(vma, static_cast<VkBuffer>(rec.buffer), rec.allocation);
        });
        m_buffers.Clear();
        m_textures.ForEach([vma](TextureHandle, TextureRec& rec) {
            if (rec.ownedImage) vmaDestroyImage(vma, static_cast<VkImage>(rec.ownedImage), rec.allocation);
        });
        m_textures.Clear(); // external (swapchain) images own nothing; the raiii views die here
    }

    // ---- Phase 1: the async compile worker ------------------------------------------------------
    // One worker thread; only it and the (mutex-guarded) main-thread creations touch the
    // pipeline cache. Callbacks fire on the worker thread — keep them short (hand the handle
    // off to the job system).
    void VulkanDevice::StartPipelineWorker() {
        std::lock_guard<std::mutex> guard(m_pipelineJobsMutex);
        if (m_pipelineWorkerRunning) return;
        m_pipelineWorkerRunning = true;
        try {
            m_pipelineWorker = std::thread(&VulkanDevice::PipelineWorkerLoop, this);
        } catch (const std::system_error&) {
            m_pipelineWorkerRunning = false; // no threads available: the sync fallback in Device.hpp's base stays
        }
    }

    void VulkanDevice::PipelineWorkerLoop() {
        for (;;) {
            AsyncPipelineJob job;
            {
                std::unique_lock<std::mutex> lock(m_pipelineJobsMutex);
                m_pipelineJobsCv.wait(lock, [&] { return !m_pipelineJobs.empty() || !m_pipelineWorkerRunning; });
                if (m_pipelineJobs.empty()) return; // stopped and drained
                job = std::move(m_pipelineJobs.front());
                m_pipelineJobs.erase(m_pipelineJobs.begin());
            }
            PipelineHandle pipeline;
            try {
                pipeline = CreateRenderPipeline(job.desc);
            } catch (...) {
                pipeline = {}; // failed compile: the callback sees the empty handle
            }
            if (job.done) job.done(pipeline);
        }
    }

    void VulkanDevice::StopPipelineWorker() {
        {
            std::lock_guard<std::mutex> guard(m_pipelineJobsMutex);
            if (!m_pipelineWorkerRunning) return;
            m_pipelineWorkerRunning = false;
        }
        m_pipelineJobsCv.notify_all();
        if (m_pipelineWorker.joinable()) m_pipelineWorker.join();
        m_pipelineJobs.clear(); // undelivered jobs: the device is going away, so are their callbacks
    }

    void VulkanDevice::CreateRenderPipelineAsync(const RenderPipelineDesc& desc, std::function<void(PipelineHandle)> done) {
        bool running = false;
        {
            std::lock_guard<std::mutex> guard(m_pipelineJobsMutex);
            running = m_pipelineWorkerRunning;
            if (running) m_pipelineJobs.push_back({RenderPipelineDesc(desc), std::move(done)});
        }
        if (!running) { // no thread available (std::thread failed to spawn): synchronous fallback
            done(CreateRenderPipeline(desc));
            return;
        }
        m_pipelineJobsCv.notify_one();
    }

    // ------------------------------------------------------------------------------------------------- pipeline cache
    // The file is only ever a hint: any problem (missing, truncated, corrupt, another GPU or driver)
    // starts an empty cache and costs a slower first launch - never a failure.
    void VulkanDevice::LoadPipelineCache() {
        const vk::PhysicalDeviceProperties props = m_context->GetPhysicalDevice().getProperties();
        PipelineCacheIdentity identity;
        identity.vendorId = props.vendorID;
        identity.deviceId = props.deviceID;
        std::memcpy(identity.uuid.data(), props.pipelineCacheUUID.data(), identity.uuid.size());

        std::vector<std::byte> file;
        std::span<const std::byte> payload;
        if (!m_pipelineCachePath.empty()) {
            if (!ReadWholeFile(m_pipelineCachePath, file)) {
                RHI_LOG_INFO("Vulkan RHI: no pipeline cache file yet ({})", m_pipelineCachePath);
            } else {
                const PipelineCacheLoad result = UnwrapPipelineCache(file, identity, payload);
                if (result != PipelineCacheLoad::Ok) {
                    RHI_LOG_WARN("Vulkan RHI: ignoring pipeline cache '{}': {}", m_pipelineCachePath, ToString(result));
                    payload = {};
                } else {
                    RHI_LOG_INFO("Vulkan RHI: pipeline cache loaded ({} KiB)", payload.size() / 1024);
                }
            }
        }

        vk::PipelineCacheCreateInfo info{};
        info.initialDataSize = payload.size();
        info.pInitialData = payload.empty() ? nullptr : payload.data();
        try {
            m_pipelineCache = vk::raii::PipelineCache(m_context->GetDevice(), info);
        } catch (const vk::SystemError& e) {
            if (payload.empty()) { RHI_LOG_WARN("Vulkan RHI: cannot create a pipeline cache ({}); pipelines are built uncached", e.what()); return; }
            RHI_LOG_WARN("Vulkan RHI: the driver rejected the cache file ({}); starting empty", e.what());
            info.initialDataSize = 0;
            info.pInitialData = nullptr;
            try { m_pipelineCache = vk::raii::PipelineCache(m_context->GetDevice(), info); }
            catch (const vk::SystemError&) { /* uncached: m_pipelineCache stays null, pipeline creation accepts that */ }
        }
    }

    bool VulkanDevice::SavePipelineCache() {
        if (m_pipelineCachePath.empty() || m_deviceLost || !static_cast<bool>(*m_pipelineCache)) return false;
        std::vector<uint8_t> data;
        try {
            data = m_pipelineCache.getData();
        } catch (const vk::DeviceLostError&) {
            MarkDeviceLost("pipeline cache save");
            return false;
        } catch (const vk::SystemError& e) {
            RHI_LOG_WARN("Vulkan RHI: cannot read the pipeline cache back: {}", e.what());
            return false;
        }
        if (data.empty()) return false;
        const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data.data()), data.size());
        if (!WriteFileAtomic(m_pipelineCachePath, WrapPipelineCache(bytes))) {
            RHI_LOG_WARN("Vulkan RHI: could not write the pipeline cache to '{}'", m_pipelineCachePath);
            return false;
        }
        RHI_LOG_INFO("Vulkan RHI: pipeline cache saved ({} KiB)", data.size() / 1024);
        return true;
    }

    void VulkanDevice::FillCaps() {
        const vk::PhysicalDeviceProperties props = m_context->GetPhysicalDevice().getProperties();
        const vk::PhysicalDeviceLimits& limits = props.limits;
        m_caps.api = GraphicsAPI::Vulkan;
        m_caps.clipDepthZeroToOne = true;
        m_caps.clipYDown = true; // MakeProjection flips Y for Vulkan
        m_caps.minUniformOffsetAlignment = limits.minUniformBufferOffsetAlignment > 0 ? static_cast<uint32_t>(limits.minUniformBufferOffsetAlignment) : 1u;
        m_caps.maxTexture2D = limits.maxImageDimension2D;
        m_caps.maxColorAttachments = std::min<uint32_t>(limits.maxColorAttachments, kMaxColorAttachments);
        // Phase 0: bind groups to the device limit (the plan: "bind groups to the device limit").
        // Vulkan guarantees >= 4; the RHI's portable floor stays 4 and pipelines may use up to this.
        m_caps.maxBindGroups = std::min<uint32_t>(std::max<uint32_t>(limits.maxBoundDescriptorSets, 4u), 8u);
        // sample-count bits equal the counts (1, 2, 4, 8): colour AND depth must support it
        m_caps.msaaMask = static_cast<uint32_t>(limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts) & 0xFu;
        m_caps.copyRowPitchAlignment = 1; // vkCmdCopyBufferToImage takes any row length
        // Compute: core Vulkan (no feature flag); the graphics queue family must also take compute.
        const std::vector<vk::QueueFamilyProperties> families = m_context->GetPhysicalDevice().getQueueFamilyProperties();
        const uint32_t family = m_context->GetGraphicsQueueIndex();
        m_caps.compute = family < families.size() && (families[family].queueFlags & vk::QueueFlagBits::eCompute);
        m_caps.storageBuffers = true;
        m_caps.instancing = true;
        m_caps.anisotropy = m_context->GetPhysicalDevice().getFeatures().samplerAnisotropy == VK_TRUE;
        // R1: the core-1.0 texture-compression features and the async-compute queue discovery.
        const vk::PhysicalDeviceFeatures coreFeatures = m_context->GetPhysicalDevice().getFeatures();
        m_caps.textureCompressionBC = coreFeatures.textureCompressionBC == VK_TRUE;
        m_caps.textureCompressionASTC = coreFeatures.textureCompressionASTC_LDR == VK_TRUE;
        m_caps.asyncCompute = m_context->HasComputeQueue();
        // Phase 1: cross-queue timeline sync and the graphics-pipeline-library probe. The
        // libraries extension is REPORTED here (a renderer can key its fast-link strategy off
        // it); enabling it is opt-in, the async compile worker works without it.
        m_caps.timelineSemaphore = m_context->HasTimelineSemaphore();
        // Phase 2 / 3: the capability surface the renderers gate on. The three probe-only
        // flags (shading rate, ray tracing, mesh shaders) come from the device extension list;
        // bindless / indirect-count come from the enabled 1.2 feature chain.
        m_caps.bindless = m_context->HasBindless();
        m_caps.indirectCount = m_context->HasDrawIndirectCount();
        m_caps.dispatchIndirect = m_caps.compute; // vkCmdDispatchIndirect is core (needs a compute queue)
        m_caps.memoryBudget = m_context->HasMemoryBudget();
        m_caps.hdr10Output = m_context->HasColorspaceExtension();
        {
            const auto props2 = m_context->GetPhysicalDevice()
                .getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceVulkan12Properties>();
            const vk::PhysicalDeviceVulkan12Properties& p12 = props2.template get<vk::PhysicalDeviceVulkan12Properties>();
            m_caps.maxBindlessResources = p12.maxPerStageDescriptorUpdateAfterBindSampledImages;
            // sparseResidencyImage2D is a core FEATURE; the virtual address space is a limit
            m_caps.sparseResidency = coreFeatures.sparseResidencyImage2D == VK_TRUE
                                  && props2.template get<vk::PhysicalDeviceProperties2>().properties.limits.sparseAddressSpaceSize > (1ull << 30);
        }
        for (const vk::ExtensionProperties& e : m_context->GetPhysicalDevice().enumerateDeviceExtensionProperties()) {
            const std::string_view name(e.extensionName);
            if (name == "VK_EXT_graphics_pipeline_library") m_caps.pipelineLibraries = true;
            else if (name == "VK_KHR_fragment_shading_rate") m_caps.fragmentShadingRate = true;
            else if (name == "VK_KHR_ray_query" || name == "VK_KHR_ray_tracing_pipeline") m_caps.rayTracing = true;
            else if (name == "VK_EXT_mesh_shader") m_caps.meshShaders = true;
        }
        // ---- RHI-V1..V4: the version matrix (the request is honoured, the truth is reported) ----
        m_caps.apiVersion = m_context->DeviceApiVersion();
        m_caps.multiview = m_context->HasMultiview();
        m_caps.storageInputOutput16 = m_context->HasStorage16();
        m_caps.bufferDeviceAddress = m_context->HasBufferDeviceAddress();
        m_caps.dynamicRendering = m_dynamicRendering;
        m_caps.synchronization2 = m_sync2;
        m_caps.hostImageCopy = m_context->HasHostImageCopy();
        // M0: dynamic-rendering depth-stencil resolve (sample-zero mode). The render-pass tier
        // resolves colour through a post-pass blit; DEPTH has no such road without
        // VK_KHR_depth_stencil_resolve subpass plumbing, so the caps say no there.
        m_caps.depthResolve = m_dynamicRendering;
        // M0: the graphics queue family's timestampValidBits says whether timestamp queries mean
        // anything on this device (0 = the queue writes no timestamps).
        m_timestampValidBits = family < families.size() ? families[family].timestampValidBits : 0u;
        // Without hostQueryReset a pool cannot legally be reset, so timestamps are off.
        m_caps.timestampQueries = m_timestampValidBits > 0 && m_context->HasHostQueryReset();
        m_caps.pipelineStatistics = m_context->HasPipelineStatistics() && m_context->HasHostQueryReset();
        m_caps.maxPushConstantsSize = limits.maxPushConstantsSize; // M0: the device's real budget (>= 128 always)
        m_caps.indirectDraw = true; // core Vulkan 1.0
        m_caps.indirectFirstInstance = m_context->HasShaderDrawParameters();
        m_caps.readback = true;
        m_caps.maxComputeWorkGroupCount = std::min<uint32_t>(
            std::min<uint32_t>(limits.maxComputeWorkGroupCount[0],
                               std::min<uint32_t>(limits.maxComputeWorkGroupCount[1], limits.maxComputeWorkGroupCount[2])),
            65535u);
    }

    vk::Format VulkanDevice::ResolveFormat(Format f) const {
        if (f == Format::Depth32Float) return m_depthFormat;
        return ToVk(f);
    }

    GpuInfo VulkanDevice::GetGpuInfo() const { return rhi::VK::BuildGpuInfo(*m_context); }

    // ---- RHI-V3: the render-pass tier (traditional VkRenderPass + VkFramebuffer caches) ------
    // One VkRenderPass per attachment configuration (formats / samples / ops). Load/store ops
    // ride the key but are NOT part of render-pass compatibility, so pipelines created against
    // the canonical Clear/Store spelling draw legally inside any op-variant of the same key.
    vk::RenderPass VulkanDevice::GetRenderPassFor(const RenderPassKey& key) {
        const auto it = m_renderPasses.find(key);
        if (it != m_renderPasses.end()) return *it->second;
        std::vector<vk::AttachmentDescription> attachments;
        attachments.reserve(key.colorCount + 1);
        std::vector<vk::AttachmentReference> colorRefs;
        colorRefs.reserve(key.colorCount);
        const vk::SampleCountFlagBits samples = static_cast<vk::SampleCountFlagBits>(key.samples);
        for (uint32_t i = 0; i < key.colorCount; ++i) {
            vk::AttachmentDescription att{};
            att.format = static_cast<vk::Format>(key.color[i]);
            att.samples = samples;
            att.loadOp = static_cast<vk::AttachmentLoadOp>(key.colorLoad[i]);
            att.storeOp = static_cast<vk::AttachmentStoreOp>(key.colorStore[i]);
            att.initialLayout = vk::ImageLayout::eColorAttachmentOptimal; // the tracked barrier already moved the image here
            att.finalLayout = vk::ImageLayout::eColorAttachmentOptimal;
            attachments.push_back(att);
            colorRefs.push_back(vk::AttachmentReference{i, vk::ImageLayout::eColorAttachmentOptimal});
        }
        bool hasDepth = key.depth != VK_FORMAT_UNDEFINED;
        vk::AttachmentReference depthRef{};
        if (hasDepth) {
            vk::AttachmentDescription att{};
            att.format = static_cast<vk::Format>(key.depth);
            att.samples = samples;
            att.loadOp = static_cast<vk::AttachmentLoadOp>(key.depthLoad);
            att.storeOp = static_cast<vk::AttachmentStoreOp>(key.depthStore);
            att.initialLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
            att.finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
            attachments.push_back(att);
            depthRef = vk::AttachmentReference{static_cast<uint32_t>(key.colorCount), vk::ImageLayout::eDepthStencilAttachmentOptimal};
        }
        vk::SubpassDescription subpass{};
        subpass.pipelineBindPoint = vk::PipelineBindPoint::eGraphics;
        subpass.colorAttachmentCount = static_cast<uint32_t>(colorRefs.size());
        subpass.pColorAttachments = colorRefs.data();
        subpass.pDepthStencilAttachment = hasDepth ? &depthRef : nullptr;
        vk::RenderPassCreateInfo rpInfo{};
        rpInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
        rpInfo.pAttachments = attachments.data();
        rpInfo.subpassCount = 1;
        rpInfo.pSubpasses = &subpass;
        vk::raii::RenderPass pass(m_context->GetDevice(), rpInfo);
        vk::RenderPass raw = *pass;
        m_renderPasses.emplace(key, std::move(pass));
        return raw;
    }

    // One VkFramebuffer per (render pass, view set, size). The swapchain purge (below) drops
    // the cached ones when its image views die on a resize.
    vk::Framebuffer VulkanDevice::GetFramebufferFor(const FramebufferKey& key) {
        const auto it = m_framebuffers.find(key);
        if (it != m_framebuffers.end()) return *it->second;
        const std::array<vk::ImageView, kMaxColorAttachments + 1> views = [key]() {
            std::array<vk::ImageView, kMaxColorAttachments + 1> out{};
            for (size_t i = 0; i < out.size(); ++i) out[i] = vk::ImageView(key.views[i]); // VkImageView bits -> vk::ImageView
            return out;
        }();
        vk::FramebufferCreateInfo fbInfo{};
        fbInfo.renderPass = vk::RenderPass(key.pass);
        fbInfo.attachmentCount = key.viewCount;
        fbInfo.pAttachments = views.data();
        fbInfo.width = key.width;
        fbInfo.height = key.height;
        fbInfo.layers = 1;
        vk::raii::Framebuffer fb(m_context->GetDevice(), fbInfo);
        vk::Framebuffer raw = *fb;
        m_framebuffers.emplace(key, std::move(fb));
        return raw;
    }

    void VulkanDevice::PurgeFramebuffers() {
        m_framebuffers.clear(); // the render passes survive: they are keyed by formats, not views
    }

    // RHI-V2: the buffer's VkDeviceAddress (Caps::bufferDeviceAddress). Buffers must have been
    // created with the ShaderDeviceAddress usage; everything else reports 0.
    uint64_t VulkanDevice::BufferDeviceAddress(BufferHandle buffer) const {
        if (!m_context->HasBufferDeviceAddress()) return 0;
        const BufferRec* rec = m_buffers.Get(buffer);
        if (!rec || !HasFlag(rec->usage, BufferUsage::ShaderDeviceAddress)) return 0; // invalid to ask otherwise
        vk::BufferDeviceAddressInfo info{};
        info.buffer = rec->buffer;
        return m_context->GetDevice().getBufferAddress(info);
    }


    NativeDeviceHandles VulkanDevice::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::Vulkan;
        h.instance = static_cast<VkInstance>(*m_context->GetInstance());
        h.adapter = static_cast<VkPhysicalDevice>(*m_context->GetPhysicalDevice());
        h.device = static_cast<VkDevice>(*m_context->GetDevice());
        h.queue = static_cast<VkQueue>(*m_context->GetGraphicsQueue());
        h.queueFamily = m_context->GetGraphicsQueueIndex();
        h.imageCount = m_imageCount;
        // Phase 0: the explicit cross-queue sync handles (raw bits; see Device.hpp).
        if (m_context->HasTimelineSemaphore()) {
            h.timelineSemaphore = reinterpret_cast<uint64_t>(static_cast<VkSemaphore>(*m_context->GetTimelineSemaphore()));
            h.timelineValue = m_context->TimelineValue();
        }
        if (!m_frameFences.empty()) h.frameFence = reinterpret_cast<uint64_t>(static_cast<VkFence>(*m_frameFences[Slot()]));
        if (!m_acquireSemaphores.empty()) h.acquireSemaphore = reinterpret_cast<uint64_t>(static_cast<VkSemaphore>(*m_acquireSemaphores[Slot()]));
        if (!m_renderFinished.empty() && m_acquire.imageIndex < m_renderFinished.size())
            h.renderFinishedSemaphore = reinterpret_cast<uint64_t>(static_cast<VkSemaphore>(*m_renderFinished[m_acquire.imageIndex]));
        if (m_context->HasTransferQueue()) {
            h.transferQueue = reinterpret_cast<uint64_t>(static_cast<VkQueue>(*m_context->GetTransferQueue()));
            h.transferQueueFamily = m_context->GetTransferQueueIndex();
        }
        if (m_context->HasComputeQueue()) {
            h.computeQueue = reinterpret_cast<uint64_t>(static_cast<VkQueue>(*m_context->GetComputeQueue()));
            h.computeQueueFamily = m_context->GetComputeQueueIndex();
        }
        return h;
    }

    // R4: the native view of one texture (RHI/Device.hpp NativeTextureHandles). Only
    // textures resting in the shader-read layout are handed out: that is where every
    // sampled texture settles after its upload barriers, and a caller binding a different
    // layout through the escape hatch would race the tracked state.
    NativeTextureHandles VulkanDevice::GetTextureNative(TextureHandle texture) const {
        NativeTextureHandles out;
        const TextureRec* rec = m_textures.Get(texture);
        if (!rec || !rec->view) return out;
        if (rec->state != Vk::Usage::ShaderRead) return out; // only the sampled resting state
        out.api = GraphicsAPI::Vulkan;
        // Handle BITS: VkImage/VkImageView are pointers on 64-bit but uint64_t on 32-bit (armv7).
        const auto bits = [](auto handle) -> uint64_t {
            if constexpr (std::is_pointer_v<decltype(handle)>) return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
            else return static_cast<uint64_t>(handle);
        };
        out.resource = bits(static_cast<VkImage>(rec->image));
        out.view = bits(static_cast<VkImageView>(rec->view));
        out.layout = static_cast<uint64_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return out;
    }

    // ----------------------------------------------------------------------------------------------- resources
    BufferHandle VulkanDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        BufferRec rec;
        rec.size = d.size;
        rec.usage = d.usage;
        rec.memoryType = d.memory;

        // Caps-first gating (RHI-V2): ShaderDeviceAddress without the feature is invalid Vulkan
        // (and VMA asserts when its allocator flag is missing). When the caps said no, create an
        // ordinary buffer: BufferDeviceAddress() answers 0 for it either way.
        BufferUsage effectiveUsage = d.usage;
        if (!m_context->HasBufferDeviceAddress() && HasFlag(effectiveUsage, BufferUsage::ShaderDeviceAddress)) {
            effectiveUsage = effectiveUsage & ~BufferUsage::ShaderDeviceAddress;
        }

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = static_cast<VkDeviceSize>(d.size);
        bufferInfo.usage = static_cast<VkBufferUsageFlags>(ToVk(effectiveUsage)) | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo allocInfo{};
        VmaAllocationInfo out{}; // pMappedData is filled for the host-visible path only
        if (d.memory == MemoryType::Upload || d.memory == MemoryType::Readback) {
            // Upload: CPU-written every frame. Readback: the same memory, but for GPU -> CPU
            // copies INTO it (CopyBuffer) and CPU reads (ReadBufferSync); nothing writes it from
            // the CPU per frame. Both read and write from the host, so both ask random access;
            // VMA picks host-coherent memory when the heap offers it and keeps the allocation
            // persistently mapped (out.pMappedData).
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            // Upload is only ever WRITTEN by the CPU: sequential-write (write-combined) memory.
            // RANDOM_ACCESS makes VMA prefer HOST_CACHED memory, which on mobile GPUs is
            // NON-coherent: without a flush the GPU read stale vertices (flicker / ghost sprites).
            // Every host write below also calls vmaFlushAllocation, so non-coherent is still correct.
            allocInfo.flags = (d.memory == MemoryType::Upload ? VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                                                              : VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT)
                            | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        } else {
            // device-local; filled through a StagingBuffer (also by WriteBuffer later)
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        }
        VkBuffer raw = VK_NULL_HANDLE;
        const VkResult res = vmaCreateBuffer(m_context->GetVmaAllocator(), &bufferInfo, &allocInfo, &raw, &rec.allocation, &out);
        if (res != VK_SUCCESS) throw rhi::Error(rhi::ErrorCode::OutOfMemory, "Failed to allocate a buffer (VMA)");
        rec.buffer = vk::Buffer(raw);
        rec.mapped = (d.memory == MemoryType::Upload || d.memory == MemoryType::Readback) ? out.pMappedData : nullptr;

        if (!initial.empty()) {
            if (rec.mapped) {
                std::memcpy(rec.mapped, initial.data(), std::min<size_t>(initial.size(), d.size));
                vmaFlushAllocation(m_context->GetVmaAllocator(), rec.allocation, 0, VK_WHOLE_SIZE);
            } else {
                // Phase 0: initial data rides the staging ring + upload batch like every other
                // upload — no blocking one-shot. The fence of the batch retires the ring space.
                const vk::DeviceSize size = std::min<uint64_t>(initial.size(), d.size);
                const auto [host, staging, stagingOffset] = StageWrite(initial.data(), size);
                GuardLoss("buffer upload", [&] {
                    const vk::raii::CommandBuffer& cmd = UploadCommand();
                    cmd.copyBuffer(staging, rec.buffer, vk::BufferCopy{stagingOffset, 0, size});
                });
            }
        }
        return m_buffers.Allocate(std::move(rec));
    }

    void VulkanDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        BufferRec* rec = m_buffers.Get(h);
        if (!rec || data.empty() || offset + data.size() > rec->size) return; // the validation layer reports it
        if (rec->memoryType == MemoryType::Upload) {
            std::memcpy(static_cast<uint8_t*>(rec->mapped) + offset, data.data(), data.size()); // immediate, see Device.hpp
            vmaFlushAllocation(m_context->GetVmaAllocator(), rec->allocation, offset, data.size()); // non-coherent mobile memory
            return;
        }
        // Phase 0: the GpuOnly path is a ring carve + a copy into the ONE upload batch, submitted
        // at the next BeginFrame — no per-call staging buffer, no vkQueueWaitIdle. The fence the
        // batch's submit signals retires the ring space after the frames-in-flight depth.
        const vk::DeviceSize size = data.size();
        const auto [host, staging, stagingOffset] = StageWrite(data.data(), size);
        GuardLoss("buffer write", [&] {
            const vk::raii::CommandBuffer& cmd = UploadCommand();
            // The same bytes may have been copied earlier in this batch.
            UploadBarrier(cmd, vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite,
                vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite);
            cmd.copyBuffer(staging, rec->buffer, vk::BufferCopy{stagingOffset, offset, size});
        });
    }

    // Phase 3 (streaming): ONE mip level of an already-created texture rides the same staging
    // ring + upload batch, with the Phase 0 per-subresource machinery transitioning exactly the
    // given mip window (every layer of it) - the rest of the image is untouched, so an
    // already-sampled texture can gain detail without any re-upload or pipeline stall.
    void VulkanDevice::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        TextureRec* rec = m_textures.Get(h);
        if (!rec || !rec->ownedImage) return; // swapchain images are not writable
        if (mip >= rec->desc.mipLevels) {
            RHI_LOG_ERROR("Vulkan RHI: WriteTextureMip level {} of a {}-level texture", mip, rec->desc.mipLevels);
            return;
        }
        const uint32_t width = std::max(1u, rec->desc.width >> mip);
        const uint32_t height = std::max(1u, rec->desc.height >> mip);
        const uint64_t expected = FormatBytesForExtent(rec->desc.format, width, height);
        if (data.size() != expected) {
            RHI_LOG_ERROR("Vulkan RHI: WriteTextureMip level {} needs {} bytes, got {}", mip, expected, data.size());
            return;
        }
        if (m_deviceLost) return;
        const auto [host, staging, stagingOffset] = StageWrite(data.data(), data.size());
        GuardLoss("mip upload", [&] {
            const vk::raii::CommandBuffer& cmd = UploadCommand();
            const bool crossesQueues = m_context->HasTransferQueue();
            const uint32_t layerCount = rec->desc.dimension == TextureViewDimension::D3 ? 1u : TextureSlices(rec->desc);
            const SubresourceRange window{mip, 1, 0, layerCount};
            const Usage from = rec->subresources.Get(mip, 0); // the window is uniform after the transition below
            if (crossesQueues && from != Usage::Undefined && rec->state == Usage::ShaderRead) {
                // release (graphics -> transfer) the mip window, copy, acquire back - same pair
                // UploadTextureLevel0 rides, narrowed to the window
                const QueueFamilyPair pair = FamiliesOf(QueueTransfer::ReleaseToTransfer,
                    m_context->GetGraphicsQueueIndex(), m_context->GetTransferQueueIndex());
                vk::ImageMemoryBarrier2 release = MakeOwnershipBarrier(rec->image, rec->aspect, mip, 1, from, Usage::TransferDst, pair);
                CmdBarriers(cmd, m_sync2, std::span<const vk::ImageMemoryBarrier2>(&release, 1));
            } else {
                CmdImageBarrierRange(cmd, m_sync2, rec->image, rec->aspect, mip, 1, 0, layerCount, from, Usage::TransferDst);
            }
            rec->subresources.Set(window, Usage::TransferDst);

            vk::BufferImageCopy region{};
            region.bufferOffset = stagingOffset;
            region.bufferRowLength = 0;   // tightly packed
            region.bufferImageHeight = 0;
            region.imageSubresource = vk::ImageSubresourceLayers{rec->aspect, mip, 0, layerCount};
            region.imageOffset = vk::Offset3D{0, 0, 0};
            region.imageExtent = vk::Extent3D{width, height, rec->desc.dimension == TextureViewDimension::D3 ? rec->desc.depth : 1u};
            cmd.copyBufferToImage(staging, rec->image, vk::ImageLayout::eTransferDstOptimal, region);

            if (HasFlag(rec->desc.usage, TextureUsage::Sampled)) {
                if (crossesQueues && from != Usage::Undefined && rec->state == Usage::ShaderRead) {
                    const QueueFamilyPair pair = FamiliesOf(QueueTransfer::AcquireFromTransfer,
                        m_context->GetGraphicsQueueIndex(), m_context->GetTransferQueueIndex());
                    vk::ImageMemoryBarrier2 acquire = MakeOwnershipBarrier(rec->image, rec->aspect, mip, 1, Usage::TransferDst, Usage::ShaderRead, pair);
                    CmdBarriers(cmd, m_sync2, std::span<const vk::ImageMemoryBarrier2>(&acquire, 1));
                } else {
                    CmdImageBarrierRange(cmd, m_sync2, rec->image, rec->aspect, mip, 1, 0, layerCount, Usage::TransferDst, Usage::ShaderRead);
                }
                rec->subresources.Set(window, Usage::ShaderRead);
            }
        });
    }

    // Level 0 from tightly packed rows; the whole image ends sampled (or a copy target if it cannot be sampled).
    // Phase 0: rides the staging ring + the one upload batch (barriers and copy recorded into the
    // batch's command buffer; the submit is FlushUploadBatch's business, never a waitIdle here).
    void VulkanDevice::UploadTextureLevel0(TextureRec& rec, std::span<const std::byte> data) {
        const vk::DeviceSize size = data.size();
        const auto [host, staging, stagingOffset] = StageWrite(data.data(), size);

        const vk::raii::CommandBuffer& cmd = UploadCommand();
        // Phase 0: the ownership pair when the upload runs on the dedicated transfer queue and
        // the texture was last used by graphics. The RELEASE half rides the upload's own submit
        // (transfer family acquires it there); the graphics queue acquires at the next frame
        // submit through the batch's queue-ownership barriers below.
        const bool crossesQueues = m_context->HasTransferQueue();
        if (crossesQueues && rec.state != Usage::Undefined) {
            const QueueFamilyPair pair = FamiliesOf(QueueTransfer::ReleaseToTransfer,
                m_context->GetGraphicsQueueIndex(), m_context->GetTransferQueueIndex());
            vk::ImageMemoryBarrier2 release = MakeOwnershipBarrier(rec.image, rec.aspect, 0, rec.desc.mipLevels, rec.state, Usage::TransferDst, pair);
            CmdBarriers(cmd, m_sync2, std::span<const vk::ImageMemoryBarrier2>(&release, 1));
        } else {
            CmdImageBarrier(cmd, m_sync2, rec.image, rec.aspect, 0, rec.desc.mipLevels, rec.state, Usage::TransferDst);
        }
        rec.subresources.ForceUniform(Usage::TransferDst); // Phase 0: whole-image write, table follows

        // M0: one copy covers every slice - array layers for 2D arrays / cubes, the depth extent for
        // volumes (data covers all slices, as the descriptor contract says).
        const uint32_t layerCount = rec.desc.dimension == TextureViewDimension::D3 ? 1u : TextureSlices(rec.desc);
        const uint32_t depth = rec.desc.dimension == TextureViewDimension::D3 ? rec.desc.depth : 1u;
        vk::BufferImageCopy region{};
        region.bufferOffset = stagingOffset;
        region.bufferRowLength = 0;   // tightly packed
        region.bufferImageHeight = 0;
        region.imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, 0, layerCount};
        region.imageOffset = vk::Offset3D{0, 0, 0};
        region.imageExtent = vk::Extent3D{rec.desc.width, rec.desc.height, depth};
        cmd.copyBufferToImage(staging, rec.image, vk::ImageLayout::eTransferDstOptimal, region);
        rec.state = Usage::TransferDst;

        if (HasFlag(rec.desc.usage, TextureUsage::Sampled)) {
            // Phase 0: hand the image back to graphics when the transfer queue took it — the
            // ACQUIRE half of the pair rides THIS submit (it transfers to the graphics family),
            // so the sampled state is immediately graphics-owned again.
            if (crossesQueues) {
                const QueueFamilyPair pair = FamiliesOf(QueueTransfer::AcquireFromTransfer,
                    m_context->GetGraphicsQueueIndex(), m_context->GetTransferQueueIndex());
                vk::ImageMemoryBarrier2 acquire = MakeOwnershipBarrier(rec.image, rec.aspect, 0, rec.desc.mipLevels, Usage::TransferDst, Usage::ShaderRead, pair);
                CmdBarriers(cmd, m_sync2, std::span<const vk::ImageMemoryBarrier2>(&acquire, 1));
            } else {
                CmdImageBarrier(cmd, m_sync2, rec.image, rec.aspect, 0, rec.desc.mipLevels, Usage::TransferDst, Usage::ShaderRead);
            }
            rec.state = Usage::ShaderRead;
            rec.subresources.ForceUniform(Usage::ShaderRead); // Phase 0
        }
    }

    TextureHandle VulkanDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        TextureRec rec;
        rec.desc = d;
        rec.format = ResolveFormat(d.format);
        if (rec.format == vk::Format::eUndefined) return {};

        const bool depth = IsDepthFormatVk(rec.format);
        rec.aspect = depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
        if (HasStencilVk(rec.format)) rec.aspect |= vk::ImageAspectFlagBits::eStencil; // barriers must name every aspect

        // Mip generation uses linear blits: without support the texture keeps a single level (as the legacy renderer).
        uint32_t mips = std::max(1u, d.mipLevels);
        if (mips > 1) {
            const vk::FormatProperties props = m_context->GetPhysicalDevice().getFormatProperties(rec.format);
            const vk::FormatFeatureFlags needed = vk::FormatFeatureFlagBits::eSampledImageFilterLinear | vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eBlitDst;
            if ((props.optimalTilingFeatures & needed) != needed) mips = 1;
        }
        rec.desc.mipLevels = mips;
        // Phase 0: the per-subresource state table (mips x layers, uniform Undefined start).
        rec.subresources.Init(mips, TextureSlices(d));

        vk::ImageUsageFlags usage = ToVk(d.usage);
        if (!initial.empty()) usage |= vk::ImageUsageFlagBits::eTransferDst;

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        // M0 dimensions: volumes are 3D images; 2D arrays and cubes are layered 2D images
        // (cubes additionally need the cube-compatibility flag).
        const uint32_t slices = TextureSlices(d);
        imageInfo.imageType = d.dimension == TextureViewDimension::D3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        imageInfo.extent = VkExtent3D{d.width, d.height, d.dimension == TextureViewDimension::D3 ? d.depth : 1u};
        imageInfo.mipLevels = mips;
        imageInfo.arrayLayers = d.dimension == TextureViewDimension::D3 ? 1u : slices;
        imageInfo.flags = d.dimension == TextureViewDimension::Cube ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) : 0u;
        imageInfo.format = static_cast<VkFormat>(rec.format);
        imageInfo.samples = static_cast<VkSampleCountFlagBits>(ToVkSamples(d.samples));
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = static_cast<VkImageUsageFlags>(usage);
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE; // render targets / sampled images: device-local
        VkImage rawImage = VK_NULL_HANDLE;
        const VkResult res = vmaCreateImage(m_context->GetVmaAllocator(), &imageInfo, &allocInfo, &rawImage, &rec.allocation, nullptr);
        if (res != VK_SUCCESS) throw rhi::Error(rhi::ErrorCode::OutOfMemory, "Failed to allocate a texture (VMA)");
        rec.ownedImage = vk::Image(rawImage);
        rec.image = rec.ownedImage;

        if (Any(d.usage & (TextureUsage::Sampled | TextureUsage::RenderTarget | TextureUsage::DepthStencil | TextureUsage::Storage))) {
            // the attachment / sampled view carries the stencil aspect too for stencil formats, so
            // the M0 stencil test can write stencil bits through the same depth view (both the
            // depth and the stencil attachment of dynamic rendering point at it)
            const vk::ImageAspectFlags aspect = depth
                ? (HasStencilVk(rec.format) ? (vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil)
                                            : vk::ImageAspectFlagBits::eDepth)
                : vk::ImageAspectFlagBits::eColor;
            // M0: the view type follows the dimension (cube arrays view multiple cubes at once).
            vk::ImageViewType viewType = vk::ImageViewType::e2D;
            uint32_t viewLayers = 1;
            switch (d.dimension) {
                case TextureViewDimension::D2: viewType = vk::ImageViewType::e2D; viewLayers = 1; break;
                case TextureViewDimension::D2Array: viewType = vk::ImageViewType::e2DArray; viewLayers = slices; break;
                case TextureViewDimension::Cube:
                    viewType = slices > 6 ? vk::ImageViewType::eCubeArray : vk::ImageViewType::eCube;
                    viewLayers = slices;
                    break;
                case TextureViewDimension::D3: viewType = vk::ImageViewType::e3D; viewLayers = 1; break;
            }
            rec.ownedView = m_context->CreateImageView(rec.image, rec.format, aspect, mips, viewType, viewLayers);
            rec.view = *rec.ownedView;
        }

        if (!initial.empty()) {
            if (initial.size() != static_cast<size_t>(d.width) * d.height * FormatBytes(d.format) * slices) {
                RHI_LOG_ERROR("Vulkan RHI: initial data of texture '{}' has the wrong size", d.name ? d.name : "");
                return {};
            }
            GuardLoss("texture upload", [&] { UploadTextureLevel0(rec, initial); });
        }
        return m_textures.Allocate(std::move(rec));
    }

    void VulkanDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        TextureRec* rec = m_textures.Get(h);
        if (!rec || rec->external || data.size() != static_cast<size_t>(rec->desc.width) * rec->desc.height * FormatBytes(rec->desc.format) * TextureSlices(rec->desc)) return;
        GuardLoss("texture write", [&] { UploadTextureLevel0(*rec, data); }); // mips 1.. keep their layout; GenerateMipmaps rebuilds them
    }

    std::vector<std::byte> VulkanDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        BufferRec* rec = m_buffers.Get(h);
        if (!rec || !rec->mapped) return {}; // validation reports bad handles / missing caps; GpuOnly buffers have no mapping
        // Phase 0: the caller's copies into this buffer may still sit in the open upload batch
        // (CopyBuffer records into the same ONE batch as uploads). Flush it blocking here so
        // the read observes the copy — the read is the one place the blocking semantic is the
        // contract (GPU -> CPU must be visible when ReadBufferSync returns).
        FlushUploadBatch(/*blockUntilDone=*/true);
        const uint64_t end = size ? std::min<uint64_t>(offset + size, rec->size) : rec->size;
        if (offset >= end) return {};
        std::vector<std::byte> out(static_cast<size_t>(end - offset));
            vmaInvalidateAllocation(m_context->GetVmaAllocator(), rec->allocation, offset, out.size()); // GPU wrote it: drop stale CPU cache lines
            std::memcpy(out.data(), static_cast<const uint8_t*>(rec->mapped) + offset, out.size());
        return out;
    }

    DeviceStats VulkanDevice::GetStats() const {
        DeviceStats s;
        s.buffers = m_buffers.Size();
        s.textures = m_textures.Size();
        s.samplers = m_samplers.Size();
        s.shaders = m_shaders.Size();
        s.bindLayouts = m_bindLayouts.Size();
        s.pipelineLayouts = m_pipelineLayouts.Size();
        s.bindGroups = m_bindGroups.Size();
        s.pipelines = m_pipelines.Size();
        s.computePipelines = m_computePipelines.Size();
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { s.bufferBytes += r.size; });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            uint32_t w = std::max(1u, r.desc.width), h = std::max(1u, r.desc.height);
            for (uint32_t level = 0; level < r.desc.mipLevels; ++level) {
                s.textureBytes += static_cast<uint64_t>(w) * h * FormatBytes(r.desc.format);
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        });
        s.frameIndex = m_frameIndex;
        s.handleGenerationWraps = HandleGenerationWraps();
        return s;
    }

    // Phase 7 diagnostics: one line per live GPU object, in pool-index order. The ValidationDevice
    // decorator feeds these strings into the leak report, so a clean teardown must leave the list
    // empty. Mirrors GetStats(): the pools visit live slots only.
    std::vector<std::string> VulkanDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        auto label = [](const char* kind, uint32_t index, const std::string& detail) {
            std::string line = std::string(kind) + " #" + std::to_string(index);
            if (!detail.empty()) line += ": " + detail;
            return line;
        };
        m_buffers.ForEach([&](BufferHandle h, const BufferRec& r) {
            out.push_back(label("buffer", h.Index(), std::to_string((r.size + 1023) / 1024) + " KiB"));
        });
        m_textures.ForEach([&](TextureHandle h, const TextureRec& r) {
            out.push_back(label("texture", h.Index(),
                                std::to_string(r.desc.width) + "x" + std::to_string(r.desc.height) +
                                    " mip" + std::to_string(r.desc.mipLevels)));
        });
        m_samplers.ForEach([&](SamplerHandle h, const SamplerRec&) { out.push_back(label("sampler", h.Index(), "")); });
        m_shaders.ForEach([&](ShaderHandle h, const ShaderRec&) { out.push_back(label("shader", h.Index(), "")); });
        m_bindLayouts.ForEach([&](BindLayoutHandle h, const BindLayoutRec&) { out.push_back(label("bindLayout", h.Index(), "")); });
        m_pipelineLayouts.ForEach([&](PipelineLayoutHandle h, const PipelineLayoutRec&) { out.push_back(label("pipelineLayout", h.Index(), "")); });
        m_bindGroups.ForEach([&](BindGroupHandle h, const BindGroupRec&) { out.push_back(label("bindGroup", h.Index(), "")); });
        m_pipelines.ForEach([&](PipelineHandle h, const PipelineRec&) { out.push_back(label("renderPipeline", h.Index(), "")); });
        m_computePipelines.ForEach([&](ComputePipelineHandle h, const ComputePipelineRec&) { out.push_back(label("computePipeline", h.Index(), "")); });
        return out;
    }

    // Device loss (driver reset / vk::Device gone), called from the swapchain's present-failure
    // path (VulkanSwapchainImpl::Present catch handlers). The Vulkan objects behind every handle
    // are invalid at this point, so there is nothing to clean up here: log loudly and let the
    // frame path unwind; further GPU work surfaces the loss through the same error path instead
    // of crashing.
    void VulkanDevice::MarkDeviceLost(const char* where) {
        if (m_deviceLost) return; // sticky, and reported once per loss (not once per skipped frame)
        m_deviceLost = true;      // Acquire / Submit / BeginFrame go quiet, Application::RecoverFromDeviceLoss rebuilds the renderer
        RHI_LOG_ERROR("Vulkan RHI: device lost{}{} (GPU reset); GPU resources are no longer valid, frames are skipped until the renderer is rebuilt",
                         where ? " during " : "", where ? where : "");
    }

    template <typename Fn>
    bool VulkanDevice::GuardLoss(const char* where, Fn&& fn) {
        if (m_deviceLost) return false;
        try {
            fn();
            return true;
        } catch (const vk::DeviceLostError&) {
            MarkDeviceLost(where);
            return false;
        }
    }

    uint64_t VulkanDevice::HandleGenerationWraps() const {
        return m_buffers.GenerationWraps() + m_textures.GenerationWraps() + m_samplers.GenerationWraps() +
               m_shaders.GenerationWraps() + m_bindLayouts.GenerationWraps() + m_pipelineLayouts.GenerationWraps() +
               m_bindGroups.GenerationWraps() + m_pipelines.GenerationWraps() + m_computePipelines.GenerationWraps();
    }

    TextureHandle VulkanDevice::RegisterExternalTexture(vk::Image image, vk::ImageView view, const TextureDesc& desc, vk::Format format, bool presentable) {
        TextureRec rec;
        rec.image = image;
        rec.view = view;
        rec.desc = desc;
        rec.format = format;
        rec.external = true;
        rec.presentable = presentable;
        rec.subresources.Init(desc.mipLevels, TextureSlices(desc)); // Phase 0: swapchain images track per-mip too
        return m_textures.Allocate(std::move(rec));
    }

    // ---- M0: query pools ---------------------------------------------------------------------------
    QueryPoolHandle VulkanDevice::CreateQueryPool(const QueryPoolDesc& d) {
        if (d.capacity == 0) return {}; // validation reports why; the raw device just refuses
        vk::QueryPoolCreateInfo info{};
        info.queryCount = d.capacity;
        if (d.kind == QueryKind::Timestamps) {
            if (!m_caps.timestampQueries) return {}; // the queue family has no timestamp counter
            info.queryType = vk::QueryType::eTimestamp;
        } else {
            if (!m_caps.pipelineStatistics) return {};
            info.queryType = vk::QueryType::ePipelineStatistics;
            info.pipelineStatistics = vk::QueryPipelineStatisticFlagBits::eInputAssemblyVertices
                                      | vk::QueryPipelineStatisticFlagBits::eInputAssemblyPrimitives
                                      | vk::QueryPipelineStatisticFlagBits::eVertexShaderInvocations
                                      | vk::QueryPipelineStatisticFlagBits::eFragmentShaderInvocations
                                      | vk::QueryPipelineStatisticFlagBits::eComputeShaderInvocations;
        }
        QueryPoolRec rec;
        rec.desc = d;
        rec.timestampValidBits = m_timestampValidBits;
        rec.pool = vk::raii::QueryPool(m_context->GetDevice(), info);
        if (d.kind == QueryKind::PipelineStatistics) // slots never queried must still be readable
            (*m_context->GetDevice()).resetQueryPool(*rec.pool, 0, d.capacity, *m_context->GetDevice().getDispatcher());
        return m_queryPools.Allocate(std::move(rec));
    }

    std::vector<uint64_t> VulkanDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery, uint32_t count) {
        const QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec || firstQuery >= rec->desc.capacity) return {};
        const uint32_t n = count ? std::min(count, rec->desc.capacity - firstQuery) : rec->desc.capacity - firstQuery;
        std::vector<uint64_t> out(n, 0);
        // Phase 0: the writes may still be in the open upload-batch command buffer — flush it
        // (blocking) so the pool's writes were actually submitted before eWait reads them.
        FlushUploadBatch(/*blockUntilDone=*/true);
        if (rec->desc.kind == QueryKind::PipelineStatistics) {
            // Each query holds five counters (in PipelineStats order) plus an availability word. No
            // eWait: it would never return for a slot that was not queried. Those resolve to zero.
            constexpr uint32_t kWords = kPipelineStatsCounters + 1;
            std::vector<uint64_t> raw(size_t(n) * kWords, 0);
            const vk::Result got = (*m_context->GetDevice()).getQueryPoolResults(
                *rec->pool, firstQuery, n, raw.size() * sizeof(uint64_t), raw.data(), kWords * sizeof(uint64_t),
                vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability,
                *m_context->GetDevice().getDispatcher());
            if (got != vk::Result::eSuccess && got != vk::Result::eNotReady) return {};
            std::vector<uint64_t> counters(size_t(n) * kPipelineStatsCounters, 0);
            for (uint32_t i = 0; i < n; ++i)
                if (raw[size_t(i) * kWords + kPipelineStatsCounters])
                    std::copy_n(raw.begin() + size_t(i) * kWords, kPipelineStatsCounters,
                                counters.begin() + size_t(i) * kPipelineStatsCounters);
            return counters;
        }
        // eWait: the documented contract is "after WaitIdle", so the results are ready; the
        // wait only covers the (already-submitted) query writes.
        // vk::raii::Device wraps only the object-lifetime commands: getQueryPoolResults lives on
        // the plain vk::Device handle (vulkan_funcs.hpp). Dereference the RAII device for the
        // handle and pass its dispatcher so the call goes through the same loader the RAII
        // objects were created with.
        const vk::Result result = (*m_context->GetDevice()).getQueryPoolResults(
            *rec->pool, firstQuery, n, out.size() * sizeof(uint64_t), out.data(), sizeof(uint64_t),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait,
            *m_context->GetDevice().getDispatcher());
        if (result != vk::Result::eSuccess) return {};
        if (rec->desc.kind == QueryKind::Timestamps && rec->timestampValidBits > 0 && rec->timestampValidBits < 64) {
            const uint64_t mask = (1ull << rec->timestampValidBits) - 1; // the upper bits are undefined
            for (uint64_t& v : out) v &= mask;
        }
        if (rec->desc.kind == QueryKind::Timestamps) {
            // Ticks -> nanoseconds (the QueryKind::Timestamps contract). Mobile GPUs tick far slower than 1 ns.
            const double period = m_context->GetPhysicalDevice().getProperties().limits.timestampPeriod;
            for (uint64_t& v : out) v = static_cast<uint64_t>(static_cast<double>(v) * period);
        }
        return out;
    }

    PipelineStats VulkanDevice::ResolveStats(QueryPoolHandle h) {
        PipelineStats sum;
        const QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec || rec->desc.kind != QueryKind::PipelineStatistics) return sum;
        const std::vector<uint64_t> v = ResolveQueryPool(h);
        for (size_t i = 0; i + kPipelineStatsCounters <= v.size(); i += kPipelineStatsCounters) {
            sum.inputVertices += v[i];
            sum.inputPrimitives += v[i + 1];
            sum.vertexInvocations += v[i + 2];
            sum.fragmentInvocations += v[i + 3];
            sum.computeInvocations += v[i + 4];
        }
        return sum;
    }

    void VulkanDevice::ResetQueryPool(QueryPoolHandle h) {
        const QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec) return;
        // Same as ResolveQueryPool above: resetQueryPool is a plain vk::Device member, not RAII.
        (*m_context->GetDevice()).resetQueryPool(*rec->pool, 0, rec->desc.capacity,
            *m_context->GetDevice().getDispatcher()); // Vulkan 1.2 core (the engine's baseline)
    }

    SamplerHandle VulkanDevice::CreateSampler(const SamplerDesc& d) {
        vk::SamplerCreateInfo info{};
        info.magFilter = ToVk(d.magFilter);
        info.minFilter = ToVk(d.minFilter);
        info.mipmapMode = ToVkMip(d.mipFilter);
        info.addressModeU = ToVk(d.addressU);
        info.addressModeV = ToVk(d.addressV);
        info.addressModeW = ToVk(d.addressU);
        info.mipLodBias = 0.0f;
        // Anisotropy only when asked AND supported. (It requires Linear filters: the validation layer enforces it,
        // some drivers otherwise silently override a Nearest magnification filter.)
        const bool aniso = d.maxAnisotropy > 1.0f && m_caps.anisotropy;
        info.anisotropyEnable = aniso ? vk::True : vk::False;
        info.maxAnisotropy = aniso ? d.maxAnisotropy : 1.0f;
        info.compareEnable = vk::False;
        info.compareOp = vk::CompareOp::eAlways;
        info.minLod = 0.0f;
        info.maxLod = 1000.0f; // no clamp: every mip level the texture has
        info.borderColor = vk::BorderColor::eIntOpaqueBlack;
        info.unnormalizedCoordinates = vk::False;
        SamplerRec rec;
        rec.sampler = vk::raii::Sampler(m_context->GetDevice(), info);
        return m_samplers.Allocate(std::move(rec));
    }

    ShaderHandle VulkanDevice::CreateShader(const ShaderDesc& d) {
        if (d.language != ShaderLanguage::SPIRV) {
            RHI_LOG_ERROR("Vulkan RHI: shader '{}' is not SPIR-V", d.name ? d.name : "");
            return {};
        }
        if (d.code.size() < 20 || d.code.size() % 4 != 0) {
            RHI_LOG_ERROR("Vulkan RHI: shader '{}' is not a valid SPIR-V binary (bad size)", d.name ? d.name : "");
            return {};
        }
        std::vector<uint32_t> spirv(d.code.size() / 4); // copy into uint32_t storage: no misaligned reads
        std::memcpy(spirv.data(), d.code.data(), d.code.size());
        if (spirv[0] != kSpirvMagic) {
            RHI_LOG_ERROR("Vulkan RHI: shader '{}' is not a valid SPIR-V binary (bad magic number)", d.name ? d.name : "");
            return {};
        }
        // slangc / spirv-link blobs can carry incomplete OpEntryPoint interface lists (strictly
        // invalid SPIR-V: "Interface variable id X is used by entry point Y, but is not listed as
        // an interface" at vkCreateShaderModule) and undecorated vertex-output Locations ("the
        // previous stage has no Output declared there" at vkCreateGraphicsPipelines). Repair both
        // before upload — see VkSpirvSanitize.hpp.
        if (CompleteSpirvEntryInterfaces(spirv)) {
            RHI_LOG_INFO("Vulkan RHI: shader '{}' had incomplete entry-point interface lists / vertex-output locations, repaired", d.name ? d.name : "");
        }
        vk::ShaderModuleCreateInfo info{};
        info.codeSize = spirv.size() * sizeof(uint32_t);
        info.pCode = spirv.data();
        ShaderRec rec;
        rec.module = vk::raii::ShaderModule(m_context->GetDevice(), info);
        rec.entryPoint = d.entryPoint ? d.entryPoint : "main";
        rec.inputsKnown = SpirvEntryInputLocations(spirv, rec.entryPoint, rec.inputLocations);
        // Phase 1: specialization constants — one packed 32-bit slot per entry, sequential
        // offsets. The SpecializationInfo's pointers go into the record's own vectors, which
        // live as long as the shader handle does (pipeline creation copies by value).
        if (!d.constants.empty()) {
            rec.specData.reserve(d.constants.size());
            for (size_t i = 0; i < d.constants.size(); ++i) {
                const SpecializationConstant& c = d.constants[i];
                rec.specEntries.push_back(vk::SpecializationMapEntry{c.constantId, static_cast<uint32_t>(i * sizeof(uint32_t)), sizeof(uint32_t)});
                if (c.type == SpecializationConstant::Type::Float) {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &c.floatValue, sizeof(bits));
                    rec.specData.push_back(bits);
                } else if (c.type == SpecializationConstant::Type::Bool) {
                    rec.specData.push_back(c.uintValue ? 1u : 0u); // Vulkan booleans are 0/1 ints
                } else {
                    rec.specData.push_back(c.uintValue); // Int: the bit pattern IS the value; UInt: the value
                }
            }
            rec.specInfo.mapEntryCount = static_cast<uint32_t>(rec.specEntries.size());
            rec.specInfo.pMapEntries = rec.specEntries.data();
            rec.specInfo.dataSize = rec.specData.size() * sizeof(uint32_t);
            rec.specInfo.pData = rec.specData.data();
        }
        return m_shaders.Allocate(std::move(rec));
    }

    BindLayoutHandle VulkanDevice::CreateBindLayout(const BindLayoutDesc& d) {
        for (const BindingDesc& b : d.bindings) {
            if (b.type == BindingType::StorageTexture) {
                RHI_LOG_ERROR("Vulkan RHI: bind layout '{}' declares a storage texture; not implemented on Vulkan yet (caps.storageTextures is false)", d.name ? d.name : "");
                return {};
            }
        }
        std::vector<vk::Sampler> immutable;
        immutable.reserve(d.bindings.size()); // pointers into it go into the create info: it must not reallocate
        std::vector<vk::DescriptorSetLayoutBinding> bindings;
        std::vector<vk::DescriptorBindingFlags> bindingFlags;
        BindLayoutRec rec;
        for (size_t index = 0; index < d.bindings.size(); ++index) {
            const BindingDesc& b = d.bindings[index];
            vk::DescriptorSetLayoutBinding binding{};
            binding.binding = b.binding;
            binding.descriptorType = ToVk(b.type, b.dynamicOffset);
            binding.descriptorCount = b.count ? b.count : 1u; // Phase 2: declared array size
            binding.stageFlags = ToVk(b.visibility);
            binding.pImmutableSamplers = nullptr;
            // Phase 2 (bindless): the descriptor-indexing flags need caps.bindless (the device
            // enabled the whole feature group or none of it).
            vk::DescriptorBindingFlags flags{};
            if (b.updateAfterBind || b.partiallyBound || b.variableCount) {
                if (!m_context->HasBindless()) {
                    RHI_LOG_ERROR("Vulkan RHI: bind layout '{}' uses descriptor-indexing flags but the device has no caps.bindless", d.name ? d.name : "");
                    return {};
                }
                if (b.updateAfterBind) flags |= vk::DescriptorBindingFlagBits::eUpdateAfterBind;
                if (b.partiallyBound) flags |= vk::DescriptorBindingFlagBits::ePartiallyBound;
                rec.updateAfterBind |= b.updateAfterBind;
            }
            if (b.variableCount) {
                if (!m_context->HasBindless() || b.count <= 1) {
                    RHI_LOG_ERROR("Vulkan RHI: bind layout '{}' declares a variableCount binding that is not an array (count {})", d.name ? d.name : "", b.count);
                    return {};
                }
                if (rec.variableBinding != ~0u || index + 1 != d.bindings.size()) {
                    RHI_LOG_ERROR("Vulkan RHI: bind layout '{}' declares more than one variableCount binding, or not as the last binding", d.name ? d.name : "");
                    return {};
                }
                flags |= vk::DescriptorBindingFlagBits::eVariableDescriptorCount;
                rec.variableBinding = b.binding;
                rec.variableMax = b.count;
            }
            bindingFlags.push_back(flags);
            if (b.type == BindingType::Sampler && b.staticSampler) {
                const SamplerRec* s = m_samplers.Get(b.staticSampler);
                if (!s) return {};
                immutable.push_back(*s->sampler); // Vulkan has real static samplers: baked into the layout
                binding.pImmutableSamplers = &immutable.back();
            }
            bindings.push_back(binding);
        }
        vk::DescriptorSetLayoutCreateInfo info{};
        info.bindingCount = static_cast<uint32_t>(bindings.size());
        info.pBindings = bindings.data();
        // Phase 2: the binding flags ride the pNext chain (all eNone when nothing is bindless)
        vk::DescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{};
        flagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
        flagsInfo.pBindingFlags = bindingFlags.data();
        info.pNext = &flagsInfo;
        rec.layout = vk::raii::DescriptorSetLayout(m_context->GetDevice(), info);
        rec.desc = d;
        return m_bindLayouts.Allocate(std::move(rec));
    }

    PipelineLayoutHandle VulkanDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        std::vector<vk::DescriptorSetLayout> sets;
        for (BindLayoutHandle h : d.sets) {
            const BindLayoutRec* l = m_bindLayouts.Get(h);
            if (!l) return {};
            sets.push_back(*l->layout);
        }
        // M0: native push constants — one VkPushConstantRange per declared RHI range.
        std::vector<vk::PushConstantRange> pushRanges;
        for (const auto& r : d.pushConstants)
            pushRanges.push_back(vk::PushConstantRange{ToVk(r.stages), r.offset, r.size});
        vk::PipelineLayoutCreateInfo info{};
        info.setLayoutCount = static_cast<uint32_t>(sets.size());
        info.pSetLayouts = sets.data();
        info.pushConstantRangeCount = static_cast<uint32_t>(pushRanges.size());
        info.pPushConstantRanges = pushRanges.data();
        PipelineLayoutRec rec;
        rec.layout = vk::raii::PipelineLayout(m_context->GetDevice(), info);
        rec.setCount = static_cast<uint32_t>(sets.size());
        return m_pipelineLayouts.Allocate(std::move(rec));
    }

    // Pools hold a fixed number of sets (deterministic: no dependence on the driver's out-of-pool-memory
    // error), sized for the worst case of kMaxBindingsPerGroup descriptors per set. Freeable pools back
    // long-lived groups; the transient ones are only ever reset as a whole.
    vk::raii::DescriptorPool VulkanDevice::MakeDescriptorPool(bool freeable) {
        return MakeDescriptorPool(freeable, false);
    }

    // The bindless overload: UPDATE_AFTER_BIND pools cannot free sets individually (the flag
    // pairs with bulk-reset semantics), which is exactly the tables' lifetime - created once,
    // rewritten every frame, alive until the device dies.
    vk::raii::DescriptorPool VulkanDevice::MakeDescriptorPool(bool freeable, bool updateAfterBind) {
        const uint32_t perType = kSetsPerPool * kMaxBindingsPerGroup;
        std::array<vk::DescriptorPoolSize, 6> sizes{{
            {vk::DescriptorType::eUniformBuffer, perType},
            {vk::DescriptorType::eUniformBufferDynamic, perType},
            {vk::DescriptorType::eStorageBuffer, perType},
            {vk::DescriptorType::eStorageBufferDynamic, perType},
            {vk::DescriptorType::eSampledImage, perType},
            {vk::DescriptorType::eSampler, perType}
        }};
        vk::DescriptorPoolCreateInfo poolInfo{};
        if (freeable) poolInfo.flags |= vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet; // vk::raii::DescriptorSet frees itself on destruction
        if (updateAfterBind) poolInfo.flags |= vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind;
        poolInfo.maxSets = kSetsPerPool;
        poolInfo.poolSizeCount = static_cast<uint32_t>(sizes.size());
        poolInfo.pPoolSizes = sizes.data();
        return vk::raii::DescriptorPool(m_context->GetDevice(), poolInfo);
    }

    // Phase 2: a set for an update-after-bind layout (the global texture/buffer tables). The
    // variable-count allocate info narrows the variable binding's array to what the caller
    // actually fills (variableEntries; 0 = the declared maximum from the layout).
    vk::DescriptorSet VulkanDevice::AllocateBindlessSet(vk::DescriptorSetLayout layout, BindGroupRec& rec,
                                                        const BindLayoutRec& layoutRec, uint32_t variableEntries) {
        if (!m_bindlessPool) m_bindlessPool = MakeDescriptorPool(/*freeable=*/false, /*updateAfterBind=*/true);
        vk::DescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = *m_bindlessPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &layout;
        uint32_t counts[1] = {variableEntries ? variableEntries : layoutRec.variableMax};
        vk::DescriptorSetVariableDescriptorCountAllocateInfo variableInfo{};
        vk::DescriptorSet set;
        if (layoutRec.variableBinding != ~0u) {
            variableInfo.descriptorSetCount = 1;
            variableInfo.pDescriptorCounts = counts;
            allocInfo.pNext = &variableInfo;
        }
        vk::raii::DescriptorSets sets(m_context->GetDevice(), allocInfo);
        rec.set = std::move(sets.front());
        rec.transient = false;
        rec.pool = ~0u; // the bindless pool never frees sets individually
        return *rec.set;
    }

    // Long-lived groups: the pool book picks a pool with room (freed sets make room again) and the chain
    // shrinks when a pool drains (see ReleaseSetAccounting).
    vk::DescriptorSet VulkanDevice::AllocateSet(vk::DescriptorSetLayout layout, BindGroupRec& rec) {
        bool createPool = false;
        const uint32_t pool = m_descriptorBook.Acquire(createPool);
        try {
            if (createPool) {
                if (pool >= m_descriptorPools.size()) m_descriptorPools.emplace_back(nullptr);
                m_descriptorPools[pool] = MakeDescriptorPool(true);
            }
            vk::DescriptorSetAllocateInfo allocInfo{};
            allocInfo.descriptorPool = *m_descriptorPools[pool];
            allocInfo.descriptorSetCount = 1;
            allocInfo.pSetLayouts = &layout;
            vk::raii::DescriptorSets sets(m_context->GetDevice(), allocInfo);
            rec.set = std::move(sets.front());
        } catch (...) {
            // The book counted a set that never came to exist: undo that so the accounting stays true.
            if (createPool) m_descriptorBook.Abandon(pool); // the pool may not exist either
            else ReleaseSetAccounting(pool);
            throw;
        }
        rec.pool = pool;
        rec.transient = false;
        return *rec.set;
    }

    // A freed set was just returned to its pool: update the books, and drop the pool if it drained.
    // Safe to destroy then: every set of the pool is already gone and none can be in use by the GPU.
    void VulkanDevice::ReleaseSetAccounting(uint32_t pool) {
        bool destroy = false;
        m_descriptorBook.Release(pool, destroy);
        if (destroy && pool < m_descriptorPools.size()) m_descriptorPools[pool] = vk::raii::DescriptorPool(nullptr);
    }

    // Per-frame groups: bump-allocated from the current frame slot's pools. The raw Vulkan call is
    // deliberate - a vk::raii::DescriptorSet would try to free itself into a pool that is about to be
    // reset (invalid), and the whole point is to skip the per-set free.
    vk::DescriptorSet VulkanDevice::AllocateTransientSet(vk::DescriptorSetLayout layout, BindGroupRec& rec) {
        TransientSlot& slot = m_transient[Slot()];
        bool createPool = false;
        const size_t pool = slot.plan.Acquire(createPool);
        try {
            if (createPool) slot.pools.push_back(MakeDescriptorPool(false));
            vk::DescriptorSetAllocateInfo allocInfo{};
            allocInfo.descriptorPool = *slot.pools[pool];
            allocInfo.descriptorSetCount = 1;
            allocInfo.pSetLayouts = &layout;
            const VkDescriptorSetAllocateInfo rawInfo = allocInfo;
            VkDescriptorSet raw = VK_NULL_HANDLE;
            const vk::raii::Device& device = m_context->GetDevice();
            const VkResult result = device.getDispatcher()->vkAllocateDescriptorSets(static_cast<VkDevice>(*device), &rawInfo, &raw);
            if (result != VK_SUCCESS) throw vk::SystemError(vk::make_error_code(static_cast<vk::Result>(result)), "vkAllocateDescriptorSets (transient)");
            rec.transientSet = vk::DescriptorSet(raw);
        } catch (...) {
            slot.plan.Rollback(); // keep the plan and the pool vector in step
            throw;
        }
        rec.transient = true;
        return rec.transientSet;
    }

    // The frame slot came around and its fence was waited on: the GPU no longer touches any of its
    // transient groups. Drop their handles (so a stale use is caught) and reset the pools in one call each.
    void VulkanDevice::RecycleTransientGroups(uint32_t slotIndex) {
        TransientSlot& slot = m_transient[slotIndex];
        for (const BindGroupHandle h : slot.groups) m_bindGroups.Free(h); // false if it was already Destroy()ed: fine
        slot.groups.clear();
        for (vk::raii::DescriptorPool& pool : slot.pools) pool.reset();
        const size_t trim = slot.plan.Reset();
        for (size_t i = 0; i < trim && !slot.pools.empty(); ++i) slot.pools.pop_back(); // pools the last frame never needed
    }

    void VulkanDevice::RetireBindGroup(BindGroupHandle h) {
        std::optional<BindGroupRec> rec = m_bindGroups.Take(h);
        if (!rec) return;
        if (rec->transient) return; // owns nothing: the slot's pool reset reclaims the set
        auto keep = std::make_shared<BindGroupRec>(std::move(*rec));
        // the GPU may still read the set for up to kFramesInFlight frames: free it then, THEN let the pool drain
        m_deferred.Defer([keep, this]() mutable {
            const uint32_t pool = keep->pool;
            keep.reset(); // ~raii::DescriptorSet frees the set back into its pool
            ReleaseSetAccounting(pool);
        });
    }

    BindGroupHandle VulkanDevice::CreateBindGroup(const BindGroupDesc& d) {
        const BindLayoutRec* layout = m_bindLayouts.Get(d.layout);
        if (!layout) return {};

        // Phase 2: validate EVERYTHING before allocating the set (a bindless set cannot be
        // freed individually, so an entry error must never reach the allocation).
        const uint32_t variableEntries = d.variableCountEntries
            ? d.variableCountEntries
            : (layout->variableBinding != ~0u ? layout->variableMax : 0u);
        for (const BindGroupEntry& e : d.entries) {
            const BindingDesc* bd = nullptr;
            for (const BindingDesc& b : layout->desc.bindings) if (b.binding == e.binding) bd = &b;
            if (!bd) return {};
            if (bd->count > 1 || bd->binding == layout->variableBinding) {
                // array bindings (including the variable one): element bounds + written length
                const uint32_t declared = (bd->binding == layout->variableBinding && d.variableCountEntries) ? d.variableCountEntries : bd->count;
                if (e.arrayElement >= declared) {
                    RHI_LOG_ERROR("Vulkan RHI: bind group '{}' writes array element {} of binding {} (declared {})", d.name ? d.name : "", e.arrayElement, e.binding, declared);
                    return {};
                }
            } else if (e.arrayElement != 0) {
                RHI_LOG_ERROR("Vulkan RHI: bind group '{}' gives an array element for the non-array binding {}", d.name ? d.name : "", e.binding);
                return {};
            }
        }
        // the variable binding's REAL length is exactly what the entries describe
        if (layout->variableBinding != ~0u) {
            uint32_t written = 0;
            for (const BindGroupEntry& e : d.entries) if (e.binding == layout->variableBinding) ++written;
            if (written != variableEntries) {
                RHI_LOG_ERROR("Vulkan RHI: bind group '{}' fills {} entries of the variableCount binding {} but declares {}", d.name ? d.name : "", written, layout->variableBinding, variableEntries);
                return {};
            }
        }

        BindGroupRec rec;
        // allocate AFTER validation: bindless sets (update-after-bind) come from the dedicated
        // pool with the variable descriptor count attached; transient / long-lived as before
        vk::DescriptorSet set;
        if (layout->updateAfterBind) set = AllocateBindlessSet(*layout->layout, rec, *layout, variableEntries);
        else set = d.transient ? AllocateTransientSet(*layout->layout, rec) : AllocateSet(*layout->layout, rec);
        // A bad entry after the allocation must not leak the set or leave the pool books wrong.
        auto fail = [&]() -> BindGroupHandle {
            if (!rec.transient && rec.pool != ~0u) {
                const uint32_t pool = rec.pool;
                rec.set = vk::raii::DescriptorSet(nullptr); // frees the unused set right away (the GPU never saw it)
                ReleaseSetAccounting(pool);
            }
            return {}; // a transient or bindless set is reclaimed with its slot / the device
        };

        // infos first (the writes point into them), writes second
        std::vector<vk::DescriptorBufferInfo> bufferInfos(d.entries.size());
        std::vector<vk::DescriptorImageInfo> imageInfos(d.entries.size());
        std::vector<vk::WriteDescriptorSet> writes;
        for (size_t i = 0; i < d.entries.size(); ++i) {
            const BindGroupEntry& e = d.entries[i];
            const BindingDesc* bd = nullptr;
            for (const BindingDesc& b : layout->desc.bindings) if (b.binding == e.binding) bd = &b;
            if (!bd) return fail();

            vk::WriteDescriptorSet write{};
            write.dstSet = set;
            write.dstBinding = e.binding;
            write.dstArrayElement = e.arrayElement; // Phase 2: the element of the binding's array
            write.descriptorType = ToVk(bd->type, bd->dynamicOffset);
            write.descriptorCount = 1;
            switch (bd->type) {
                case BindingType::UniformBuffer:
                case BindingType::StorageBuffer: {
                    const BufferRec* b = m_buffers.Get(e.buffer);
                    if (!b) return fail();
                    // range = ONE draw's data for dynamic bindings: the dynamic offset moves this window through the buffer
                    bufferInfos[i] = vk::DescriptorBufferInfo{b->buffer, e.offset, e.size ? e.size : VK_WHOLE_SIZE};
                    write.pBufferInfo = &bufferInfos[i];
                    break;
                }
                case BindingType::SampledTexture: {
                    const TextureRec* t = m_textures.Get(e.texture);
                    if (!t || !t->view) return fail();
                    imageInfos[i] = vk::DescriptorImageInfo{vk::Sampler{}, t->view, vk::ImageLayout::eShaderReadOnlyOptimal};
                    write.pImageInfo = &imageInfos[i];
                    break;
                }
                case BindingType::StorageTexture:
                    return fail(); // refused at the layout
                case BindingType::Sampler: {
                    if (bd->staticSampler) continue; // immutable: baked into the layout, nothing to write
                    const SamplerRec* s = m_samplers.Get(e.sampler);
                    if (!s) return fail();
                    imageInfos[i] = vk::DescriptorImageInfo{*s->sampler, vk::ImageView{}, vk::ImageLayout::eUndefined};
                    write.pImageInfo = &imageInfos[i];
                    break;
                }
            }
            writes.push_back(write);
        }
        if (!writes.empty()) m_context->GetDevice().updateDescriptorSets(writes, {});
        const bool transient = rec.transient;
        const BindGroupHandle handle = m_bindGroups.Allocate(std::move(rec));
        if (transient && handle) m_transient[Slot()].groups.push_back(handle);
        return handle;
    }

    PipelineHandle VulkanDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const ShaderRec* vs = m_shaders.Get(d.vertex);
        const ShaderRec* fs = d.fragment ? m_shaders.Get(d.fragment) : nullptr;
        const PipelineLayoutRec* layout = m_pipelineLayouts.Get(d.layout);
        if (!vs || !layout || (d.fragment && !fs)) return {};
        // Phase 1: the async compile worker also calls in here — the pipeline cache is
        // host-external-sync, so creations serialize (the compile happens off the frame thread).
        std::lock_guard<std::mutex> guard(m_pipelineCacheMutex);

        std::vector<vk::PipelineShaderStageCreateInfo> stages;
        vk::PipelineShaderStageCreateInfo vertStage{};
        vertStage.stage = vk::ShaderStageFlagBits::eVertex;
        vertStage.module = *vs->module;
        vertStage.pName = vs->entryPoint.c_str();
        vertStage.pSpecializationInfo = vs->specInfo.mapEntryCount ? &vs->specInfo : nullptr; // Phase 1
        stages.push_back(vertStage);
        if (fs) {
            vk::PipelineShaderStageCreateInfo fragStage{};
            fragStage.stage = vk::ShaderStageFlagBits::eFragment;
            fragStage.module = *fs->module;
            fragStage.pName = fs->entryPoint.c_str();
            fragStage.pSpecializationInfo = fs->specInfo.mapEntryCount ? &fs->specInfo : nullptr; // Phase 1
            stages.push_back(fragStage);
        }

        std::vector<vk::VertexInputBindingDescription> bindingDescs;
        std::vector<vk::VertexInputAttributeDescription> attributeDescs;
        for (size_t slot = 0; slot < d.vertexBuffers.size(); ++slot) {
            const VertexLayout& vl = d.vertexBuffers[slot];
            bindingDescs.push_back({static_cast<uint32_t>(slot), vl.stride, ToVk(vl.step)});
            for (const VertexAttribute& a : vl.attributes) {
                // A vertex buffer may carry attributes this particular shader never reads (the
                // instanced unlit stage ignores the vertex colour): Vulkan validation flags those, so
                // only describe what the entry point consumes.
                if (vs->inputsKnown && std::find(vs->inputLocations.begin(), vs->inputLocations.end(), a.location) == vs->inputLocations.end()) continue;
                attributeDescs.push_back({a.location, static_cast<uint32_t>(slot), ToVk(a.format), a.offset});
            }
        }
        vk::PipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(bindingDescs.size());
        vertexInput.pVertexBindingDescriptions = bindingDescs.data();
        vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescs.size());
        vertexInput.pVertexAttributeDescriptions = attributeDescs.data();

        vk::PipelineInputAssemblyStateCreateInfo inputAssembly{};
        inputAssembly.topology = ToVk(d.primitive.topology);

        std::vector<vk::DynamicState> dynamicStates = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
        // RHI-V3 ("extended dynamic state where useful"): the dynamic stencil reference needs
        // core 1.3 or VK_EXT_extended_dynamic_state — on a 1.0/1.1 device without the extension
        // the pipeline's static value stays (SetStencilReference keeps it).
        if (m_hasExtendedDynamicState) dynamicStates.push_back(vk::DynamicState::eStencilReference);
        vk::PipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
        dynamicState.pDynamicStates = dynamicStates.data();

        vk::PipelineViewportStateCreateInfo viewportState{};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        vk::PipelineRasterizationStateCreateInfo raster{};
        raster.depthClampEnable = vk::False;
        raster.rasterizerDiscardEnable = vk::False;
        raster.polygonMode = vk::PolygonMode::eFill;
        raster.cullMode = ToVk(d.primitive.cull);
        raster.frontFace = ToVk(d.primitive.frontFace);
        raster.depthBiasEnable = vk::False;
        raster.lineWidth = 1.0f;

        vk::PipelineMultisampleStateCreateInfo multisample{};
        multisample.rasterizationSamples = ToVkSamples(d.samples);
        multisample.sampleShadingEnable = vk::False;
        multisample.minSampleShading = 0.2f;

        const bool hasDepth = d.depthStencil.format != Format::Undefined;
        const bool hasStencil = hasDepth && d.depthStencil.stencilTest;
        vk::PipelineDepthStencilStateCreateInfo depthStencil{};
        depthStencil.depthTestEnable = hasDepth ? vk::True : vk::False;
        depthStencil.depthWriteEnable = (hasDepth && d.depthStencil.depthWrite) ? vk::True : vk::False;
        depthStencil.depthCompareOp = ToVk(d.depthStencil.depthCompare);
        depthStencil.depthBoundsTestEnable = vk::False;
        depthStencil.stencilTestEnable = hasStencil ? vk::True : vk::False;
        if (hasStencil) {
            // the reference is DYNAMIC (set at SetPipeline / SetStencilReference), but the static
            // value still fills the state so a pipeline bound without any reference call works
            depthStencil.front = ToVk(d.depthStencil.stencilFront, d.depthStencil.stencilReadMask,
                                      d.depthStencil.stencilWriteMask, d.depthStencil.stencilReference);
            depthStencil.back = ToVk(d.depthStencil.stencilBack, d.depthStencil.stencilReadMask,
                                     d.depthStencil.stencilWriteMask, d.depthStencil.stencilReference);
        }

        std::vector<vk::PipelineColorBlendAttachmentState> blendStates;
        std::vector<vk::Format> colorFormats;
        for (const ColorTargetState& c : d.colorTargets) {
            vk::PipelineColorBlendAttachmentState s{};
            s.blendEnable = c.blendEnable ? vk::True : vk::False;
            s.srcColorBlendFactor = ToVk(c.srcColor);
            s.dstColorBlendFactor = ToVk(c.dstColor);
            s.colorBlendOp = ToVk(c.colorOp);
            s.srcAlphaBlendFactor = ToVk(c.srcAlpha);
            s.dstAlphaBlendFactor = ToVk(c.dstAlpha);
            s.alphaBlendOp = ToVk(c.alphaOp);
            s.colorWriteMask = ToVk(c.writeMask);
            blendStates.push_back(s);
            colorFormats.push_back(ResolveFormat(c.format));
        }
        vk::PipelineColorBlendStateCreateInfo colorBlending{};
        colorBlending.logicOpEnable = vk::False;
        colorBlending.logicOp = vk::LogicOp::eCopy;
        colorBlending.attachmentCount = static_cast<uint32_t>(blendStates.size());
        colorBlending.pAttachments = blendStates.data();

        // dynamic rendering: the attachment formats stand in for a render pass (the depth view carries
        // the stencil aspect for stencil formats, so the stencil format is declared alongside)
        vk::PipelineRenderingCreateInfo rendering{};
        rendering.colorAttachmentCount = static_cast<uint32_t>(colorFormats.size());
        rendering.pColorAttachmentFormats = colorFormats.data();
        const vk::Format depthFormat = hasDepth ? ResolveFormat(d.depthStencil.format) : vk::Format::eUndefined;
        rendering.depthAttachmentFormat = depthFormat;
        rendering.stencilAttachmentFormat = (hasDepth && HasStencilVk(depthFormat)) ? depthFormat : vk::Format::eUndefined;

        vk::GraphicsPipelineCreateInfo info{};
        info.stageCount = static_cast<uint32_t>(stages.size());
        info.pStages = stages.data();
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &inputAssembly;
        info.pTessellationState = nullptr;
        info.pViewportState = &viewportState;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &colorBlending;
        info.pDynamicState = &dynamicState;
        info.pDepthStencilState = &depthStencil;
        info.layout = *layout->layout;
        info.renderPass = nullptr;
        info.pNext = &rendering;
        if (!m_dynamicRendering) {
            // RHI-V3: the render-pass tier needs a (compatible) VkRenderPass on the pipeline.
            // The canonical Clear/Store spelling of the desc's attachment configuration is
            // compatible with every execution pass of the same formats/samples (ops are not
            // part of render-pass compatibility).
            RenderPassKey key{};
            key.colorCount = static_cast<uint32_t>(colorFormats.size());
            for (size_t i = 0; i < colorFormats.size() && i < kMaxColorAttachments; ++i) {
                key.color[i] = static_cast<VkFormat>(colorFormats[i]);
                key.colorLoad[i] = 1;  // eClear
                key.colorStore[i] = 0; // eStore
            }
            if (hasDepth) {
                key.depth = static_cast<VkFormat>(depthFormat);
                key.depthLoad = 1;  // eClear
                key.depthStore = 0; // eStore
                key.hasStencil = HasStencilVk(depthFormat);
            }
            key.samples = d.samples ? d.samples : 1u;
            info.renderPass = GetRenderPassFor(key);
            info.pNext = nullptr; // PipelineRenderingCreateInfo with a renderPass is a VUID violation
        }

        PipelineRec rec;
        rec.pipeline = vk::raii::Pipeline(m_context->GetDevice(), m_pipelineCache, info);
        rec.layout = *layout->layout;
        rec.setCount = layout->setCount;
        rec.stencilReference = hasStencil ? d.depthStencil.stencilReference : 0u; // applied at bind time (dynamic state)
        return m_pipelines.Allocate(std::move(rec));
    }

    ComputePipelineHandle VulkanDevice::CreateComputePipeline(const ComputePipelineDesc& d) {
        const ShaderRec* cs = m_shaders.Get(d.shader);
        const PipelineLayoutRec* layout = m_pipelineLayouts.Get(d.layout);
        if (!cs || !layout) return {};

        vk::PipelineShaderStageCreateInfo stage{};
        stage.stage = vk::ShaderStageFlagBits::eCompute;
        stage.module = *cs->module;
        stage.pName = cs->entryPoint.c_str();
        stage.pSpecializationInfo = cs->specInfo.mapEntryCount ? &cs->specInfo : nullptr; // Phase 1
        std::lock_guard<std::mutex> guard(m_pipelineCacheMutex); // the async worker shares this cache

        vk::ComputePipelineCreateInfo info{};
        info.stage = stage;
        info.layout = *layout->layout;

        ComputePipelineRec rec;
        rec.pipeline = vk::raii::Pipeline(m_context->GetDevice(), m_pipelineCache, info);
        rec.layout = *layout->layout;
        rec.setCount = layout->setCount;
        return m_computePipelines.Allocate(std::move(rec));
    }

    // ------------------------------------------------------------------------------------------------- frames
    std::unique_ptr<ICommandList> VulkanDevice::CreateCommandList() { return std::make_unique<VulkanCommandList>(*this); }

    std::unique_ptr<ICommandList> VulkanDevice::CreateCommandList(QueueType queue) {
        return std::make_unique<VulkanCommandList>(*this, queue);
    }

    std::unique_ptr<ISwapchain> VulkanDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        NativeWindow* swapchainWindow = window ? window : m_window;
        if (!swapchainWindow) {
            throw rhi::Error(rhi::ErrorCode::WindowRequired, 
                "The Vulkan RHI device was created headless (no window): CreateSwapchain needs a window to present from");
        }
        return std::make_unique<VulkanSwapchainImpl>(*this, *swapchainWindow, desc);
    }

    void VulkanDevice::ResetRenderFinished(size_t imageCount) {
        m_renderFinished.clear();
        for (size_t i = 0; i < imageCount; ++i) m_renderFinished.emplace_back(m_context->GetDevice(), vk::SemaphoreCreateInfo{});
        m_acquire = {};
    }

    void VulkanDevice::BeginFrame() {
        ++m_frameIndex;
        m_acquire = {};
        m_inFrame = false;
        // A dead device never waits (a fence a failed submit left unsignalled would block forever) and
        // never submits: the application notices IsDeviceLost() and rebuilds the renderer.
        if (m_deviceLost) return;
        const uint32_t slot = Slot();
        // wait until the GPU is done with this frame slot's resources
        if (!GuardLoss("frame fence wait", [&] { (void)m_context->GetDevice().waitForFences(*m_frameFences[slot], vk::True, UINT64_MAX); })) return;
        RecycleTransientGroups(slot); // the GPU is done with this slot: its transient bind groups die in bulk
        m_inflight[slot].clear();     // those command buffers have finished
        // Phase 3: the slot's transient TEXTURES die with the same fence, then the slot's
        // linear VMA pool resets - the same memory serves the next cycle (aliasing by reuse).
        ResetTransientMemoryPool(slot);
        // The fence of this slot was just waited on: the GPU has finished every frame up to
        // (this frame - kFramesInFlight), so free exactly what was destroyed during those frames.
        m_deferred.AdvanceFrame();
        if (m_deferred.Frame() >= kFramesInFlight) m_deferred.CollectCompleted(m_deferred.Frame() - kFramesInFlight);

        // Phase 0: the previous frame's upload batch rides from here — ONE upload submit per
        // frame, fence-tracked (its ring space retires below once the fence is waited on).
        // The frame-slot fence above guarantees every submit of frame (this - kFramesInFlight)
        // has completed, so the ring space of those batches is reusable exactly now.
        if (m_uploadBatch.open) FlushUploadBatch();
        // RetireStaging waits every retireable batch's OWN fence (transfer-queue work is not
        // covered by the frame-slot fence above); the batch CBs die inside that pop.
        RetireStaging(m_frameIndex > kFramesInFlight ? m_frameIndex - kFramesInFlight : 0);

        m_inFrame = true;

        // Handle generations wrapping is harmless unless a stale handle outlives 2^bits reuses of its slot:
        // say so once per new wrap so a leak of stale handles shows up in the log, not as a mystery.
        const uint64_t wraps = HandleGenerationWraps();
        if (wraps != m_loggedHandleWraps) {
            RHI_LOG_WARN("Vulkan RHI: {} handle slot generation wrap(s) so far - a handle held across {} reuses of its slot could alias a newer object",
                            wraps, BufferHandle::kMaxGeneration);
            m_loggedHandleWraps = wraps;
        }
    }

    // ---- Phase 0: the persistent staging ring + the one-per-frame upload batch --------------------------------
    // StageWrite: carve ring space for `size` bytes, memcpy into it, flush (non-coherent host
    // memory). Blocks are 1 MiB host-mapped VMA buffers; a write larger than a whole block gets
    // a dedicated oversized block appended (never blocks, never fails).
    std::tuple<void*, vk::Buffer, vk::DeviceSize> VulkanDevice::StageWrite(const void* data, vk::DeviceSize size) {
        // Phase 1: resource creation may come from WORKER threads — the ring carve and the
        // host write serialize here (see m_uploadMutex in VulkanDevice.hpp).
        std::lock_guard<std::mutex> guard(m_uploadMutex);
        VmaAllocator vma = m_context->GetVmaAllocator();
        const vk::DeviceSize kBlock = static_cast<vk::DeviceSize>(StagingRing::kBlockSize);
        // WHERE the write goes is the pure PlanStagingCarve decision (unit-tested: after a
        // dedicated oversized block the cursor spans several 1-MiB slots, so cursor / kBlockSize
        // must NEVER be used to find a block — that was the Windows validation report).
        m_staging.cursor += size; // retirement bookkeeping only
        std::vector<StagingBlockState> states;
        states.reserve(m_staging.blocks.size());
        for (const StagingRing::Block& b : m_staging.blocks)
            states.push_back({b.used, b.capacity, b.dedicated});
        const StagingCarve carve = PlanStagingCarve(states, static_cast<uint64_t>(size), static_cast<uint64_t>(kBlock));
        if (carve.appended) {
            VkBufferCreateInfo bufferInfo{};
            bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.size = static_cast<vk::DeviceSize>(carve.newCapacity);
            bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            VmaAllocationCreateInfo allocInfo{};
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                            | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            StagingRing::Block block;
            block.dedicated = size > kBlock;
            block.capacity = carve.newCapacity;
            VmaAllocationInfo out{};
            const VkResult res = vmaCreateBuffer(vma, &bufferInfo, &allocInfo, &block.buffer, &block.allocation, &out);
            if (res != VK_SUCCESS) throw rhi::Error(rhi::ErrorCode::OutOfMemory, "Failed to allocate a staging block (VMA)");
            block.mapped = out.pMappedData;
            m_staging.blocks.push_back(std::move(block));
        } else {
            StagingRing::Block& b = m_staging.blocks[carve.blockIndex];
            b.used = states[carve.blockIndex].used; // the planner updated the carve state
        }
        const uint64_t blockIdx = carve.appended ? m_staging.blocks.size() - 1 : carve.blockIndex;
        StagingRing::Block& block = m_staging.blocks[blockIdx];
        const vk::DeviceSize inBlock = carve.appended ? 0 : static_cast<vk::DeviceSize>(carve.inBlockOffset); // a fresh block starts at 0
        // sync the device-side carve state with the planner's decision (an appended block
        // occupies `size` from 0; a reused dedicated block was marked by the planner itself)
        block.used = carve.appended ? size : states[carve.blockIndex].used;
        void* host = static_cast<uint8_t*>(block.mapped) + inBlock;
        std::memcpy(host, data, static_cast<size_t>(size));
        vmaFlushAllocation(vma, block.allocation, inBlock, size); // non-coherent host memory
        return {host, vk::Buffer(block.buffer), inBlock};
    }

    // The batch's command buffer: allocated from the TRANSFER pool when the dedicated family
    // exists (uploads leave the graphics queue alone), else the graphics creator pool.
    const vk::raii::CommandBuffer& VulkanDevice::UploadCommand() {
        // Phase 1: worker threads record their copies into the shared batch buffer — the
        // begin/allocation is serialized (the RETURNED buffer's recording callers already hold
        // this lock through the StageWrite-then-record sequence in CreateBuffer/CreateTexture).
        std::lock_guard<std::mutex> guard(m_uploadMutex);
        if (!m_uploadBatch.cb) {
            vk::CommandBufferAllocateInfo allocInfo{};
            allocInfo.commandPool = m_context->HasTransferQueue() ? *m_context->GetTransferPool() : *m_context->GetCreatorPool();
            allocInfo.level = vk::CommandBufferLevel::ePrimary;
            allocInfo.commandBufferCount = 1;
            vk::raii::CommandBuffers buffers(m_context->GetDevice(), allocInfo);
            m_uploadBatch.cb = std::move(buffers.front());
            vk::CommandBufferBeginInfo beginInfo{};
            beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
            m_uploadBatch.cb->begin(beginInfo);
            // The batch's copies wait for earlier work that may still be using their destinations.
            UploadBarrier(*m_uploadBatch.cb, vk::PipelineStageFlagBits::eAllCommands,
                vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
                vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite);
            m_uploadBatch.open = true;
        }
        return *m_uploadBatch.cb;
    }

    // Submit the open batch: ONE submit per frame (or per flush trigger), one fence, the
    // transfer queue when present. The fence stamps the batch into the retired list; ring space
    // is reused only once that fence is waited on — "fence-tracked uploads" (never waitIdle).
    void VulkanDevice::FlushUploadBatch(bool blockUntilDone) {
        std::lock_guard<std::mutex> guard(m_uploadMutex); // worker threads may flush concurrently (batch-full paths)
        if (!m_uploadBatch.cb || !m_uploadBatch.open) return;
        GuardLoss("upload batch submit", [&] {
            // Later submits on this queue (draws, dispatches) read what the batch copied.
            UploadBarrier(*m_uploadBatch.cb, vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite,
                vk::PipelineStageFlagBits::eAllCommands,
                vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
            (*m_uploadBatch.cb).end();
            vk::raii::Fence fence(m_context->GetDevice(), vk::FenceCreateInfo{});
            const vk::raii::Queue& queue = m_context->HasTransferQueue() ? m_context->GetTransferQueue()
                                                                        : m_context->GetGraphicsQueue();
            // Cross-queue handoff (the UNDEFINED-layout validation report): a batch riding the
            // DEDICATED transfer queue is unordered against the graphics queue — the ownership
            // acquire inside the batch says nothing about WHEN graphics may sample, so
            // validation saw the image still UNDEFINED at the draw. A non-blocking flush
            // stamps a timeline value the next frame submit waits (eAllCommands); a blocking
            // flush fences on the host instead; a same-queue batch is ordered by the queue.
            const bool signalTimeline = !blockUntilDone && m_context->HasTransferQueue() && m_context->HasTimelineSemaphore();
            if (signalTimeline) {
                vk::CommandBufferSubmitInfo cbInfo{};
                cbInfo.commandBuffer = *m_uploadBatch.cb;
                vk::SemaphoreSubmitInfo signal{};
                signal.semaphore = *m_context->GetTimelineSemaphore();
                signal.value = m_context->ReleaseTimeline(); // frame submits wait m_pendingUploadTimeline
                signal.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                vk::SubmitInfo2 info2{};
                info2.commandBufferInfoCount = 1;
                info2.pCommandBufferInfos = &cbInfo;
                info2.signalSemaphoreInfoCount = 1;
                info2.pSignalSemaphoreInfos = &signal;
                queue.submit2(info2, *fence);
                m_pendingUploadTimeline = signal.value;
            } else {
                vk::SubmitInfo info{};
                info.commandBufferCount = 1;
                info.pCommandBuffers = &**m_uploadBatch.cb;
                queue.submit(info, *fence);
            }
            if (blockUntilDone) {
                (void)m_context->GetDevice().waitForFences(*fence, vk::True, UINT64_MAX);
                // blocking flush: this batch is done, but OLDER retired batches may still be
                // pending on the transfer queue — the ring Reset would hand their staging space
                // out again while their copies run. Wait them out too (a blocking caller wants
                // "everything visible" anyway), then reset.
                for (const RetiredBatch& b : m_retiredUploads)
                    (void)m_context->GetDevice().waitForFences(*b.fence, vk::True, UINT64_MAX);
                m_retiredUploads.clear(); // the CBs die here, after their fences
                m_staging.Reset();
                m_uploadBatch = {};
            } else {
                if (m_context->HasTransferQueue() && !m_context->HasTimelineSemaphore()) {
                    // pre-1.2 hardware without the timeline: no cross-queue primitive to wait
                    // on — order on the host instead (one upload submit per frame: a blink).
                    (void)m_context->GetDevice().waitForFences(*fence, vk::True, UINT64_MAX);
                }
                // the CB moves WITH its fence: it is freed in RetireStaging, after that fence
                // was waited (never while the transfer queue is still executing it)
                m_retiredUploads.push_back({m_frameIndex, m_staging.cursor, std::move(fence), std::move(*m_uploadBatch.cb)});
                m_uploadBatch = {};
            }
        });
    }

    // Retire ring space: drop every retired batch whose frame-fence is signalled (its work is
    // done; the ring space below its cursor is reusable). Called from BeginFrame after the
    // frame-slot fence wait, which guarantees every submit of frames <= (this - kFramesInFlight)
    // has completed.
    void VulkanDevice::RetireStaging(uint64_t completedFrame) {
        std::lock_guard<std::mutex> guard(m_uploadMutex); // BeginFrame and blocking readbacks may race
        while (!m_retiredUploads.empty() && m_retiredUploads.front().frame <= completedFrame) {
            // WAIT the batch's own fence: uploads submit to the TRANSFER queue, whose progress
            // the graphics frame-slot fence does NOT cover. The wait is a blink (the work is
            // kFramesInFlight frames old), and it is what makes both the ring-space reuse and
            // the CB destruction below legal.
            const RetiredBatch& batch = m_retiredUploads.front();
            if (m_context) {
                GuardLoss("retired upload fence", [&] {
                    (void)m_context->GetDevice().waitForFences(*batch.fence, vk::True, UINT64_MAX);
                });
            }
            m_retiredUploads.pop_front(); // fence waited: the CB and the ring space are reusable
        }
        // Reset the ring cursor when everything is retired: the next writes start from block 0.
        if (m_retiredUploads.empty() && !m_uploadBatch.open) m_staging.Reset();
    }

    // The legacy one-shot: kept ONLY for teardown (WaitIdle) and the first-frame paths where a
    // blocking semantic is genuinely required (nothing else calls it — the upload paths ride
    // the batch above).
    void VulkanDevice::BlockingOneShot(const std::function<void(const vk::raii::CommandBuffer&)>& record) {
        // One-shots submit with plain SubmitInfo on the GRAPHICS queue (EndSingleTimeCommands):
        // unordered against the transfer queue's upload batch — join the handoff on the host
        // first, or a one-shot that samples textures draws before the batch's transitions ran.
        if (m_pendingUploadTimeline != 0) {
            m_context->WaitTimeline(m_pendingUploadTimeline);
            m_pendingUploadTimeline = 0;
        }
        GuardLoss("blocking one-shot", [&] {
            auto cmd = m_context->BeginSingleTimeCommands();
            record(cmd);
            m_context->EndSingleTimeCommands(cmd);
        });
    }

    void VulkanDevice::Submit(ICommandList& commands) {
        auto* list = dynamic_cast<VulkanCommandList*>(&commands);
        if (!list) return;
        std::optional<VulkanCommandList::Finished> finished = list->Finish();
        if (!finished) return;

        if (m_deviceLost) return; // the recorded work is dropped with the list; nothing can run on a dead device

        // Textures are created lazily while the frame is being recorded (the first frame uploads every
        // atlas / material), and their copies + layout transitions sit in the open upload batch. Submit
        // that batch BEFORE this frame's command buffer, or the frame samples images that are still
        // VK_IMAGE_LAYOUT_UNDEFINED (the vkQueueSubmit validation errors). The non-blocking flush stamps
        // the timeline value this submit waits on (or, on a single queue, queue order does the job).
        if (m_uploadBatch.open) FlushUploadBatch();

        const SubmitPlan plan = PlanSubmit({finished->touchesPresentable, m_acquire.pending, m_acquire.renderFinishedSignalled});
        if (plan.blocking) {
            // Phase 0: the one-off path keeps its "done when this returns" contract but waits a
            // per-submit FENCE (never the whole queue's waitIdle): submit + waitForFences.
            // It submits with plain SubmitInfo — no timeline wait rides it — so join the upload
            // handoff on the HOST first: the early non-presenting frames drew here and sampled
            // images the transfer queue had not finished transitioning yet (validation saw
            // vkQueueSubmit, not submit2 — the UNDEFINED-layout report on the first frames).
            if (m_pendingUploadTimeline != 0) {
                m_context->WaitTimeline(m_pendingUploadTimeline);
                m_pendingUploadTimeline = 0;
            }
            GuardLoss("blocking submit", [&] {
                vk::raii::Fence fence(m_context->GetDevice(), vk::FenceCreateInfo{});
                vk::SubmitInfo info{};
                info.commandBufferCount = 1;
                info.pCommandBuffers = &*finished->commandBuffer;
                m_context->GetGraphicsQueue().submit(info, *fence);
                (void)m_context->GetDevice().waitForFences(*fence, vk::True, UINT64_MAX);
            });
            return;
        }

        const uint32_t slot = Slot();

        if (m_context->HasTimelineSemaphore()) {
            // Phase 1: the whole frame path goes through SubmitInfo2 so the compute submits can
            // order themselves by TIMELINE VALUE instead of binary semaphores: this submit waits
            // every pending compute value, then signals the frame's own value (ReleaseTimeline's)
            // — the host can join the frame with VulkanContext::WaitTimeline(frameValue).
            std::vector<vk::SemaphoreSubmitInfo> waits;
            if (m_pendingUploadTimeline != 0) {
                // the upload batch's cross-queue handoff (see FlushUploadBatch): this frame
                // samples images the TRANSFER queue wrote — wait its timeline value first.
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_context->GetTimelineSemaphore();
                w.value = m_pendingUploadTimeline;
                w.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                waits.push_back(w);
                m_pendingUploadTimeline = 0; // waited here; later submits are ordered after this one
            }
            if (plan.waitAcquire) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_acquireSemaphores[slot];
                w.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
                waits.push_back(w);
            }
            for (uint64_t value : m_computeTimelinePending) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_context->GetTimelineSemaphore();
                w.value = value;
                w.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                waits.push_back(w);
            }
            std::vector<vk::SemaphoreSubmitInfo> signals;
            if (plan.signalRenderFinished) {
                vk::SemaphoreSubmitInfo s{};
                s.semaphore = *m_renderFinished[m_acquire.imageIndex];
                s.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
                signals.push_back(s);
            }
            vk::SemaphoreSubmitInfo frameSignal{};
            frameSignal.semaphore = *m_context->GetTimelineSemaphore();
            frameSignal.value = m_context->ReleaseTimeline();
            frameSignal.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
            signals.push_back(frameSignal);

            vk::CommandBufferSubmitInfo cbInfo{};
            cbInfo.commandBuffer = *finished->commandBuffer;
            vk::SubmitInfo2 info2{};
            info2.waitSemaphoreInfoCount = static_cast<uint32_t>(waits.size());
            info2.pWaitSemaphoreInfos = waits.data();
            info2.commandBufferInfoCount = 1;
            info2.pCommandBufferInfos = &cbInfo;
            info2.signalSemaphoreInfoCount = static_cast<uint32_t>(signals.size());
            info2.pSignalSemaphoreInfos = signals.data();

            const bool submitted = GuardLoss("submit (timeline)", [&] {
                m_context->GetDevice().resetFences(*m_frameFences[slot]);
                m_context->GetGraphicsQueue().submit2(info2, *m_frameFences[slot]);
            });
            if (!submitted) return;
            m_computeTimelinePending.clear(); // the values were waited on by this submit
        } else {
            vk::Semaphore signalSemaphore = nullptr;
            std::vector<vk::Semaphore> waits;
            std::vector<vk::PipelineStageFlags> waitStages;
            if (plan.waitAcquire) {
                waits.push_back(*m_acquireSemaphores[slot]);
                waitStages.push_back(vk::PipelineStageFlagBits::eColorAttachmentOutput);
            }
            // R1 async compute: the graphics submit waits (all commands) on every semaphore the
            // async-compute queue signalled since the last frame submit - cross-queue ordering
            // without serializing the work on the host.
            for (vk::Semaphore done : m_computeDonePending) {
                waits.push_back(done);
                waitStages.push_back(vk::PipelineStageFlagBits::eAllCommands);
            }
            vk::SubmitInfo info{};
            info.commandBufferCount = 1;
            info.pCommandBuffers = &*finished->commandBuffer;
            if (!waits.empty()) {
                info.waitSemaphoreCount = static_cast<uint32_t>(waits.size());
                info.pWaitSemaphores = waits.data();
                info.pWaitDstStageMask = waitStages.data();
            }
            if (plan.signalRenderFinished) {
                signalSemaphore = *m_renderFinished[m_acquire.imageIndex];
                info.signalSemaphoreCount = 1;
                info.pSignalSemaphores = &signalSemaphore;
            }
            const bool submitted = GuardLoss("submit", [&] {
                m_context->GetDevice().resetFences(*m_frameFences[slot]); // unsignalled right before the submit that will signal it
                m_context->GetGraphicsQueue().submit(info, *m_frameFences[slot]);
            });
            if (!submitted) return;
            // the compute semaphores were consumed by this submit: recycle them for the next batch
            for (vk::Semaphore done : m_computeDonePending) m_computeDoneFree.push_back(done);
            m_computeDonePending.clear();
        }
        if (plan.waitAcquire) m_acquire.pending = false;
        if (plan.signalRenderFinished) m_acquire.renderFinishedSignalled = true;
        m_inflight[slot].push_back(std::move(finished->commandBuffer)); // freed once this slot's fence has been waited on
    }

    // ---- Phase 1: parallel recording, deterministic submit order --------------------------------
    // N lists recorded on worker threads arrive as ONE queue submission whose command-buffer
    // order is exactly the vector's order: no other submit can slip between them, so the GPU
    // executes the batch in a deterministic order regardless of which thread finished when.
    // The sync plan (PlanSubmitBatch) is the same rules as PlanSubmit, evaluated for the batch:
    // one acquire wait, one present signal (at most one list may touch the swapchain image),
    // ONE frame fence retiring every list and secondary of the batch.
    bool VulkanDevice::SubmitBatch(std::vector<ICommandList*>& lists) {
        if (lists.empty()) return !m_deviceLost;
        std::vector<vk::raii::CommandBuffer> primaries;
        std::vector<std::vector<vk::raii::CommandBuffer>> secondaries;
        bool anyTouchesPresentable = false;
        primaries.reserve(lists.size());
        secondaries.reserve(lists.size());
        for (ICommandList* l : lists) {
            auto* list = dynamic_cast<VulkanCommandList*>(l);
            if (!list) continue;
            std::optional<VulkanCommandList::Finished> finished = list->Finish();
            if (!finished) continue;
            anyTouchesPresentable |= finished->touchesPresentable;
            primaries.push_back(std::move(finished->commandBuffer));
            secondaries.push_back(std::move(finished->secondaries));
        }
        if (primaries.empty() || m_deviceLost) return !m_deviceLost;

        const uint32_t slot = Slot();
        const SubmitBatchPlan plan = PlanSubmitBatch({static_cast<uint32_t>(primaries.size()), anyTouchesPresentable,
                                                      m_acquire.pending, m_acquire.renderFinishedSignalled});
        if (plan.empty) return true;

        std::vector<vk::CommandBuffer> cbs;
        cbs.reserve(primaries.size());
        for (const vk::raii::CommandBuffer& cb : primaries) cbs.push_back(*cb);

        bool submitted = false;
        if (m_context->HasTimelineSemaphore()) {
            // the timeline batch: identical semaphore layout to Submit's frame path, N command buffers
            std::vector<vk::SemaphoreSubmitInfo> waits;
            if (m_pendingUploadTimeline != 0) {
                // batches draw the same freshly-uploaded images Submit does: wait the handoff
                // value here too (the first submit to fire consumes the pending stamp; every
                // later submit on this queue is ordered after it anyway).
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_context->GetTimelineSemaphore();
                w.value = m_pendingUploadTimeline;
                w.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                waits.push_back(w);
                m_pendingUploadTimeline = 0;
            }
            if (plan.waitAcquire) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_acquireSemaphores[slot];
                w.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
                waits.push_back(w);
            }
            for (uint64_t value : m_computeTimelinePending) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_context->GetTimelineSemaphore();
                w.value = value;
                w.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                waits.push_back(w);
            }
            std::vector<vk::SemaphoreSubmitInfo> signals;
            if (plan.signalRenderFinished) {
                vk::SemaphoreSubmitInfo s{};
                s.semaphore = *m_renderFinished[m_acquire.imageIndex];
                s.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
                signals.push_back(s);
            }
            vk::SemaphoreSubmitInfo frameSignal{};
            frameSignal.semaphore = *m_context->GetTimelineSemaphore();
            frameSignal.value = m_context->ReleaseTimeline();
            frameSignal.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
            signals.push_back(frameSignal);

            std::vector<vk::CommandBufferSubmitInfo> cbInfos;
            cbInfos.reserve(cbs.size());
            for (vk::CommandBuffer cb : cbs) {
                vk::CommandBufferSubmitInfo info{};
                info.commandBuffer = cb;
                cbInfos.push_back(info);
            }
            vk::SubmitInfo2 info2{};
            info2.waitSemaphoreInfoCount = static_cast<uint32_t>(waits.size());
            info2.pWaitSemaphoreInfos = waits.data();
            info2.commandBufferInfoCount = static_cast<uint32_t>(cbInfos.size());
            info2.pCommandBufferInfos = cbInfos.data();
            info2.signalSemaphoreInfoCount = static_cast<uint32_t>(signals.size());
            info2.pSignalSemaphoreInfos = signals.data();

            submitted = GuardLoss("batch submit (timeline)", [&] {
                m_context->GetDevice().resetFences(*m_frameFences[slot]);
                m_context->GetGraphicsQueue().submit2(info2, *m_frameFences[slot]);
            });
            if (submitted) m_computeTimelinePending.clear();
        } else {
            // the binary fallback: same layout as Submit's legacy path, N command buffers
            std::vector<vk::Semaphore> waits;
            std::vector<vk::PipelineStageFlags> waitStages;
            if (plan.waitAcquire) {
                waits.push_back(*m_acquireSemaphores[slot]);
                waitStages.push_back(vk::PipelineStageFlagBits::eColorAttachmentOutput);
            }
            for (vk::Semaphore done : m_computeDonePending) {
                waits.push_back(done);
                waitStages.push_back(vk::PipelineStageFlagBits::eAllCommands);
            }
            vk::SubmitInfo info{};
            info.commandBufferCount = static_cast<uint32_t>(cbs.size());
            info.pCommandBuffers = cbs.data();
            if (!waits.empty()) {
                info.waitSemaphoreCount = static_cast<uint32_t>(waits.size());
                info.pWaitSemaphores = waits.data();
                info.pWaitDstStageMask = waitStages.data();
            }
            vk::Semaphore signalSemaphore = nullptr;
            if (plan.signalRenderFinished) {
                signalSemaphore = *m_renderFinished[m_acquire.imageIndex];
                info.signalSemaphoreCount = 1;
                info.pSignalSemaphores = &signalSemaphore;
            }
            submitted = GuardLoss("batch submit", [&] {
                m_context->GetDevice().resetFences(*m_frameFences[slot]);
                m_context->GetGraphicsQueue().submit(info, *m_frameFences[slot]);
            });
            if (submitted) {
                for (vk::Semaphore done : m_computeDonePending) m_computeDoneFree.push_back(done);
                m_computeDonePending.clear();
            }
        }
        if (!submitted) return false;
        if (plan.waitAcquire) m_acquire.pending = false;
        if (plan.signalRenderFinished) m_acquire.renderFinishedSignalled = true;
        // every list and every executed secondary retires on this slot's fence (the secondary
        // raii buffers free themselves back into their per-thread pools when the slot clears)
        auto& inflight = m_inflight[slot];
        for (size_t i = 0; i < primaries.size(); ++i) {
            inflight.push_back(std::move(primaries[i]));
            for (vk::raii::CommandBuffer& s : secondaries[i]) inflight.push_back(std::move(s));
        }
        return true;
    }

    // R1 async compute: submits to the dedicated compute family; the next graphics submit
    // waits on the signalled semaphore (cross-queue ordering). Without a dedicated family
    // this serializes into Submit - the same behavior GL and WebGPU always have.
    void VulkanDevice::SubmitToQueue(ICommandList& commands, QueueType queue) {
        if (queue != QueueType::AsyncCompute || !m_context->HasComputeQueue()) {
            Submit(commands);
            return;
        }
        auto* list = dynamic_cast<VulkanCommandList*>(&commands);
        if (!list) return;
        std::optional<VulkanCommandList::Finished> finished = list->Finish();
        if (!finished) return;
        if (m_deviceLost) return; // the recorded work is dropped with the list; nothing can run on a dead device

        if (m_context->HasTimelineSemaphore()) {
            // Phase 1: signal the DEVICE TIMELINE at a unique value above the frame values. The
            // next frame-path submit (Submit / SubmitBatch) waits this pending value before its
            // commands run - cross-queue ordering with no binary-semaphore recycling, and the
            // host can additionally join any value with VulkanContext::WaitTimeline.
            vk::CommandBufferSubmitInfo cbInfo{};
            cbInfo.commandBuffer = *finished->commandBuffer;
            vk::SemaphoreSubmitInfo signal{};
            signal.semaphore = *m_context->GetTimelineSemaphore();
            signal.value = NextComputeTimelineValue();
            signal.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
            vk::SubmitInfo2 info2{};
            info2.commandBufferInfoCount = 1;
            info2.pCommandBufferInfos = &cbInfo;
            info2.signalSemaphoreInfoCount = 1;
            info2.pSignalSemaphoreInfos = &signal;
            const bool submitted = GuardLoss("compute submit (timeline)", [&] {
                m_context->GetComputeQueue().submit2(info2);
            });
            if (!submitted) return;
            m_computeTimelinePending.push_back(signal.value);
        } else {
            if (m_computeDoneFree.empty()) {
                m_computeDonePool.emplace_back(m_context->GetDevice().createSemaphore(vk::SemaphoreCreateInfo{}));
                m_computeDoneFree.push_back(*m_computeDonePool.back());
            }
            vk::Semaphore done = m_computeDoneFree.back();
            m_computeDoneFree.pop_back();
            vk::SubmitInfo info{};
            info.commandBufferCount = 1;
            info.pCommandBuffers = &*finished->commandBuffer;
            info.signalSemaphoreCount = 1;
            info.pSignalSemaphores = &done;
            const bool submitted = GuardLoss("compute submit", [&] {
                m_context->GetComputeQueue().submit(info);
            });
            if (!submitted) return;
            m_computeDonePending.push_back(done);
        }
        // The list runs before the current frame's graphics submit (the semaphore orders it
        // there), so the frame fence that retires this slot also retires this command buffer.
        m_inflight[Slot()].push_back(std::move(finished->commandBuffer));
    }

    void VulkanDevice::SubmitEmpty() {
        const uint32_t slot = Slot();
        if (m_context->HasTimelineSemaphore()) {
            // Phase 1: an empty frame still orders pending async-compute timeline values (the
            // compute work of frame N must be done before frame N+1's reads, frame fence or not)
            // and keeps the frame timeline advancing for the host join.
            std::vector<vk::SemaphoreSubmitInfo> waits;
            if (m_acquire.pending) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_acquireSemaphores[slot];
                w.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
                waits.push_back(w);
            }
            for (uint64_t value : m_computeTimelinePending) {
                vk::SemaphoreSubmitInfo w{};
                w.semaphore = *m_context->GetTimelineSemaphore();
                w.value = value;
                w.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
                waits.push_back(w);
            }
            vk::SemaphoreSubmitInfo renderSignal{};
            renderSignal.semaphore = *m_renderFinished[m_acquire.imageIndex];
            renderSignal.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
            vk::SemaphoreSubmitInfo frameSignal{};
            frameSignal.semaphore = *m_context->GetTimelineSemaphore();
            frameSignal.value = m_context->ReleaseTimeline();
            frameSignal.stageMask = vk::PipelineStageFlagBits2::eAllCommands;
            vk::SemaphoreSubmitInfo signals[] = {renderSignal, frameSignal};
            vk::SubmitInfo2 info2{};
            info2.waitSemaphoreInfoCount = static_cast<uint32_t>(waits.size());
            info2.pWaitSemaphoreInfos = waits.data();
            info2.signalSemaphoreInfoCount = 2;
            info2.pSignalSemaphoreInfos = signals;
            const bool submitted = GuardLoss("empty submit (timeline)", [&] {
                m_context->GetDevice().resetFences(*m_frameFences[slot]);
                m_context->GetGraphicsQueue().submit2(info2, *m_frameFences[slot]);
            });
            if (!submitted) return;
            m_computeTimelinePending.clear();
            m_acquire.pending = false;
            m_acquire.renderFinishedSignalled = true;
            return;
        }
        vk::Semaphore waitSemaphore = *m_acquireSemaphores[slot];
        vk::Semaphore signalSemaphore = *m_renderFinished[m_acquire.imageIndex];
        vk::PipelineStageFlags waitStage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
        vk::SubmitInfo info{};
        if (m_acquire.pending) {
            info.waitSemaphoreCount = 1;
            info.pWaitSemaphores = &waitSemaphore;
            info.pWaitDstStageMask = &waitStage;
        }
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &signalSemaphore;
        const bool submitted = GuardLoss("empty submit", [&] {
            m_context->GetDevice().resetFences(*m_frameFences[slot]);
            m_context->GetGraphicsQueue().submit(info, *m_frameFences[slot]);
        });
        if (!submitted) return;
        m_acquire.pending = false;
        m_acquire.renderFinishedSignalled = true;
    }

    // Phase 3 (VRAM budget): the driver's own accounting through VMA's memory-budget
    // extension support. Zeros when the device lacks VK_EXT_memory_budget (caps.memoryBudget).
    IDevice::MemoryBudget VulkanDevice::GetMemoryBudget() const {
        IDevice::MemoryBudget out;
        if (!m_context || !m_context->HasMemoryBudget()) return out;
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(m_context->GetVmaAllocator(), budgets);
        for (uint32_t i = 0; i < VK_MAX_MEMORY_HEAPS; ++i) {
            out.usedBytes += budgets[i].usage;
            out.budgetBytes += budgets[i].budget;
        }
        return out;
    }

    // ---- Phase 3: transient memory pools (aliasing by reuse) -----------------------------------
    // One bump-allocated VMA pool per frame slot (LINEAR algorithm: in-order carve, whole-pool
    // reset). Every CreateTransientTexture of a frame carves from its slot's pool; when the
    // slot's fence is waited on the textures die and the pool resets in one call - the SAME
    // memory serves the next cycle. Transient render targets therefore cost one allocation
    // per slot instead of one per texture per frame.
    VmaPool VulkanDevice::TransientMemoryPoolFor(uint32_t slotIndex) {
        TransientMemoryPool& slot = m_transientMemory[slotIndex];
        if (slot.pool) return slot.pool;
        VmaPoolCreateInfo info{};
        // transient render targets: a DEVICE_LOCAL type (VMA pools pick a fixed memory type)
        const vk::PhysicalDeviceMemoryProperties memory = m_context->GetPhysicalDevice().getMemoryProperties();
        for (uint32_t type = 0; type < memory.memoryTypeCount; ++type) {
            const vk::MemoryPropertyFlags flags = memory.memoryTypes[type].propertyFlags;
            if ((flags & vk::MemoryPropertyFlagBits::eDeviceLocal) && !(flags & vk::MemoryPropertyFlagBits::eHostVisible)) {
                info.memoryTypeIndex = type;
                break;
            }
        }
        info.flags = VMA_POOL_CREATE_LINEAR_ALGORITHM_BIT; // bump-allocate + reset whole pool
        info.blockSize = 32u << 20; // 32 MiB blocks, up to 8 per slot: a 256 MiB transient ceiling
        info.minBlockCount = 1;
        info.maxBlockCount = 8;
        if (vmaCreatePool(m_context->GetVmaAllocator(), &info, &slot.pool) != VK_SUCCESS) {
            slot.pool = VK_NULL_HANDLE;
            return VK_NULL_HANDLE; // the caller falls back to a normal texture
        }
        return slot.pool;
    }

    TextureHandle VulkanDevice::CreateTransientTexture(const TextureDesc& d) {
        const VmaPool pool = TransientMemoryPoolFor(Slot());
        if (!pool) return CreateTexture(d); // no transient pool available: behave like a normal texture
        TextureRec rec;
        rec.desc = d;
        rec.format = ResolveFormat(d.format);
        if (rec.format == vk::Format::eUndefined) return {};
        const bool depth = IsDepthFormatVk(rec.format);
        rec.aspect = depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
        if (HasStencilVk(rec.format)) rec.aspect |= vk::ImageAspectFlagBits::eStencil;
        rec.desc.mipLevels = std::max(1u, d.mipLevels); // transients never generate mips
        rec.subresources.Init(rec.desc.mipLevels, TextureSlices(d));

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = d.dimension == TextureViewDimension::D3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        imageInfo.extent = VkExtent3D{d.width, d.height, d.dimension == TextureViewDimension::D3 ? d.depth : 1u};
        imageInfo.mipLevels = rec.desc.mipLevels;
        imageInfo.arrayLayers = d.dimension == TextureViewDimension::D3 ? 1u : TextureSlices(d);
        imageInfo.flags = d.dimension == TextureViewDimension::Cube ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) : 0u;
        imageInfo.format = static_cast<VkFormat>(rec.format);
        imageInfo.samples = static_cast<VkSampleCountFlagBits>(ToVkSamples(d.samples));
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = static_cast<VkImageUsageFlags>(ToVk(d.usage));
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        allocInfo.pool = pool;
        VkImage rawImage = VK_NULL_HANDLE;
        if (vmaCreateImage(m_context->GetVmaAllocator(), &imageInfo, &allocInfo, &rawImage, &rec.allocation, nullptr) != VK_SUCCESS) {
            RHI_LOG_WARN("Vulkan RHI: the transient pool is exhausted - texture '{}' takes a normal allocation this frame", d.name ? d.name : "");
            return CreateTexture(d);
        }
        rec.ownedImage = vk::Image(rawImage);
        rec.image = rec.ownedImage;
        if (Any(d.usage & (TextureUsage::Sampled | TextureUsage::RenderTarget | TextureUsage::DepthStencil | TextureUsage::Storage))) {
            const vk::ImageAspectFlags viewAspect = depth
                ? (HasStencilVk(rec.format) ? (vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil)
                                            : vk::ImageAspectFlagBits::eDepth)
                : vk::ImageAspectFlagBits::eColor;
            rec.ownedView = m_context->CreateImageView(rec.image, rec.format, viewAspect, rec.desc.mipLevels, vk::ImageViewType::e2D, 1);
            rec.view = *rec.ownedView;
        }
        TextureHandle handle = m_textures.Allocate(std::move(rec));
        if (handle) m_transientTextures.emplace(handle.Index(), std::pair<TextureHandle, uint32_t>{handle, Slot()}); // dies with its slot's fence
        return handle;
    }

    // The frame slot came around and its fence was waited on (BeginFrame): every transient
    // texture registered to it dies, then the pool resets for the next cycle.
    void VulkanDevice::ResetTransientMemoryPool(uint32_t slotIndex) {
        TransientMemoryPool& slot = m_transientMemory[slotIndex];
        if (!slot.pool) return;
        for (auto it = m_transientTextures.begin(); it != m_transientTextures.end();) {
            if (it->second.second != slotIndex) { ++it; continue; }
            const TextureHandle& handle = it->second.first;
            if (TextureRec* rec = m_textures.Get(handle)) {
                if (rec->view) rec->ownedView = vk::raii::ImageView(nullptr); // the raw view dies with the raii owner
                if (rec->ownedImage) {
                    vmaDestroyImage(m_context->GetVmaAllocator(), static_cast<VkImage>(rec->ownedImage), rec->allocation);
                    rec->ownedImage = vk::Image{};
                    rec->allocation = VK_NULL_HANDLE;
                }
                m_textures.Free(handle); // the slot's fence waited: the GPU never touches it again
            }
            it = m_transientTextures.erase(it);
        }
        // VMA has no whole-pool reset: with every allocation destroyed the pool is emptied by
        // destroying it - the next frame's TransientMemoryPoolFor creates a fresh one (VMA's
        // block cache keeps the device memory mapped, so this is bookkeeping, not reallocation).
        vmaDestroyPool(m_context->GetVmaAllocator(), slot.pool);
        slot.pool = VK_NULL_HANDLE;
        slot.bytes = 0;
    }

    // Phase 3: the frame-path half of WaitIdle - wait every frame-slot fence and clear the
    // in-flight command buffers, but do NOT flush upload batches or deferred destroys. This is
    // the exact condition swapchain retirement needs ("no frame still uses the old images")
    // without stalling the transfer queue or the deferred-deletion schedule.
    void VulkanDevice::WaitFramesIdle() {
        if (!m_context) return;
        if (m_deviceLost) return;
        const bool waited = GuardLoss("frame fences wait", [&] {
            for (const vk::raii::Fence& fence : m_frameFences)
                (void)m_context->GetDevice().waitForFences(*fence, vk::True, UINT64_MAX);
            // The frame fences only cover the graphics SUBMITS. The vkQueuePresentKHR calls that follow
            // them still reference the old swapchain's images and wait on the renderFinished semaphores,
            // and no fence reports their completion - destroying either then trips
            // "vkDestroySwapchainKHR / vkDestroySemaphore ... currently in use by VkQueue". Draining the
            // graphics/present queue closes that gap (a resize is rare, and it is still far cheaper than
            // a full device WaitIdle: upload batches and deferred destroys keep their own schedules).
            m_context->GetGraphicsQueue().waitIdle();
        });
        if (!waited || m_deviceLost) return;
        for (auto& list : m_inflight) list.clear();
    }

    void VulkanDevice::WaitIdle() {
        if (!m_context) return;
        // The whole device goes idle FIRST: the public contract ("everything is done") and the
        // teardown path both need frame command buffers, present operations and async compute
        // retired, not just the upload fences — destroying a device with frames still pending
        // throws the full "in use by VkCommandBuffer / VkQueue" validation flood and frees
        // resources a submitted batch still reads. The phases below then only flush
        // bookkeeping (the blocking upload flush returns immediately: its work is already done).
        if (!m_deviceLost) GuardLoss("device idle", [&] { (void)m_context->GetDevice().waitIdle(); });
        FlushUploadBatch(/*blockUntilDone=*/true);
        GuardLoss("wait retired uploads", [&] {
            for (const RetiredBatch& b : m_retiredUploads)
                (void)m_context->GetDevice().waitForFences(*b.fence, vk::True, UINT64_MAX);
        });
        m_retiredUploads.clear(); // the fences above were waited: the batch CBs die here safely
        m_deferred.Flush(); // nothing is in flight: free everything that was waiting
    }
}
