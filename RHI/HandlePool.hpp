// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "RHI/Handle.hpp"

namespace rhi {
    // Slot storage for one handle type. Phase 0: THREAD-SAFE ("Make HandlePool thread-safe, so
    // resources can be created from worker threads") — every mutation takes a small mutex; the
    // read paths (Get / Contains / ForEach) also lock because a worker thread may be allocating
    // concurrently with the render thread reading. Pointers returned by Get() stay valid until
    // that handle is freed (slots never move) — but the REC itself may be mutated by its owning
    // thread; the callers' discipline (one owner per resource) is unchanged.
    template <typename Tag, typename T>
    class HandlePool {
        public:
        using HandleType = Handle<Tag>;

        // A freed slot is not handed out again until at least `minFreeBeforeReuse` other slots are
        // waiting in the (FIFO) free list. Reuse then rotates through the whole free list instead of
        // hammering the one slot that was freed last, so a single slot's generation advances slowly
        // and a stale handle needs ~minFreeBeforeReuse * 2^generationBits allocations to alias a
        // new object. Pass 0 for immediate reuse (tests that want to provoke a generation wrap).
        static constexpr size_t kDefaultMinFreeBeforeReuse = 1024;

        explicit HandlePool(size_t minFreeBeforeReuse = kDefaultMinFreeBeforeReuse)
            : m_minFreeBeforeReuse(minFreeBeforeReuse) {
            m_slots.emplace_back(); // slot 0 is reserved so that value 0 == null
        }

        // Returns a null handle only if the 2^18 - 1 slots are exhausted.
        HandleType Allocate(T value) {
            std::lock_guard<std::mutex> lock(m_mutex);
            uint32_t index;
            const bool atCapacity = m_slots.size() > HandleType::kIndexMask;
            // Reuse the OLDEST freed slot, but only once enough slots are queued (or the pool cannot grow).
            if (!m_free.empty() && (m_free.size() > m_minFreeBeforeReuse || atCapacity)) {
                index = m_free.front();
                m_free.pop_front();
            } else {
                if (atCapacity) return {};
                index = static_cast<uint32_t>(m_slots.size());
                m_slots.emplace_back();
            }
            Slot& slot = m_slots[index];
            slot.value.emplace(std::move(value));
            ++m_alive;
            return HandleType::Make(index, slot.generation);
        }

        bool Contains(HandleType h) const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return FindSlot(h) != nullptr;
        }

        T* Get(HandleType h) { return const_cast<T*>(Find(h)); }
        const T* Get(HandleType h) const { return Find(h); }
        // Removes the object and invalidates every copy of the handle. False if it was not alive.
        bool Free(HandleType h) { return Take(h).has_value(); }

        // Like Free, but hands the object back (to move it into a deferred deletion, for example).
        std::optional<T> Take(HandleType h) {
            std::lock_guard<std::mutex> lock(m_mutex);
            Slot* slot = FindSlot(h);
            if (!slot) return std::nullopt;
            std::optional<T> out = std::move(slot->value);
            slot->value.reset();
            AdvanceGeneration(*slot);
            m_free.push_back(h.Index());
            --m_alive;
            return out;
        }

        size_t Size() const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_alive;
        }

        // Debug counters: how many times any slot's generation wrapped around (aliasing becomes
        // theoretically possible after the first wrap), and how many freed slots are queued.
        uint64_t GenerationWraps() const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_generationWraps;
        }
        size_t FreeQueueSize() const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_free.size();
        }
        size_t SlotCapacity() const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_slots.size();
        }

        template <typename Fn>
        void ForEach(Fn&& fn) {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (uint32_t i = 1; i < m_slots.size(); ++i)
                if (m_slots[i].value) fn(HandleType::Make(i, m_slots[i].generation), *m_slots[i].value);
        }

        // Const visitor (read-only callbacks): selected automatically from const methods like GetStats().
        template <typename Fn>
        void ForEach(Fn&& fn) const {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (uint32_t i = 1; i < m_slots.size(); ++i)
                if (m_slots[i].value) fn(HandleType::Make(i, m_slots[i].generation), std::as_const(*m_slots[i].value));
        }

        void Clear() {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (uint32_t i = 1; i < m_slots.size(); ++i)
                if (m_slots[i].value) {
                    m_slots[i].value.reset();
                    AdvanceGeneration(m_slots[i]); // old handles must not match the next object
                    m_free.push_back(i);
                }
            m_alive = 0;
        }

        private:
        struct Slot {
            std::optional<T> value;
            uint32_t generation = 1;
        };

        // The CALLER holds m_mutex.
        void AdvanceGeneration(Slot& slot) {
            if (slot.generation >= HandleType::kMaxGeneration) {
                slot.generation = 1u; // never 0
                ++m_generationWraps;  // from here on, a stale handle from 2^bits reuses ago would alias
            } else {
                ++slot.generation;
            }
        }

        Slot* FindSlot(HandleType h) {
            return const_cast<Slot*>(std::as_const(*this).FindSlot(h));
        }
        const Slot* FindSlot(HandleType h) const {
            // The CALLER holds m_mutex: every locked path (Allocate / Take / Find) has taken it.
            const uint32_t index = h.Index();
            if (h.value == 0 || index == 0 || index >= m_slots.size()) return nullptr;
            const Slot& s = m_slots[index];
            return (s.value && s.generation == h.Generation()) ? &s : nullptr;
        }
        const T* Find(HandleType h) const {
            // RACE FIX (found by the ConcurrentAllocateFromManyThreads stress test): the lookup
            // reads m_slots.size() and the slots themselves while a worker thread's Allocate
            // grows the deque — that read MUST hold the same mutex, or the two threads race
            // (intermittent segfaults under load). The returned pointer stays valid afterwards:
            // deque slots never move, and the slot is only reset through Free/Take of its own
            // handle, so the value read is governed by the callers' owner discipline.
            std::lock_guard<std::mutex> lock(m_mutex);
            Slot* s = const_cast<HandlePool*>(this)->FindSlot(h);
            return s ? &*s->value : nullptr;
        }

        std::deque<Slot> m_slots;
        std::deque<uint32_t> m_free; // FIFO: oldest freed slot first
        size_t m_minFreeBeforeReuse;
        size_t m_alive = 0;
        uint64_t m_generationWraps = 0;
        mutable std::mutex m_mutex; // Phase 0: every mutation and count takes it (resource creation from worker threads)
    };
}
