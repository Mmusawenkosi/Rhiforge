#pragma once
#include <memory>
#include <string>
#include "RHI/GraphicsAPI.hpp"
#include "RHI/NativeWindow.hpp"
#include "RHI/Types.hpp"

namespace testbed {
    class Platform {
    public:
        virtual ~Platform() = default;
        virtual bool Poll() = 0;                       // false = the user asked to quit
        virtual rhi::Extent2D PixelSize() const = 0;
        virtual rhi::NativeWindow* Window() = 0;       // nullptr when headless
        virtual void SetTitle(const std::string&) {}
    };
    // Implemented by PlatformSdl.cpp or PlatformNone.cpp. Throws std::runtime_error.
    std::unique_ptr<Platform> CreateWindowPlatform(int width, int height, bool vsync, rhi::GraphicsAPI api, bool hidden = false);
}
