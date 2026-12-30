// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "VulkanSwapchain.hpp"

#include <array>
#include <algorithm>
#include <limits>
#include <stdexcept>

#include "RHI/vulkan/VkConvert.hpp"

#include "RHI/Log.hpp"

namespace rhi::VK {
    VulkanSwapchain::VulkanSwapchain(bool vsync, VulkanContext& ctx, bool hdr10, vk::Format preferred) : m_context(ctx), m_vsync(vsync), m_preferred(preferred), m_hdr10(hdr10) {
        // Formats are fixed up-front so the pipeline can be built even if the window
        // starts minimised (zero-sized surface); the swapchain itself appears on first resize.
        m_swapchainSurfaceFormat = ChooseSwapSurfaceFormat(m_context.GetPhysicalDevice().getSurfaceFormatsKHR(*m_context.GetSurface()));
        m_depthFormat = FindDepthFormat();
        Recreate();
    }

    VulkanSwapchain::~VulkanSwapchain() {
        Release();
    }

    namespace {
        // Destroys a VMA-owned image + allocation together; null handles are legal no-ops, so
        // callers can reset unconditionally.
        void DestroyVmaImage(VulkanContext& ctx, vk::Image& image, VmaAllocation& allocation) {
            vmaDestroyImage(ctx.GetVmaAllocator(), static_cast<VkImage>(image), allocation);
            image = nullptr;
            allocation = VK_NULL_HANDLE;
        }
    }

    void VulkanSwapchain::Release() {
        // Order matters: views and depth first, then the swapchain they came from.
        m_framebuffers.clear();
        m_renderPass = nullptr;
        m_swapchainImageViews.clear();
        m_depthImageView = vk::raii::ImageView(nullptr);
        DestroyVmaImage(m_context, m_depthImage, m_depthAllocation);
        m_swapchainImages.clear();
        m_swapchain = vk::raii::SwapchainKHR(nullptr);
    }

    bool VulkanSwapchain::Recreate() {
        // Views reference the old swapchain's images, so they go first. The old
        // swapchain itself is kept alive until the new one exists (oldSwapchain),
        // which lets the driver recycle resources and avoids NATIVE_WINDOW_IN_USE.
        m_framebuffers.clear();
        m_renderPass = nullptr;
        m_swapchainImageViews.clear();
        m_depthImageView = vk::raii::ImageView(nullptr);
        DestroyVmaImage(m_context, m_depthImage, m_depthAllocation);

        if (!CreateSwapchain()) {
            Release();
            return false;
        }
        CreateImageViews();
        CreateDepthResources();

        // Traditional render-pass path for devices without dynamic rendering.
        if (!m_context.HasDynamicRendering()) {
            CreateRenderPass();
            CreateFramebuffers();
        }
        return true;
    }

    bool VulkanSwapchain::CreateSwapchain() {
        const auto& physicalDevice = m_context.GetPhysicalDevice();
        const vk::SurfaceKHR surface = *m_context.GetSurface();

        vk::SurfaceCapabilitiesKHR surfaceCapabilities = physicalDevice.getSurfaceCapabilitiesKHR(surface);
        vk::Extent2D extent = ChooseSwapExtent(surfaceCapabilities);
        if (extent.width == 0 || extent.height == 0) return false;

        std::vector<vk::SurfaceFormatKHR> availableFormats = physicalDevice.getSurfaceFormatsKHR(surface);
        std::vector<vk::PresentModeKHR> availablePresentModes = physicalDevice.getSurfacePresentModesKHR(surface);

        vk::SurfaceFormatKHR surfaceFormat = ChooseSwapSurfaceFormat(availableFormats);
        if (surfaceFormat.format != m_swapchainSurfaceFormat.format) {
            // The pipeline was built for the old colour format. Rare (HDR toggle); surface it loudly.
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "Swapchain surface format changed during recreation (pipeline rebuild required)");
        }

        vk::SwapchainCreateInfoKHR swapchainCreateInfo{};
        swapchainCreateInfo.surface = surface;
        swapchainCreateInfo.minImageCount = ChooseSwapMinImageCount(surfaceCapabilities);
        swapchainCreateInfo.imageFormat = surfaceFormat.format;
        swapchainCreateInfo.imageColorSpace = surfaceFormat.colorSpace;
        swapchainCreateInfo.imageExtent = extent;
        swapchainCreateInfo.imageArrayLayers = 1;
        swapchainCreateInfo.imageUsage = vk::ImageUsageFlagBits::eColorAttachment;
        swapchainCreateInfo.imageSharingMode = vk::SharingMode::eExclusive;
        // Identity, always: the compositor rotates for us and the image stays upright. Adopting
        // currentTransform on a rotated Android display (ROTATE_90 for a landscape activity on a
        // portrait panel) would require PRE-ROTATED rendering — which this renderer does not do —
        // and the picture comes out turned by 90 degrees (the "app is landscape, game renders
        // portrait" bug seen in the field). Some Mali beta drivers flag every present
        // SUBOPTIMAL/OUT_OF_DATE when the transforms differ; the swapchain owner handles that
        // with rate-limited recreation, never by turning the picture.
        swapchainCreateInfo.preTransform =
            (surfaceCapabilities.supportedTransforms & vk::SurfaceTransformFlagBitsKHR::eIdentity)
                ? vk::SurfaceTransformFlagBitsKHR::eIdentity
                : surfaceCapabilities.currentTransform; // driver offers nothing else: no choice
        swapchainCreateInfo.compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
        swapchainCreateInfo.presentMode = ChooseSwapPresentMode(availablePresentModes);
        swapchainCreateInfo.clipped = true;
        swapchainCreateInfo.oldSwapchain = IsValid() ? *m_swapchain : vk::SwapchainKHR{};

