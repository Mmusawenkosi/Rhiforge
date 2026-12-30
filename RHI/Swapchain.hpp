// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include "RHI/Handle.hpp"
#include "RHI/Types.hpp"

namespace rhi {
    // Phase 3: what colour space the presented pixels are encoded in. Srgb is the default
    // UNORM/SRGB chain; Hdr10 asks for an HDR10 (ST2084) presentation when the instance has
    // VK_EXT_swapchain_colorspace AND a matching format exists (caps.hdr10Output), otherwise
    // the swapchain silently falls back to Srgb.
    enum class ColorSpace : uint8_t { Srgb, Hdr10 };

    struct SwapchainDesc {
        uint32_t width = 0, height = 0; // pixels; 0 = ask the window
        Format preferredFormat = Format::Undefined; // Undefined = the backend's choice
        bool vsync = true;
        ColorSpace colorSpace = ColorSpace::Srgb; // Phase 3: HDR10 output where available
    };

    // The image to render into this frame. The handle is owned by the swapchain: valid until the
    // next Acquire / Resize, usable as a render-pass colour attachment, never Destroy()ed by callers.
    struct BackBuffer {
        TextureHandle texture;
        uint32_t width = 0, height = 0;
        Format format = Format::Undefined;
    };

    class ISwapchain {
        public:
        virtual ~ISwapchain() = default;

        // nullopt = skip this frame (minimized, surface lost, out of date and being recreated). Not an error.
        virtual std::optional<BackBuffer> Acquire() = 0;
        virtual void Present() = 0;
        virtual void Resize(uint32_t width, uint32_t height) = 0;

        // Same contract as IRenderer: the OS took the native window away / gave one back.
        virtual void OnSurfaceLost() = 0;
        virtual void OnSurfaceCreated() = 0; // may throw if the OS has not handed the window back yet; the caller retries
        virtual bool HasSurface() const = 0;

        virtual Format GetFormat() const = 0;
        // Vulkan's usual swapchain is sRGB-encoded (clear colour must be converted to linear);
        // OpenGL's default framebuffer and the WebGPU canvas are used as-is.
        virtual bool IsSrgbEncoded() const = 0;
    };
}
