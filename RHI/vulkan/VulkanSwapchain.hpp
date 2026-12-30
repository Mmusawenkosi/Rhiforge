// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <vector>

#include "VulkanContext.hpp"

namespace rhi::VK {
    // Swapchain + its image views + the depth buffer sized to match.
    // Recreate() is safe to call repeatedly (resize, vsync change, surface recreated).
    class VulkanSwapchain {
        public:
        VulkanSwapchain(bool vsync, VulkanContext& ctx, bool hdr10 = false, vk::Format preferred = vk::Format::eUndefined); // Phase 3: Hdr10 prefers ST2084 formats
        ~VulkanSwapchain();

        VulkanSwapchain(const VulkanSwapchain&) = delete;
        VulkanSwapchain& operator=(const VulkanSwapchain&) = delete;

        // Rebuilds everything for the window's current pixel size. The caller must
        // have waited for the device to be idle. Returns false (and keeps the swapchain
        // released) when the surface currently has zero area, e.g. a minimised window.
        bool Recreate();

        // Destroys the swapchain and everything derived from it (needed before the
        // surface can be destroyed).
        void Release();

        [[nodiscard]] bool IsValid() const { return *m_swapchain != vk::SwapchainKHR{}; }

        vk::Format FindDepthFormat() const;

        [[nodiscard]] const vk::SurfaceFormatKHR& GetSwapchainSurfaceFormat() const { return m_swapchainSurfaceFormat; }
        [[nodiscard]] const vk::raii::SwapchainKHR& GetSwapchain() const { return m_swapchain; }
        [[nodiscard]] const std::vector<vk::raii::ImageView>& GetSwapchainImageView() const { return m_swapchainImageViews; }
        [[nodiscard]] const vk::raii::ImageView& GetDepthImageView() const { return m_depthImageView; }
        [[nodiscard]] const vk::Image& GetDepthImage() const { return m_depthImage; }
        [[nodiscard]] vk::ImageAspectFlags GetDepthAspect() const { return m_depthAspect; }
        [[nodiscard]] const std::vector<vk::Image>& GetSwapchainImages() const { return m_swapchainImages; }
        [[nodiscard]] vk::Extent2D GetSwapchainExtent() const { return m_swapchainExtent; }
        [[nodiscard]] vk::Format GetDepthFormat() const { return m_depthFormat; }

        // Traditional render-pass path (used when the device has no dynamic rendering).
        [[nodiscard]] bool HasRenderPass() const { return *m_renderPass != vk::RenderPass{}; }
        [[nodiscard]] const vk::raii::RenderPass& GetRenderPass() const { return m_renderPass; }
        [[nodiscard]] const vk::raii::Framebuffer& GetFramebuffer(uint32_t imageIndex) const {
            return m_framebuffers[imageIndex];
        }

        private:
        bool CreateSwapchain();
        void CreateImageViews();
        void CreateDepthResources();
        void CreateRenderPass();
        void CreateFramebuffers();

        vk::SurfaceFormatKHR ChooseSwapSurfaceFormat(const std::vector<vk::SurfaceFormatKHR>& available) const;
        vk::PresentModeKHR ChooseSwapPresentMode(const std::vector<vk::PresentModeKHR>& available) const;
        vk::Extent2D ChooseSwapExtent(const vk::SurfaceCapabilitiesKHR& capabilities) const;
        uint32_t ChooseSwapMinImageCount(const vk::SurfaceCapabilitiesKHR& capabilities) const;
        vk::Format FindSupportedFormat(const std::vector<vk::Format>& candidates, vk::ImageTiling tiling, vk::FormatFeatureFlags features) const;

        VulkanContext& m_context;
        bool m_vsync = false;
        vk::Format m_preferred = vk::Format::eUndefined;
        bool m_hdr10 = false; // Phase 3: prefer ST2084 surface formats when the surface offers them
        // Views must die before the swapchain, depth before nothing else matters.
        vk::raii::SwapchainKHR m_swapchain = nullptr;
        std::vector<vk::Image> m_swapchainImages;
        vk::SurfaceFormatKHR m_swapchainSurfaceFormat;
        vk::Extent2D m_swapchainExtent;
        vk::Extent2D m_lastLoggedExtent{}; // the "Swapchain WxH" INFO line only prints on change
        std::vector<vk::raii::ImageView> m_swapchainImageViews;

        vk::Format m_depthFormat = vk::Format::eUndefined;
        vk::ImageAspectFlags m_depthAspect = vk::ImageAspectFlagBits::eDepth;
        vk::Image m_depthImage = nullptr;                    // created through VMA (vmaDestroyImage frees image + allocation)
        VmaAllocation m_depthAllocation = VK_NULL_HANDLE;
        vk::raii::ImageView m_depthImageView = nullptr;

        // Only created when the device lacks dynamic rendering.
        vk::raii::RenderPass m_renderPass = nullptr;
        std::vector<vk::raii::Framebuffer> m_framebuffers;
    };
}
