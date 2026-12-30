// SPDX-License-Identifier: Apache-2.0
// Phase 4: the D3D12 ISwapchain implementation. Windows-only (see D3D12Swapchain.hpp).
#include "RHI/Error.hpp"

#include "RHI/d3d12/D3D12Swapchain.hpp"
#include "RHI/d3d12/D3D12Shared.hpp"
#include "RHI/d3d12/D3D12Convert.hpp" // D3D12Abi (the swap-effect / tearing constants)

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <stdexcept>

#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::Dx12 {
    using Microsoft::WRL::ComPtr;

    struct D3D12Swapchain::PresentList {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        uint64_t fence = 0; // frame-fence value that marks its last execution done
    };

    D3D12Swapchain::D3D12Swapchain(D3D12Device& device, NativeWindow* window, const SwapchainDesc& desc)
        : m_device(device), m_window(window), m_vsync(desc.vsync), m_tearing(device.Impl().tearingAllowed) {
        m_wantHdr10 = desc.colorSpace == ColorSpace::Hdr10;
        if (!window) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D12: the swapchain needs a window");
        const HWND hwnd = static_cast<HWND>(window->GetWin32Window());
        if (!hwnd) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D12: this window has no Win32 handle");
        const uint32_t width = desc.width ? desc.width : window->GetPixelSize().width;
        const uint32_t height = desc.height ? desc.height : window->GetPixelSize().height;
        Create(hwnd, width ? width : 1, height ? height : 1);
    }

    D3D12Swapchain::~D3D12Swapchain() {
        m_device.WaitIdle(); // the queue may still be rendering into / presenting these buffers
        ReleaseImages();
        if (m_swapchain) static_cast<IDXGISwapChain4*>(m_swapchain)->Release();
    }

    void D3D12Swapchain::ReleaseImages() {
        for (auto& image : m_images) {
            m_device.UnregisterSwapchainImage(image);
            image = {};
        }
        m_imageCount = 0;
    }

    namespace {
        // The monitor the swapchain is on, as DXGI reports it: HDR is "on" when Windows runs that
        // display in the ST2084 colour space.
        bool OutputIsHdr10(IDXGISwapChain4* swapchain) {
            ComPtr<IDXGIOutput> output;
            if (FAILED(swapchain->GetContainingOutput(&output))) return false;
            ComPtr<IDXGIOutput6> output6;
            if (FAILED(output.As(&output6))) return false;
            DXGI_OUTPUT_DESC1 desc{};
            return SUCCEEDED(output6->GetDesc1(&desc)) && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
    }

    // Colour space of the presented pixels. Called after every (re)creation and resize: the swapchain
    // can end up on a monitor whose HDR state differs from the one it was created on.
    void D3D12Swapchain::ApplyColorSpace() {
        auto* swapchain = static_cast<IDXGISwapChain4*>(m_swapchain);
        if (!swapchain || !m_hdr10) return;
        UINT support = 0;
        if (FAILED(swapchain->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support))
            || !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
            || FAILED(swapchain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020))) {
            RHI_LOG_WARN("D3D12: the output cannot present HDR10; the colours will look wrong until the swapchain is rebuilt as sRGB");
            return;
        }
        // Mastering metadata: Rec.2020 primaries, D65, a conservative 1000-nit peak.
        DXGI_HDR_METADATA_HDR10 meta{};
        meta.RedPrimary[0] = 34000;   meta.RedPrimary[1] = 16000;
        meta.GreenPrimary[0] = 13250; meta.GreenPrimary[1] = 34500;
        meta.BluePrimary[0] = 7500;   meta.BluePrimary[1] = 3000;
        meta.WhitePoint[0] = 15635;   meta.WhitePoint[1] = 16450;
        meta.MaxMasteringLuminance = 1000 * 10000; // units of 0.0001 nit
        meta.MinMasteringLuminance = 1;
        meta.MaxContentLightLevel = 1000;
        meta.MaxFrameAverageLightLevel = 400;
        (void)swapchain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(meta), &meta);
    }

    void D3D12Swapchain::Create(void* hwnd, uint32_t width, uint32_t height) {
        const HWND hWnd = static_cast<HWND>(hwnd);
        auto& impl = m_device.Impl();
        // A window can own only ONE flip-model swapchain: CreateSwapChainForHwnd fails with
        // DXGI_ERROR_INVALID_CALL while the old one lives (the surface-lost rebuild path). Drain the
        // GPU, drop the old back buffers and the old swapchain FIRST.
        if (m_swapchain) {
            m_device.WaitIdle();
            ReleaseImages();
            static_cast<IDXGISwapChain4*>(m_swapchain)->Release();
            m_swapchain = nullptr;
        }
        ComPtr<IDXGISwapChain1> swapchain1;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = width;
        sd.Height = height;
        // HDR10 needs the 10-bit format (DXGI refuses G2084 on 8-bit); the display must be in HDR mode
        // or the request quietly falls back to the as-is 8-bit regime, as on Vulkan.
        m_hdr10 = false;
        m_format = Format::BGRA8Unorm;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; // the as-is color regime (see D3D12Convert.hpp)
        if (m_wantHdr10 && impl.hdrCapable) {
            sd.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
            m_format = Format::RGB10A2Unorm;
        }
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 3;
        sd.SwapEffect = static_cast<DXGI_SWAP_EFFECT>(D3D12Abi::kSwapEffectFlipDiscard);
        sd.Flags = m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        if (FAILED(impl.factory->CreateSwapChainForHwnd(impl.graphicsQueue.Get(), hWnd, &sd, nullptr, nullptr, &swapchain1)))
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "D3D12: CreateSwapChainForHwnd failed");
        ComPtr<IDXGISwapChain4> swapchain4;
        if (FAILED(swapchain1.As(&swapchain4))) throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D12: no IDXGISwapChain4 (Windows 10+ is required)");
        m_swapchain = swapchain4.Detach();
        if (m_format == Format::RGB10A2Unorm) {
            m_hdr10 = OutputIsHdr10(static_cast<IDXGISwapChain4*>(m_swapchain));
            if (!m_hdr10) {
                // Windows is not running this display in HDR: rebuild as plain 8-bit sRGB-regime.
                m_wantHdr10 = false;
                static_cast<IDXGISwapChain4*>(m_swapchain)->Release();
                m_swapchain = nullptr;
                Create(hwnd, width, height);
                return;
            }
            ApplyColorSpace();
        }
        m_width = width;
        m_height = height;
        m_currentImage = 0;

        // Fullscreen flip optimizations: disable the Alt-Enter mode switch (the engine owns resizing).
        // NOTE: go through m_swapchain — the local ComPtr was Detach()'ed above and is null now.
        (void)static_cast<IDXGISwapChain4*>(m_swapchain)->SetFullscreenState(FALSE, nullptr);
        // SetFullscreenState alone does not stop DXGI's Alt+Enter handler: associate the window flags too.
        (void)impl.factory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);

        ReleaseImages();
        DXGI_SWAP_CHAIN_DESC full{};
        if (SUCCEEDED(static_cast<IDXGISwapChain4*>(m_swapchain)->GetDesc(&full))) m_imageCount = full.BufferCount;
        for (UINT i = 0; i < m_imageCount && i < 3; ++i) {
            ComPtr<ID3D12Resource> backBuffer;
            if (FAILED(static_cast<IDXGISwapChain4*>(m_swapchain)->GetBuffer(i, IID_PPV_ARGS(&backBuffer)))) continue;
            m_images[i] = m_device.RegisterSwapchainImage(backBuffer.Detach(), m_width, m_height, m_format);
        }
        if (m_imageCount < 1 || m_imageCount > 3) m_imageCount = std::clamp<uint32_t>(m_imageCount, 1, 3);
    }

    std::optional<BackBuffer> D3D12Swapchain::Acquire() {
        if (m_lost || !m_swapchain) return std::nullopt;
        const uint32_t image = static_cast<IDXGISwapChain4*>(m_swapchain)->GetCurrentBackBufferIndex();
        if (image >= 3 || !m_images[image].IsValid()) return std::nullopt;
        m_currentImage = image;
        return BackBuffer{m_images[image], m_width, m_height, Format::BGRA8Unorm};
    }

    void D3D12Swapchain::Present() {
        if (!m_swapchain || m_lost) return;
        auto& impl = m_device.Impl();
        // The back buffer transitions to PRESENT before presenting (the tracker tracked it as a
        // render target / copy source; the transition here matches what EndRenderPass left).
        auto* rec = m_device.Texture(m_images[m_currentImage]);
        if (rec && rec->resource && rec->state != static_cast<uint32_t>(D3D12_RESOURCE_STATE_PRESENT)) {
            // A barrier recorded through a throwaway list (Present needs it in the SAME queue
            // submission — the device's EndFrame already closed the frame's lists, so this rides
            // a minimal one-off list; D3D12 coalesces the state change at Present for FLIP models
            // where possible, but explicit is correct).
            // Reused per back buffer. Wait only if its previous execution has not finished: stalling
            // every frame serialised the CPU and GPU.
            std::unique_ptr<PresentList>& slot = m_present[m_currentImage];
            HRESULT hr = S_OK;
            if (!slot) {
                auto made = std::make_unique<PresentList>();
                hr = impl.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&made->allocator));
                if (SUCCEEDED(hr))
                    hr = impl.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, made->allocator.Get(), nullptr, IID_PPV_ARGS(&made->list));
                if (SUCCEEDED(hr)) slot = std::move(made); // a new list starts open
            } else {
                if (impl.frameFence->GetCompletedValue() < slot->fence) {
                    impl.frameFence->SetEventOnCompletion(slot->fence, impl.fenceEvent);
                    WaitForSingleObject(impl.fenceEvent, INFINITE);
                }
                hr = slot->allocator->Reset();
                if (SUCCEEDED(hr)) hr = slot->list->Reset(slot->allocator.Get(), nullptr);
            }
            if (FAILED(hr)) { // usually a removed device: EndFrame reports it and the app recovers
                RHI_LOG_ERROR("D3D12: present barrier list failed (HRESULT 0x{:08X}, removed reason 0x{:08X})",
                                 static_cast<unsigned>(hr), static_cast<unsigned>(impl.device->GetDeviceRemovedReason()));
                return;
            }
            ID3D12GraphicsCommandList* list = slot->list.Get();
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
            barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(rec->state);
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &barrier);
            list->Close();
            ID3D12CommandList* lists[] = {list};
            impl.graphicsQueue->ExecuteCommandLists(1, lists);
            slot->fence = ++impl.fenceSignalValue;
            impl.graphicsQueue->Signal(impl.frameFence.Get(), slot->fence);
            rec->state = kStatePresent;
        }
        const UINT interval = m_vsync ? 1 : 0;
        const UINT flags = (!m_vsync && m_tearing) ? D3D12Abi::kPresentAllowTearing : 0;
        if (FAILED(static_cast<IDXGISwapChain4*>(m_swapchain)->Present(interval, flags)))
            m_device.CheckDeviceRemoved();
    }

    void D3D12Swapchain::Resize(uint32_t width, uint32_t height) {
        if (!m_swapchain || m_lost || width == 0 || height == 0) return;
        if (width == m_width && height == m_height && m_images[0].IsValid()) return; // as Vulkan and GL do
        m_device.WaitIdle(); // ResizeBuffers needs every back buffer idle AND unreferenced
        ReleaseImages();
        const HRESULT hr = static_cast<IDXGISwapChain4*>(m_swapchain)->ResizeBuffers(
            0, width, height, m_hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM,
            m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        if (FAILED(hr)) {
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                m_lost = true;
                RHI_LOG_WARN("D3D12: the device was lost during ResizeBuffers");
                return;
            }
            RHI_LOG_WARN("D3D12: ResizeBuffers failed (HRESULT 0x{:08x})", static_cast<unsigned long>(hr));
            return;
        }
        m_width = width;
        m_height = height;
        DXGI_SWAP_CHAIN_DESC full{};
        if (SUCCEEDED(static_cast<IDXGISwapChain4*>(m_swapchain)->GetDesc(&full))) {
            m_imageCount = full.BufferCount;
            for (UINT i = 0; i < m_imageCount && i < 3; ++i) {
                ComPtr<ID3D12Resource> backBuffer;
                if (FAILED(static_cast<IDXGISwapChain4*>(m_swapchain)->GetBuffer(i, IID_PPV_ARGS(&backBuffer)))) continue;
                m_images[i] = m_device.RegisterSwapchainImage(backBuffer.Detach(), m_width, m_height, m_format);
            }
        }
        ApplyColorSpace(); // the display may have changed while the window moved
    }

    void D3D12Swapchain::OnSurfaceLost() { m_lost = true; }
    void D3D12Swapchain::OnSurfaceCreated() {
        // Recreate from the window's (possibly new) HWND.
        if (!m_window) return;
        const HWND hwnd = static_cast<HWND>(m_window->GetWin32Window());
        if (!hwnd) throw rhi::Error(rhi::ErrorCode::WindowRequired, "D3D12: the window has no Win32 handle yet");
        const uint32_t width = m_window->GetPixelSize().width;
        const uint32_t height = m_window->GetPixelSize().height;
        Create(hwnd, width ? width : 1, height ? height : 1);
        m_lost = false;
    }

    bool D3D12Swapchain::HasSurface() const { return !m_lost && m_swapchain != nullptr; }
}
