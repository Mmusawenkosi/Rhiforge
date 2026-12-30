#pragma once
#include <span>
#include <string>
#include "RHI/Device.hpp"

namespace testbed {
    // Pixel-exact checks of the RHI operations that run the backends' own shaders.
    struct CheckContext {
        rhi::IDevice& device;
        rhi::GraphicsAPI api;
        bool corrupt;       // damage one read-back byte: the check must then fail
        std::string why;    // failure or skip reason
    };
    enum class CheckResult { Pass, Fail, Skip };
    struct Check {
        const char* name;
        CheckResult (*run)(CheckContext&);
    };
    std::span<const Check> InternalChecks();
}
