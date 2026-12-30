// SPDX-License-Identifier: Apache-2.0
// RhiForge - describing a window without subclassing anything.
//
//     rhi::SurfaceDesc surface;
//     surface.native = {rhi::NativeHandles::Kind::Win32, hwnd, hinstance};
//     surface.pixelSize = [&] { RECT r; GetClientRect(hwnd, &r); return rhi::Extent2D{uint32_t(r.right), uint32_t(r.bottom)}; };
//     auto window = rhi::MakeNativeWindow(std::move(surface));          // keep it alive while the device lives
//     auto device = rhi::CreateDevice(rhi::GraphicsAPI::D3D12, config, window.get());
//
// Native handles are enough for D3D11 / D3D12 and WebGPU. Vulkan and OpenGL are better served by the optional hooks,
// because the surface / context usually belongs to the windowing library (SDL, GLFW, ...) that owns the window.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "RHI/Export.hpp"
#include "RHI/NativeWindow.hpp"

namespace rhi {
    struct NativeHandles {
        enum class Kind : uint8_t { None, Win32, Xlib, Wayland, MetalLayer, Android, WebCanvas };
        Kind kind = Kind::None;
        // Win32: HWND.   Xlib: the X11 Window (XID) cast to a pointer.   Wayland: wl_surface*.
        // MetalLayer: CAMetalLayer*.   Android: ANativeWindow*.
        void* window = nullptr;
        // Win32: HINSTANCE.   Xlib: Display*.   Wayland: wl_display*.
        void* display = nullptr;
        // WebCanvas: CSS selector of the <canvas>, e.g. "#canvas". Must outlive the window object.
        const char* canvas = nullptr;
    };

    // OpenGL context ownership stays with the windowing library: these are the four things the backend needs.
    struct GLContextHooks {
        std::function<bool(const GLContextDesc&)> createContext;   // create + make current on the calling thread
        std::function<void(int)> setSwapInterval;                  // 0 = immediate, 1 = vsync
        std::function<void()> swapBuffers;
        std::function<void*(const char*)> getProcAddress;
    };

    struct SurfaceDesc {
        NativeHandles native;
        std::function<Extent2D()> pixelSize;                              // required: the drawable size in pixels
        // Vulkan, for libraries that create the surface themselves (the common case).
        std::function<bool(VulkanInstanceHandle, VulkanSurfaceHandle*)> createVulkanSurface;
        std::vector<const char*> vulkanInstanceExtensions;                // the strings must outlive the window object
        GLContextHooks gl;
        // WebGPU, optional: see NativeWindow::CreateWebGPUSurface.
        std::function<void*(void* instance)> createWebGPUSurface;
        // Software backend: shows a finished CPU frame (see NativeWindow::PresentPixels). Optional.
        std::function<bool(const void* pixels, uint32_t width, uint32_t height, uint32_t rowBytes, bool bgra)> presentPixels;
    };

    // Wraps a SurfaceDesc in a NativeWindow. Missing hooks behave like an unimplemented section: they report failure
    // or an empty answer, never crash. The returned object must outlive every device and swapchain made from it.
    [[nodiscard]] RHI_API std::unique_ptr<NativeWindow> MakeNativeWindow(SurfaceDesc desc);
}
