// RhiForge surface layer: rhi::SurfaceDesc / rhi::MakeNativeWindow. Plain C++ - no window system, no GPU, no driver.
// (That the ENGINE's window class is a rhi::NativeWindow is checked on the engine side: tests/EngineWindowTests.cpp.)

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/Device.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/null/NullDevice.hpp"

namespace {
    int g_marker = 0; // a stable address to use as a fake native handle
    void* Handle(int offset = 0) { return &g_marker + offset; }
}

TEST(SurfaceDesc, PixelSizeComesFromTheHook) {
    rhi::SurfaceDesc d;
    uint32_t w = 800, h = 600;
    d.pixelSize = [&] { return rhi::Extent2D{w, h}; };
    auto win = rhi::MakeNativeWindow(std::move(d));
    EXPECT_EQ(win->GetPixelSize().width, 800u);
    w = 1024; h = 0; // the hook is live: a minimised window reports a zero axis
    EXPECT_EQ(win->GetPixelSize().width, 1024u);
    EXPECT_TRUE(win->GetPixelSize().IsZero());
}

TEST(SurfaceDesc, MissingHooksAreSafeDefaults) {
    auto win = rhi::MakeNativeWindow({});
    EXPECT_TRUE(win->GetPixelSize().IsZero());
    EXPECT_TRUE(win->GetRequiredVulkanInstanceExtensions().empty());
    rhi::VulkanSurfaceHandle surface = 7;
    EXPECT_FALSE(win->CreateVulkanSurface(Handle(), &surface));
    EXPECT_FALSE(win->CreateGLContext({}));
    win->SetGLSwapInterval(1); // must not crash
    win->GLSwapBuffers();
    EXPECT_EQ(win->GetGLProcAddress("glClear"), nullptr);
    EXPECT_TRUE(win->GetCanvasSelector().empty());
    EXPECT_EQ(win->GetWin32Window(), nullptr);
}

TEST(SurfaceDesc, VulkanHooksAreForwarded) {
    rhi::SurfaceDesc d;
    d.vulkanInstanceExtensions = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    void* seenInstance = nullptr;
    d.createVulkanSurface = [&](rhi::VulkanInstanceHandle inst, rhi::VulkanSurfaceHandle* out) { seenInstance = inst; *out = 0xABCD; return true; };
    auto win = rhi::MakeNativeWindow(std::move(d));
    const auto ext = win->GetRequiredVulkanInstanceExtensions();
    ASSERT_EQ(ext.size(), 2u);
    EXPECT_STREQ(ext[1], "VK_KHR_win32_surface");
    rhi::VulkanSurfaceHandle surface = 0;
    EXPECT_TRUE(win->CreateVulkanSurface(Handle(3), &surface));
    EXPECT_EQ(seenInstance, Handle(3));
    EXPECT_EQ(surface, 0xABCDu);
    EXPECT_FALSE(win->CreateVulkanSurface(Handle(), nullptr)) << "a null out-pointer is a failure, not a crash";
}

TEST(SurfaceDesc, GLHooksAreForwarded) {
    rhi::SurfaceDesc d;
    rhi::GLContextDesc seen;
    int interval = -1, swaps = 0;
    d.gl.createContext = [&](const rhi::GLContextDesc& c) { seen = c; return true; };
    d.gl.setSwapInterval = [&](int i) { interval = i; };
    d.gl.swapBuffers = [&] { ++swaps; };
    d.gl.getProcAddress = [](const char* name) -> void* { return std::string(name) == "glClear" ? Handle(5) : nullptr; };
    auto win = rhi::MakeNativeWindow(std::move(d));
    rhi::GLContextDesc want; want.major = 4; want.minor = 6; want.esProfile = true; want.vsync = false;
    EXPECT_TRUE(win->CreateGLContext(want));
    EXPECT_EQ(seen.major, 4); EXPECT_EQ(seen.minor, 6); EXPECT_TRUE(seen.esProfile); EXPECT_FALSE(seen.vsync);
    win->SetGLSwapInterval(0);
    win->GLSwapBuffers(); win->GLSwapBuffers();
    EXPECT_EQ(interval, 0);
    EXPECT_EQ(swaps, 2);
    EXPECT_EQ(win->GetGLProcAddress("glClear"), Handle(5));
    EXPECT_EQ(win->GetGLProcAddress("glNope"), nullptr);
}

TEST(SurfaceDesc, NativeHandlesAreOnlyReportedForTheirOwnKind) {
    using Kind = rhi::NativeHandles::Kind;
    auto make = [](Kind kind, void* window, void* display, const char* canvas = nullptr) {
        rhi::SurfaceDesc d; d.native = {kind, window, display, canvas};
        return rhi::MakeNativeWindow(std::move(d));
    };
    auto win32 = make(Kind::Win32, Handle(1), Handle(2));
    EXPECT_EQ(win32->GetWin32Window(), Handle(1));
    EXPECT_EQ(win32->GetWin32Instance(), Handle(2));
    EXPECT_EQ(win32->GetX11Display(), nullptr);
    EXPECT_EQ(win32->GetWaylandSurface(), nullptr);

    auto xlib = make(Kind::Xlib, reinterpret_cast<void*>(uintptr_t{0x1234}), Handle(4));
    EXPECT_EQ(xlib->GetX11Window(), 0x1234u);
    EXPECT_EQ(xlib->GetX11Display(), Handle(4));
    EXPECT_EQ(xlib->GetWin32Window(), nullptr);

    auto wayland = make(Kind::Wayland, Handle(5), Handle(6));
    EXPECT_EQ(wayland->GetWaylandSurface(), Handle(5));
    EXPECT_EQ(wayland->GetWaylandDisplay(), Handle(6));
    EXPECT_EQ(wayland->GetX11Window(), 0u);

    auto metal = make(Kind::MetalLayer, Handle(7), nullptr);
    EXPECT_EQ(metal->GetCAMetalLayer(), Handle(7));
    auto android = make(Kind::Android, Handle(8), nullptr);
    EXPECT_EQ(android->GetAndroidNativeWindow(), Handle(8));
    EXPECT_EQ(android->GetCAMetalLayer(), nullptr);
    auto web = make(Kind::WebCanvas, nullptr, nullptr, "#canvas");
    EXPECT_EQ(web->GetCanvasSelector(), "#canvas");
    auto none = make(Kind::None, Handle(9), Handle(9), "#x");
    EXPECT_EQ(none->GetWin32Window(), nullptr);
    EXPECT_TRUE(none->GetCanvasSelector().empty());
}

TEST(SurfaceDesc, DrivesASwapchainOnTheNullDevice) {
    rhi::SurfaceDesc d;
    d.pixelSize = [] { return rhi::Extent2D{1280, 720}; };
    auto win = rhi::MakeNativeWindow(std::move(d));
    auto dev = rhi::CreateDevice(rhi::GraphicsAPI::None, rhi::DeviceConfig{}, win.get());
    ASSERT_TRUE(dev);
    auto sc = dev->CreateSwapchain(win.get(), {}); // size 0 = ask the window
    ASSERT_TRUE(sc);
    const auto frame = sc->Acquire();
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->width, 1280u);
    EXPECT_EQ(frame->height, 720u);
}
