// SPDX-License-Identifier: Apache-2.0
#include <algorithm>

#include "RHI/software/SwExecutor.hpp"
#include "RHI/software/SwTexSample.hpp"

namespace rhi::Software {
    void BoundResources::Build(SwPools& pools, const std::array<SetBinding, kMaxBindGroups>& sets, const std::vector<std::byte>* push) {
        m_slots.clear();
        for (auto& row : m_direct) for (auto& e : row) e = nullptr;
        for (uint32_t s = 0; s < kMaxBindGroups; ++s) {
            const SwBindGroup* group = pools.bindGroups.Get(sets[s].group);
            if (!group) continue;
            const SwBindLayout* layout = pools.bindLayouts.Get(group->desc.layout);
            if (!layout) continue;

            // Dynamic offsets are consumed in ascending binding order, over the layout's dynamic buffer bindings.
            std::vector<uint32_t> dynamicBindings;
            for (const BindingDesc& b : layout->desc.bindings)
                if (b.dynamicOffset) dynamicBindings.push_back(b.binding);
            std::sort(dynamicBindings.begin(), dynamicBindings.end());

            for (const BindingDesc& b : layout->desc.bindings) {
                if (b.type == BindingType::Sampler && b.staticSampler) {
                    if (const SwSampler* sampler = pools.samplers.Get(b.staticSampler)) {
                        Slot slot;
                        slot.set = s; slot.binding = b.binding;
                        slot.sampler = &sampler->desc;
                        m_slots.push_back(slot);
                    }
                }
            }
            for (const BindGroupEntry& e : group->desc.entries) {
                Slot slot;
                slot.set = s; slot.binding = e.binding; slot.element = e.arrayElement;
                if (e.buffer) {
                    if (SwBuffer* buffer = pools.buffers.Get(e.buffer)) {
                        uint64_t dynamic = 0;
                        const auto it = std::find(dynamicBindings.begin(), dynamicBindings.end(), e.binding);
                        if (it != dynamicBindings.end()) {
                            const size_t k = static_cast<size_t>(it - dynamicBindings.begin());
                            if (k < sets[s].dynamicOffsets.size()) dynamic = sets[s].dynamicOffsets[k];
                        }
                        const uint64_t offset = std::min<uint64_t>(e.offset + dynamic, buffer->data.size());
                        const uint64_t remaining = buffer->data.size() - offset;
                        slot.buffer = buffer;
                        slot.offset = offset;
                        slot.size = e.size ? std::min<uint64_t>(e.size, remaining) : remaining;
                    }
                }
                if (e.texture) slot.texture = pools.textures.Get(e.texture);
                if (e.sampler) if (const SwSampler* sampler = pools.samplers.Get(e.sampler)) slot.sampler = &sampler->desc;
                m_slots.push_back(slot);
            }
        }
        for (const Slot& slot : m_slots)
            if (slot.element == 0 && slot.set < kMaxBindGroups && slot.binding < kDirectBindings && !m_direct[slot.set][slot.binding]) m_direct[slot.set][slot.binding] = &slot;
        m_push = push && !push->empty() ? push->data() : nullptr;
        m_pushSize = push ? static_cast<uint32_t>(push->size()) : 0;
    }

    const BoundResources::Slot* BoundResources::Find(uint32_t set, uint32_t binding, uint32_t element) const {
        if (element == 0 && set < kMaxBindGroups && binding < kDirectBindings) return m_direct[set][binding];
        for (const Slot& s : m_slots)
            if (s.set == set && s.binding == binding && s.element == element) return &s;
        return nullptr;
    }

    std::byte* BoundResources::Buffer(uint32_t set, uint32_t binding, uint64_t* size, uint32_t arrayElement) const {
        const Slot* s = Find(set, binding, arrayElement);
        if (!s || !s->buffer) { if (size) *size = 0; return nullptr; }
        if (size) *size = s->size;
        return s->buffer->data.data() + s->offset;
    }

    Vec4 BoundResources::Sample(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding, const SampleParams& params,
                                uint32_t arrayElement) const {
        const Slot* t = Find(textureSet, textureBinding, arrayElement);
        const Slot* s = Find(samplerSet, samplerBinding, 0);
        if (!t || !t->texture || !s || !s->sampler) return {1.0f, 0.0f, 1.0f, 1.0f};
        return SampleTexture(*t->texture, *s->sampler, params);
    }

    float BoundResources::SampleDepthCompare(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding, Vec2 uv,
                                             float layer, float reference, uint32_t arrayElement) const {
        const Slot* t = Find(textureSet, textureBinding, arrayElement);
        const Slot* s = Find(samplerSet, samplerBinding, 0);
        if (!t || !t->texture || !s || !s->sampler) return 1.0f;
        return Software::SampleDepthCompare(*t->texture, *s->sampler, uv, layer, reference);
    }

    Vec4 BoundResources::Fetch(uint32_t set, uint32_t textureBinding, int32_t x, int32_t y, uint32_t mip, uint32_t layer, uint32_t arrayElement) const {
        const Slot* t = Find(set, textureBinding, arrayElement);
        if (!t || !t->texture) return {};
        return FetchTexel(*t->texture, mip, layer, x, y);
    }

    bool BoundResources::TextureSize(uint32_t set, uint32_t textureBinding, uint32_t mip, uint32_t* width, uint32_t* height, uint32_t arrayElement) const {
        const Slot* t = Find(set, textureBinding, arrayElement);
        if (!t || !t->texture) return false;
        mip = std::min(mip, t->texture->desc.mipLevels - 1);
        const SwSubresource& sub = t->texture->Sub(mip, 0);
        if (width) *width = sub.width;
        if (height) *height = sub.height;
        return true;
    }

    const std::byte* BoundResources::PushConstants(uint32_t* size) const {
        if (size) *size = m_pushSize;
        return m_push;
    }
}
