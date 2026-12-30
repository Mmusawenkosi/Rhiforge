#pragma once
#include <memory>
#include "scenes/Scene.hpp"

namespace testbed {
    std::unique_ptr<Scene> MakeDraws();
    std::unique_ptr<Scene> MakeFill();
    std::unique_ptr<Scene> MakeChurn();
}
