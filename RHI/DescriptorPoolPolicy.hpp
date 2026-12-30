// SPDX-License-Identifier: Apache-2.0
#pragma once

// Descriptor-pool bookkeeping, separated from Vulkan so the policy is unit-testable without a GPU.
//
// Two policies live here:
//
//  * DescriptorPoolBook  - long-lived bind groups. Tracks how many sets each pool holds, hands out a
//    pool that still has room (freed sets make room again), and tells the caller when an emptied pool
//    should be destroyed. At most `keepEmptyPools` empty pools are retained, so a group that is
//    created and destroyed in a loop does not create/destroy a VkDescriptorPool every time.
//
//  * TransientPoolPlan   - per-frame bind groups. One plan per frame slot: sets are bump-allocated
//    from pool 0, then pool 1, ... and the whole slot is reset with ONE vkResetDescriptorPool per
//    pool when the slot comes around again. Pools the last frame did not need are trimmed.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rhi {
    class DescriptorPoolBook {
        public:
        explicit DescriptorPoolBook(uint32_t setsPerPool, uint32_t keepEmptyPools = 1)
            : m_setsPerPool(setsPerPool ? setsPerPool : 1), m_keepEmpty(keepEmptyPools) {}

        // Picks the pool for one more set. `createPool` is true when the caller must create a
        // VkDescriptorPool at the returned index first (a brand-new index or a recycled hole).
        uint32_t Acquire(bool& createPool) {
            createPool = false;
            // Prefer the fullest pool that still has room: keeps live sets packed together so the
            // other pools drain and can be destroyed.
            uint32_t best = kNone;
            for (uint32_t i = 0; i < m_pools.size(); ++i) {
                const Pool& p = m_pools[i];
                if (!p.exists || p.live >= m_setsPerPool) continue;
                if (best == kNone || p.live > m_pools[best].live) best = i;
            }
            if (best == kNone) {
                createPool = true;
                for (uint32_t i = 0; i < m_pools.size(); ++i) {
                    if (!m_pools[i].exists) { best = i; break; } // recycle a hole
                }
                if (best == kNone) {
                    best = static_cast<uint32_t>(m_pools.size());
                    m_pools.emplace_back();
                }
                m_pools[best].exists = true;
                m_pools[best].live = 0;
            }
            ++m_pools[best].live;
            ++m_liveSets;
            return best;
        }

        // Call AFTER the set was actually freed. `destroyPool` is true when the (now empty) pool
        // should be destroyed by the caller; the book already forgot it.
        void Release(uint32_t pool, bool& destroyPool) {
            destroyPool = false;
            if (pool >= m_pools.size() || !m_pools[pool].exists || m_pools[pool].live == 0) return; // double release: ignored
            --m_pools[pool].live;
            --m_liveSets;
            if (m_pools[pool].live != 0) return;
            // Empty. Keep up to m_keepEmpty empty pools (including this one); destroy the rest.
            if (EmptyPools() > m_keepEmpty) {
                m_pools[pool].exists = false;
                destroyPool = true;
            }
        }

        // The caller could not create the VkDescriptorPool it was told to (Acquire returned createPool):
        // forget the pool and the set that was counted against it, so no later Acquire is sent to a
        // pool that does not exist.
        void Abandon(uint32_t pool) {
            if (pool >= m_pools.size() || !m_pools[pool].exists) return;
            m_liveSets -= m_pools[pool].live;
            m_pools[pool] = Pool{};
        }

        uint32_t SetsPerPool() const { return m_setsPerPool; }
        size_t LiveSets() const { return m_liveSets; }
        size_t PoolCount() const {
            size_t n = 0;
            for (const Pool& p : m_pools) n += p.exists ? 1 : 0;
            return n;
        }
        size_t EmptyPools() const {
            size_t n = 0;
            for (const Pool& p : m_pools) n += (p.exists && p.live == 0) ? 1 : 0;
            return n;
        }

        private:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;
        struct Pool {
            uint32_t live = 0;
            bool exists = false;
        };
        std::vector<Pool> m_pools;
        uint32_t m_setsPerPool;
        uint32_t m_keepEmpty;
        size_t m_liveSets = 0;
    };

    class TransientPoolPlan {
        public:
        explicit TransientPoolPlan(uint32_t setsPerPool) : m_setsPerPool(setsPerPool ? setsPerPool : 1) {}

        // Index of the pool the next set comes from. `createPool` is true when that pool does not
        // exist yet (the caller creates it at exactly that index: indices are always dense).
        size_t Acquire(bool& createPool) {
            createPool = false;
            if (m_used.empty() || m_used[m_cursor] >= m_setsPerPool) {
                if (!m_used.empty()) ++m_cursor;
                if (m_cursor >= m_used.size()) {
                    m_used.push_back(0);
                    createPool = true;
                }
            }
            ++m_used[m_cursor];
            m_lastCreated = createPool;
            return m_cursor;
        }

        // Undoes the last Acquire (the caller failed to create the pool or allocate the set). A pool
        // that Acquire announced as new is forgotten again, so indices stay dense.
        void Rollback() {
            if (m_used.empty()) return;
            if (m_used[m_cursor] > 0) --m_used[m_cursor];
            if (m_lastCreated) {
                m_used.pop_back();
                m_cursor = m_used.empty() ? 0 : m_used.size() - 1;
                m_lastCreated = false;
            }
        }

        // The slot's frame is over and the GPU is done with it: every set is reclaimed by resetting
        // each pool. Returns how many pools (from the back) the caller should destroy - those the
        // previous frame never touched.
        size_t Reset() {
            size_t trim = 0;
            if (!m_used.empty()) {
                const size_t needed = m_cursor + 1; // pools 0..m_cursor were in use last frame
                trim = m_used.size() - needed;
                m_used.resize(needed);
            }
            for (uint32_t& u : m_used) u = 0;
            m_cursor = 0;
            return trim;
        }

        size_t PoolCount() const { return m_used.size(); }
        uint32_t SetsPerPool() const { return m_setsPerPool; }

        private:
        std::vector<uint32_t> m_used; // sets allocated per pool this frame
        size_t m_cursor = 0;
        bool m_lastCreated = false;
        uint32_t m_setsPerPool;
    };
}
