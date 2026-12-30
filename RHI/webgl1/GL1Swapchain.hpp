// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include "RHI/Swapchain.hpp"
#include "RHI/webgl1/GL1Device.hpp"

namespace rhi::Gl1 {
    // The GL swapchain: the window's default framebuffer, wrapped as an external "texture".
    // Acquire returns the current drawable size (0x0 = minimized: skip the frame), Present
    // calls Window::GLSwapBuffers. OnSurfaceLost/OnSurfaceCreated are the Android EGL window
    // lifecycle (the context is destroyed / rebuilt by the OS): the swapchain drops its back
    // buffer registration and reports no surface until the window hands one back.
    class GL1Swapchain final : public ISwapchain {
        public:
        GL1Swapchain(GL1Device& device, const SwapchainDesc& desc);
        ~GL1Swapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override;
        void OnSurfaceLost() override;
        void OnSurfaceCreated() override;
        bool HasSurface() const override { return m_surface; }
        Format GetFormat() const override { return m_format; }
        // The default framebuffer is not sRGB-encoded: clear colours are used as given, exactly
        // like the legacy GL renderer (and the WebGPU canvas).
        bool IsSrgbEncoded() const override { return false; }

        private:
        void Register();
        void Unregister();

        GL1Device& m_dev;
        uint32_t m_width = 1, m_height = 1;
        Format m_format = Format::RGBA8Unorm; // what a standard 8-bit window framebuffer gives
        bool m_surface = true;
        bool m_acquired = false;
        TextureHandle m_backBuffer;
    };
}
