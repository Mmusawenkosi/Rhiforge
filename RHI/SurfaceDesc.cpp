// SPDX-License-Identifier: Apache-2.0
#include "RHI/SurfaceDesc.hpp"

#include <utility>

namespace rhi {
    namespace {
        class DescWindow final : public NativeWindow {
            public:
            explicit DescWindow(SurfaceDesc desc) : m_desc(std::move(desc)) {}

            Extent2D GetPixelSize() const override { return m_desc.pixelSize ? m_desc.pixelSize() : Extent2D{}; }

            std::vector<const char*> GetRequiredVulkanInstanceExtensions() const override { return m_desc.vulkanInstanceExtensions; }
            bool CreateVulkanSurface(VulkanInstanceHandle instance, VulkanSurfaceHandle* out) override {
                return m_desc.createVulkanSurface && out && m_desc.createVulkanSurface(instance, out);
            }

            bool CreateGLContext(const GLContextDesc& d) override { return m_desc.gl.createContext && m_desc.gl.createContext(d); }
            void SetGLSwapInterval(int interval) override { if (m_desc.gl.setSwapInterval) m_desc.gl.setSwapInterval(interval); }
            void GLSwapBuffers() override { if (m_desc.gl.swapBuffers) m_desc.gl.swapBuffers(); }
            void* GetGLProcAddress(const char* name) const override { return m_desc.gl.getProcAddress ? m_desc.gl.getProcAddress(name) : nullptr; }

            bool PresentPixels(const void* pixels, uint32_t width, uint32_t height, uint32_t rowBytes, bool bgra) override {
                return m_desc.presentPixels && m_desc.presentPixels(pixels, width, height, rowBytes, bgra);
            }

            void* CreateWebGPUSurface(void* instance) override { return m_desc.createWebGPUSurface ? m_desc.createWebGPUSurface(instance) : nullptr; }
            std::string GetCanvasSelector() const override { return Is(NativeHandles::Kind::WebCanvas) && m_desc.native.canvas ? m_desc.native.canvas : std::string{}; }
            void* GetWin32Window() const override { return Is(NativeHandles::Kind::Win32) ? m_desc.native.window : nullptr; }
            void* GetWin32Instance() const override { return Is(NativeHandles::Kind::Win32) ? m_desc.native.display : nullptr; }
            void* GetAndroidNativeWindow() const override { return Is(NativeHandles::Kind::Android) ? m_desc.native.window : nullptr; }
            uint64_t GetX11Window() const override { return Is(NativeHandles::Kind::Xlib) ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(m_desc.native.window)) : 0; }
            void* GetX11Display() const override { return Is(NativeHandles::Kind::Xlib) ? m_desc.native.display : nullptr; }
            void* GetWaylandDisplay() const override { return Is(NativeHandles::Kind::Wayland) ? m_desc.native.display : nullptr; }
            void* GetWaylandSurface() const override { return Is(NativeHandles::Kind::Wayland) ? m_desc.native.window : nullptr; }
            void* GetCAMetalLayer() const override { return Is(NativeHandles::Kind::MetalLayer) ? m_desc.native.window : nullptr; }

            private:
            bool Is(NativeHandles::Kind kind) const { return m_desc.native.kind == kind; }
            SurfaceDesc m_desc;
        };
    }

    std::unique_ptr<NativeWindow> MakeNativeWindow(SurfaceDesc desc) { return std::make_unique<DescWindow>(std::move(desc)); }
}
