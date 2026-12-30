// SPDX-License-Identifier: Apache-2.0
// The D3D11 ISwapchain implementation. Windows-only (see D3D11Swapchain.hpp).
#include "RHI/Error.hpp"

#include "RHI/d3d11/D3D11Swapchain.hpp"

#include <algorithm>
#include <stdexcept>

#include "RHI/d3d11/D3D11Shared.hpp"
#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::Dx11 {
    namespace {
        IDXGISwapChain1* Chain(void* p) { return static_cast<IDXGISwapChain1*>(p); }
    }

    D3D11Swapchain::D3D11Swapchain(D3D11Device& device, NativeWindow* window, const SwapchainDesc& desc)
        : m_device(device), m_window(window), m_vsync(desc.vsync), m_tearing(device.Impl().tearingAllowed) {
        if (!window) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D11: the swapchain needs a window");
        const HWND hwnd = static_cast<HWND>(window->GetWin32Window());
        if (!hwnd) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D11: this window has no Win32 handle");
        const uint32_t width = desc.width ? desc.width : window->GetPixelSize().width;
        const uint32_t height = desc.height ? desc.height : window->GetPixelSize().height;
        Create(hwnd, width ? width : 1, height ? height : 1);
    }

    D3D11Swapchain::~D3D11Swapchain() {
        std::lock_guard lock(m_device.Impl().ctxMutex);
        m_device.Impl().WaitIdleLocked();
        ReleaseImage();
        if (m_swapchain) Chain(m_swapchain)->Release();
    }

    // The runtime refuses ResizeBuffers / a second swapchain while anything still references the back
    // buffer: drop the record's views and clear the context's bindings, then flush the deferred release.
    void D3D11Swapchain::ReleaseImage() {
        DeviceImpl& impl = m_device.Impl();
        if (m_image.IsValid()) impl.UnregisterSwapchainImage(m_image);
        m_image = {};
        impl.ctx->ClearState();
        impl.ctx->Flush();
    }

    void D3D11Swapchain::Create(void* hwnd, uint32_t width, uint32_t height) {
        const HWND hWnd = static_cast<HWND>(hwnd);
        DeviceImpl& impl = m_device.Impl();
        std::lock_guard lock(impl.ctxMutex);
        // A window can own only ONE swapchain: drain the GPU and drop the old one first (the surface-lost rebuild path).
        if (m_swapchain) {
            impl.WaitIdleLocked();
            ReleaseImage();
            Chain(m_swapchain)->Release();
            m_swapchain = nullptr;
        }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = width;
        sd.Height = height;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; // the as-is colour regime
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.Flags = m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        ComPtr<IDXGISwapChain1> chain;
        HRESULT hr = impl.factory->CreateSwapChainForHwnd(impl.device.Get(), hWnd, &sd, nullptr, nullptr, &chain);
        if (FAILED(hr)) { // a runtime without flip-model support: the classic blit model (no tearing)
            RHI_LOG_WARN("D3D11: the flip-model swapchain failed (HRESULT 0x{:08x}) - falling back to the blit model", static_cast<unsigned long>(hr));
            m_tearing = false;
            sd.BufferCount = 1;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            sd.Flags = 0;
            hr = impl.factory->CreateSwapChainForHwnd(impl.device.Get(), hWnd, &sd, nullptr, nullptr, &chain);
        }
        if (FAILED(hr)) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "D3D11: CreateSwapChainForHwnd failed");
        m_swapchain = chain.Detach();
        m_width = width;
        m_height = height;

        // The engine owns resizing: no Alt+Enter exclusive-fullscreen switch.
        (void)impl.factory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);
        RegisterBackBuffer();
        if (!m_image.IsValid()) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "D3D11: the swapchain back buffer could not be wrapped");
    }

    void D3D11Swapchain::RegisterBackBuffer() {
        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(Chain(m_swapchain)->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) return;
        m_image = m_device.Impl().RegisterSwapchainImage(backBuffer.Get(), m_width, m_height, Format::BGRA8Unorm);
    }

    std::optional<BackBuffer> D3D11Swapchain::Acquire() {
        if (m_lost || !m_swapchain || !m_image.IsValid()) return std::nullopt;
        return BackBuffer{m_image, m_width, m_height, Format::BGRA8Unorm};
    }

    void D3D11Swapchain::Present() {
        if (!m_swapchain || m_lost) return;
        std::lock_guard lock(m_device.Impl().ctxMutex);
        const UINT interval = m_vsync ? 1 : 0;
        const UINT flags = (!m_vsync && m_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        const HRESULT hr = Chain(m_swapchain)->Present(interval, flags);
        if (FAILED(hr)) {
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) m_device.MarkDeviceLost();
            m_device.CheckDeviceRemoved();
        }
    }

    void D3D11Swapchain::Resize(uint32_t width, uint32_t height) {
        if (!m_swapchain || m_lost || width == 0 || height == 0) return;
        if (width == m_width && height == m_height && m_image.IsValid()) return; // as Vulkan and GL do
        DeviceImpl& impl = m_device.Impl();
        std::lock_guard lock(impl.ctxMutex);
        impl.WaitIdleLocked();
        ReleaseImage();
        const HRESULT hr = Chain(m_swapchain)->ResizeBuffers(0, width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                             m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        if (FAILED(hr)) {
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                m_lost = true;
                m_device.MarkDeviceLost();
                RHI_LOG_WARN("D3D11: the device was lost during ResizeBuffers");
                return;
            }
            RHI_LOG_WARN("D3D11: ResizeBuffers failed (HRESULT 0x{:08x})", static_cast<unsigned long>(hr));
            return;
        }
        m_width = width;
        m_height = height;
        RegisterBackBuffer();
    }

    void D3D11Swapchain::OnSurfaceLost() { m_lost = true; }

    void D3D11Swapchain::OnSurfaceCreated() {
        if (!m_window) return;
        const HWND hwnd = static_cast<HWND>(m_window->GetWin32Window());
        if (!hwnd) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D11: the window has no Win32 handle yet");
        const uint32_t width = m_window->GetPixelSize().width;
        const uint32_t height = m_window->GetPixelSize().height;
        Create(hwnd, width ? width : 1, height ? height : 1);
        m_lost = false;
    }

    bool D3D11Swapchain::HasSurface() const { return !m_lost && m_swapchain != nullptr; }
}
