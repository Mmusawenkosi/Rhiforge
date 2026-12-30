#include "profile/Profiler.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>

namespace testbed {
    namespace {
        double NowMs() {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        using File = std::unique_ptr<std::FILE, int (*)(std::FILE*)>;
        File Create(const std::string& path) {
            File f(std::fopen(path.c_str(), "w"), &std::fclose);
            if (!f) throw std::runtime_error("cannot write " + path);
            return f;
        }
        void Stats(std::FILE* f, const char* name, std::vector<double> v) {
            if (v.empty()) { std::fprintf(f, "  \"%s\": null", name); return; } // not available is not zero
            std::sort(v.begin(), v.end());
            const auto at = [&v](double q) { return v[static_cast<size_t>(q * (v.size() - 1) + 0.5)]; };
            std::fprintf(f, "  \"%s\": {\"samples\": %zu, \"median\": %.4f, \"p95\": %.4f, \"p99\": %.4f, \"max\": %.4f}",
                         name, v.size(), at(0.5), at(0.95), at(0.99), v.back());
        }
    }
    Profiler::Profiler(rhi::IDevice& device, int warmup) : m_device(device), m_warmup(warmup) {
        if (device.GetCaps().timestampQueries)
            for (auto& pool : m_pools) pool = device.CreateQueryPool({.kind = rhi::QueryKind::Timestamps, .capacity = 2});
    }
    Profiler::~Profiler() {
        for (auto pool : m_pools)
            if (pool.IsValid()) m_device.Destroy(pool);
    }
    void Profiler::BeginFrame(rhi::ICommandList& commands, int frame) {
        m_frame = frame;
        const auto pool = m_pools[frame % kPools];
        if (pool.IsValid()) {
            const int written = frame - kPools; // the frame whose results this pool still holds
            if (written >= m_warmup) {
                const auto t = m_device.ResolveQueryPool(pool);
                if (t.size() == 2 && t[1] > t[0]) m_gpuMs.push_back(static_cast<double>(t[1] - t[0]) / 1e6);
            }
            if (written >= 0) m_device.ResetQueryPool(pool);
        }
        m_recordStart = NowMs();
        if (pool.IsValid()) commands.WriteTimestamp(pool, 0);
    }
    void Profiler::EndPass(rhi::ICommandList& commands) {
        const auto pool = m_pools[m_frame % kPools];
        if (pool.IsValid()) commands.WriteTimestamp(pool, 1);
        if (m_frame >= m_warmup) m_recordMs.push_back(NowMs() - m_recordStart);
    }
    void Profiler::EndFrame(double frameMs) {
        if (m_frame >= m_warmup) m_frameMs.push_back(frameMs);
    }
    void Profiler::Write(const RunInfo& info, const std::string& jsonPath, const std::string& tracePath) const {
        const File f = Create(jsonPath);
        const auto memory = m_device.GetMemoryBudget();
#if defined(NDEBUG)
        const char* build = "release";
#else
        const char* build = "debug";
#endif
        std::fprintf(f.get(), "{\n  \"scene\": \"%s\",\n  \"backend\": \"%s\",\n  \"build\": \"%s\",\n  \"width\": %u,\n"
                              "  \"height\": %u,\n  \"warmup\": %d,\n  \"count\": %d,\n  \"memory_used_bytes\": %llu,\n",
                     info.scene.c_str(), info.backend.c_str(), build, info.width, info.height, info.warmup, info.count,
                     static_cast<unsigned long long>(memory.usedBytes));
        Stats(f.get(), "frame_ms", m_frameMs);
        std::fprintf(f.get(), ",\n");
        Stats(f.get(), "cpu_record_ms", m_recordMs);
        std::fprintf(f.get(), ",\n");
        Stats(f.get(), "gpu_pass_ms", m_gpuMs);
        std::fprintf(f.get(), "\n}\n");
        if (!tracePath.empty()) { // Chrome trace format; frames laid end to end
            const File t = Create(tracePath);
            double at = 0;
            std::fprintf(t.get(), "[");
            for (size_t i = 0; i < m_frameMs.size(); ++i) {
                std::fprintf(t.get(), "%s\n{\"name\":\"frame\",\"ph\":\"X\",\"pid\":1,\"tid\":1,\"ts\":%.1f,\"dur\":%.1f}",
                             i ? "," : "", at * 1000, m_frameMs[i] * 1000);
                if (i < m_recordMs.size())
                    std::fprintf(t.get(), ",\n{\"name\":\"record\",\"ph\":\"X\",\"pid\":1,\"tid\":2,\"ts\":%.1f,\"dur\":%.1f}",
                                 at * 1000, m_recordMs[i] * 1000);
                at += m_frameMs[i];
            }
            std::fprintf(t.get(), "\n]\n");
        }
        std::printf("wrote %s (%zu frames)\n", jsonPath.c_str(), m_frameMs.size());
    }
}
