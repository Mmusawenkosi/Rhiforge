#pragma once
#include <cstdint>

namespace testbed {
    // Average frames per second over a short window, so the number is readable.
    class FpsCounter {
    public:
        explicit FpsCounter(double window = 0.5) : m_window(window) {}
        // Call once per frame with that frame's duration. True when the reading changed.
        bool Tick(double seconds) {
            m_time += seconds;
            ++m_frames;
            if (m_time < m_window) return false;
            m_fps = m_frames / m_time;
            m_ms = 1000.0 * m_time / m_frames;
            m_time = 0;
            m_frames = 0;
            return true;
        }
        double Fps() const { return m_fps; }
        double Ms() const { return m_ms; }
    private:
        double m_window, m_time = 0, m_fps = 0, m_ms = 0;
        uint32_t m_frames = 0;
    };
}
