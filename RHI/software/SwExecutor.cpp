// SPDX-License-Identifier: Apache-2.0
// Software backend - command execution: passes, copies, blits, mip generation, compute, queries. Draws live in SwDraw.cpp.
#include "RHI/software/SwExecutor.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <variant>

#include "RHI/software/SwFormat.hpp"
#include "RHI/software/SwTexSample.hpp"

namespace rhi::Software {
    uint64_t NowNs() {
        static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
    }

    namespace {
        // Replicates one texel over `count` texels; the 4 / 8 / 16-byte cases (every colour format) are plain typed stores the
        // compiler turns into vector fills - a 1080p clear is a memset-speed operation, not 2M tiny memcpys.
        void FillTexels(std::byte* dst, size_t count, const std::byte* texel, uint32_t bpp) {
            switch (bpp) {
                case 4: { uint32_t v; std::memcpy(&v, texel, 4); auto* p = reinterpret_cast<uint32_t*>(dst); for (size_t i = 0; i < count; ++i) p[i] = v; return; }
                case 8: { uint64_t v; std::memcpy(&v, texel, 8); auto* p = reinterpret_cast<uint64_t*>(dst); for (size_t i = 0; i < count; ++i) p[i] = v; return; }
                case 16: { uint64_t v[2]; std::memcpy(v, texel, 16); auto* p = reinterpret_cast<uint64_t*>(dst); for (size_t i = 0; i < count; ++i) { p[2 * i] = v[0]; p[2 * i + 1] = v[1]; } return; }
                default: for (size_t i = 0; i < count; ++i) std::memcpy(dst + i * bpp, texel, bpp); return;
            }
        }
        std::byte* TexelPtr(SwSubresource& sub, uint32_t bpp, uint32_t x, uint32_t y) {
            return sub.color.data() + (static_cast<size_t>(y) * sub.width + x) * bpp;
        }
    }

    void Executor::Run(const CommandStream& commands) {
        m_pass = PassState{};
        ResetBindings();
        m_activeStats.clear();
        m_resourcesDirty = true;
        for (const Command& command : commands) std::visit([this](const auto& c) { Handle(c); }, command);
    }

    void Executor::ResetBindings() {
        m_pipeline = {};
        m_computePipeline = {};
        for (auto& s : m_sets) s = {};
        for (auto& v : m_vertexBuffers) v = {};
        m_indexBuffer = {};
        m_resourcesDirty = true;
    }

    void Executor::RefreshResources() {
        if (!m_resourcesDirty) return;
        m_resources.Build(m_pools, m_sets, &m_push);
        m_resourcesDirty = false;
    }

    void Executor::AddQueryStats(const PipelineStats& add) {
        for (const ActiveStatQuery& q : m_activeStats) {
            SwQueryPool* pool = m_pools.queryPools.Get(q.pool);
            if (!pool || q.index >= pool->stats.size()) continue;
            PipelineStats& s = pool->stats[q.index];
            s.inputVertices += add.inputVertices;
            s.inputPrimitives += add.inputPrimitives;
            s.vertexInvocations += add.vertexInvocations;
            s.fragmentInvocations += add.fragmentInvocations;
            s.computeInvocations += add.computeInvocations;
        }
    }

