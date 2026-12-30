// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgl1/GL1Swapchain.hpp"

#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::Gl1 {
    GL1Swapchain::GL1Swapchain(GL1Device& device, const SwapchainDesc& desc) : m_dev(device) {
        // A default framebuffer's format: not queryable through GL 3.3 / ES 3.0 (the legacy renderer
        // never asks), so the RHI name is the 8-bit one the legacy renderer assumes. The pipeline's
        // colour format comes from GetFormat() and must match what the scene renderer builds.
        if (desc.preferredFormat == Format::RGBA8Unorm || desc.preferredFormat == Format::BGRA8Unorm ||
            desc.preferredFormat == Format::RGBA8Srgb || desc.preferredFormat == Format::BGRA8Srgb) {
            m_format = desc.preferredFormat;
        }
        const Extent2D px = (desc.width && desc.height) ? Extent2D{desc.width, desc.height} : m_dev.GetWindow().GetPixelSize();
        m_width = px.width;
        m_height = px.height;
        Register();
        RHI_LOG_INFO("WebGL1 RHI swapchain: {} x {}", m_width, m_height);
    }

    GL1Swapchain::~GL1Swapchain() { Unregister(); }

    void GL1Swapchain::Register() {
        Unregister();
        if (m_width == 0 || m_height == 0) return;
        TextureDesc td;
        td.width = m_width;
        td.height = m_height;
        td.format = m_format;
        td.usage = TextureUsage::RenderTarget;
        td.name = "swapchain.backbuffer";
        m_backBuffer = m_dev.RegisterBackBuffer(td);
    }

    void GL1Swapchain::Unregister() {
        if (m_backBuffer) m_dev.UnregisterBackBuffer(m_backBuffer);
        m_backBuffer = {};
    }

    std::optional<BackBuffer> GL1Swapchain::Acquire() {
        if (!m_surface) return std::nullopt;
        if (m_dev.IsDeviceLost()) return std::nullopt; // Phase 4: reset context — skip frames
        // The drawable size can change without an OnResize (SDL on some platforms): poll it, like
        // the WebGPU backend polls the canvas size every frame.
        const Extent2D px = m_dev.GetWindow().GetPixelSize();
        if (px.width != m_width || px.height != m_height) Resize(px.width, px.height);
        if (m_width == 0 || m_height == 0 || !m_backBuffer) return std::nullopt; // minimized
        m_acquired = true;
        return BackBuffer{m_backBuffer, m_width, m_height, m_format};
    }

    void GL1Swapchain::Present() {
        if (!m_acquired) return;
        m_acquired = false;
        const auto presentStart = FrameSpikeMeter::Clock::now();
        m_dev.GetWindow().GLSwapBuffers(); // blocks until the display / compositor takes the frame
        m_dev.NotePresentWait(FrameSpikeMeter::MsSince(presentStart));
    }

    void GL1Swapchain::Resize(uint32_t width, uint32_t height) {
        if (width == m_width && height == m_height) return;
        m_width = width;
        m_height = height;
        Register(); // the "back buffer" is the same default framebuffer; only its size changed
    }

    void GL1Swapchain::OnSurfaceLost() {
        Unregister();
        m_surface = false;
    }

    void GL1Swapchain::OnSurfaceCreated() {
        if (m_surface) return;
        const Extent2D px = m_dev.GetWindow().GetPixelSize();
        m_width = px.width;
        m_height = px.height;
        m_surface = true;
        Register();
    }
}
