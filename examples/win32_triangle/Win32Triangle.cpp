// SPDX-License-Identifier: Apache-2.0
// win32_triangle - the package's showcase: a triangle drawn with RhiForge into a window made
// with the RAW Win32 window API (RegisterClassExW / CreateWindowExW / the message loop - no SDL,
// no GLFW), through this folder's RHI alone - on EVERY renderer the build was made with.
//
//   build: cmake -S . -B build && cmake --build build --config Release
//   run:   build\bin\win32_triangle.exe [--renderer=d3d12|d3d11|vulkan|opengl|webgpu] [--novsync]
//   keys:  F2 switches the renderer at RUNTIME, ESC quits.
//
// What it demonstrates, in order:
//   1. a raw Win32 window (WM_SIZE -> swapchain resize, WM_KEYDOWN F2 -> renderer switch),
//   2. rhi::SurfaceDesc describing that window: the native HWND handles, a pixel-size hook, the
//      Vulkan instance extensions, and the WGL hooks the OpenGL backend needs (a GL context
//      belongs to the windowing library - here the example itself, ~90 lines of classic WGL:
//      pixel format, a bootstrap legacy context, wglCreateContextAttribsARB, SwapBuffers),
//   3. the same triangle in the shader language of each backend: HLSL (the D3D backends compile
//      it at RUNTIME through d3dcompiler_47.dll, which ships with Windows), GLSL 330 for OpenGL,
//      WGSL for WebGPU, and SPIR-V bytecode embedded as words for Vulkan - generated once with
//      glslangValidator (--target-env vulkan1.3 -V), so nothing but the exe is needed to run,
//   4. a RenderSession per renderer (device -> swapchain -> shaders -> pipeline -> vertex buffer
//      -> command list) that is torn down and rebuilt whole on every F2 switch,
//   5. the frame loop: BeginFrame -> Acquire -> BeginRenderPass(clear) -> SetPipeline ->
//      SetVertexBuffer -> Draw(3) -> EndRenderPass -> Submit -> Present -> EndFrame.

#if defined(_WIN32)

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "../common/SlangShaders.hpp"
#include "RHI/Device.hpp"
#include "kTrianglePack.hpp" // generated from shaders/triangle.slang
#include "RHI/Descriptors.hpp"
#include "RHI/Error.hpp"
#include "RHI/Log.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/Swapchain.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

// The WGL_ARB_create_context constants (normally from <GL/wglext.h>; defined here so the example
// builds with toolchains that do not ship the header).
#ifndef WGL_CONTEXT_MAJOR_VERSION_ARB
    #define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
    #define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
    #define WGL_CONTEXT_PROFILE_MASK_ARB  0x2094
#endif
#ifndef WGL_CONTEXT_CORE_PROFILE_BIT_ARB
    #define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001
    #define WGL_CONTEXT_ES2_PROFILE_BIT_EXT  0x00000004
#endif

namespace {

    // One triangle: red bottom-left, green bottom-right, blue top.
    struct Vertex { float x, y, z, r, g, b; };
    const Vertex kTriangle[3] = {
        {-0.5f, -0.5f, 0.0f, 1.0f, 0.2f, 0.2f},
        { 0.5f, -0.5f, 0.0f, 0.2f, 1.0f, 0.2f},
        { 0.0f,  0.5f, 0.0f, 0.2f, 0.4f, 1.0f},
    };

    // WM_PAINT's brush colour without the macro collision risk (RGB is a windows.h macro; keep
    // the literal form so the RHI headers never see it expand inside a namespace).
    HBRUSH CreateSolidBrushRGB(uint8_t r, uint8_t g, uint8_t b) {
        return CreateSolidBrush(RGB(r, g, b));
    }

    // ---- the raw Win32 window -----------------------------------------------------------------
    struct Win32Window {
        HWND hwnd = nullptr;
        HINSTANCE instance = nullptr;
        bool closed = false;
        bool resized = false;
        bool switchRequested = false;   // F2
        uint32_t width = 1280, height = 720;
    };

    LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* win = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (message) {
            case WM_DESTROY:
                if (win) { // null for a window being replaced on a renderer switch
                    win->closed = true;
                    PostQuitMessage(0);
                }
                return 0;
            case WM_SIZE:
                if (win && wparam != SIZE_MINIMIZED) {
                    win->width = static_cast<uint32_t>(LOWORD(lparam));
                    win->height = static_cast<uint32_t>(HIWORD(lparam));
                    win->resized = true;
                }
                return 0;
            case WM_KEYDOWN:
                if (wparam == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
                if (wparam == VK_F2 && win) { win->switchRequested = true; return 0; }
                break;
            case WM_PAINT: {
                // The frame loop presents continuously; validate the region so Windows stops
                // asking. (Swap chains are not done in WM_PAINT on purpose.)
                PAINTSTRUCT paint;
                BeginPaint(hwnd, &paint);
                EndPaint(hwnd, &paint);
                return 0;
            }
            default: break;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    bool CreateRawWindow(Win32Window& win, const wchar_t* title) {
        win.instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = win.instance;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)); // the mingw IDC macros need the explicit spelling
        wc.hbrBackground = CreateSolidBrushRGB(0x10, 0x14, 0x1c);
        wc.lpszClassName = L"RhiforgeWin32Triangle";
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

        RECT rect{0, 0, static_cast<LONG>(win.width), static_cast<LONG>(win.height)};
        AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
        win.hwnd = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW,
                                   CW_USEDEFAULT, CW_USEDEFAULT,
                                   rect.right - rect.left, rect.bottom - rect.top,
                                   nullptr, nullptr, win.instance, nullptr);
        if (!win.hwnd) return false;
        SetWindowLongPtrW(win.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&win));
        ShowWindow(win.hwnd, SW_SHOW);
        UpdateWindow(win.hwnd);
        return true;
    }

    // ---- the WGL plumbing the OpenGL backend needs --------------------------------------------
    // A GL context belongs to the windowing library, and this example IS the windowing library.
    // The state lives across F2 switches: the pixel format is chosen once per window, the context
    // itself is rebuilt with every OpenGL session (and deleted when that session goes away).
    struct GlState {
        HDC hdc = nullptr;
        HGLRC context = nullptr;     // the context the CURRENT OpenGL session renders into
        HMODULE opengl32 = nullptr;
        bool pixelFormatSet = false;
    };
    GlState g_gl;

    void EnsureGlPixelFormat() {
        if (g_gl.pixelFormatSet || !g_gl.hdc) return;
        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cDepthBits = 24;
        pfd.cStencilBits = 8;
        pfd.iLayerType = PFD_MAIN_PLANE;
        if (const int format = ChoosePixelFormat(g_gl.hdc, &pfd); format > 0) {
            // SetPixelFormat succeeds exactly once per window; coming back to OpenGL after an F2
            // round trip finds it already chosen (ChoosePixelFormat is deterministic for the same
            // descriptor) and SetPixelFormat's failure is ignored.
            SetPixelFormat(g_gl.hdc, format, &pfd);
        }
        g_gl.pixelFormatSet = GetPixelFormat(g_gl.hdc) > 0;
    }

    bool GlCreateContext(const rhi::GLContextDesc& desc) {
        EnsureGlPixelFormat();
        if (!g_gl.hdc || !g_gl.pixelFormatSet) return false;
        if (g_gl.context) { // an earlier OpenGL session: release and delete before the new one
            wglMakeCurrent(g_gl.hdc, nullptr);
            wglDeleteContext(g_gl.context);
            g_gl.context = nullptr;
        }
        // The modern context (wglCreateContextAttribsARB) is only reachable while SOME context is
        // current, so bootstrap a legacy one, fetch the extension pointer, then swap.
        HGLRC bootstrap = wglCreateContext(g_gl.hdc);
        if (!bootstrap || !wglMakeCurrent(g_gl.hdc, bootstrap)) return false;
        using PFN_CreateContextAttribsARB = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
        const auto createAttribs = reinterpret_cast<PFN_CreateContextAttribsARB>(
            wglGetProcAddress("wglCreateContextAttribsARB"));
        const int attribs[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB, desc.major,
            WGL_CONTEXT_MINOR_VERSION_ARB, desc.minor,
            WGL_CONTEXT_PROFILE_MASK_ARB,
            desc.esProfile ? WGL_CONTEXT_ES2_PROFILE_BIT_EXT : WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            0};
        HGLRC modern = createAttribs ? createAttribs(g_gl.hdc, nullptr, attribs) : nullptr;
        if (modern) {
            wglMakeCurrent(g_gl.hdc, nullptr);
            wglDeleteContext(bootstrap);
            if (!wglMakeCurrent(g_gl.hdc, modern)) { wglDeleteContext(modern); return false; }
        } else {
            modern = bootstrap;   // pre-3.0 driver: the legacy (compatibility) context still works
        }
        g_gl.context = modern;
        return true;
    }

    void GlReleaseContext() {
        if (!g_gl.context) return;
        wglMakeCurrent(g_gl.hdc, nullptr);
        wglDeleteContext(g_gl.context);
        g_gl.context = nullptr;
    }

    void GlSetSwapInterval(int interval) {
        using PFN_SwapIntervalEXT = BOOL(WINAPI*)(int);
        if (const auto swapInterval = reinterpret_cast<PFN_SwapIntervalEXT>(wglGetProcAddress("wglSwapIntervalEXT")))
            swapInterval(interval);
    }

    void GlSwapBuffers() {
        if (g_gl.hdc) SwapBuffers(g_gl.hdc);
    }

    void* GlGetProcAddress(const char* name) {
        if (const FARPROC proc = wglGetProcAddress(name)) return reinterpret_cast<void*>(proc);
        if (!g_gl.opengl32) g_gl.opengl32 = LoadLibraryW(L"opengl32.dll"); // GL 1.x entry points live in opengl32.dll itself
        return g_gl.opengl32 ? reinterpret_cast<void*>(GetProcAddress(g_gl.opengl32, name)) : nullptr;
    }

    // ---- the rhi window description ------------------------------------------------------------
    rhi::SurfaceDesc DescribeSurface(const Win32Window& win) {
        rhi::SurfaceDesc surface;
        surface.native = {rhi::NativeHandles::Kind::Win32, win.hwnd, win.instance};
        surface.pixelSize = [&win] {
            RECT client{};
            GetClientRect(win.hwnd, &client);
            return rhi::Extent2D{uint32_t(client.right), uint32_t(client.bottom)};
        };
        // The Vulkan road: the backend creates the surface from the HWND itself
        // (TryCreateSurfaceFromNativeHandles), but the INSTANCE must be created with the
        // surface extensions, and those come from the window description.
        surface.vulkanInstanceExtensions = {"VK_KHR_surface", "VK_KHR_win32_surface"};
        // The OpenGL road: the context belongs to the window, so the backend asks these hooks.
        surface.gl.createContext = [](const rhi::GLContextDesc& d) { return GlCreateContext(d); };
        surface.gl.setSwapInterval = [](int interval) { GlSetSwapInterval(interval); };
        surface.gl.swapBuffers = [] { GlSwapBuffers(); };
        surface.gl.getProcAddress = [](const char* name) { return GlGetProcAddress(name); };
        return surface;
    }

    // Every renderer gets its own HWND. Once a D3D flip-model swapchain has presented to a window,
    // other presentation paths on that window can fail (Vulkan: an endless OUT_OF_DATE loop).
    // Call only while no session is alive.
    bool ReplaceWindow(Win32Window& win, std::unique_ptr<rhi::NativeWindow>& window) {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        GetWindowPlacement(win.hwnd, &placement);
        const HWND old = win.hwnd;
        window.reset();
        if (g_gl.hdc) ReleaseDC(old, g_gl.hdc);
        g_gl.hdc = nullptr;
        g_gl.pixelFormatSet = false;
        SetWindowLongPtrW(old, GWLP_USERDATA, 0);
        if (!CreateRawWindow(win, L"Rhiforge triangle")) return false;
        SetWindowPlacement(win.hwnd, &placement);
        SetForegroundWindow(win.hwnd);
        DestroyWindow(old);
        g_gl.hdc = GetDC(win.hwnd);
        window = rhi::MakeNativeWindow(DescribeSurface(win));
        return true;
    }

    // ---- device config --------------------------------------------------------------------------
    rhi::DeviceConfig DeviceSetup(bool vsync, bool validation) {
        rhi::DeviceConfig config;
        config.enableValidation = validation; // RHI checks + Vulkan layers + D3D12 / D3D11 debug layers
        config.vsync = vsync;
        return config;
    }

    // ---- the shaders of ONE renderer -------------------------------------------------------------
    bool CreateShaders(rhi::IDevice& device, rhi::GraphicsAPI api, rhi::ShaderHandle& vs, rhi::ShaderHandle& fs) {
        return examples::CreateShaders(device, api, kTrianglePack, "win32_triangle", vs, fs);
    }

    // ---- one renderer, whole: built and torn down on every switch --------------------------------
    struct RenderSession {
        rhi::GraphicsAPI api = rhi::GraphicsAPI::None;
        std::unique_ptr<rhi::IDevice> device;
        std::unique_ptr<rhi::ISwapchain> swapchain;
        rhi::ShaderHandle vs, fs;
        rhi::PipelineLayoutHandle layout;
        rhi::PipelineHandle pipeline;
        rhi::BufferHandle vertices;
        std::unique_ptr<rhi::ICommandList> commands;
        rhi::Format backBuffer = rhi::Format::Undefined;
    };

    void DestroySession(RenderSession& s) {
        if (s.device) {
            if (s.vertices) s.device->Destroy(s.vertices);
            if (s.pipeline) s.device->Destroy(s.pipeline);
            if (s.layout) s.device->Destroy(s.layout);
            if (s.fs) s.device->Destroy(s.fs);
            if (s.vs) s.device->Destroy(s.vs);
            s.commands.reset();
            s.swapchain.reset();
            s.device.reset();   // handles must be dead before the device
        }
        // The GL context is the app's: the device died while it was current, now it can go.
        // (A partial build that failed before setting s.api still lands here - it is a no-op
        // when no context was ever created.)
        GlReleaseContext();
        s = RenderSession{};
    }

    // Builds a complete session on `window`; false means the renderer is not usable here. Only one
    // session may own the window at a time, so destroy the old one before calling this.
    bool BuildSession(rhi::GraphicsAPI api, rhi::NativeWindow* window, bool vsync, bool validation, RenderSession& out) {
        try {
            out.device = rhi::CreateDevice(api, DeviceSetup(vsync, validation), window);
            out.device->BeginFrame();

            rhi::SwapchainDesc swapDesc;
            swapDesc.vsync = vsync;
            // Vulkan would otherwise pick an sRGB format and brighten the colors compared to the others.
            if (api == rhi::GraphicsAPI::Vulkan) swapDesc.preferredFormat = rhi::Format::BGRA8Unorm;
            out.swapchain = out.device->CreateSwapchain(window, swapDesc);
            // Ask for the format instead of acquiring: every acquired image must be presented.
            out.backBuffer = out.swapchain->GetFormat();

            if (!CreateShaders(*out.device, api, out.vs, out.fs))
                throw rhi::Error(rhi::ErrorCode::ShaderCompileFailed, "shader compilation failed");

            out.layout = out.device->CreatePipelineLayout(rhi::PipelineLayoutDesc{});

            rhi::VertexLayout stream;
            stream.stride = sizeof(Vertex);
            stream.attributes = {{0, rhi::VertexFormat::Float32x3, offsetof(Vertex, x)},
                                 {1, rhi::VertexFormat::Float32x3, offsetof(Vertex, r)}};

            rhi::RenderPipelineDesc pipe;
            pipe.vertex = out.vs;
            pipe.fragment = out.fs;
            pipe.layout = out.layout;
            pipe.vertexBuffers = {stream};
            pipe.primitive.cull = rhi::CullMode::None;
            pipe.colorTargets = {{out.backBuffer}};
            pipe.name = "win32_triangle";
            out.pipeline = out.device->CreateRenderPipeline(pipe);
            if (!out.pipeline) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "pipeline creation failed");

            rhi::BufferDesc vbd;
            vbd.size = sizeof(kTriangle);
            vbd.usage = rhi::BufferUsage::Vertex;
            vbd.memory = rhi::MemoryType::Upload;
            vbd.name = "triangle";
            // Vulkan's clip-space Y points down; there is no projection matrix here, so flip the data.
            Vertex triangle[std::size(kTriangle)];
            std::copy(std::begin(kTriangle), std::end(kTriangle), triangle);
            if (out.device->GetCaps().clipYDown)
                for (Vertex& v : triangle) v.y = -v.y;
            out.vertices = out.device->CreateBuffer(vbd, std::as_bytes(std::span(triangle)));
            out.commands = out.device->CreateCommandList();
            out.device->EndFrame();
            out.api = api;
            return true;
        } catch (const rhi::Error& error) {
            std::printf("  %s: %s (%s)\n", rhi::ToString(api), error.what(), rhi::ErrorCodeName(error.Code()));
        }
        if (out.device) out.device->EndFrame();   // release the frame slot the build used
        DestroySession(out);
        return false;
    }

    void SetTitle(HWND hwnd, rhi::GraphicsAPI api) {
        char title[128];
        std::snprintf(title, sizeof(title), "Rhiforge triangle - %s (F2 = next renderer, ESC = quit)", rhi::ToString(api));
        SetWindowTextA(hwnd, title);
    }

} // namespace

