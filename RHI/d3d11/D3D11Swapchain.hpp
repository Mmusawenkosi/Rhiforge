// SPDX-License-Identifier: Apache-2.0
#pragma once

// The D3D11 ISwapchain: a DXGI flip-model swapchain over the window's HWND (a blit-model fallback
// for runtimes without flip). D3D11 exposes only buffer 0 of a flip chain - the runtime rotates
// the real surfaces behind it on Present - so one render-target view serves every frame, and
// Acquire() always hands out the same texture handle. The SDK types stay in the .cpp.

#include "RHI/Swapchain.hpp"

#include <cstdint>

#include "RHI/NativeWindow.hpp"

namespace rhi::Dx11 {
    class D3D11Device;

    class D3D11Swapchain final : public ISwapchain {
        public:
        D3D11Swapchain(D3D11Device& device, NativeWindow* window, const SwapchainDesc& desc);
        ~D3D11Swapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override;
        void OnSurfaceLost() override;
        void OnSurfaceCreated() override;
        bool HasSurface() const override;
        Format GetFormat() const override { return Format::BGRA8Unorm; }
        bool IsSrgbEncoded() const override { return false; } // the as-is regime (see D3D11Convert.hpp)

        private:
        void Create(void* hwnd, uint32_t width, uint32_t height); // HWND as void*: the SDK types leak only in the .cpp
        void RegisterBackBuffer();
        void ReleaseImage();                                       // needs ctxMutex held

        D3D11Device& m_device;
        NativeWindow* m_window = nullptr;
        bool m_vsync = true;
        bool m_tearing = false;
        void* m_swapchain = nullptr; // IDXGISwapChain1* (the SDK type leaks only in the .cpp)
        uint32_t m_width = 0, m_height = 0;
        bool m_lost = false;
        TextureHandle m_image;
    };
}
