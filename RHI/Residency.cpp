// SPDX-License-Identifier: Apache-2.0
#include "RHI/Residency.hpp"

#include <algorithm>
#include <limits>

namespace rhi {

    std::vector<ResidencyDecision> PlanResidency(std::vector<ResidencyTexture>& tracked,
                                                 uint64_t budgetBytes, uint64_t currentFrame,
                                                 uint32_t maxSteps) {
        std::vector<ResidencyDecision> decisions;
        if (tracked.empty() || maxSteps == 0) return decisions;

        uint64_t total = 0;
        for (const ResidencyTexture& t : tracked) total += ResidencyBytes(t);

        // the step budget counts TRANSFERS (a texture demoted twice used two steps even though
        // its single decision entry was updated in place)
        uint32_t steps = 0;
        auto stepTaken = [&steps, maxSteps]() {
            ++steps;
            return steps >= maxSteps;
        };

        // ---- demote (over budget): one LRU texture loses its largest resident mip per step ----
        while (total > budgetBytes) {
            if (steps >= maxSteps) return decisions;
            // pick the least recently used texture that can still shrink
            size_t victim = SIZE_MAX;
            for (size_t i = 0; i < tracked.size(); ++i) {
                const ResidencyTexture& t = tracked[i];
                if (t.residentMips <= 1) continue; // a resident texture must keep at least one level
                if (victim == SIZE_MAX ||
                    t.lastUsedFrame < tracked[victim].lastUsedFrame ||
                    (t.lastUsedFrame == tracked[victim].lastUsedFrame && t.id < tracked[victim].id)) {
                    victim = i;
                }
            }
            if (victim == SIZE_MAX) break; // everything is at the floor: the budget is simply exceeded
            ResidencyTexture& t = tracked[victim];
            const uint64_t freed = t.mipBytes[t.mipCount - t.residentMips]; // the largest resident level
            total = total > freed ? total - freed : 0;
            t.residentMips -= 1;
            const auto existing = std::find_if(decisions.begin(), decisions.end(),
                                               [id = t.id](const ResidencyDecision& d) { return d.id == id; });
            if (existing != decisions.end()) existing->targetMips = t.residentMips;
            else decisions.push_back({t.id, t.residentMips});
            if (stepTaken()) return decisions;
        }

        // ---- promote (under budget): used-this-frame textures grow cheapest-level-first ----
        for (;;) {
            size_t best = SIZE_MAX;
            uint64_t bestDelta = std::numeric_limits<uint64_t>::max();
            for (size_t i = 0; i < tracked.size(); ++i) {
                const ResidencyTexture& t = tracked[i];
                if (t.lastUsedFrame != currentFrame) continue; // only textures the renderer actually sampled
                if (t.residentMips >= t.mipCount) continue;    // full chain already
                const uint64_t delta = t.mipBytes[t.mipCount - t.residentMips - 1]; // the next (larger) level
                if (delta > budgetBytes - total) continue;     // does not fit (total <= budget here)
                if (delta < bestDelta || (delta == bestDelta && t.id < tracked[best].id)) {
                    best = i;
                    bestDelta = delta;
                }
            }
            if (best == SIZE_MAX) break;
            ResidencyTexture& t = tracked[best];
            total += bestDelta;
            t.residentMips += 1;
            const auto existing = std::find_if(decisions.begin(), decisions.end(),
                                               [id = t.id](const ResidencyDecision& d) { return d.id == id; });
            if (existing != decisions.end()) existing->targetMips = t.residentMips;
            else decisions.push_back({t.id, t.residentMips});
            if (stepTaken()) break;
        }
        return decisions;
    }

} // namespace rhi
