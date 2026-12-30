// SPDX-License-Identifier: Apache-2.0
#include "RHI/software/SwSwapchain.hpp"

#include <algorithm>
#include <cmath>

namespace rhi::Software {
    namespace {
        // Two-channels-at-once lerp of 32-bit pixels, t in 0..256.
        inline uint32_t Lerp32(uint32_t a, uint32_t b, uint32_t t) {
            const uint32_t lo = (((a & 0x00FF00FFu) * (256u - t) + (b & 0x00FF00FFu) * t) >> 8) & 0x00FF00FFu;
            const uint32_t hi = (((a >> 8) & 0x00FF00FFu) * (256u - t) + ((b >> 8) & 0x00FF00FFu) * t) & 0xFF00FF00u;
            return lo | hi;
        }
        struct Tap { uint32_t i0, i1, t; };
        Tap TapFor(uint32_t d, uint32_t dstSize, uint32_t srcSize) {
            // source coordinate of the destination pixel centre, in 1/256 texel
            int64_t p = (static_cast<int64_t>(2 * d + 1) * srcSize * 128) / dstSize - 128;
            p = std::clamp<int64_t>(p, 0, static_cast<int64_t>(srcSize - 1) * 256);
            const uint32_t i0 = static_cast<uint32_t>(p >> 8);
            return {i0, std::min(i0 + 1, srcSize - 1), static_cast<uint32_t>(p & 255)};
        }
    }

    void UpscaleBilinear(const uint32_t* src, uint32_t srcW, uint32_t srcH, uint32_t* dst, uint32_t dstW, uint32_t dstH, WorkerPool& workers) {
        if (!srcW || !srcH || !dstW || !dstH) return;
        std::vector<Tap> columns(dstW);
        for (uint32_t x = 0; x < dstW; ++x) columns[x] = TapFor(x, dstW, srcW);
        const uint32_t bands = std::min(dstH, workers.Concurrency() * 2);
        workers.ParallelFor(bands, [&](uint32_t band) {
            const uint32_t y0 = dstH * band / bands, y1 = dstH * (band + 1) / bands;
            for (uint32_t y = y0; y < y1; ++y) {
                const Tap row = TapFor(y, dstH, srcH);
                const uint32_t* a = src + static_cast<size_t>(row.i0) * srcW;
                const uint32_t* b = src + static_cast<size_t>(row.i1) * srcW;
                uint32_t* out = dst + static_cast<size_t>(y) * dstW;
                for (uint32_t x = 0; x < dstW; ++x) {
                    const Tap c = columns[x];
                    out[x] = Lerp32(Lerp32(a[c.i0], a[c.i1], c.t), Lerp32(b[c.i0], b[c.i1], c.t), row.t);
                }
            }
        });
    }

    SoftwareSwapchain::SoftwareSwapchain(SoftwareDevice& device, NativeWindow* window, const SwapchainDesc& desc)
        : m_device(device), m_window(window),
          m_format(desc.preferredFormat == Format::Undefined ? Format::BGRA8Unorm : desc.preferredFormat),
          m_outputWidth(desc.width), m_outputHeight(desc.height) {
        if (window && (m_outputWidth == 0 || m_outputHeight == 0)) {
            const Extent2D px = window->GetPixelSize();
            m_outputWidth = px.width;
            m_outputHeight = px.height;
        }
        // Scaling is about presenting to a screen: a headless swapchain (tests, screenshots) renders at the requested size.
        const Settings settings = GetSettings();
        if (window) {
            if (settings.renderScale > 0.0f) m_scale = settings.renderScale;
            else {
                m_controller = std::make_unique<ResolutionController>(settings);
                m_scale = m_controller->Scale();
            }
        }
        Recreate();
    }
    SoftwareSwapchain::~SoftwareSwapchain() { if (m_backBuffer) m_device.Destroy(m_backBuffer); }

    void SoftwareSwapchain::Recreate() {
        if (m_backBuffer) m_device.Destroy(m_backBuffer);
        m_backBuffer = {};
        m_width = m_height = 0;
        if (m_outputWidth == 0 || m_outputHeight == 0) return; // minimized
        m_width = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(m_outputWidth) * m_scale)));
        m_height = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(m_outputHeight) * m_scale)));
        TextureDesc td;
        td.width = m_width;
        td.height = m_height;
        td.format = m_format;
        td.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc;
        td.name = "SoftwareSwapchain.backbuffer";
        m_backBuffer = m_device.CreateTexture(td);
    }

    void SoftwareSwapchain::ApplyScale(float scale) {
        if (scale == m_scale) return;
        m_scale = scale;
        Recreate();
    }

    std::optional<BackBuffer> SoftwareSwapchain::Acquire() {
        if (m_controller) ApplyScale(m_controller->Scale()); // between frames: the old back buffer is no longer in use
        if (!m_surface || !m_backBuffer || m_device.IsDeviceLost()) return std::nullopt;
        m_acquired = true;
        return BackBuffer{m_backBuffer, m_width, m_height, m_format};
    }

    const SwSubresource* SoftwareSwapchain::FrontBuffer() const {
        const SwTexture* t = m_device.TextureRecord(m_backBuffer);
        return t ? &t->Sub(0, 0) : nullptr;
    }

    void SoftwareSwapchain::Present() {
        if (!m_acquired) return;
        m_acquired = false;
        ++m_presented;
        if (!m_window) return;
        const uint64_t start = NowNs();
        const SwSubresource* f = FrontBuffer();
        const bool bgra = m_format == Format::BGRA8Unorm || m_format == Format::BGRA8Srgb;
        const bool rgba = m_format == Format::RGBA8Unorm || m_format == Format::RGBA8Srgb;
        if (f && (bgra || rgba)) {
            const bool sameSize = f->width == m_outputWidth && f->height == m_outputHeight;
            if (sameSize) m_window->PresentPixels(f->color.data(), f->width, f->height, f->width * 4, bgra);
            else if (!m_window->PresentPixelsScaled(f->color.data(), f->width, f->height, f->width * 4, bgra)) {
                m_upscaled.resize(static_cast<size_t>(m_outputWidth) * m_outputHeight);
                UpscaleBilinear(reinterpret_cast<const uint32_t*>(f->color.data()), f->width, f->height, m_upscaled.data(),
                                m_outputWidth, m_outputHeight, m_device.Workers());
                m_window->PresentPixels(m_upscaled.data(), m_outputWidth, m_outputHeight, m_outputWidth * 4, bgra);
            }
        }
        m_lastPresentMs = static_cast<float>(NowNs() - start) * 1e-6f;
        if (m_controller) m_controller->Update(m_device.FrameRenderMs() + m_lastPresentMs);
    }

    void SoftwareSwapchain::Resize(uint32_t width, uint32_t height) {
        if (width == m_outputWidth && height == m_outputHeight) return;
        m_outputWidth = width;
        m_outputHeight = height;
        m_acquired = false;
        Recreate();
    }
}
