// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/webgpu/WgpuSwapchain.hpp"

#include <algorithm>
#include <stdexcept>

#include "RHI/webgpu/WgpuConvert.hpp"
#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi::Wgpu {
    WgpuSwapchain::WgpuSwapchain(WgpuDevice& device, NativeWindow& window, const SwapchainDesc& desc) : m_dev(device), m_window(window) {
        ChooseSurfaceFormat(desc.preferredFormat);
        const Extent2D px = (desc.width && desc.height) ? Extent2D{desc.width, desc.height} : m_window.GetPixelSize();
        Resize(px.width, px.height);
    }

    WgpuSwapchain::~WgpuSwapchain() { DropFrame(); }

    void WgpuSwapchain::DropFrame() {
        if (m_backBuffer) m_dev.UnregisterExternalTexture(m_backBuffer);
        m_backBuffer = {};
    }

    void WgpuSwapchain::ChooseSurfaceFormat(Format preferred) {
        WGPUSurfaceCapabilities caps = {};
        wgpuSurfaceGetCapabilities(m_dev.Surface(), m_dev.Adapter(), &caps);
        if (caps.formatCount == 0) {
            wgpuSurfaceCapabilitiesFreeMembers(caps);
            m_dev.ReleaseSurface();
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the surface reports no supported texture formats");
        }
        if (caps.alphaModeCount == 0) {
            wgpuSurfaceCapabilitiesFreeMembers(caps);
            m_dev.ReleaseSurface();
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the surface reports no supported alpha modes");
        }
        if (caps.presentModeCount == 0) {
            wgpuSurfaceCapabilitiesFreeMembers(caps);
            m_dev.ReleaseSurface();
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the surface reports no supported present modes");
        }

        // The canvas must NOT be sRGB-encoded: textures are sampled as-is and written as-is, which is exactly
        // what the OpenGL backend does (and what an sRGB swapchain + sRGB texture gives Vulkan).
        WGPUTextureFormat chosen = caps.formats[0];
        bool found = false;
        if (preferred != Format::Undefined) {
            for (size_t i = 0; i < caps.formatCount && !found; ++i) {
                if (caps.formats[i] == ToWgpu(preferred)) { chosen = caps.formats[i]; found = true; }
            }
        }
        for (size_t i = 0; i < caps.formatCount && !found; ++i) {
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) {
                chosen = caps.formats[i];
                found = true;
            }
        }
        if (!found) RHI_LOG_WARN("WebGPU: no BGRA8Unorm/RGBA8Unorm canvas format offered; colours may differ from the other backends");

        constexpr WGPUCompositeAlphaMode preferredAlphaModes[] = {
            WGPUCompositeAlphaMode_Opaque,
            WGPUCompositeAlphaMode_Premultiplied,
            WGPUCompositeAlphaMode_Unpremultiplied,
            WGPUCompositeAlphaMode_Inherit
        };
        bool alphaFound = false;
        WGPUCompositeAlphaMode alphaMode = caps.alphaModes[0];
        for (WGPUCompositeAlphaMode wanted : preferredAlphaModes) {
            for (size_t i = 0; i < caps.alphaModeCount; ++i) {
                if (caps.alphaModes[i] == wanted) { alphaMode = wanted; alphaFound = true; break; }
            }
            if (alphaFound) break;
        }
        if (!alphaFound) {
            wgpuSurfaceCapabilitiesFreeMembers(caps);
            m_dev.ReleaseSurface();
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the surface advertises no supported composite alpha mode");
        }

        const auto supportsPresentMode = [&](WGPUPresentMode mode) {
            for (size_t i = 0; i < caps.presentModeCount; ++i) if (caps.presentModes[i] == mode) return true;
            return false;
        };
        WGPUPresentMode presentMode = WGPUPresentMode_Fifo;
        if (!m_dev.Vsync() && supportsPresentMode(WGPUPresentMode_Immediate)) presentMode = WGPUPresentMode_Immediate;

        const Format mapped = FromWgpu(chosen);
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        if (mapped == Format::Undefined) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the canvas offers only texture formats the RHI cannot name");

        m_wgpuFormat = chosen;
        m_format = mapped;
        m_alphaMode = alphaMode;
        m_presentMode = presentMode;
        m_dev.SetSurfaceInfo(chosen, presentMode);
    }

    void WgpuSwapchain::Configure() {
        if (!m_dev.Surface()) return;
        WGPUSurfaceConfiguration config = {};
        config.device = m_dev.Device();
        config.format = m_wgpuFormat;
        config.usage = WGPUTextureUsage_RenderAttachment;
        config.width = m_width;
        config.height = m_height;
        config.alphaMode = m_alphaMode;
        config.presentMode = m_presentMode;
        wgpuSurfaceConfigure(m_dev.Surface(), &config);
    }

    void WgpuSwapchain::Resize(uint32_t width, uint32_t height) {
        const bool sameAsSeen = width == m_seenWidth && height == m_seenHeight;
        m_seenWidth = width;
        m_seenHeight = height;
        if (width == 0 || height == 0) { // minimized: Acquire skips frames until the size is valid again
            DropFrame();
            m_width = m_height = 0;
            return;
        }

        const uint32_t w = std::min(width, m_dev.MaxTextureDimension());
        const uint32_t h = std::min(height, m_dev.MaxTextureDimension());
        if (sameAsSeen && w == m_width && h == m_height) return;

        DropFrame();
        m_width = w;
        m_height = h;
        Configure();
    }

    std::optional<BackBuffer> WgpuSwapchain::Acquire() {
        DropFrame(); // a previous Acquire that was never presented
        // The canvas can change size without us hearing about it first (CSS layout, devicePixelRatio).
        const Extent2D px = m_window.GetPixelSize();
        if (px.width != m_seenWidth || px.height != m_seenHeight) Resize(px.width, px.height);
        if (m_width == 0 || m_height == 0 || m_dev.IsLost() || !m_dev.Surface()) return std::nullopt;

        WGPUSurfaceTexture surfaceTexture = {};
        wgpuSurfaceGetCurrentTexture(m_dev.Surface(), &surfaceTexture);
        const bool usable = surfaceTexture.texture &&
            (surfaceTexture.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
             surfaceTexture.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal);
        if (!usable) {
            const bool stale = surfaceTexture.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
                               surfaceTexture.status == WGPUSurfaceGetCurrentTextureStatus_Lost;
            if (surfaceTexture.texture) wgpuTextureRelease(surfaceTexture.texture);
            if (surfaceTexture.status == WGPUSurfaceGetCurrentTextureStatus_Lost) {
#if defined(__ANDROID__)
                OnSurfaceLost();
#else
                if (stale) Configure(); // try again next frame
#endif
            } else if (stale) {
                Configure(); // try again next frame
            }
            return std::nullopt;
        }

        TextureDesc td;
        td.width = m_width;
        td.height = m_height;
        td.format = m_format;
        td.usage = TextureUsage::RenderTarget;
        td.name = "swapchain.backbuffer";
        m_backBuffer = m_dev.RegisterExternalTexture(surfaceTexture.texture, td); // takes over the reference
        if (!m_backBuffer) return std::nullopt;
        return BackBuffer{m_backBuffer, m_width, m_height, m_format};
    }

    void WgpuSwapchain::Present() {
        if (!m_backBuffer) return;
#if !defined(__EMSCRIPTEN__)
        wgpuSurfacePresent(m_dev.Surface()); // the browser presents by itself when the frame callback returns
#endif
        DropFrame();
    }

    void WgpuSwapchain::OnSurfaceLost() {
#if defined(__ANDROID__)
        DropFrame();
        m_dev.ReleaseSurface();
#endif
    }

    void WgpuSwapchain::OnSurfaceCreated() {
#if defined(__ANDROID__)
        if (m_dev.Surface()) return;
        m_dev.CreateSurface();
        const WGPUTextureFormat previousFormat = m_wgpuFormat;
        const Format previous = m_format;
        ChooseSurfaceFormat(Format::Undefined);
        if (m_wgpuFormat != previousFormat) {
            m_wgpuFormat = previousFormat;
            m_format = previous;
            m_dev.ReleaseSurface();
            throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: the recreated Android surface no longer supports its configured format");
        }
        if (m_width != 0 && m_height != 0) Configure();
#endif
    }
}
