#pragma once
#include <string>
#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"

namespace testbed {
    struct Context {
        rhi::IDevice& device;
        rhi::Format format;
        rhi::GraphicsAPI api;
    };
    struct Scene {
        virtual ~Scene() = default;
        virtual const char* Name() const = 0;
        virtual bool Supported(const rhi::DeviceCaps&, std::string& why) const = 0;
        virtual void SetCount(int) {} // --count; 0 keeps the default. Call before Setup.
        virtual void Setup(Context&) = 0;
        virtual void Update(double fixedDt) = 0;
        virtual void Render(Context&, rhi::ICommandList&, rhi::TextureHandle target) = 0;
        virtual void Teardown(Context&) = 0;
    };
}
