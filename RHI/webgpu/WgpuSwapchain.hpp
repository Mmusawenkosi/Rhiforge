// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RHI/Swapchain.hpp"
#include "RHI/webgpu/WgpuDevice.hpp"

namespace rhi::Wgpu {
    // The canvas / window surface. Mirrors the legacy renderer's behaviour:
    //   * the format is BGRA8Unorm / RGBA8Unorm (never sRGB-encoded: colours are used as given)
    //   * the window size is polled every Acquire (a canvas can resize without an event)
    //   * Outdated / Lost surface textures reconfigure the surface and skip the frame
    //   * Android: the surface is released / recreated across pause / resume, the device stays alive
    class WgpuSwapchain final : public ISwapchain {
        public:
        WgpuSwapchain(WgpuDevice& device, NativeWindow& window, const SwapchainDesc& desc);
        ~WgpuSwapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override;
        void OnSurfaceLost() override;
        void OnSurfaceCreated() override;
        bool HasSurface() const override { return m_dev.Surface() != nullptr; }
        Format GetFormat() const override { return m_format; }
        bool IsSrgbEncoded() const override { return IsSrgbFormat(m_format); }

        private:
        void ChooseSurfaceFormat(Format preferred);
        void Configure();
        void DropFrame();

        WgpuDevice& m_dev;
        NativeWindow& m_window;
        Format m_format = Format::BGRA8Unorm;
        WGPUTextureFormat m_wgpuFormat = WGPUTextureFormat_BGRA8Unorm;
        WGPUCompositeAlphaMode m_alphaMode = WGPUCompositeAlphaMode_Opaque;
        WGPUPresentMode m_presentMode = WGPUPresentMode_Fifo;
        uint32_t m_seenWidth = 0, m_seenHeight = 0; // last drawable size reported by the window
        uint32_t m_width = 0, m_height = 0;         // size the surface is configured with
        TextureHandle m_backBuffer;                 // this frame's surface texture, between Acquire and Present
    };
}