        vk::raii::SwapchainKHR newSwapchain(m_context.GetDevice(), swapchainCreateInfo);

        // Assigning destroys the retired swapchain now that its replacement exists.
        m_swapchain = std::move(newSwapchain);
        m_swapchainImages = m_swapchain.getImages();
        m_swapchainSurfaceFormat = surfaceFormat;
        m_swapchainExtent = extent;
        // If this is smaller than the window's pixel size the OS stretches the image (bilinear) and no sampler
        // setting can make it sharp: this line makes that easy to spot. Logged only when the extent
        // CHANGED — a recreate storm (driver OUT_OF_DATE loop) would otherwise print once per frame
        // and bury the real warnings.
        const Extent2D windowPixels = m_context.GetWindow()->GetPixelSize();
        if (extent.width != m_lastLoggedExtent.width || extent.height != m_lastLoggedExtent.height) {
            RHI_LOG_INFO("Swapchain {}x{} (window is {}x{} pixels)", extent.width, extent.height, windowPixels.width, windowPixels.height);
            m_lastLoggedExtent = extent;
        }
        return true;
    }

    void VulkanSwapchain::CreateImageViews() {
        m_framebuffers.clear();
        m_renderPass = nullptr;
        m_swapchainImageViews.clear();
        m_swapchainImageViews.reserve(m_swapchainImages.size());
        for (const auto& image : m_swapchainImages) {
            m_swapchainImageViews.emplace_back(m_context.CreateImageView(image, m_swapchainSurfaceFormat.format, vk::ImageAspectFlagBits::eColor, 1));
        }
    }

    void VulkanSwapchain::CreateDepthResources() {
        m_depthAspect = vk::ImageAspectFlagBits::eDepth;
        // Layout transitions must name every aspect the format has.
        if (m_depthFormat == vk::Format::eD32SfloatS8Uint || m_depthFormat == vk::Format::eD24UnormS8Uint) {
            m_depthAspect |= vk::ImageAspectFlagBits::eStencil;
        }

        // The depth buffer is a VMA allocation like every other image (device-local preference).
        VkImageCreateInfo depthInfo{};
        depthInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        depthInfo.imageType = VK_IMAGE_TYPE_2D;
        depthInfo.extent = VkExtent3D{m_swapchainExtent.width, m_swapchainExtent.height, 1};
        depthInfo.mipLevels = 1;
        depthInfo.arrayLayers = 1;
        depthInfo.format = static_cast<VkFormat>(m_depthFormat);
        depthInfo.samples = static_cast<VkSampleCountFlagBits>(m_context.GetSampleCount());
        depthInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        depthInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        depthInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        depthInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VmaAllocationCreateInfo depthAllocInfo{};
        depthAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        VkImage rawImage = VK_NULL_HANDLE;
        const VkResult res = vmaCreateImage(
            m_context.GetVmaAllocator(), &depthInfo, &depthAllocInfo, &rawImage, &m_depthAllocation, nullptr);
        if (res != VK_SUCCESS) throw rhi::Error(rhi::ErrorCode::OutOfMemory, "Failed to allocate the swapchain depth buffer (VMA)");
        m_depthImage = vk::Image(rawImage);

        // The view used as a render-target attachment is depth-only.
        m_depthImageView = m_context.CreateImageView(m_depthImage, m_depthFormat, vk::ImageAspectFlagBits::eDepth, 1);
    }

    vk::Format VulkanSwapchain::FindSupportedFormat(const std::vector<vk::Format>& candidates, vk::ImageTiling tiling, vk::FormatFeatureFlags features) const {
        for (const auto format : candidates) {
            vk::FormatProperties props = m_context.GetPhysicalDevice().getFormatProperties(format);
            if (((tiling == vk::ImageTiling::eLinear) && ((props.linearTilingFeatures & features) == features)) ||
                ((tiling == vk::ImageTiling::eOptimal) && ((props.optimalTilingFeatures & features) == features))) {
                return format;
            }
        }
        throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "Failed to find supported format!");
    }

    vk::Format VulkanSwapchain::FindDepthFormat() const {
        return FindSupportedFormat({vk::Format::eD32Sfloat, vk::Format::eD32SfloatS8Uint, vk::Format::eD24UnormS8Uint}, vk::ImageTiling::eOptimal, vk::FormatFeatureFlagBits::eDepthStencilAttachment);
    }

    // Phase 3: the pick itself is the pure PickSwapchainColorFormat (VkSyncLogic, unit-tested):
    // HDR10 ST2084 formats first when requested and offered, then the classic SRGB order.
    vk::SurfaceFormatKHR VulkanSwapchain::ChooseSwapSurfaceFormat(const std::vector<vk::SurfaceFormatKHR>& available) const {
        return rhi::Vk::PickSwapchainColorFormat(available, m_hdr10, m_preferred);
    }

    vk::PresentModeKHR VulkanSwapchain::ChooseSwapPresentMode(const std::vector<vk::PresentModeKHR>& available) const {
        if (m_vsync) return vk::PresentModeKHR::eFifo; // always supported

        for (const auto& mode : available) {
            if (mode == vk::PresentModeKHR::eMailbox) return mode;
        }
        for (const auto& mode : available) {
            if (mode == vk::PresentModeKHR::eImmediate) return mode;
        }
        return vk::PresentModeKHR::eFifo;
    }

    vk::Extent2D VulkanSwapchain::ChooseSwapExtent(const vk::SurfaceCapabilitiesKHR& capabilities) const {
        if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
            return capabilities.currentExtent; // may legitimately be 0x0 while minimised
        }

        // Surface lets us choose (Wayland): use the window's drawable size in pixels.
        const Extent2D px = m_context.GetWindow()->GetPixelSize();
        return {
            std::clamp(px.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            std::clamp(px.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height)
        };
    }

    uint32_t VulkanSwapchain::ChooseSwapMinImageCount(const vk::SurfaceCapabilitiesKHR& capabilities) const {
        auto minImageCount = std::max(3u, capabilities.minImageCount);
        if (capabilities.maxImageCount > 0 && capabilities.maxImageCount < minImageCount) {
            minImageCount = capabilities.maxImageCount;
        }
        return minImageCount;
    }


    void VulkanSwapchain::CreateRenderPass() {
        vk::AttachmentDescription colorAttachment{};
        colorAttachment.format = m_swapchainSurfaceFormat.format;
        colorAttachment.samples = vk::SampleCountFlagBits::e1;
        colorAttachment.loadOp = vk::AttachmentLoadOp::eClear;
        colorAttachment.storeOp = vk::AttachmentStoreOp::eStore;
        colorAttachment.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        colorAttachment.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        colorAttachment.initialLayout = vk::ImageLayout::eUndefined;
        colorAttachment.finalLayout = vk::ImageLayout::ePresentSrcKHR;

        vk::AttachmentDescription depthAttachment{};
        depthAttachment.format = m_depthFormat;
        depthAttachment.samples = vk::SampleCountFlagBits::e1;
        depthAttachment.loadOp = vk::AttachmentLoadOp::eClear;
        depthAttachment.storeOp = vk::AttachmentStoreOp::eDontCare;
        depthAttachment.stencilLoadOp = vk::AttachmentLoadOp::eDontCare;
        depthAttachment.stencilStoreOp = vk::AttachmentStoreOp::eDontCare;
        depthAttachment.initialLayout = vk::ImageLayout::eUndefined;
        depthAttachment.finalLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;

        vk::AttachmentReference colorRef{0, vk::ImageLayout::eColorAttachmentOptimal};
        vk::AttachmentReference depthRef{1, vk::ImageLayout::eDepthStencilAttachmentOptimal};

        vk::SubpassDescription subpass{};
        subpass.pipelineBindPoint = vk::PipelineBindPoint::eGraphics;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;
        subpass.pDepthStencilAttachment = &depthRef;

        vk::SubpassDependency dependency{};
        dependency.srcSubpass = vk::SubpassExternal;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput | vk::PipelineStageFlagBits::eEarlyFragmentTests;
        dependency.srcAccessMask = {};
        dependency.dstStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput | vk::PipelineStageFlagBits::eEarlyFragmentTests;
        dependency.dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eDepthStencilAttachmentWrite;

        std::array<vk::AttachmentDescription, 2> attachments = {colorAttachment, depthAttachment};
        vk::RenderPassCreateInfo rpInfo{};
        rpInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
        rpInfo.pAttachments = attachments.data();
        rpInfo.subpassCount = 1;
        rpInfo.pSubpasses = &subpass;
        rpInfo.dependencyCount = 1;
        rpInfo.pDependencies = &dependency;

        m_renderPass = vk::raii::RenderPass(m_context.GetDevice(), rpInfo);
    }

    void VulkanSwapchain::CreateFramebuffers() {
        m_framebuffers.clear();
        m_framebuffers.reserve(m_swapchainImageViews.size());
        for (const auto& view : m_swapchainImageViews) {
            std::array<vk::ImageView, 2> attachments = {*view, *m_depthImageView};
            vk::FramebufferCreateInfo fbInfo{};
            fbInfo.renderPass = *m_renderPass;
            fbInfo.attachmentCount = static_cast<uint32_t>(attachments.size());
            fbInfo.pAttachments = attachments.data();
            fbInfo.width = m_swapchainExtent.width;
            fbInfo.height = m_swapchainExtent.height;
            fbInfo.layers = 1;
            m_framebuffers.emplace_back(m_context.GetDevice(), fbInfo);
        }
    }
}
