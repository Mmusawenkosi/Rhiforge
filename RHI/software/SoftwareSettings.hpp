// SPDX-License-Identifier: Apache-2.0
// Software backend - performance settings. A CPU cannot shade a native-resolution frame in real time, so the swapchain
// renders at an INTERNAL resolution and scales the finished frame up to the window (see SwSwapchain.hpp).
#pragma once

#include <cstdint>

namespace rhi::Software {
    struct Settings {
        // Internal resolution as a fraction of the window's, per axis (0.5 on a 1920x1080 window renders 960x540, a quarter of
        // the pixels). 0 = adaptive: chosen at run time to hold targetFps.
        float renderScale = 0.0f;
        float targetFps = 30.0f;   // adaptive mode: the frame-rate to aim for
        float minScale = 0.25f;    // adaptive mode: never go below this
        float initialScale = 0.5f; // adaptive mode: where it starts
    };

    // Applies to swapchains created afterwards. The environment overrides it, field by field:
    // TITAN_SW_SCALE (0.1..1, or 0 = adaptive), TITAN_SW_FPS, TITAN_SW_MIN_SCALE.
    void SetSettings(const Settings& settings);
    Settings GetSettings();

    // Chooses the internal resolution from measured frame costs. Rendering cost is proportional to the pixel count, i.e. to
    // scale^2, so a frame that takes r times the budget wants scale / sqrt(r). It moves in 1/16 steps, drops quickly when
    // over budget and climbs back slowly (every change re-creates the renderer's targets, so it must not oscillate).
    class ResolutionController {
        public:
        explicit ResolutionController(const Settings& settings);
        float Scale() const { return m_scale; }
        // Call once per presented frame with that frame's CPU render time. Returns the scale for the next frame.
        float Update(float frameMs);

        private:
        float m_budgetMs, m_minScale, m_scale;
        float m_average = 0.0f;
        uint32_t m_framesSinceChange = 0;
    };
}
