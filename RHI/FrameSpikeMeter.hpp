// SPDX-License-Identifier: Apache-2.0
#pragma once

// Per-frame CPU cost counters for the GL backends. A hitch with a steady frame counter is one slow
// frame: this says how slow, and what that frame did (replay time, commands, uploads), so the cause
// can be read from the log instead of guessed.
//
// The time the frame spent BLOCKED presenting (SwapBuffers waiting for the display / compositor) is measured
// separately and is not CPU work: with vsync a frame that finishes its work in 13 ms still takes 33 ms when it just
// misses a vblank, and calling that "28 ms CPU" sends you looking for a problem the CPU does not have. Only the work
// the CPU actually did is compared with the threshold; the present wait is reported next to it for context.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace rhi {
    class FrameSpikeMeter {
        public:
        using Clock = std::chrono::steady_clock;

        void Begin(Clock::time_point now = Clock::now()) {
            m_start = now;
            m_replayMs = 0.0;
            m_presentMs = 0.0;
            m_commands = m_writes = m_writeBytes = m_uploads = m_uploadBytes = 0;
            ++m_frame;
        }
        void NoteBufferWrite(size_t bytes) { ++m_writes; m_writeBytes += bytes; }
        void NoteTextureUpload(size_t bytes) { ++m_uploads; m_uploadBytes += bytes; }
        void NoteReplay(double ms, size_t commands) { m_replayMs += ms; m_commands += commands; }
        void NotePresent(double ms) { m_presentMs += ms; } // time blocked in SwapBuffers: waiting, not working

        static double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

        // True (and `report` filled) when this frame's CPU time went over the threshold. CPU time is
        // BeginFrame to EndFrame MINUS the time blocked in present. The first frames are skipped: startup
        // compiles are logged by their own timers.
        bool End(double thresholdMs, std::string& report, Clock::time_point now = Clock::now()) const {
            if (m_frame < 60) return false;
            const double total = std::chrono::duration<double, std::milli>(now - m_start).count();
            const double ms = total > m_presentMs ? total - m_presentMs : 0.0;
            if (ms < thresholdMs) return false;
            char text[320];
            std::snprintf(text, sizeof(text),
                          "frame %llu: %.1f ms CPU (replay %.1f ms, %llu commands; plus %.1f ms waiting in present), %llu buffer writes (%llu KB), %llu texture uploads (%llu KB)",
                          static_cast<unsigned long long>(m_frame), ms, m_replayMs, static_cast<unsigned long long>(m_commands), m_presentMs,
                          static_cast<unsigned long long>(m_writes), static_cast<unsigned long long>(m_writeBytes / 1024),
                          static_cast<unsigned long long>(m_uploads), static_cast<unsigned long long>(m_uploadBytes / 1024));
            report = text;
            return true;
        }

        private:
        Clock::time_point m_start = Clock::now();
        double m_replayMs = 0.0, m_presentMs = 0.0;
        uint64_t m_frame = 0, m_commands = 0, m_writes = 0, m_writeBytes = 0, m_uploads = 0, m_uploadBytes = 0;
    };
}
