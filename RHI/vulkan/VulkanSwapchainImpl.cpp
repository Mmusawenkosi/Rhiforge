// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/vulkan/VulkanSwapchainImpl.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>

#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::Vk {
    // How often (in Acquires) the surface capabilities are polled for a size change. An explicit
    // Resize event bypasses this timer entirely; the poll only covers resizes nobody told us about.
    constexpr uint32_t kExtentPollFrames = 30;

    VulkanSwapchainImpl::VulkanSwapchainImpl(VulkanDevice& device, NativeWindow& window, const SwapchainDesc& desc) : m_dev(device), m_window(window) {
        // Phase 3: the HDR10 request rides through - the pick degrades to Srgb when the surface
        // has no ST2084 format (the pure PickSwapchainColorFormat decides).
        m_swapchain = std::make_unique<rhi::VK::VulkanSwapchain>(desc.vsync, m_dev.Context(), desc.colorSpace == ColorSpace::Hdr10,
            desc.preferredFormat == Format::Undefined ? vk::Format::eUndefined : ToVk(desc.preferredFormat));
        if (m_swapchain->IsValid()) RegisterImages();
        else m_resize = true; // zero-sized window right now: the first Acquire retries
    }

    VulkanSwapchainImpl::~VulkanSwapchainImpl() {
        try { m_dev.WaitIdle(); } catch (...) {}
        UnregisterImages();
    }

    void VulkanSwapchainImpl::RegisterImages() {
        UnregisterImages();
        const vk::Format vkFormat = m_swapchain->GetSwapchainSurfaceFormat().format;
        m_format = FromVk(vkFormat);
        if (m_format == Format::Undefined) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "Vulkan: the swapchain format is one the RHI cannot name");

        const vk::Extent2D extent = m_swapchain->GetSwapchainExtent();
        const auto& images = m_swapchain->GetSwapchainImages();
        const auto& views = m_swapchain->GetSwapchainImageView();
        for (size_t i = 0; i < images.size(); ++i) {
            TextureDesc td;
            td.width = extent.width;
            td.height = extent.height;
            td.format = m_format;
            td.usage = TextureUsage::RenderTarget;
            td.name = "swapchain.image";
            m_images.push_back(m_dev.RegisterExternalTexture(images[i], *views[i], td, vkFormat, /*presentable=*/true));
        }
        m_dev.ResetRenderFinished(images.size()); // one render-finished semaphore per image
        m_dev.SetImageCount(static_cast<uint32_t>(images.size()));
    }

    void VulkanSwapchainImpl::UnregisterImages() {
        for (TextureHandle h : m_images) m_dev.UnregisterExternalTexture(h);
        m_images.clear();
        // RHI-V3 (render-pass tier): the cached VkFramebuffers reference the image views being
        // dropped here — clear them so a stale framebuffer can never be recorded again.
        m_dev.PurgeFramebuffers();
    }

    // Ported from the legacy renderer: has the surface (or, when the surface leaves it to us, the window) changed size?
    bool VulkanSwapchainImpl::SurfaceExtentChanged() const {
        const vk::SurfaceCapabilitiesKHR caps = m_dev.Context().GetPhysicalDevice().getSurfaceCapabilitiesKHR(*m_dev.Context().GetSurface());

        vk::Extent2D target = caps.currentExtent;
        if (target.width == std::numeric_limits<uint32_t>::max()) {
            // The surface leaves the size to us: same rule as the swapchain's own extent choice.
            const Extent2D px = m_window.GetPixelSize();
            target.width = std::clamp(px.width, caps.minImageExtent.width, caps.maxImageExtent.width);
            target.height = std::clamp(px.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        }

        const vk::Extent2D current = m_swapchain->GetSwapchainExtent();
        return target.width != current.width || target.height != current.height;
    }

    bool VulkanSwapchainImpl::Recreate() {
        if (m_window.GetPixelSize().IsZero()) return false; // minimized: nothing to build
        // Phase 3: the resize waits the FRAME fences only - "swapchain resize without WaitIdle".
        // The fences guarantee no frame still uses the old swapchain images (that is exactly the
        // retirement condition), while upload batches and deferred destroys keep their own
        // schedules: a window drag no longer stalls every other queue of the device.
        m_dev.WaitFramesIdle();
        UnregisterImages();
        if (!m_swapchain->Recreate()) return false;        // the legacy class releases itself on failure
        RegisterImages();
        m_resize = false;
        m_suboptimalStreak = 0; // a fresh swapchain: the old streak is meaningless
        return true;
    }

    void VulkanSwapchainImpl::Resize(uint32_t width, uint32_t height) {
        // Resize events fire per-frame on some platforms (Android inset churn): a Resize to the
        // extent the swapchain already has must NOT schedule a rebuild, or the swapchain is torn
        // down and rebuilt every frame (image views, depth image, render pass, everything).
        if (m_swapchain && m_swapchain->IsValid()) {
            const vk::Extent2D extent = m_swapchain->GetSwapchainExtent();
            if (extent.width == width && extent.height == height) {
                m_resize = false;
                return;
            }
        }
        m_resize = true;        // a real resize: the next Suboptimal streak may schedule a rebuild again
        m_recreateReason = "Resize()";
        m_suboptimalRecreate = false;
    }

    // Recreate-storm bookkeeping: more than 2 recreations per second at the SAME extent means a
    // driver OUT_OF_DATE / SUBOPTIMAL loop (seen on Mali beta drivers), not a real resize. Only
    // same-extent recreations count: an orientation change or a window resize legitimately
    // recreates several times per second (surface lost -> created -> resized), and the old
    // unconditional counter fired on exactly that — its mitigation then switched the swapchain
    // to preTransform = currentTransform, which turned the picture 90 degrees on Android (the
    // renderer does not pre-rotate). The transform is off the table now (VulkanSwapchain always
    // uses IDENTITY when the surface supports it), so the storm handling is rate tracking and
    // logging only; the poll-driven extent check already covers real resizes.
    void VulkanSwapchainImpl::NoteRecreate() {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const vk::Extent2D extent = m_swapchain->IsValid() ? m_swapchain->GetSwapchainExtent() : vk::Extent2D{};
        const bool sameExtent = extent == m_lastRecreateExtent;
        if (m_secondWindowStart <= 0.0 || now - m_secondWindowStart > 1.0 || !sameExtent) {
            m_secondWindowStart = now;
            m_recreatesInWindow = 0;
        }
        m_lastRecreateExtent = extent;
        ++m_recreatesInWindow;
        if (m_recreatesInWindow > 2 && now - m_lastStormLog > 10.0) {
            // Keep rendering, but say what it costs once every 10 seconds instead of rebuilding
            // silently every frame.
            RHI_LOG_WARN(
                "Vulkan: swapchain recreated {} times within 1 second at extent {}x{} (driver "
                "last cause: {}) - each recreate rebuilds the whole swapchain, this "
                "costs several ms per frame",
                m_recreatesInWindow, extent.width, extent.height, m_recreateReason);
            m_lastStormLog = now;
        }
    }

    std::optional<BackBuffer> VulkanSwapchainImpl::Acquire() {
        if (!m_surfaceValid) return std::nullopt;
        if (m_dev.IsDeviceLost()) return std::nullopt; // Phase 4: dead GPU — skip frames, never touch it
        try {
            // Polling surface capabilities is a driver round-trip; once a second is plenty for a
            // resize (explicit Resize events still go through immediately). m_resize paths and an
            // invalid swapchain never reach the poll.
            if (m_swapchain->IsValid() && !m_resize && m_extentPollCountdown == 0 && SurfaceExtentChanged()) {
                m_resize = true; // a real resize: the next Suboptimal streak may schedule a rebuild again
                m_recreateReason = "surface extent changed";
                m_suboptimalRecreate = false;
            }
            m_extentPollCountdown = (m_extentPollCountdown == 0) ? kExtentPollFrames - 1 : m_extentPollCountdown - 1;
            if (!m_swapchain->IsValid() || m_resize) {
                NoteRecreate();
                if (!Recreate()) return std::nullopt;
            }
            auto [result, imageIndex] = m_swapchain->GetSwapchain().acquireNextImage(UINT64_MAX, *m_dev.AcquireSemaphore(), nullptr);
            (void)result; // Suboptimal still renders; it is handled by the next recreation
            m_dev.Acquire() = VulkanDevice::AcquireState{true, false, imageIndex};
            const vk::Extent2D extent = m_swapchain->GetSwapchainExtent();
            return BackBuffer{m_images[imageIndex], extent.width, extent.height, m_format};
        } catch (const vk::OutOfDateKHRError&) {
            m_resize = true; // OUT_OF_DATE is always real: the next Suboptimal streak may rebuild again
            m_recreateReason = "OUT_OF_DATE from acquire";
            m_suboptimalRecreate = false;
            return std::nullopt;
        } catch (const vk::SurfaceLostKHRError&) {
            HandleSurfaceLost();
            return std::nullopt;
        } catch (const vk::DeviceLostError&) {
            m_dev.MarkDeviceLost("swapchain acquire"); // the app rebuilds the renderer; never let it unwind into the frame loop
            return std::nullopt;
        }
    }

    void VulkanSwapchainImpl::Present() {
        VulkanDevice::AcquireState& acquire = m_dev.Acquire();
        if (m_images.empty() || (!acquire.pending && !acquire.renderFinishedSignalled)) return; // nothing was acquired
        if (m_dev.IsDeviceLost()) { acquire = {}; return; } // dead GPU: nothing to submit or present
        if (PresentNeedsEmptySubmit(acquire.pending, acquire.renderFinishedSignalled)) m_dev.SubmitEmpty();

        const uint32_t imageIndex = acquire.imageIndex;
        const vk::Semaphore waitSemaphore = *m_dev.RenderFinishedSemaphore(imageIndex);
        const vk::SwapchainKHR swapchain = *m_swapchain->GetSwapchain();
        vk::PresentInfoKHR presentInfo{};
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &waitSemaphore;
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &swapchain;
        presentInfo.pImageIndices = &imageIndex;
        acquire = {};
        try {
            const vk::Result result = m_dev.Context().GetGraphicsQueue().presentKHR(presentInfo) /* same queue as the legacy renderer */;
            if (result == vk::Result::eErrorDeviceLost) {
                // Phase 4: present sees device loss first on many drivers. The sticky device flag
                // stops Acquire / Submit; the app rebuilds the renderer.
                m_dev.MarkDeviceLost("present");
                return;
            }
            if (result == vk::Result::eSuboptimalKHR) {
                // Suboptimal still presents fine — recreate only when the extent really changed or
                // the driver keeps flagging it. ONE suboptimal-triggered rebuild per episode: some
                // Mali drivers (beta builds) flag Suboptimal on EVERY present forever, so a fresh
                // swapchain is flagged again immediately and a blind rebuild every 3 frames costs
                // several ms per frame (the recreate-storm warning measured up to 17 rebuilds/s).
                // After that rebuild the steady state is accepted — the frame budget matters more
                // than the theoretical "optimal" chain. Real resizes still come through the extent
                // poll, explicit Resize events and OUT_OF_DATE, all of which re-arm the streak.
                if (++m_suboptimalStreak >= 3 && !m_suboptimalRecreate) {
                    m_resize = true;
                    m_recreateReason = "SUBOPTIMAL from present";
                    m_suboptimalRecreate = true;
                }
            } else {
                m_suboptimalStreak = 0;
            }
        } catch (const vk::OutOfDateKHRError&) {
            m_resize = true; // OUT_OF_DATE is always real: the next Suboptimal streak may rebuild again
            m_recreateReason = "OUT_OF_DATE from present";
            m_suboptimalRecreate = false;
        } catch (const vk::SurfaceLostKHRError&) {
            HandleSurfaceLost();
        } catch (const vk::DeviceLostError&) {
            m_dev.MarkDeviceLost("present");
        }
    }

    void VulkanSwapchainImpl::HandleSurfaceLost() {
        try { m_dev.WaitIdle(); } catch (...) {}
        UnregisterImages();
        m_swapchain->Release();
        m_dev.Context().DestroySurface();
        m_dev.Acquire() = {};
        m_surfaceValid = false;
    }

    void VulkanSwapchainImpl::OnSurfaceCreated() {
        if (m_surfaceValid) return;
        m_dev.Context().RecreateSurface(); // may throw: the caller retries (IRenderer contract)
        m_surfaceValid = true;
        m_resize = true; // the next Acquire builds the swapchain for the new surface
        m_suboptimalRecreate = false; // a fresh surface: the next Suboptimal streak may rebuild again
    }
}
