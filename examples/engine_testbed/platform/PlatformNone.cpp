#include <stdexcept>
#include "platform/Platform.hpp"

namespace testbed {
    std::unique_ptr<Platform> CreateWindowPlatform(int, int, bool, rhi::GraphicsAPI, bool) {
        throw std::runtime_error("built without SDL: use --headless");
    }
}
