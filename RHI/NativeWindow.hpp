// SPDX-License-Identifier: Apache-2.0
// RhiForge - the window the library draws into.
//
// The RHI never creates or owns a window. It asks the application's window for the handful of things a graphics
// API needs: the drawable size, a Vulkan surface, a GL context, or the native handles WebGPU builds a surface from.
//
// There are two ways to supply one:
//   1. Derive from rhi::NativeWindow and override what your graphics API needs (an engine's window class does this).
//   2. Fill in a rhi::SurfaceDesc (RHI/SurfaceDesc.hpp) and let rhi::MakeNativeWindow() wrap it - no subclass needed.
//
// Every virtual has a safe default (an empty / failing answer), so a window only implements the sections that apply
// to the backend it is used with. The object must outlive every device and swapchain created from it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rhi {
    struct Extent2D {
        uint32_t width = 0, height = 0;
        bool IsZero() const { return width == 0 || height == 0; }
    };

    // How the application's windowing library should create the OpenGL / OpenGL ES context.
    struct GLContextDesc {
        int major = 3, minor = 3;
        bool coreProfile = true;   // desktop core profile
        bool esProfile = false;    // OpenGL ES (Android / mobile)
        bool vsync = true;
        int depthBits = 24;
    };

    // Opaque, header-independent Vulkan handles (the library's public headers never include vulkan.h).
    // VkInstance is a dispatchable handle (pointer); VkSurfaceKHR is always carried as uint64_t, which is exactly how
    // Vulkan defines it on 32-bit targets.
    using VulkanInstanceHandle = void*;
    using VulkanSurfaceHandle  = uint64_t;

    class NativeWindow {
        public:
        virtual ~NativeWindow() = default;

        // ---- Generic -------------------------------------------------------
        // Drawable size in pixels (not logical points). Zero while minimised.
        virtual Extent2D GetPixelSize() const = 0;

        // ---- Vulkan --------------------------------------------------------
        virtual std::vector<const char*> GetRequiredVulkanInstanceExtensions() const { return {}; }
        // Creates a VkSurfaceKHR for this window. The caller owns the surface and must destroy it with
        // vkDestroySurfaceKHR before destroying the instance.
        virtual bool CreateVulkanSurface(VulkanInstanceHandle /*instance*/, VulkanSurfaceHandle* /*outSurface*/) { return false; }

        // ---- OpenGL --------------------------------------------------------
        // The context belongs to the windowing library, so the library asks the window to make one current.
        virtual bool CreateGLContext(const GLContextDesc&) { return false; }
        virtual void SetGLSwapInterval(int /*interval*/) {}
        virtual void GLSwapBuffers() {}
        virtual void* GetGLProcAddress(const char* /*name*/) const { return nullptr; }

        // ---- Software (CPU) renderer ---------------------------------------
        // Shows a finished CPU frame: 32-bit pixels, `rowBytes` between rows, channel order BGRA (bgra = true: byte 0 is
        // blue, the Windows / Linux / SDL surface default) or RGBA. Returns false when this window cannot display raw
        // pixels (the Software swapchain then simply keeps the frame readable from the CPU, as in headless tests).
        virtual bool PresentPixels(const void* /*pixels*/, uint32_t /*width*/, uint32_t /*height*/, uint32_t /*rowBytes*/, bool /*bgra*/) { return false; }

        // Like PresentPixels, but the image is smaller (or larger) than the window and is scaled to fill it, preferably by the
        // GPU. Return false to have the Software swapchain scale on the CPU and call PresentPixels instead.
        virtual bool PresentPixelsScaled(const void* /*pixels*/, uint32_t /*width*/, uint32_t /*height*/, uint32_t /*rowBytes*/, bool /*bgra*/) { return false; }

        // ---- WebGPU --------------------------------------------------------
        // Browser builds: CSS selector of the <canvas> this window draws into (e.g. "#canvas"). Empty otherwise.
        virtual std::string GetCanvasSelector() const { return {}; }
        // Optional: build the surface yourself (e.g. with sdl3webgpu). `instance` is a WGPUInstance; return a
        // WGPUSurface, which the device then owns. nullptr = the backend builds it from the handles below.
        virtual void* CreateWebGPUSurface(void* /*instance*/) { return nullptr; }
        // Windows: the HWND / HINSTANCE a native WebGPU surface is created from.
        virtual void* GetWin32Window() const { return nullptr; }
        virtual void* GetWin32Instance() const { return nullptr; }
        // Android: the ANativeWindow.
        virtual void* GetAndroidNativeWindow() const { return nullptr; }
        // X11 session: the X11 Window (numeric XID) and the Display it lives on.
        virtual uint64_t GetX11Window() const { return 0; }
        virtual void* GetX11Display() const { return nullptr; }
        // Wayland session: the wl_display and the window's wl_surface.
        virtual void* GetWaylandDisplay() const { return nullptr; }
        virtual void* GetWaylandSurface() const { return nullptr; }
        // Apple: the NSWindow and its CAMetalLayer (owned by the window - callers must not release it).
        virtual void* GetNSWindow() const { return nullptr; }
        virtual void* GetCAMetalLayer() const { return nullptr; }
    };
}
