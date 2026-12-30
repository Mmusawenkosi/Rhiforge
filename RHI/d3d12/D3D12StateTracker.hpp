// SPDX-License-Identifier: Apache-2.0
#pragma once

// Per-command-list resource state tracking. No Windows headers: the logic is tested on every OS.
//
// A list can be recorded long before it is submitted, and uploads or other lists may reach the queue
// in between, so a list never knows what state a texture will be in when it starts. It records the
// state it NEEDS first, emits barriers only for changes it makes itself, and the device supplies the
// missing "current -> first needed" barriers at submit time, against the queue's real state.

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "RHI/Handle.hpp"

namespace rhi::Dx12 {
    template <class Handle>
    struct BasicStateBarrier {
        Handle handle;
        uint32_t before = 0;
        uint32_t after = 0;
    };

    template <class Handle>
    class BasicListStateTracker {
        public:
        // Ask for `state` from this point of the list. Returns the state to transition FROM when the
        // list itself must record a barrier; nothing on first use (resolved at submit) or no change.
        std::optional<uint32_t> Require(Handle texture, uint32_t state) {
            const auto it = m_index.find(texture.value);
            if (it == m_index.end()) {
                m_index.emplace(texture.value, m_entries.size());
                m_entries.push_back({texture, state, state});
                return std::nullopt;
            }
            Entry& e = m_entries[it->second];
            if (e.current == state) return std::nullopt;
            const uint32_t before = e.current;
            e.current = state;
            return before;
        }

        // The state at this point of the list, if the list has used the texture at all.
        std::optional<uint32_t> Current(Handle texture) const {
            const auto it = m_index.find(texture.value);
            if (it == m_index.end()) return std::nullopt;
            return m_entries[it->second].current;
        }

        // Submit time, in queue order. `global(handle)` returns the device's state for a live texture
        // (uint32_t*) or nullptr. Returns the barriers that must run before the list and moves the
        // global states to where the list leaves them.
        template <typename GlobalState>
        std::vector<BasicStateBarrier<Handle>> Resolve(GlobalState&& global) {
            std::vector<BasicStateBarrier<Handle>> barriers;
            for (const Entry& e : m_entries) {
                uint32_t* state = global(e.texture);
                if (!state) continue;
                if (*state != e.first) barriers.push_back({e.texture, *state, e.first});
                *state = e.current;
            }
            Reset();
            return barriers;
        }

        void Reset() {
            m_entries.clear();
            m_index.clear();
        }

        private:
        struct Entry { Handle texture; uint32_t first; uint32_t current; };
        std::vector<Entry> m_entries;
        std::unordered_map<uint32_t, size_t> m_index;
    };

    // Textures, and the buffers that are written on the GPU (BufferUsage::Storage), are tracked.
    using StateBarrier = BasicStateBarrier<TextureHandle>;
    using ListStateTracker = BasicListStateTracker<TextureHandle>;
    using BufferStateBarrier = BasicStateBarrier<BufferHandle>;
    using BufferStateTracker = BasicListStateTracker<BufferHandle>;
}
