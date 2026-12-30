// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>

#include "RHI/Env.hpp"
#include "RHI/software/SoftwareSettings.hpp"

namespace rhi::Software {
    namespace {
        std::mutex g_mutex;
        Settings g_settings;

        void Override(const char* name, float& value) {
            if (const auto env = rhi::detail::EnvValue(name); env && !env->empty()) value = static_cast<float>(std::atof(env->c_str()));
        }
        constexpr float kStep = 1.0f / 16.0f;
    }

    void SetSettings(const Settings& s) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_settings = s;
    }
    Settings GetSettings() {
        Settings s;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            s = g_settings;
        }
        Override("TITAN_SW_SCALE", s.renderScale);
        Override("TITAN_SW_FPS", s.targetFps);
        Override("TITAN_SW_MIN_SCALE", s.minScale);
        s.minScale = std::clamp(s.minScale, 0.1f, 1.0f);
        if (s.renderScale > 0.0f) s.renderScale = std::clamp(s.renderScale, 0.1f, 1.0f);
        s.initialScale = std::clamp(s.initialScale, s.minScale, 1.0f);
        if (!(s.targetFps >= 1.0f)) s.targetFps = 30.0f;
        return s;
    }

    ResolutionController::ResolutionController(const Settings& s)
        : m_budgetMs(1000.0f / s.targetFps), m_minScale(s.minScale), m_scale(s.initialScale) {}

    float ResolutionController::Update(float frameMs) {
        m_average = m_average <= 0.0f ? frameMs : m_average * 0.8f + frameMs * 0.2f;
        ++m_framesSinceChange;
        if (m_framesSinceChange < 8) return m_scale; // let the average settle at the current resolution
        float next = m_scale;
        if (m_average > m_budgetMs * 1.1f) {
            next = std::floor(m_scale * std::sqrt(m_budgetMs / m_average) / kStep) * kStep;
            next = std::min(next, m_scale - kStep);
        } else if (m_framesSinceChange >= 45) {
            const float up = m_scale + kStep;
            if (m_average * (up / m_scale) * (up / m_scale) < m_budgetMs * 0.9f) next = up; // only if the bigger frame still fits
        }
        next = std::clamp(next, m_minScale, 1.0f);
        if (next != m_scale) {
            m_scale = next;
            m_average = 0.0f;
            m_framesSinceChange = 0;
        }
        return m_scale;
    }
}
