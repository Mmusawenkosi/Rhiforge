// SPDX-License-Identifier: Apache-2.0
// Software backend - the swapchain renders into one CPU texture at an INTERNAL resolution (SoftwareSettings: fixed or
// adaptive) and Present() scales it to the window: through NativeWindow::PresentPixelsScaled when the window can (SDL does
// it on the GPU), else with a CPU bilinear filter. The renderer needs no changes: it sizes every target from the back
// buffer Acquire() returns. With no window the frame just stays readable through FrontBuffer().
#pragma once

#include <memory>
#include <vector>

#include "RHI/software/SoftwareSettings.hpp"
#include "RHI/software/SwDevice.hpp"

namespace rhi::Software {
    // Bilinear resize of 32-bit pixels (any channel order), 8-bit weights. Rows are split over `workers`.
    void UpscaleBilinear(const uint32_t* src, uint32_t srcW, uint32_t srcH, uint32_t* dst, uint32_t dstW, uint32_t dstH, WorkerPool& workers);

    class SoftwareSwapchain final : public ISwapchain {
        public:
        SoftwareSwapchain(SoftwareDevice& device, NativeWindow* window, const SwapchainDesc& desc);
        ~SoftwareSwapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override; // the WINDOW's pixel size; the back buffer is scaled from it
        void OnSurfaceLost() override { m_surface = false; }
        void OnSurfaceCreated() override { m_surface = true; }
        bool HasSurface() const override { return m_surface; }
        Format GetFormat() const override { return m_format; }
        bool IsSrgbEncoded() const override { return IsSrgbFormat(m_format); }

        uint32_t PresentCount() const { return m_presented; }
        float RenderScale() const { return m_scale; }
        // The last presented (or current) frame at the internal resolution: bytes in GetFormat(), tightly packed rows.
        const SwSubresource* FrontBuffer() const;

        private:
        void Recreate();
        void ApplyScale(float scale);
        SoftwareDevice& m_device;
        NativeWindow* m_window;
        Format m_format;
        uint32_t m_outputWidth, m_outputHeight;   // the window
        uint32_t m_width = 0, m_height = 0;       // internal resolution
        float m_scale = 1.0f;
        std::unique_ptr<ResolutionController> m_controller; // adaptive mode only
        bool m_surface = true, m_acquired = false;
        uint32_t m_presented = 0;
        float m_lastPresentMs = 0.0f;
        std::vector<uint32_t> m_upscaled;
        TextureHandle m_backBuffer;
    };
}
