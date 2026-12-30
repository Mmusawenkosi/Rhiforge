// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>

namespace rhi {
    // The GPU may still be reading a resource for up to N frames after the CPU "destroys" it.
    // Backends hand the real destruction to Defer(); it runs N frames later, N = frames in flight.
    // N = 0 (WebGPU, OpenGL: the driver tracks lifetime) runs it immediately.
    //
    //   Defer() during frame 5 with N = 2  ->  runs at BeginFrame() of frame 7.
    class DeferredDeletion {
        public:
        explicit DeferredDeletion(uint32_t delayFrames = 2) : m_delay(delayFrames) {}
        ~DeferredDeletion() { Flush(); }
        DeferredDeletion(const DeferredDeletion&) = delete;
        DeferredDeletion& operator=(const DeferredDeletion&) = delete;

        void Defer(std::function<void()> destroy) {
            if (!destroy) return;
            if (m_delay == 0) { destroy(); return; }
            m_items.push_back({m_frame + m_delay, m_frame, std::move(destroy)});
        }

        // Call once at the start of every frame, after the frame-slot fence has been waited on.
        void BeginFrame() {
            ++m_frame;
            while (!m_items.empty() && m_items.front().dueFrame <= m_frame) RunFront();
        }

        // ---- fence-driven mode (Vulkan) -----------------------------------------------------------
        // BeginFrame() above frees by a fixed frame count: correct only while the backend really keeps
        // exactly `delayFrames` frames in flight. A backend that has a fence per frame slot can do better:
        // AdvanceFrame() starts the frame WITHOUT freeing anything, and once the slot's fence has been
        // waited on, CollectCompleted(n) frees every item that was deferred during frame n or earlier -
        // i.e. exactly what the GPU is known to be finished with, whatever the in-flight depth is.
        void AdvanceFrame() { ++m_frame; }
        void CollectCompleted(uint64_t completedFrame) {
            while (!m_items.empty() && m_items.front().deferredFrame <= completedFrame) RunFront();
        }

        // Run everything now (device WaitIdle, shutdown).
        void Flush() { while (!m_items.empty()) RunFront(); }

        size_t Pending() const { return m_items.size(); }
        uint64_t Frame() const { return m_frame; }
        uint32_t DelayFrames() const { return m_delay; }

        private:
        struct Item {
            uint64_t dueFrame;      // frame-count mode: free once the frame counter reaches this
            uint64_t deferredFrame; // fence mode: the frame during which Defer() was called
            std::function<void()> destroy;
        };
        void RunFront() {
            auto fn = std::move(m_items.front().destroy);
            m_items.pop_front(); // pop first: the callback may Defer() again
            fn();
        }

        uint32_t m_delay;
        uint64_t m_frame = 0;
        std::deque<Item> m_items;
    };
}
