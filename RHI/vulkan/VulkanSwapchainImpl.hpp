// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <vector>

#include "RHI/Swapchain.hpp"
#include "RHI/vulkan/VulkanDevice.hpp"
#include "RHI/vulkan/VulkanSwapchain.hpp"

namespace rhi::Vk {
    // ISwapchain on top of the legacy VK::VulkanSwapchain (format / present mode / image count choice, recreation).
    // Each swapchain image is registered once as an external RHI texture, so BackBuffer::texture is stable per image.
//   * resizes are filtered here: a Resize to the extent the swapchain already has is a no-op, and the
//     surface size is only polled every kExtentPollFrames Acquires (a driver round-trip per frame
//     costs real time on mobile GPUs)
//   * OutOfDate / SurfaceLost during acquire or present are handled here, never thrown into the renderer.
//     A driver that flags OutOfDate/Suboptimal EVERY frame with an unchanged extent (seen on Mali beta
//     drivers) would otherwise rebuild the whole swapchain once per frame: same-extent recreations are
//     rate-tracked and logged (never "mitigated" by turning the picture — see NoteRecreate), and the
//     surface-size polls are spaced out
//   * Android: OnSurfaceLost destroys the surface, OnSurfaceCreated recreates it; the device stays alive
    // (The legacy swapchain also allocates a depth image the RHI does not use: slimming it is a later cleanup.)
    class VulkanSwapchainImpl final : public ISwapchain {
        public:
        VulkanSwapchainImpl(VulkanDevice& device, NativeWindow& window, const SwapchainDesc& desc);
        ~VulkanSwapchainImpl() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override; // same-size calls are ignored
        void OnSurfaceLost() override { HandleSurfaceLost(); }
        void OnSurfaceCreated() override;
        bool HasSurface() const override { return m_surfaceValid; }
        Format GetFormat() const override { return m_format; }
        bool IsSrgbEncoded() const override { return IsSrgbFormat(m_format); }

        private:
        bool SurfaceExtentChanged() const;
        bool Recreate();
        void NoteRecreate(); // recreate-storm bookkeeping (same-extent rate tracking + logging)
        void RegisterImages();
        void UnregisterImages();
        void HandleSurfaceLost();

        VulkanDevice& m_dev;
        NativeWindow& m_window;
        std::unique_ptr<rhi::VK::VulkanSwapchain> m_swapchain;
        std::vector<TextureHandle> m_images;
        Format m_format = Format::Undefined;
        bool m_surfaceValid = true;
        bool m_resize = false;

        // Recreate-storm bookkeeping (see the class comment). Times are steady_clock seconds.
        double m_secondWindowStart = 0.0;
        int m_recreatesInWindow = 0;
        double m_lastStormLog = -60.0;
        const char* m_recreateReason = "first use"; // why the pending rebuild was scheduled (storm log)
        vk::Extent2D m_lastRecreateExtent{}; // the storm counts only same-extent recreations
        uint32_t m_extentPollCountdown = 0; // frames left before the next SurfaceExtentChanged poll
        uint32_t m_suboptimalStreak = 0;  // consecutive Suboptimal presents with an unchanged extent
        // The pending recreate was scheduled by the Suboptimal streak, not by a real resize: after
        // it fires, further Suboptimal frames never schedule another one (a Mali driver flags
        // Suboptimal on EVERY present forever; recreating again is pure frame-budget loss).
        bool m_suboptimalRecreate = false;
    };
}
