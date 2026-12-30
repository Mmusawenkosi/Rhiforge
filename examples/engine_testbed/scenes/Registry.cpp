#include "scenes/Registry.hpp"
#include "scenes/ClearTriangle.hpp"
#include "scenes/Workloads.hpp"

namespace testbed {
    std::span<const SceneEntry> Scenes() {
        static constexpr SceneEntry kScenes[] = {
            {"clear_triangle", &MakeClearTriangle},
            {"draws", &MakeDraws},
            {"fill", &MakeFill},
            {"churn", &MakeChurn},
        };
        return kScenes;
    }
}