    // ---- passes ----------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdBeginRenderPass& c) {
        m_pass = PassState{};
        m_pass.active = true;
        m_pass.desc = c.desc;
        ResetBindings();
        for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i) {
            const ColorAttachment& a = c.desc.colors[i];
            SwTexture* t = m_pools.textures.Get(a.target);
            if (!t || t->IsDepth() || !IsColorTexelFormat(t->desc.format)) continue;
            SwSubresource& sub = t->Sub(0, 0);
            ColorAttachmentState& state = m_pass.colors[i];
            state.sub = &sub;
            state.format = t->desc.format;
            state.bytesPerPixel = FormatBytes(t->desc.format);
            m_pass.width = m_pass.width ? std::min(m_pass.width, sub.width) : sub.width;
            m_pass.height = m_pass.height ? std::min(m_pass.height, sub.height) : sub.height;
            if (a.load == LoadOp::Clear) {
                std::byte texel[16] = {};
                EncodeTexel(state.format, texel, Vec4{a.clear[0], a.clear[1], a.clear[2], a.clear[3]});
                FillTexels(sub.color.data(), static_cast<size_t>(sub.width) * sub.height, texel, state.bytesPerPixel);
            }
        }
        m_pass.colorCount = std::min<uint32_t>(c.desc.colorCount, kMaxColorAttachments);
        if (c.desc.depth.target) {
            if (SwTexture* d = m_pools.textures.Get(c.desc.depth.target); d && d->IsDepth()) {
                const uint32_t slice = std::min(c.desc.depth.baseLayer, d->slices - 1);
                SwSubresource& sub = d->Sub(0, slice);
                m_pass.depth = &sub;
                m_pass.depthFormat = d->desc.format;
                m_pass.width = m_pass.width ? std::min(m_pass.width, sub.width) : sub.width;
                m_pass.height = m_pass.height ? std::min(m_pass.height, sub.height) : sub.height;
                if (c.desc.depth.load == LoadOp::Clear) {
                    std::fill(sub.depth.begin(), sub.depth.end(), c.desc.depth.clearDepth);
                    std::fill(sub.stencil.begin(), sub.stencil.end(), static_cast<uint8_t>(c.desc.depth.clearStencil));
                }
            }
        }
        m_pass.viewport = {0, 0, static_cast<float>(m_pass.width), static_cast<float>(m_pass.height), 0.0f, 1.0f};
        m_pass.scissor = {0, 0, m_pass.width, m_pass.height};
    }

    void Executor::Handle(const CmdEndRenderPass&) {
        if (!m_pass.active) return;
        // Single-sample only: a "resolve" target just receives the colour (the RHI contract resolves MSAA into it).
        for (uint32_t i = 0; i < m_pass.colorCount; ++i) {
            const ColorAttachment& a = m_pass.desc.colors[i];
            if (!a.resolveTarget || !m_pass.colors[i].sub) continue;
            SwTexture* r = m_pools.textures.Get(a.resolveTarget);
            if (!r || r->desc.format != m_pass.colors[i].format) continue;
            SwSubresource& dst = r->Sub(0, 0);
            if (dst.color.size() == m_pass.colors[i].sub->color.size()) dst.color = m_pass.colors[i].sub->color;
        }
        if (m_pass.desc.depth.resolveTarget && m_pass.depth) {
            if (SwTexture* r = m_pools.textures.Get(m_pass.desc.depth.resolveTarget); r && r->IsDepth()) {
                SwSubresource& dst = r->Sub(0, 0);
                if (dst.depth.size() == m_pass.depth->depth.size()) { dst.depth = m_pass.depth->depth; dst.stencil = m_pass.depth->stencil; }
            }
        }
        m_pass.active = false;
        ResetBindings();
    }

    // ---- state -----------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdSetPipeline& c) {
        m_pipeline = c.pipeline;
        if (const SwPipeline* p = m_pools.pipelines.Get(c.pipeline)) m_stencilRef = p->desc.depthStencil.stencilReference;
    }
    void Executor::Handle(const CmdSetBindGroup& c) {
        if (c.set >= kMaxBindGroups) return;
        m_sets[c.set].group = c.group;
        m_sets[c.set].dynamicOffsets = c.dynamicOffsets;
        m_resourcesDirty = true;
    }
    void Executor::Handle(const CmdSetVertexBuffer& c) {
        if (c.slot < kMaxVertexBuffers) m_vertexBuffers[c.slot] = {c.buffer, c.offset};
    }
    void Executor::Handle(const CmdSetIndexBuffer& c) { m_indexBuffer = {c.buffer, c.type, c.offset}; }
    void Executor::Handle(const CmdSetViewport& c) { m_pass.viewport = c.viewport; }
    void Executor::Handle(const CmdSetScissor& c) { m_pass.scissor = c.rect; }
    void Executor::Handle(const CmdSetStencilReference& c) { m_stencilRef = c.reference; }
    void Executor::Handle(const CmdSetPushConstants& c) {
        if (m_push.size() < c.data.size()) m_push.resize(c.data.size());
        if (!c.data.empty()) std::memcpy(m_push.data(), c.data.data(), c.data.size());
        m_resourcesDirty = true;
    }
    void Executor::Handle(const CmdPushDebugGroup&) { ++counters.debugGroups; }
    void Executor::Handle(const CmdPopDebugGroup&) {}

    // ---- draws -----------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdDraw& c) { DoDraw({false, c.vertexCount, c.instanceCount, c.firstVertex, c.firstInstance, 0}); }
    void Executor::Handle(const CmdDrawIndexed& c) { DoDraw({true, c.indexCount, c.instanceCount, c.firstIndex, c.firstInstance, c.baseVertex}); }

    void Executor::Handle(const CmdDrawIndirect& c) {
        const SwBuffer* b = m_pools.buffers.Get(c.argsBuffer);
        if (!b || c.offset + sizeof(DrawIndirectArgs) > b->data.size()) return;
        DrawIndirectArgs a;
        std::memcpy(&a, b->data.data() + c.offset, sizeof(a));
        DoDraw({false, a.vertexCount, a.instanceCount, a.firstVertex, a.firstInstance, 0});
    }
    void Executor::Handle(const CmdDrawIndexedIndirect& c) {
        const SwBuffer* b = m_pools.buffers.Get(c.argsBuffer);
        if (!b || c.offset + sizeof(DrawIndexedIndirectArgs) > b->data.size()) return;
        DrawIndexedIndirectArgs a;
        std::memcpy(&a, b->data.data() + c.offset, sizeof(a));
        DoDraw({true, a.indexCount, a.instanceCount, a.firstIndex, a.firstInstance, a.baseVertex});
    }
    void Executor::Handle(const CmdDrawIndirectCount& c) {
        const SwBuffer* args = m_pools.buffers.Get(c.argsBuffer);
        const SwBuffer* countBuffer = m_pools.buffers.Get(c.countBuffer);
        if (!args || !countBuffer || c.countOffset + 4 > countBuffer->data.size()) return;
        uint32_t count = 0;
        std::memcpy(&count, countBuffer->data.data() + c.countOffset, 4);
        for (uint32_t i = 0; i < std::min(count, c.maxDraws); ++i) {
            const uint64_t offset = c.argsOffset + static_cast<uint64_t>(i) * sizeof(DrawIndirectArgs);
            if (offset + sizeof(DrawIndirectArgs) > args->data.size()) break;
            DrawIndirectArgs a;
            std::memcpy(&a, args->data.data() + offset, sizeof(a));
            DoDraw({false, a.vertexCount, a.instanceCount, a.firstVertex, a.firstInstance, 0});
        }
    }
    void Executor::Handle(const CmdDrawIndexedIndirectCount& c) {
        const SwBuffer* args = m_pools.buffers.Get(c.argsBuffer);
        const SwBuffer* countBuffer = m_pools.buffers.Get(c.countBuffer);
        if (!args || !countBuffer || c.countOffset + 4 > countBuffer->data.size()) return;
        uint32_t count = 0;
        std::memcpy(&count, countBuffer->data.data() + c.countOffset, 4);
        for (uint32_t i = 0; i < std::min(count, c.maxDraws); ++i) {
            const uint64_t offset = c.argsOffset + static_cast<uint64_t>(i) * sizeof(DrawIndexedIndirectArgs);
            if (offset + sizeof(DrawIndexedIndirectArgs) > args->data.size()) break;
            DrawIndexedIndirectArgs a;
            std::memcpy(&a, args->data.data() + offset, sizeof(a));
            DoDraw({true, a.indexCount, a.instanceCount, a.firstIndex, a.firstInstance, a.baseVertex});
        }
    }

    // ---- compute ---------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdBeginComputePass&) { ResetBindings(); }
    void Executor::Handle(const CmdEndComputePass&) { ResetBindings(); }
    void Executor::Handle(const CmdSetComputePipeline& c) { m_computePipeline = c.pipeline; }

    void Executor::RunDispatch(uint32_t x, uint32_t y, uint32_t z) {
        const SwComputePipeline* p = m_pools.computePipelines.Get(m_computePipeline);
        const uint32_t limit = m_caps.maxComputeWorkGroupCount;
        if (!p || !p->cs.fn || x > limit || y > limit || z > limit) return;
        RefreshResources();
        ComputeInput in;
        in.groupCount[0] = x; in.groupCount[1] = y; in.groupCount[2] = z;
        for (uint32_t gz = 0; gz < z; ++gz)
            for (uint32_t gy = 0; gy < y; ++gy)
                for (uint32_t gx = 0; gx < x; ++gx) {
                    in.groupId[0] = gx; in.groupId[1] = gy; in.groupId[2] = gz;
                    p->cs.fn(m_resources, in);
                }
        PipelineStats add;
        add.computeInvocations = static_cast<uint64_t>(x) * y * z;
        AddQueryStats(add);
    }
    void Executor::Handle(const CmdDispatch& c) { RunDispatch(c.x, c.y, c.z); }
    void Executor::Handle(const CmdDispatchIndirect& c) {
        const SwBuffer* b = m_pools.buffers.Get(c.argsBuffer);
        if (!b || c.offset + sizeof(DispatchIndirectArgs) > b->data.size()) return;
        DispatchIndirectArgs a;
        std::memcpy(&a, b->data.data() + c.offset, sizeof(a));
        RunDispatch(a.x, a.y, a.z);
    }

    // ---- copies ----------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdCopyBuffer& c) {
        SwBuffer* src = m_pools.buffers.Get(c.src);
        SwBuffer* dst = m_pools.buffers.Get(c.dst);
        if (!src || !dst || c.srcOffset + c.size > src->data.size() || c.dstOffset + c.size > dst->data.size()) return;
        std::memmove(dst->data.data() + c.dstOffset, src->data.data() + c.srcOffset, static_cast<size_t>(c.size));
    }

    void Executor::Handle(const CmdCopyBufferToTexture& c) {
        SwBuffer* b = m_pools.buffers.Get(c.src);
        SwTexture* t = m_pools.textures.Get(c.dst);
        if (!b || !t || !IsColorTexelFormat(t->desc.format) || c.copy.mipLevel >= t->desc.mipLevels) return;
        const TextureCopy& cp = c.copy;
        const uint32_t bpp = FormatBytes(t->desc.format);
        const uint64_t rowBytes = static_cast<uint64_t>(cp.width) * bpp;
        const uint64_t stride = cp.bytesPerRow ? cp.bytesPerRow : rowBytes;
        for (uint32_t layer = 0; layer < cp.depthOrLayers; ++layer) {
            if (cp.z + layer >= t->slices) break;
            SwSubresource& sub = t->Sub(cp.mipLevel, cp.z + layer);
            for (uint32_t row = 0; row < cp.height && cp.y + row < sub.height; ++row) {
                const uint64_t srcOffset = cp.bufferOffset + (static_cast<uint64_t>(layer) * cp.height + row) * stride;
                const uint64_t n = std::min<uint64_t>(rowBytes, static_cast<uint64_t>(sub.width - std::min(cp.x, sub.width)) * bpp);
                if (srcOffset + n > b->data.size()) return;
                std::memcpy(TexelPtr(sub, bpp, cp.x, cp.y + row), b->data.data() + srcOffset, static_cast<size_t>(n));
            }
        }
    }

    void Executor::Handle(const CmdCopyTextureToBuffer& c) {
        SwTexture* t = m_pools.textures.Get(c.src);
        SwBuffer* b = m_pools.buffers.Get(c.dst);
        if (!b || !t || !IsColorTexelFormat(t->desc.format) || c.copy.mipLevel >= t->desc.mipLevels) return;
        const TextureCopy& cp = c.copy;
        const uint32_t bpp = FormatBytes(t->desc.format);
        const uint64_t rowBytes = static_cast<uint64_t>(cp.width) * bpp;
        const uint64_t stride = cp.bytesPerRow ? cp.bytesPerRow : rowBytes;
        for (uint32_t layer = 0; layer < cp.depthOrLayers; ++layer) {
            if (cp.z + layer >= t->slices) break;
            SwSubresource& sub = t->Sub(cp.mipLevel, cp.z + layer);
            for (uint32_t row = 0; row < cp.height && cp.y + row < sub.height; ++row) {
                const uint64_t dstOffset = cp.bufferOffset + (static_cast<uint64_t>(layer) * cp.height + row) * stride;
                const uint64_t n = std::min<uint64_t>(rowBytes, static_cast<uint64_t>(sub.width - std::min(cp.x, sub.width)) * bpp);
                if (dstOffset + n > b->data.size()) return;
                std::memcpy(b->data.data() + dstOffset, TexelPtr(sub, bpp, cp.x, cp.y + row), static_cast<size_t>(n));
            }
        }
    }

    void Executor::Handle(const CmdCopyTextureToTexture& c) {
        const TextureCopyRegion& r = c.region;
        SwTexture* src = m_pools.textures.Get(r.src);
        SwTexture* dst = m_pools.textures.Get(r.dst);
        if (!src || !dst || src->desc.format != dst->desc.format || r.srcMip >= src->desc.mipLevels || r.dstMip >= dst->desc.mipLevels) return;
        const SwSubresource& s = src->Sub(r.srcMip, 0);
        SwSubresource& d = dst->Sub(r.dstMip, 0); // layer 0 (the portable common denominator, as the D3D11 backend)
        const uint32_t w = std::min(r.width ? r.width : s.width - std::min(r.srcX, s.width), std::min(s.width - std::min(r.srcX, s.width), d.width - std::min(r.dstX, d.width)));
        const uint32_t h = std::min(r.height ? r.height : s.height - std::min(r.srcY, s.height), std::min(s.height - std::min(r.srcY, s.height), d.height - std::min(r.dstY, d.height)));
        if (src->IsDepth()) {
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const size_t si = static_cast<size_t>(r.srcY + y) * s.width + r.srcX + x, di = static_cast<size_t>(r.dstY + y) * d.width + r.dstX + x;
                    d.depth[di] = s.depth[si];
                    if (!s.stencil.empty() && !d.stencil.empty()) d.stencil[di] = s.stencil[si];
                }
            return;
        }
        const uint32_t bpp = FormatBytes(src->desc.format);
        if (!bpp) return;
        for (uint32_t y = 0; y < h; ++y)
            std::memmove(TexelPtr(d, bpp, r.dstX, r.dstY + y), TexelPtr(const_cast<SwSubresource&>(s), bpp, r.srcX, r.srcY + y), static_cast<size_t>(w) * bpp);
    }

    void Executor::Handle(const CmdBlitTexture& c) {
        const BlitRegion& r = c.region;
        SwTexture* src = m_pools.textures.Get(r.src);
        SwTexture* dst = m_pools.textures.Get(r.dst);
        if (!src || !dst || src->desc.format != dst->desc.format || r.srcMip >= src->desc.mipLevels || r.dstMip >= dst->desc.mipLevels) return;
        const SwSubresource& ss = src->Sub(r.srcMip, 0);
        SwSubresource& ds = dst->Sub(r.dstMip, 0);
        Rect2D sr = r.srcRect, dr = r.dstRect;
        if (sr.width == 0 || sr.height == 0) sr = {0, 0, ss.width, ss.height};
        if (dr.width == 0 || dr.height == 0) dr = {0, 0, ds.width, ds.height};
        const bool depth = src->IsDepth();
        const bool linear = r.filter == FilterMode::Linear && !depth;
        const uint32_t bpp = depth ? 0 : FormatBytes(src->desc.format);
        for (uint32_t dy = 0; dy < dr.height; ++dy) {
            for (uint32_t dx = 0; dx < dr.width; ++dx) {
                const int32_t ox = dr.x + static_cast<int32_t>(dx), oy = dr.y + static_cast<int32_t>(dy);
                if (ox < 0 || oy < 0 || ox >= static_cast<int32_t>(ds.width) || oy >= static_cast<int32_t>(ds.height)) continue;
                const float fx = static_cast<float>(sr.x) + (static_cast<float>(dx) + 0.5f) * static_cast<float>(sr.width) / static_cast<float>(dr.width);
                const float fy = static_cast<float>(sr.y) + (static_cast<float>(dy) + 0.5f) * static_cast<float>(sr.height) / static_cast<float>(dr.height);
                Vec4 value;
                if (linear) {
                    const float px = fx - 0.5f, py = fy - 0.5f;
                    const float x0 = std::floor(px), y0 = std::floor(py);
                    const int32_t ix = static_cast<int32_t>(x0), iy = static_cast<int32_t>(y0);
                    value = Mix(Mix(FetchTexel(*src, r.srcMip, 0, ix, iy), FetchTexel(*src, r.srcMip, 0, ix + 1, iy), px - x0),
                                Mix(FetchTexel(*src, r.srcMip, 0, ix, iy + 1), FetchTexel(*src, r.srcMip, 0, ix + 1, iy + 1), px - x0), py - y0);
                } else {
                    value = FetchTexel(*src, r.srcMip, 0, static_cast<int32_t>(std::floor(fx)), static_cast<int32_t>(std::floor(fy)));
                }
                if (depth) ds.depth[static_cast<size_t>(oy) * ds.width + static_cast<size_t>(ox)] = value.x;
                else EncodeTexel(dst->desc.format, TexelPtr(ds, bpp, static_cast<uint32_t>(ox), static_cast<uint32_t>(oy)), value);
            }
        }
    }

    void Executor::Handle(const CmdGenerateMipmaps& c) {
        if (SwTexture* t = m_pools.textures.Get(c.texture)) GenerateMipChain(*t);
    }

    // ---- queries ---------------------------------------------------------------------------------------------
    void Executor::Handle(const CmdWriteTimestamp& c) {
        SwQueryPool* pool = m_pools.queryPools.Get(c.pool);
        if (!pool || c.index >= pool->desc.capacity || pool->desc.kind != QueryKind::Timestamps) return;
        pool->timestamps[c.index] = NowNs();
        pool->written[c.index] = 1;
    }
    void Executor::Handle(const CmdBeginQuery& c) {
        SwQueryPool* pool = m_pools.queryPools.Get(c.pool);
        if (!pool || c.index >= pool->desc.capacity || pool->desc.kind != QueryKind::PipelineStatistics) return;
        pool->stats[c.index] = PipelineStats{};
        pool->written[c.index] = 1;
        m_activeStats.push_back({c.pool, c.index});
    }
    void Executor::Handle(const CmdEndQuery& c) {
        std::erase_if(m_activeStats, [&](const ActiveStatQuery& q) { return q.pool == c.pool && q.index == c.index; });
    }
}
