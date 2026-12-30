// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace rhi {
    // Fence-tagged deferred release for explicit APIs. T releases its GPU object in its destructor.
    //   Retire(x)  - the application destroyed x; work that uses it may not be submitted yet.
    //   Seal(v)    - fence value v was signalled after all work submitted so far: tag pending items.
    //   Collect(c) - the fence reached c: release every item tagged <= c.
    template <class T>
    class RetireQueue {
        public:
        void Retire(T item) {
            std::lock_guard lock(m_mutex);
            m_pending.push_back(std::move(item));
        }
        void Seal(uint64_t fence) {
            std::lock_guard lock(m_mutex);
            for (T& item : m_pending) m_sealed.emplace_back(fence, std::move(item));
            m_pending.clear();
        }
        void Collect(uint64_t completed) {
            std::deque<std::pair<uint64_t, T>> done; // destroyed after the lock is dropped
            std::lock_guard lock(m_mutex);
            while (!m_sealed.empty() && m_sealed.front().first <= completed) {
                done.push_back(std::move(m_sealed.front()));
                m_sealed.pop_front();
            }
        }
        // Only when the GPU is idle and nothing recorded is still waiting to be submitted.
        void DrainAll() {
            std::vector<T> pending;
            std::deque<std::pair<uint64_t, T>> sealed;
            std::lock_guard lock(m_mutex);
            pending.swap(m_pending);
            sealed.swap(m_sealed);
        }
        size_t Pending() const {
            std::lock_guard lock(m_mutex);
            return m_pending.size() + m_sealed.size();
        }

        private:
        mutable std::mutex m_mutex;
        std::vector<T> m_pending;
        std::deque<std::pair<uint64_t, T>> m_sealed;
    };
}
