#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"

namespace testbed {
    struct RunInfo {
        std::string scene, backend;
        uint32_t width, height;
        int warmup, count;
    };
    // Bench measurements: wall time per frame, CPU recording time and, where supported, GPU pass time.
    class Profiler {
    public:
        Profiler(rhi::IDevice& device, int warmup);
        ~Profiler();
        void BeginFrame(rhi::ICommandList& commands, int frame);
        void EndPass(rhi::ICommandList& commands);
        void EndFrame(double frameMs);
        void Write(const RunInfo& info, const std::string& jsonPath, const std::string& tracePath) const;
    private:
        static constexpr int kPools = 4; // more than the frames in flight, so reading never waits
        rhi::IDevice& m_device;
        rhi::QueryPoolHandle m_pools[kPools];
        int m_warmup, m_frame = 0;
        double m_recordStart = 0;
        std::vector<double> m_frameMs, m_recordMs, m_gpuMs;
    };
}
