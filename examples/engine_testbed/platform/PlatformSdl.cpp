#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <cstring>
#if defined(SDL_PLATFORM_MACOS)
#include <SDL3/SDL_metal.h>
#endif
#include <stdexcept>
#include "RHI/SurfaceDesc.hpp"
#include "platform/Platform.hpp"

namespace testbed {
    namespace {
        class SdlPlatform final : public Platform {
        public:
            SdlPlatform(int width, int height, bool vsync, rhi::GraphicsAPI api, bool hidden) {
                if (!SDL_Init(SDL_INIT_VIDEO)) Fail("SDL_Init");
                SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
                if (hidden) flags |= SDL_WINDOW_HIDDEN;
                if (api == rhi::GraphicsAPI::Vulkan) flags |= SDL_WINDOW_VULKAN;
                const bool gl = api == rhi::GraphicsAPI::OpenGL || api == rhi::GraphicsAPI::WebGL1;
                if (gl) {
                    const bool es = api == rhi::GraphicsAPI::WebGL1;
                    flags |= SDL_WINDOW_OPENGL;
                    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, es ? 2 : 3);
                    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, es ? 0 : 3);
                    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
                }
                m_window = SDL_CreateWindow("Testbed", width, height, flags);
                if (!m_window) Fail("SDL_CreateWindow");
                // Not every video driver supports this; presenting still works without it.
                const bool software = api == rhi::GraphicsAPI::Software;
                if (software && !SDL_SetWindowSurfaceVSync(m_window, vsync ? 1 : 0) && vsync) SDL_Log("vsync unavailable: %s", SDL_GetError());

                rhi::SurfaceDesc surface;
                surface.pixelSize = [this] { return PixelSize(); };
                if (software) {
                surface.presentPixels = [this](const void* pixels, uint32_t w, uint32_t h, uint32_t pitch, bool bgra) {
                    SDL_Surface* target = SDL_GetWindowSurface(m_window); // re-query: it changes on resize
                    SDL_Surface* frame = SDL_CreateSurfaceFrom(static_cast<int>(w), static_cast<int>(h),
                        bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32, const_cast<void*>(pixels), static_cast<int>(pitch));
                    if (frame) SDL_SetSurfaceBlendMode(frame, SDL_BLENDMODE_NONE);
                    const bool ok = target && frame && SDL_BlitSurface(frame, nullptr, target, nullptr) && SDL_UpdateWindowSurface(m_window);
                    SDL_DestroySurface(frame);
                    return ok;
                };
                }
                using Kind = rhi::NativeHandles::Kind;
#if defined(__EMSCRIPTEN__)
                surface.native.kind = Kind::WebCanvas;
                surface.native.canvas = "#canvas";
#endif
                const SDL_PropertiesID p = SDL_GetWindowProperties(m_window);
                const auto ptr = [p](const char* name) { return SDL_GetPointerProperty(p, name, nullptr); };
                if (void* hwnd = ptr(SDL_PROP_WINDOW_WIN32_HWND_POINTER))
                    surface.native = {Kind::Win32, hwnd, ptr(SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER)};
                else if (void* wl = ptr(SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER))
                    surface.native = {Kind::Wayland, wl, ptr(SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER)};
                else if (auto x = SDL_GetNumberProperty(p, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0))
                    surface.native = {Kind::Xlib, reinterpret_cast<void*>(static_cast<uintptr_t>(x)), ptr(SDL_PROP_WINDOW_X11_DISPLAY_POINTER)};
#if defined(SDL_PLATFORM_MACOS)
                if (api != rhi::GraphicsAPI::OpenGL && !software) {
                    m_metal = SDL_Metal_CreateView(m_window);
                    if (!m_metal) Fail("SDL_Metal_CreateView");
                    surface.native = {Kind::MetalLayer, SDL_Metal_GetLayer(m_metal), nullptr};
                }
#endif
                if (api == rhi::GraphicsAPI::Vulkan) {
                    Uint32 count = 0;
                    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
                    if (!names) Fail("SDL_Vulkan_GetInstanceExtensions");
                    surface.vulkanInstanceExtensions.assign(names, names + count);
                    surface.createVulkanSurface = [this](rhi::VulkanInstanceHandle instance, rhi::VulkanSurfaceHandle* out) {
                        VkSurfaceKHR made{};
                        if (!SDL_Vulkan_CreateSurface(m_window, static_cast<VkInstance>(instance), nullptr, &made)) return false;
                        std::memcpy(out, &made, sizeof(made));
                        return true;
                    };
                }
                if (gl) {
                    surface.gl.createContext = [this](const rhi::GLContextDesc&) {
                        if (!m_gl) m_gl = SDL_GL_CreateContext(m_window);
                        return m_gl && SDL_GL_MakeCurrent(m_window, m_gl);
                    };
                    surface.gl.setSwapInterval = [](int interval) { SDL_GL_SetSwapInterval(interval); };
                    surface.gl.swapBuffers = [this] { SDL_GL_SwapWindow(m_window); };
                    surface.gl.getProcAddress = [](const char* name) { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); };
                }
                m_native = rhi::MakeNativeWindow(std::move(surface));
            }
            ~SdlPlatform() override {
                m_native.reset();
                if (m_gl) SDL_GL_DestroyContext(m_gl);
#if defined(SDL_PLATFORM_MACOS)
                if (m_metal) SDL_Metal_DestroyView(m_metal);
#endif
                SDL_DestroyWindow(m_window);
                SDL_Quit();
            }
            bool Poll() override {
                SDL_Event e;
                bool run = true;
                while (SDL_PollEvent(&e)) {
                    if (e.type == SDL_EVENT_QUIT) run = false;
                    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) run = false;
                }
                return run;
            }
            rhi::Extent2D PixelSize() const override {
                if (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) return {0, 0};
                int w = 0, h = 0;
                SDL_GetWindowSizeInPixels(m_window, &w, &h);
                return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
            }
            rhi::NativeWindow* Window() override { return m_native.get(); }
            void SetTitle(const std::string& title) override { SDL_SetWindowTitle(m_window, title.c_str()); }

        private:
            [[noreturn]] static void Fail(const char* what) {
                throw std::runtime_error(std::string(what) + ": " + SDL_GetError());
            }
            SDL_Window* m_window = nullptr;
            SDL_GLContext m_gl = nullptr;
#if defined(SDL_PLATFORM_MACOS)
            SDL_MetalView m_metal = nullptr;
#endif
            std::unique_ptr<rhi::NativeWindow> m_native;
        };
    }
    std::unique_ptr<Platform> CreateWindowPlatform(int width, int height, bool vsync, rhi::GraphicsAPI api, bool hidden) {
        return std::make_unique<SdlPlatform>(width, height, vsync, api, hidden);
    }
}
