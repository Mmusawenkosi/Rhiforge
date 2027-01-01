// SPDX-License-Identifier: Apache-2.0
#pragma once

// Descriptor slot bookkeeping for the D3D12 backend. No SDK types, so it is unit-tested on every OS.

#include <atomic>
#include <cstdint>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>

namespace rhi::Dx12 {
    // Free-list over slots [first, capacity). Allocates contiguous ranges (one UAV per mip).
    // For CPU-only heaps a freed slot may be reused at once: D3D12 reads those descriptors while
    // recording (CopyDescriptors, OMSetRenderTargets, Clear*), never later on the GPU.
    class DescriptorAllocator {
        public:
        DescriptorAllocator(uint32_t first, uint32_t capacity) {
            if (capacity > first) m_free.emplace(first, capacity - first);
        }

        std::optional<uint32_t> Allocate(uint32_t count = 1) {
            std::lock_guard lock(m_mutex);
            if (count == 0) return std::nullopt;
            for (auto it = m_free.begin(); it != m_free.end(); ++it) {
                const auto [start, size] = *it;
                if (size < count) continue;
                m_free.erase(it);
                if (size > count) m_free.emplace(start + count, size - count);
                m_used += count;
                return start;
            }
            return std::nullopt;
        }

        // `start` and `count` must be exactly what one Allocate returned, freed once.
        void Free(uint32_t start, uint32_t count = 1) {
            std::lock_guard lock(m_mutex);
            if (count == 0) return;
            m_used -= count;
            auto next = m_free.lower_bound(start);
            if (next != m_free.begin()) {
                const auto prev = std::prev(next);
                if (prev->first + prev->second == start) {
                    start = prev->first;
                    count += prev->second;
                    m_free.erase(prev);
                }
            }
            if (next != m_free.end() && start + count == next->first) {
                count += next->second;
                m_free.erase(next);
            }
            m_free.emplace(start, count);
        }

        uint32_t Used() const {
            std::lock_guard lock(m_mutex);
            return m_used;
        }

        private:
        mutable std::mutex m_mutex;
        std::map<uint32_t, uint32_t> m_free; // start -> length
        uint32_t m_used = 0;
    };

    // One frame slot's shader-visible heap: a bump allocator that never wraps. Lists recorded on
    // several threads share it, hence the atomic. Slot 0 stays reserved.
    class DescriptorRing {
        public:
        void Init(uint32_t capacity) { m_capacity = capacity; Reset(); }

        std::optional<uint32_t> Allocate(uint32_t count = 1) {
            uint32_t slot = m_next.load(std::memory_order_relaxed);
            for (;;) {
                if (count == 0 || slot >= m_capacity || count > m_capacity - slot) return std::nullopt;
                if (m_next.compare_exchange_weak(slot, slot + count, std::memory_order_relaxed)) return slot;
            }
        }

        // Only once the GPU and every open command list are done with the slots.
        void Reset() {
            m_next.store(1, std::memory_order_relaxed);
            m_reported.store(false, std::memory_order_relaxed);
        }

        // True the first time it is called after a Reset: log exhaustion once, not per draw.
        bool ShouldReport() { return !m_reported.exchange(true, std::memory_order_relaxed); }

        private:
        std::atomic<uint32_t> m_next{1};
        std::atomic<bool> m_reported{false};
        uint32_t m_capacity = 0;
    };
}
