// SPDX-License-Identifier: Apache-2.0
// Software backend - a tiny fork/join pool for the rasterizer's screen bands. The calling (render) thread works too, so a
// pool of N workers gives N + 1 way parallelism; ParallelFor returns when every index has run.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace rhi::Software {
    class WorkerPool {
        public:
        explicit WorkerPool(unsigned workers) {
            for (unsigned i = 0; i < workers; ++i) m_threads.emplace_back([this] { Loop(); });
        }
        ~WorkerPool() {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stop = true;
            }
            m_wake.notify_all();
            for (std::thread& t : m_threads) t.join();
        }
        WorkerPool(const WorkerPool&) = delete;
        WorkerPool& operator=(const WorkerPool&) = delete;

        unsigned Concurrency() const { return static_cast<unsigned>(m_threads.size()) + 1u; }

        // Runs fn(0) .. fn(count - 1), in any order and on any thread, and waits for all of them. Single caller at a time.
        void ParallelFor(uint32_t count, const std::function<void(uint32_t)>& fn) {
            if (count == 0) return;
            if (m_threads.empty() || count == 1) {
                for (uint32_t i = 0; i < count; ++i) fn(i);
                return;
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_fn = &fn;
                m_count = count;
                m_next.store(0, std::memory_order_relaxed);
                m_pending = static_cast<uint32_t>(m_threads.size());
                ++m_generation;
            }
            m_wake.notify_all();
            Work();
            std::unique_lock<std::mutex> lock(m_mutex);
            m_done.wait(lock, [this] { return m_pending == 0; });
            m_fn = nullptr;
        }

        private:
        void Work() {
            for (;;) {
                const uint32_t i = m_next.fetch_add(1, std::memory_order_relaxed);
                if (i >= m_count) return;
                (*m_fn)(i);
            }
        }
        void Loop() {
            uint64_t seen = 0;
            for (;;) {
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    m_wake.wait(lock, [&] { return m_stop || m_generation != seen; });
                    if (m_stop) return;
                    seen = m_generation;
                }
                Work();
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (--m_pending == 0) m_done.notify_one();
                }
            }
        }

        std::vector<std::thread> m_threads;
        std::mutex m_mutex;
        std::condition_variable m_wake, m_done;
        const std::function<void(uint32_t)>* m_fn = nullptr;
        uint32_t m_count = 0;
        std::atomic<uint32_t> m_next{0};
        uint32_t m_pending = 0;
        uint64_t m_generation = 0;
        bool m_stop = false;
    };
}
