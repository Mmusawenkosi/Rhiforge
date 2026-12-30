#pragma once
#include <string>
#include "RHI/Types.hpp"
#include "RHI/Device.hpp"

namespace testbed {
    struct TestOptions {
        rhi::GraphicsAPI api = rhi::GraphicsAPI::Software;
        std::string scene = "all";
        rhi::NativeWindow* window = nullptr; // only OpenGL needs one
        std::string references, output = "testbed-output";
        int tolerance = 2;
        bool update = false;       // write references instead of comparing
        bool corruptPixel = false; // self-check: damage one pixel, the run must fail
    };
    // Returns the process exit code: 0 = nothing failed. `errors` counts RHI errors logged so far.
    int RunTests(const TestOptions& options, const int& errors);
}
