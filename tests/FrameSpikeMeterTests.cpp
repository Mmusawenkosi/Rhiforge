// RhiForge FrameSpikeMeter: the CPU-cost counter behind the GL backends' "slow frame" warning. Header-only, clock injected,
// so every case is deterministic. The numbers below are real frames from a GL run on an Intel HD 620.

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "RHI/FrameSpikeMeter.hpp"

namespace {
    using Clock = rhi::FrameSpikeMeter::Clock;
    using Ms = std::chrono::duration<double, std::milli>;

    // Runs `frames - 1` quiet frames, then one frame that took `totalMs` with the given breakdown.
    struct Scenario {
        rhi::FrameSpikeMeter meter;
        Clock::time_point t0 = Clock::now();
        void Warmup(int frames = 70) { for (int i = 0; i < frames; ++i) { meter.Begin(t0); std::string ignored; (void)meter.End(1e9, ignored, t0); } }
        bool Frame(double totalMs, double replayMs, size_t commands, double presentMs, std::string& report, double thresholdMs = 24.0) {
            meter.Begin(t0);
            meter.NoteReplay(replayMs, commands);
            meter.NotePresent(presentMs);
            return meter.End(thresholdMs, report, t0 + std::chrono::duration_cast<Clock::duration>(Ms(totalMs)));
        }
    };
}

TEST(FrameSpikeMeter, StartupFramesAreNeverReported) {
    rhi::FrameSpikeMeter meter;
    const auto t0 = Clock::now();
    std::string report;
    for (int i = 0; i < 59; ++i) {
        meter.Begin(t0);
        EXPECT_FALSE(meter.End(1.0, report, t0 + std::chrono::seconds(1))) << "frame " << i;
    }
}

TEST(FrameSpikeMeter, AVsyncWaitIsNotCpuTime) {
    // frame 3336 of the log: 26.9 ms total, 10.7 ms of replay; the rest was the display, not the CPU.
    Scenario s; s.Warmup();
    std::string report;
    EXPECT_FALSE(s.Frame(26.9, 10.7, 12, /*present*/ 14.0, report)) << report;
}

TEST(FrameSpikeMeter, ARealCpuStallIsReportedWithItsBreakdown) {
    // frame 246 of the log: 187.9 ms, of which 182.1 ms inside the replay.
    Scenario s; s.Warmup();
    std::string report;
    ASSERT_TRUE(s.Frame(187.9, 182.1, 340, /*present*/ 3.0, report));
    EXPECT_NE(report.find("replay 182.1 ms"), std::string::npos) << report;
    EXPECT_NE(report.find("340 commands"), std::string::npos) << "the command count must reach the report: " << report;
    EXPECT_NE(report.find("3.0 ms waiting in present"), std::string::npos) << report;
    EXPECT_NE(report.find("184.9 ms CPU"), std::string::npos) << "CPU = total minus the present wait: " << report;
}

TEST(FrameSpikeMeter, TheThresholdAppliesToCpuTimeOnly) {
    Scenario s; s.Warmup();
    std::string report;
    EXPECT_TRUE(s.Frame(40.0, 30.0, 5, 2.0, report)) << "38 ms of CPU work is over a 24 ms budget";
    EXPECT_FALSE(s.Frame(40.0, 5.0, 5, 30.0, report)) << "10 ms of CPU work then a 30 ms wait is fine";
    EXPECT_FALSE(s.Frame(24.0, 1.0, 1, 24.0, report)) << "a frame that was all waiting";
}

TEST(FrameSpikeMeter, PresentLongerThanTheFrameNeverGoesNegative) {
    Scenario s; s.Warmup();
    std::string report;
    EXPECT_FALSE(s.Frame(10.0, 1.0, 1, 50.0, report));
}

TEST(FrameSpikeMeter, CountersResetEveryFrame) {
    Scenario s; s.Warmup();
    std::string report;
    ASSERT_TRUE(s.Frame(100.0, 90.0, 500, 0.0, report));
    ASSERT_TRUE(s.Frame(100.0, 90.0, 7, 0.0, report));
    EXPECT_NE(report.find("7 commands"), std::string::npos) << "the second report must not carry the first frame's 500: " << report;
}