int main(int argc, char** argv) {
    std::string rendererArg; // "", "d3d12", "d3d11", "vulkan", "opengl", "webgpu"
    bool vsync = true;
    bool validation = true;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.starts_with("--renderer=")) rendererArg = arg.substr(10);
        else if (arg == "--novsync") vsync = false;
        else if (arg == "--no-validation") validation = false;
        else if (arg == "--help") {
            std::printf("usage: win32_triangle [--renderer=d3d12|d3d11|vulkan|opengl|webgpu] [--novsync] [--no-validation]\n"
                        "  F2 switches the renderer at runtime, ESC quits.\n");
            return 0;
        }
    }

    rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) {
        std::printf("  [rhi %s] %.*s\n", rhi::LogLevelName(level), static_cast<int>(message.size()),
                    message.data());
    });

    Win32Window win;
    if (!CreateRawWindow(win, L"Rhiforge triangle")) {
        std::printf("cannot create the Win32 window\n");
        return 1;
    }
    g_gl.hdc = GetDC(win.hwnd);   // one device context for the whole run (the WGL hooks use it)

    // The rhi::NativeWindow must outlive every device and swapchain made from it.
    std::unique_ptr<rhi::NativeWindow> window = rhi::MakeNativeWindow(DescribeSurface(win));

    // The renderer cycle, in switch order. Whatever is compiled into THIS build participates;
    // the argument forces the start (with no argument the chain runs D3D12 first).
    const rhi::GraphicsAPI kAllCycle[] = {rhi::GraphicsAPI::D3D12, rhi::GraphicsAPI::D3D11,
                                          rhi::GraphicsAPI::Vulkan, rhi::GraphicsAPI::OpenGL,
                                          rhi::GraphicsAPI::WebGPU};
    std::vector<rhi::GraphicsAPI> cycle;
    for (const rhi::GraphicsAPI candidate : kAllCycle) {
        for (const rhi::GraphicsAPI available : rhi::AvailableApis())
            if (available == candidate) { cycle.push_back(candidate); break; }
    }
    if (cycle.empty()) {
        std::printf("no renderer is compiled into this build\n");
        return 1;
    }
    if (!rendererArg.empty()) {   // explicit --renderer=xxx: exactly that backend, no fallback
        const auto match = [&](const rhi::GraphicsAPI api) {
            std::string name = rhi::ToString(api);
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return name == rendererArg;
        };
        auto it = std::find_if(cycle.begin(), cycle.end(), match);
        if (it == cycle.end()) {
            std::printf("--renderer=%s: that renderer is not compiled into this build (available:",
                        rendererArg.c_str());
            for (const rhi::GraphicsAPI api : cycle) std::printf(" %s", rhi::ToString(api));
            std::printf(")\n");
            return 1;
        }
        const rhi::GraphicsAPI chosen = *it;
        cycle.clear();
        cycle.push_back(chosen);
    }

    // Startup: the first renderer of the cycle that builds a whole session wins.
    RenderSession session;
    bool started = false;
    for (const rhi::GraphicsAPI candidate : cycle) {
        if (candidate != cycle.front() && !ReplaceWindow(win, window)) break;
        std::printf("trying %s ...\n", rhi::ToString(candidate));
        if (BuildSession(candidate, window.get(), vsync, validation, session)) { started = true; break; }
    }
    if (!started) {
        std::printf("no renderer could create a session\n");
        return 1;
    }
    std::printf("renderer: %s\n", rhi::ToString(session.api));
    SetTitle(win.hwnd, session.api);

    // ---- the frame loop -------------------------------------------------------------------------
    const std::array<float, 4> clear{0.06f, 0.08f, 0.11f, 1.0f};
    MSG message{};
    while (!win.closed) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) win.closed = true;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (win.closed) break;

        if (win.switchRequested) {
            win.switchRequested = false;
            const auto current = std::find(cycle.begin(), cycle.end(), session.api);
            const size_t index = current == cycle.end() ? 0 : static_cast<size_t>(current - cycle.begin());
            // Destroy FIRST: two swapchains (or a GL context and a swapchain) must not share a window.
            DestroySession(session);
            // The last step is the previous renderer again, in case no other one works.
            for (size_t step = 1; step <= cycle.size(); ++step) {
                const rhi::GraphicsAPI candidate = cycle[(index + step) % cycle.size()];
                std::printf("F2: switching to %s ...\n", rhi::ToString(candidate));
                if (!ReplaceWindow(win, window)) break;
                if (BuildSession(candidate, window.get(), vsync, validation, session)) {
                    std::printf("F2: renderer is now %s\n", rhi::ToString(session.api));
                    SetTitle(win.hwnd, session.api);
                    break;
                }
                std::printf("  %s unavailable - trying the next renderer\n", rhi::ToString(candidate));
            }
            if (!session.device) {
                std::printf("no renderer could create a session\n");
                break;
            }
            if (win.closed) break;
        }

        if (win.resized) {
            session.swapchain->Resize(win.width, win.height);
            win.resized = false;
        }

        session.device->BeginFrame();
        auto back = session.swapchain->Acquire();
        if (!back) { session.device->EndFrame(); Sleep(10); continue; } // minimized / out of date: skip, don't spin

        rhi::RenderPassDesc pass;
        pass.colors[0] = rhi::ColorAttachment{back->texture, {}, rhi::LoadOp::Clear,
                                              rhi::StoreOp::Store, clear};
        pass.colorCount = 1;
        pass.name = "frame";

        session.commands->BeginRenderPass(pass);
        session.commands->SetPipeline(session.pipeline);
        session.commands->SetVertexBuffer(0, session.vertices);
        session.commands->Draw(3);
        session.commands->EndRenderPass();

        session.device->Submit(*session.commands);
        session.swapchain->Present();
        session.device->EndFrame();
    }

    // Cleanup in the reverse order of creation (handles must be dead before the device).
    DestroySession(session);
    if (g_gl.hdc) ReleaseDC(win.hwnd, g_gl.hdc);
    window.reset();
    return 0;
}

#else // !_WIN32

// The example is a Windows showcase (the raw Win32 window API); everywhere else it builds to a
// note so the package still configures on every platform.
#include <cstdio>
int main() {
    std::printf("win32_triangle needs Windows (it is the raw Win32 window API showcase).\n");
    return 0;
}

#endif // _WIN32
