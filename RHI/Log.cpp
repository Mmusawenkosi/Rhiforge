// SPDX-License-Identifier: Apache-2.0
#include "RHI/Log.hpp"

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>

namespace rhi {
    namespace {
        std::mutex g_mutex;
        std::shared_ptr<const LogSink> g_sink; // null = default sink
        std::atomic<LogLevel> g_minimum{LogLevel::Trace};

        void DefaultSink(LogLevel level, std::string_view message) {
            std::FILE* out = (level == LogLevel::Warn || level == LogLevel::Error) ? stderr : stdout;
            std::fprintf(out, "[rhi][%s] %.*s\n", LogLevelName(level), static_cast<int>(message.size()), message.data());
        }
    }

    void SetLogSink(LogSink sink) {
        std::shared_ptr<const LogSink> next = sink ? std::make_shared<const LogSink>(std::move(sink)) : nullptr;
        std::lock_guard lock(g_mutex);
        g_sink = std::move(next);
    }

    void SetLogLevel(LogLevel minimum) { g_minimum.store(minimum, std::memory_order_relaxed); }
    LogLevel GetLogLevel() { return g_minimum.load(std::memory_order_relaxed); }

    const char* LogLevelName(LogLevel level) {
        switch (level) {
            case LogLevel::Trace: return "trace";
            case LogLevel::Info:  return "info";
            case LogLevel::Warn:  return "warn";
            case LogLevel::Error: return "error";
        }
        return "?";
    }

    void Log(LogLevel level, std::string_view message) {
        if (level < GetLogLevel()) return;
        std::shared_ptr<const LogSink> sink;
        {
            std::lock_guard lock(g_mutex);
            sink = g_sink;
        }
        if (sink) (*sink)(level, message); // outside the lock: a sink may itself log
        else DefaultSink(level, message);
    }
}
