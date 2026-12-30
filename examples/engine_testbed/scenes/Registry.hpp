#pragma once
#include <memory>
#include <span>
#include "scenes/Scene.hpp"

namespace testbed {
    struct SceneEntry {
        const char* name;
        std::unique_ptr<Scene> (*make)();
    };
    std::span<const SceneEntry> Scenes();
}
