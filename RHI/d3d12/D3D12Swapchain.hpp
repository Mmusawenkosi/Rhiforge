// SPDX-License-Identifier: Apache-2.0
#pragma once

// Phase 4: the D3D12 ISwapchain (Windows-only implementation; see D3D12Device.hpp for the scope
// notes). FLIP_DISCARD, 3 buffers, B8G8R8A8_UNORM — the as-is color regime (IsSrgbEncoded() is
// false, matching GL and WebGPU). Vsync: SyncInterval 1; vsync off = SyncInterval 0 with
// DXGI_PRESENT_ALLOW_TEARING when the factory allows tearing — "disable vsync if the device
// allows it" (the D3D12 counterpart of MAILBOX / Immediate / swap-interval 0).

#include "RHI/Swapchain.hpp"

#include <cstdint>
#include <memory>

#include "RHI/NativeWindow.hpp"

namespace rhi::Dx12 {
    class D3D12Device;

    class D3D12Swapchain final : public ISwapchain {
        public:
        D3D12Swapchain(D3D12Device& device, NativeWindow* window, const SwapchainDesc& desc);
        ~D3D12Swapchain() override;

        std::optional<BackBuffer> Acquire() override;
        void Present() override;
        void Resize(uint32_t width, uint32_t height) override;
        void OnSurfaceLost() override;
        void OnSurfaceCreated() override;
        bool HasSurface() const override;
        Format GetFormat() const override { return m_format; }
        // True when the swapchain presents ST2084 (HDR10): the pixels must be PQ-encoded Rec.2020.
        bool IsHdr10() const { return m_hdr10; }
        bool IsSrgbEncoded() const override { return false; } // the as-is regime (see D3D12Convert.hpp)

        private:
        void Create(void* hwnd, uint32_t width, uint32_t height); // HWND as void*: the SDK types leak only in the .cpp
        void ReleaseImages();

        D3D12Device& m_device;
        NativeWindow* m_window = nullptr;
        bool m_vsync = true;
        bool m_tearing = false;
        bool m_hdr10 = false;               // presenting R10G10B10A2 in the G2084 / P2020 colour space
        Format m_format = Format::BGRA8Unorm;
        bool WantsHdr10() const { return m_wantHdr10; }
        bool m_wantHdr10 = false;
        void ApplyColorSpace();             // SetColorSpace1 + HDR10 metadata when the display can take it
        void* m_swapchain = nullptr; // IDXGISwapChain4* (the SDK type leaks only in the .cpp)
        uint32_t m_width = 0, m_height = 0;
        bool m_lost = false;
        TextureHandle m_images[3] = {};
        uint32_t m_imageCount = 0;
        uint32_t m_currentImage = 0;
        struct PresentList; // the render-target -> present barrier, one per back buffer, reused
        std::unique_ptr<PresentList> m_present[3];
    };
}
