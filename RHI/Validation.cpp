// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/Validation.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace rhi {
    namespace {
        std::string Where(const char* fn, const char* name) {
            std::string s = fn;
            if (name && *name) { s += " '"; s += name; s += "'"; }
            return s + ": ";
        }
        bool ValidSampleCount(uint32_t s) { return s == 1 || s == 2 || s == 4 || s == 8; }
        bool IsBufferBinding(BindingType t) { return t == BindingType::UniformBuffer || t == BindingType::StorageBuffer; }
        bool SingleStage(ShaderStage s) { return s == ShaderStage::Vertex || s == ShaderStage::Fragment || s == ShaderStage::Compute; }
        template <typename Map>
        auto* Find(Map& map, uint32_t key) {
            auto it = map.find(key);
            return it == map.end() ? nullptr : &it->second;
        }
    }

    // =========================================================================================
    //  command list
    // =========================================================================================
    class ValidationCommandList final : public ICommandList {
        public:
        ValidationCommandList(ValidationDevice& device, std::unique_ptr<ICommandList> inner) : m_dev(device), m_inner(std::move(inner)) {}

        ICommandList& Inner() { return *m_inner; }
        bool InPass() const { return m_inPass; }
        bool InComputePass() const { return m_inCompute; }
        int DebugDepth() const { return m_debugDepth; }
        void ResetAfterSubmit() {
            m_inPass = false;
            m_passValid = false;
            m_inCompute = false;
            m_computePassValid = false;
            m_debugDepth = 0;
            // A submitted inner list starts its next recording with undefined root/bind state:
            // every set must be forwarded again at the next draw / dispatch.
            InvalidateForwarded();
            ResetPassState();
        }

        void BeginRenderPass(const RenderPassDesc& d) override {
            if (m_inCompute) { Err("BeginRenderPass: a compute pass is open (call EndComputePass first)"); return; }
            if (m_inPass) { Err("BeginRenderPass: a render pass is already open (call EndRenderPass first)"); return; }
            ResetPassState();
            m_inPass = true;
            m_passValid = true;
            const std::string w = Where("BeginRenderPass", d.name);
            const DeviceCaps& caps = m_dev.GetCaps();

            if (d.colorCount > kMaxColorAttachments || d.colorCount > caps.maxColorAttachments) {
                Bad(w + "too many colour attachments (" + std::to_string(d.colorCount) + ")");
            }
            if (d.colorCount == 0 && !d.depth.target) Bad(w + "no attachments");

            // Phase 3: a transient texture lives for the frame slot that created it - using one
            // as an attachment of a LATER frame would read recycled memory.
            const auto checkTransient = [&](TextureHandle t) {
                const auto it = m_dev.m_transientTextures.find(t.value);
                if (it != m_dev.m_transientTextures.end() && it->second != m_dev.FrameIndex()) {
                    Bad(w + "attachment is a transient texture of an earlier frame (they die with their frame slot)");
                }
            };
            for (uint32_t i = 0; i < d.colorCount && i < kMaxColorAttachments; ++i) checkTransient(d.colors[i].target);
            if (d.depth.target) checkTransient(d.depth.target);

            uint32_t refW = 0, refH = 0, refSamples = 0;
            auto note = [&](const TextureDesc& t) {
                if (refW == 0) { refW = t.width; refH = t.height; refSamples = t.samples; return; }
                if (t.width != refW || t.height != refH) Bad(w + "attachments have different sizes");
                if (t.samples != refSamples) Bad(w + "attachments have different sample counts");
            };
            for (uint32_t i = 0; i < d.colorCount && i < kMaxColorAttachments; ++i) {
                const auto* t = Find(m_dev.m_textures, d.colors[i].target.value);
                if (!t) { Bad(w + "colour attachment " + std::to_string(i) + " is not a live texture"); continue; }
                if (!HasFlag(t->desc.usage, TextureUsage::RenderTarget)) Bad(w + "colour attachment " + std::to_string(i) + " lacks the RenderTarget usage");
                if (IsDepthFormat(t->desc.format)) Bad(w + "colour attachment " + std::to_string(i) + " has a depth format");
                note(t->desc);
                m_colorFormats[i] = t->desc.format;
                // M0 resolve rules: the target must be multisampled, the resolve target single-sample,
                // same format and size, renderable.
                if (d.colors[i].resolveTarget) {
                    const auto* r = Find(m_dev.m_textures, d.colors[i].resolveTarget.value);
                    if (!r) Bad(w + "colour resolve target " + std::to_string(i) + " is not a live texture");
                    else {
                        if (t->desc.samples == 1) Bad(w + "colour resolve target " + std::to_string(i) + " set but the attachment is not multisampled");
                        if (r->desc.samples != 1) Bad(w + "colour resolve target " + std::to_string(i) + " must be single-sample");
                        if (r->desc.format != t->desc.format) Bad(w + "colour resolve target " + std::to_string(i) + " format differs from the attachment");
                        if (r->desc.width != t->desc.width || r->desc.height != t->desc.height) Bad(w + "colour resolve target " + std::to_string(i) + " has a different size than the attachment");
                        if (!HasFlag(r->desc.usage, TextureUsage::RenderTarget)) Bad(w + "colour resolve target " + std::to_string(i) + " lacks the RenderTarget usage");
                    }
                }
            }
            if (d.depth.target) {
                const auto* t = Find(m_dev.m_textures, d.depth.target.value);
                if (!t) Bad(w + "depth attachment is not a live texture");
                else {
                    if (!HasFlag(t->desc.usage, TextureUsage::DepthStencil)) Bad(w + "depth attachment lacks the DepthStencil usage");
                    if (!IsDepthFormat(t->desc.format)) Bad(w + "depth attachment has a colour format");
                    note(t->desc);
                    m_depthFormat = t->desc.format;
                }
                if (d.depth.resolveTarget) {
                    const auto* r = Find(m_dev.m_textures, d.depth.resolveTarget.value);
                    if (!r) Bad(w + "depth resolve target is not a live texture");
                    else {
                        if (!caps.depthResolve) Bad(w + "depth resolve is not supported by this device (caps.depthResolve is false)");
                        if (t && t->desc.samples == 1) Bad(w + "depth resolve target set but the attachment is not multisampled");
                        if (r->desc.samples != 1) Bad(w + "depth resolve target must be single-sample");
                        if (r->desc.format != (t ? t->desc.format : Format::Undefined)) Bad(w + "depth resolve target format differs from the attachment");
                        if (t && (r->desc.width != t->desc.width || r->desc.height != t->desc.height)) Bad(w + "depth resolve target has a different size than the attachment");
                        if (!HasFlag(r->desc.usage, TextureUsage::DepthStencil)) Bad(w + "depth resolve target lacks the DepthStencil usage");
                    }
                }
            }
            m_colorCount = d.colorCount;
            m_samples = refSamples ? refSamples : 1;
            if (m_passValid) m_inner->BeginRenderPass(d);
        }

        void EndRenderPass() override {
            if (!m_inPass) { Err("EndRenderPass: no render pass is open"); return; }
            if (m_passValid) m_inner->EndRenderPass();
            m_inPass = false;
            m_passValid = false;
            ResetPassState();
        }

        // ---- GPU-driven / indirect draws ------------------------------------------------------------
        void DrawIndirect(BufferHandle argsBuffer, uint64_t offset) override {
            if (!CheckIndirectArgs("DrawIndirect", argsBuffer, offset, sizeof(DrawIndirectArgs))) return;
            if (!CheckDraw("DrawIndirect", false)) return;
            m_inner->DrawIndirect(argsBuffer, offset);
        }

        void DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) override {
            if (!CheckIndirectArgs("DrawIndexedIndirect", argsBuffer, offset, sizeof(DrawIndexedIndirectArgs))) return;
            if (!CheckDraw("DrawIndexedIndirect", true)) return; // the CPU index-range check is skipped: the GPU owns the args
            m_inner->DrawIndexedIndirect(argsBuffer, offset);
        }

        // ---- Phase 2: device-side count / dispatch args ----------------------------------------------
        void DrawIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer, uint32_t maxDraws,
                               uint64_t argsOffset, uint64_t countOffset) override {
            if (!m_dev.GetCaps().indirectCount) { Err("DrawIndirectCount needs caps.indirectCount"); return; }
            if (!CheckIndirectArgs("DrawIndirectCount", argsBuffer, argsOffset, sizeof(DrawIndirectArgs) * maxDraws)) return;
            if (!CheckIndirectArgs("DrawIndirectCount (count buffer)", countBuffer, countOffset, sizeof(uint32_t))) return;
            if (!CheckDraw("DrawIndirectCount", false)) return;
            m_inner->DrawIndirectCount(argsBuffer, countBuffer, maxDraws, argsOffset, countOffset);
        }

        void DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer, uint32_t maxDraws,
                                      uint64_t argsOffset, uint64_t countOffset) override {
            if (!m_dev.GetCaps().indirectCount) { Err("DrawIndexedIndirectCount needs caps.indirectCount"); return; }
            if (!CheckIndirectArgs("DrawIndexedIndirectCount", argsBuffer, argsOffset, sizeof(DrawIndexedIndirectArgs) * maxDraws)) return;
            if (!CheckIndirectArgs("DrawIndexedIndirectCount (count buffer)", countBuffer, countOffset, sizeof(uint32_t))) return;
            if (!CheckDraw("DrawIndexedIndirectCount", true)) return;
            m_inner->DrawIndexedIndirectCount(argsBuffer, countBuffer, maxDraws, argsOffset, countOffset);
        }

        // ---- compute ---------------------------------------------------------------------------------
        void BeginComputePass(const char* name) override {
            if (m_inPass) { Err("BeginComputePass: a render pass is open (call EndRenderPass first)"); return; }
            if (m_inCompute) { Err("BeginComputePass: a compute pass is already open"); return; }
            ResetPassState();
            m_inCompute = true;
            m_computePassValid = true;
            m_inner->BeginComputePass(name); // (was never forwarded: End and Dispatch were, so no backend ever ran a validated compute pass)
        }

        void EndComputePass() override {
            if (!m_inCompute) { Err("EndComputePass: no compute pass is open"); return; }
            if (m_computePassValid) m_inner->EndComputePass();
            m_inCompute = false;
            m_computePassValid = false;
            ResetPassState();
        }

        void SetComputePipeline(ComputePipelineHandle p) override {
            if (!ComputeActive("SetComputePipeline")) return;
            const auto* info = Find(m_dev.m_computePipelines, p.value);
            if (!info) { Err("SetComputePipeline: not a live compute pipeline"); return; }
            if (!m_dev.m_pipelineLayouts.count(info->layout.value)) { Err("SetComputePipeline: the pipeline layout was destroyed"); return; }
            m_computePipeline = p;
            m_inner->SetComputePipeline(p);
        }

        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override {
            if (!ComputeActive("Dispatch")) return;
            const auto* pipe = Find(m_dev.m_computePipelines, m_computePipeline.value);
            if (!m_computePipeline || !pipe) { Err("Dispatch: no (live) compute pipeline set"); return; }
            const auto* layout = Find(m_dev.m_pipelineLayouts, pipe->layout.value);
            if (!layout) { Err("Dispatch: the pipeline layout was destroyed"); return; }
            for (uint32_t i = 0; i < layout->sets.size(); ++i) {
                if (!m_bound[i].group || !m_dev.m_bindGroups.count(m_bound[i].group.value)) { Err("Dispatch: bind group for set " + std::to_string(i) + " is not set"); return; }
                if (m_bound[i].layout != layout->sets[i]) { Err("Dispatch: bind group in set " + std::to_string(i) + " was made for a different layout than the compute pipeline's"); return; }
            }
            // Same deferred forward as CheckDraw: the backend only ever sees matched state.
            for (uint32_t i = 0; i < layout->sets.size(); ++i) ForwardBoundSet(i);
            const DeviceCaps& caps = m_dev.GetCaps();
            const uint32_t max = std::max(1u, caps.maxComputeWorkGroupCount);
            if (x == 0 || y == 0 || z == 0 || x > max || y > max || z > max) {
                Err("Dispatch: workgroup counts (" + std::to_string(x) + ", " + std::to_string(y) + ", " + std::to_string(z) + ") must each be in [1, " + std::to_string(max) + "]");
                return;
            }
            m_inner->Dispatch(x, y, z);
        }

        // Phase 2: device-side dispatch args
        void DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) override {
            if (!ComputeActive("DispatchIndirect")) return;
            if (!m_dev.GetCaps().dispatchIndirect) { Err("DispatchIndirect needs caps.dispatchIndirect"); return; }
            if (!CheckDispatchArgs(argsBuffer, offset)) return;
            m_inner->DispatchIndirect(argsBuffer, offset);
        }

        // ---- texture -> texture ----------------------------------------------------------------------
        void CopyTextureToTexture(const TextureCopyRegion& region) override {
            if (m_inPass || m_inCompute) { Err("CopyTextureToTexture: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* src = Find(m_dev.m_textures, region.src.value);
            const auto* dst = Find(m_dev.m_textures, region.dst.value);
            if (!src || !dst) { Err("CopyTextureToTexture: source or destination is not a live texture"); return; }
            const std::string w = Where("CopyTextureToTexture", dst->desc.name);
            if (!HasFlag(src->desc.usage, TextureUsage::CopySrc)) { Err(w + "source lacks the CopySrc usage"); return; }
            if (!HasFlag(dst->desc.usage, TextureUsage::CopyDst)) { Err(w + "destination lacks the CopyDst usage"); return; }
            if (src->desc.format != dst->desc.format) {
                Err(w + "formats differ (" + ToString(src->desc.format) + " -> " + ToString(dst->desc.format) + "); the portable rule is same-format copies");
                return;
            }
            if (src->desc.samples != dst->desc.samples) { Err(w + "sample counts differ"); return; }
            if (IsDepthFormat(src->desc.format) != IsDepthFormat(dst->desc.format)) { Err(w + "a depth texture and a colour texture cannot be copied between"); return; }
            if (region.srcMip >= src->desc.mipLevels) { Err(w + "source mip level out of range"); return; }
            if (region.dstMip >= dst->desc.mipLevels) { Err(w + "destination mip level out of range"); return; }
            const uint32_t sw = std::max(1u, src->desc.width >> region.srcMip), sh = std::max(1u, src->desc.height >> region.srcMip);
            const uint32_t dw = std::max(1u, dst->desc.width >> region.dstMip), dh = std::max(1u, dst->desc.height >> region.dstMip);
            const uint32_t cw = region.width ? region.width : sw;
            const uint32_t ch = region.height ? region.height : sh;
            if (cw == 0 || ch == 0 || region.srcX + cw > sw || region.srcY + ch > sh) { Err(w + "source region outside the mip level"); return; }
            if (region.dstX + cw > dw || region.dstY + ch > dh) { Err(w + "destination region outside the mip level"); return; }
            TextureCopyRegion copy = region;
            copy.width = cw;
            copy.height = ch;
            m_inner->CopyTextureToTexture(copy);
        }

        // M0: the scaled blit — the same rules as the copy plus the blit-specific ones (2D,
        // single sample, no stencil formats, Nearest-only depth), from BlitRegion's contract.
        void BlitTexture(const BlitRegion& region) override {
            if (m_inPass || m_inCompute) { Err("BlitTexture: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* src = Find(m_dev.m_textures, region.src.value);
            const auto* dst = Find(m_dev.m_textures, region.dst.value);
            if (!src || !dst) { Err("BlitTexture: source or destination is not a live texture"); return; }
            const std::string w = Where("BlitTexture", dst->desc.name);
            if (src->external || dst->external) { Err(w + "a swapchain back buffer cannot be blitted (blit through an offscreen texture)"); return; }
            if (!HasFlag(src->desc.usage, TextureUsage::CopySrc)) { Err(w + "source lacks the CopySrc usage"); return; }
            if (!HasFlag(dst->desc.usage, TextureUsage::CopyDst)) { Err(w + "destination lacks the CopyDst usage"); return; }
            if (src->desc.format != dst->desc.format) {
                Err(w + "formats differ (" + ToString(src->desc.format) + " -> " + ToString(dst->desc.format) + "); a blit needs the same format on both sides");
                return;
            }
            if (src->desc.samples != dst->desc.samples || src->desc.samples != 1) {
                Err(w + "a blit needs single-sample textures on both sides (resolve a multisampled one first)");
                return;
            }
            if (IsDepthFormat(src->desc.format) != IsDepthFormat(dst->desc.format)) { Err(w + "a depth texture and a colour texture cannot be blitted between"); return; }
            if (HasStencil(src->desc.format)) { Err(w + "Depth24Stencil8 has no portable blit (no API blits stencil bits); use Depth32Float"); return; }
            if (src->desc.dimension != TextureViewDimension::D2 || dst->desc.dimension != TextureViewDimension::D2) {
                Err(w + "blits are 2D-only (the portable subset)");
                return;
            }
            if (region.srcMip >= src->desc.mipLevels) { Err(w + "source mip level out of range"); return; }
            if (region.dstMip >= dst->desc.mipLevels) { Err(w + "destination mip level out of range"); return; }
            const uint32_t sw = std::max(1u, src->desc.width >> region.srcMip), sh = std::max(1u, src->desc.height >> region.srcMip);
            const uint32_t dw = std::max(1u, dst->desc.width >> region.dstMip), dh = std::max(1u, dst->desc.height >> region.dstMip);
            Rect2D srcRect = region.srcRect.width && region.srcRect.height ? region.srcRect : Rect2D{0, 0, sw, sh};
            Rect2D dstRect = region.dstRect.width && region.dstRect.height ? region.dstRect : Rect2D{0, 0, dw, dh};
            if (srcRect.x < 0 || srcRect.y < 0 || dstRect.x < 0 || dstRect.y < 0) { Err(w + "a negative rect origin"); return; }
            if (srcRect.x + static_cast<int32_t>(srcRect.width) > static_cast<int32_t>(sw) ||
                srcRect.y + static_cast<int32_t>(srcRect.height) > static_cast<int32_t>(sh)) { Err(w + "source rect outside the mip level"); return; }
            if (dstRect.x + static_cast<int32_t>(dstRect.width) > static_cast<int32_t>(dw) ||
                dstRect.y + static_cast<int32_t>(dstRect.height) > static_cast<int32_t>(dh)) { Err(w + "destination rect outside the mip level"); return; }
            if (IsDepthFormat(src->desc.format) && region.filter != FilterMode::Nearest) {
                Err(w + "a depth blit must use Nearest (Linear-filtered depth is undefined everywhere)");
                return;
            }
            BlitRegion copy = region;
            copy.srcRect = srcRect;
            copy.dstRect = dstRect;
            m_inner->BlitTexture(copy);
        }

        // M0: queries. The pools are checked against the validation tables; an unended
        // statistics query is reported by the list's destructor (the last point that knows).
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override {
            if (!pool) { Err("WriteTimestamp: not a live query pool"); return; }
            const auto* info = Find(m_dev.m_queryPools, pool.value);
            if (!info) { Err("WriteTimestamp: not a live query pool (already destroyed?)"); return; }
            const std::string w = Where("WriteTimestamp", info->desc.name);
            if (info->desc.kind != QueryKind::Timestamps) { Err(w + "the pool is a pipeline-statistics pool (BeginQuery/EndQuery drive those)"); return; }
            if (index >= info->desc.capacity) { Err(w + "index " + std::to_string(index) + " is outside the pool's " + std::to_string(info->desc.capacity) + " slots"); return; }
            m_inner->WriteTimestamp(pool, index);
        }
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override {
            if (!pool) { Err("BeginQuery: not a live query pool"); return; }
            const auto* info = Find(m_dev.m_queryPools, pool.value);
            if (!info) { Err("BeginQuery: not a live query pool (already destroyed?)"); return; }
            const std::string w = Where("BeginQuery", info->desc.name);
            if (info->desc.kind != QueryKind::PipelineStatistics) { Err(w + "the pool is a timestamps pool (WriteTimestamp drives those)"); return; }
            if (index >= info->desc.capacity) { Err(w + "index " + std::to_string(index) + " is outside the pool's " + std::to_string(info->desc.capacity) + " slots"); return; }
            m_queryStats.insert(pool.value);
            m_inner->BeginQuery(pool, index);
        }
        void EndQuery(QueryPoolHandle pool, uint32_t index) override {
            const auto* info = Find(m_dev.m_queryPools, pool.value);
            if (!pool || !info) { Err("EndQuery: not a live query pool (or a BeginQuery was never made)"); return; }
            m_queryStats.erase(pool.value);
            m_inner->EndQuery(pool, index);
        }

        // M0: push constants. The write must land inside a declared range of the BOUND pipeline's
        // layout (its stages within the range's, the bytes inside the range's size, 4-byte
        // aligned) — the same shape every backend maps onto its native mechanism.
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override {
            if (data.empty()) return; // a no-op write
            const ValidationDevice::PipelineInfo* pipe = Find(m_dev.m_pipelines, m_pipeline.value);
            const ValidationDevice::ComputePipelineInfo* cpipe = m_inCompute ? Find(m_dev.m_computePipelines, m_computePipeline.value) : nullptr;
            const ValidationDevice::PipelineLayoutInfo* layout = nullptr;
            if (pipe) layout = Find(m_dev.m_pipelineLayouts, pipe->desc.layout.value);
            else if (cpipe) layout = Find(m_dev.m_pipelineLayouts, cpipe->layout.value);
            if (!layout) { Err("SetPushConstants: no pipeline is bound (the write's ranges come from the pipeline's layout)"); return; }
            const std::string w = Where("SetPushConstants", "push constants");
            if (data.size() % 4 != 0) { Err(w + "the write is not 4-byte aligned"); return; }
            for (const auto& r : layout->pushConstants) {
                if ((stages & r.stages) != stages) continue;
                if (data.size() > r.size) {
                    Err(w + "the write (" + std::to_string(data.size()) + " B) does not fit the range's " + std::to_string(r.size) + " B");
                    return;
                }
                m_inner->SetPushConstants(stages, data);
                return;
            }
            Err(w + "no declared push-constant range covers these stages (declare one in PipelineLayoutDesc::pushConstants)");
        }

        void SetPipeline(PipelineHandle p) override {
            if (m_inCompute) { Err("SetPipeline: a compute pipeline is required inside a compute pass (SetComputePipeline)"); return; }
            if (!Active("SetPipeline")) return;
            const auto* info = Find(m_dev.m_pipelines, p.value);
            if (!info) { Err("SetPipeline: not a live pipeline"); return; }
            const RenderPipelineDesc& pd = info->desc;
            const std::string w = Where("SetPipeline", pd.name);
            bool ok = true;
            if (pd.colorTargets.size() != m_colorCount) { Err(w + "pipeline has " + std::to_string(pd.colorTargets.size()) + " colour targets, the pass has " + std::to_string(m_colorCount)); ok = false; }
            else for (uint32_t i = 0; i < m_colorCount; ++i)
                if (pd.colorTargets[i].format != m_colorFormats[i]) {
                    Err(w + "colour target " + std::to_string(i) + " is " + ToString(pd.colorTargets[i].format) + ", the pass attachment is " + ToString(m_colorFormats[i]));
                    ok = false;
                }
            if (pd.depthStencil.format != m_depthFormat) { Err(w + "depth format " + ToString(pd.depthStencil.format) + " does not match the pass (" + ToString(m_depthFormat) + ")"); ok = false; }
            if (pd.samples != m_samples) { Err(w + "sample count does not match the pass"); ok = false; }
            if (!ok) return;
            m_pipeline = p;
            m_inner->SetPipeline(p);
            InvalidateForwarded(); // the next draw re-forwards every set through THIS pipeline's mapping
        }

        void SetBindGroup(uint32_t set, BindGroupHandle g, std::span<const uint32_t> offsets) override {
            if (!AnyPass("SetBindGroup")) return;
            if (set >= kMaxBindGroups) { Err("SetBindGroup: set " + std::to_string(set) + " is out of range"); return; }
            const auto* bg = Find(m_dev.m_bindGroups, g.value);
            if (!bg) { Err("SetBindGroup: set " + std::to_string(set) + " is not a live bind group"); return; }
            if (offsets.size() != bg->dynamics.size()) {
                Err("SetBindGroup: set " + std::to_string(set) + " expects " + std::to_string(bg->dynamics.size()) + " dynamic offsets, got " + std::to_string(offsets.size()));
                return;
            }
            const uint32_t align = std::max(1u, m_dev.GetCaps().minUniformOffsetAlignment);
            for (size_t i = 0; i < offsets.size(); ++i) {
                if (offsets[i] % align != 0) { Err("SetBindGroup: dynamic offset " + std::to_string(offsets[i]) + " is not a multiple of " + std::to_string(align)); return; }
                const auto& dr = bg->dynamics[i];
                const auto* buf = Find(m_dev.m_buffers, dr.buffer.value);
                if (!buf) { Err("SetBindGroup: a buffer of the bind group was destroyed"); return; }
                const uint64_t length = dr.size ? dr.size : buf->size - std::min(buf->size, dr.baseOffset);
                if (dr.baseOffset + offsets[i] + length > buf->size) {
                    Err("SetBindGroup: dynamic offset " + std::to_string(offsets[i]) + " runs past the end of the buffer (" + std::to_string(buf->size) + " bytes)");
                    return;
                }
            }
            // Stored WITHOUT forwarding: a bind group may legally be set before its pipeline
            // (WebGPU ordering), so draw / dispatch time is the first point where every set is
            // known to match the bound pipeline's layout - and only then does the inner backend
            // see it. Forwarding immediately made stateful backends resolve the bind group
            // through the STILL-BOUND previous pipeline (the D3D12 backend indexes root
            // parameters by that pipeline's map), producing illegal root arguments for the
            // submit - the device-hung old Intel iGPUs report when the mismatched state lands.
            m_bound[set] = {g, bg->layout, {offsets.begin(), offsets.end()}};
        }

        void SetVertexBuffer(uint32_t slot, BufferHandle b, uint64_t offset) override {
            if (!Active("SetVertexBuffer")) return;
            if (slot >= kMaxVertexBuffers) { Err("SetVertexBuffer: slot out of range"); return; }
            const auto* buf = Find(m_dev.m_buffers, b.value);
            if (!buf) { Err("SetVertexBuffer: not a live buffer"); return; }
            if (!HasFlag(buf->usage, BufferUsage::Vertex)) { Err("SetVertexBuffer: buffer lacks the Vertex usage"); return; }
            if (offset > buf->size) { Err("SetVertexBuffer: offset past the end of the buffer"); return; }
            m_vertexBuffers[slot] = b;
            m_inner->SetVertexBuffer(slot, b, offset);
        }

        void SetIndexBuffer(BufferHandle b, IndexType type, uint64_t offset) override {
            if (!Active("SetIndexBuffer")) return;
            const auto* buf = Find(m_dev.m_buffers, b.value);
            if (!buf) { Err("SetIndexBuffer: not a live buffer"); return; }
            if (!HasFlag(buf->usage, BufferUsage::Index)) { Err("SetIndexBuffer: buffer lacks the Index usage"); return; }
            if (offset > buf->size || offset % IndexBytes(type) != 0) { Err("SetIndexBuffer: bad offset"); return; }
            m_indexBuffer = b;
            m_indexType = type;
            m_indexOffset = offset;
            m_inner->SetIndexBuffer(b, type, offset);
        }

        void SetViewport(const Viewport& v) override {
            if (!Active("SetViewport")) return;
            if (v.width <= 0.0f || v.height <= 0.0f) { Err("SetViewport: empty viewport"); return; }
            m_inner->SetViewport(v);
        }
        void SetScissor(const Rect2D& r) override {
            if (!Active("SetScissor")) return;
            m_inner->SetScissor(r);
        }
        void SetStencilReference(uint32_t reference) override {
            if (!Active("SetStencilReference")) return;
            if (!HasStencil(m_depthFormat)) {
                Err("SetStencilReference: the render pass has no depth attachment with stencil bits (Depth24Stencil8)");
                return;
            }
            m_inner->SetStencilReference(reference);
        }

        void Draw(uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) override {
            if (m_inCompute) { Err("Draw: a render pass is required (this is a compute pass)"); return; }
            if (!CheckDraw("Draw", false)) return;
            m_inner->Draw(vc, ic, fv, fi);
        }

        void DrawIndexed(uint32_t ic, uint32_t inst, uint32_t first, int32_t baseVertex, uint32_t firstInst) override {
            if (m_inCompute) { Err("DrawIndexed: a render pass is required (this is a compute pass)"); return; }
            if (!CheckDraw("DrawIndexed", true)) return;
            const auto* buf = Find(m_dev.m_buffers, m_indexBuffer.value);
            if (!buf) { Err("DrawIndexed: the index buffer was destroyed"); return; }
            const uint64_t end = m_indexOffset + (uint64_t(first) + ic) * IndexBytes(m_indexType);
            if (end > buf->size) { Err("DrawIndexed: indices [" + std::to_string(first) + ", " + std::to_string(first + ic) + ") run past the end of the index buffer"); return; }
            m_inner->DrawIndexed(ic, inst, first, baseVertex, firstInst);
        }

        void CopyBuffer(BufferHandle s, BufferHandle d, uint64_t size, uint64_t so, uint64_t dof) override {
            if (m_inPass || m_inCompute) { Err("CopyBuffer: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* src = Find(m_dev.m_buffers, s.value);
            const auto* dst = Find(m_dev.m_buffers, d.value);
            if (!src || !dst) { Err("CopyBuffer: source or destination is not a live buffer"); return; }
            if (!HasFlag(src->usage, BufferUsage::CopySrc)) { Err("CopyBuffer: source lacks the CopySrc usage"); return; }
            if (!HasFlag(dst->usage, BufferUsage::CopyDst)) { Err("CopyBuffer: destination lacks the CopyDst usage"); return; }
            if (so + size > src->size || dof + size > dst->size) { Err("CopyBuffer: range out of bounds"); return; }
            if (so % 4 != 0 || dof % 4 != 0 || size % 4 != 0) { Err("CopyBuffer: offsets and size must be multiples of 4"); return; }
            m_inner->CopyBuffer(s, d, size, so, dof);
        }

        void CopyBufferToTexture(BufferHandle s, TextureHandle d, const TextureCopy& c) override {
            if (m_inPass || m_inCompute) { Err("CopyBufferToTexture: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* src = Find(m_dev.m_buffers, s.value);
            const auto* dst = Find(m_dev.m_textures, d.value);
            if (!src || !dst) { Err("CopyBufferToTexture: source buffer or destination texture is not live"); return; }
            if (!HasFlag(src->usage, BufferUsage::CopySrc)) { Err("CopyBufferToTexture: buffer lacks the CopySrc usage"); return; }
            if (!HasFlag(dst->desc.usage, TextureUsage::CopyDst)) { Err("CopyBufferToTexture: texture lacks the CopyDst usage"); return; }
            if (c.mipLevel >= dst->desc.mipLevels) { Err("CopyBufferToTexture: mip level out of range"); return; }
            const uint32_t mw = std::max(1u, dst->desc.width >> c.mipLevel), mh = std::max(1u, dst->desc.height >> c.mipLevel);
            if (c.width == 0 || c.height == 0 || c.x + c.width > mw || c.y + c.height > mh) { Err("CopyBufferToTexture: region outside the mip level"); return; }
            if (c.depthOrLayers == 0 || c.z + c.depthOrLayers > TextureSlices(dst->desc)) { Err("CopyBufferToTexture: slice range outside the texture"); return; }
            const uint32_t bpp = FormatBytes(dst->desc.format);
            const uint32_t rowBytes = c.width * bpp;
            const uint32_t stride = c.bytesPerRow ? c.bytesPerRow : rowBytes;
            if (stride < rowBytes) { Err("CopyBufferToTexture: bytesPerRow is smaller than one row"); return; }
            const uint32_t pitchAlign = std::max(1u, m_dev.GetCaps().copyRowPitchAlignment);
            if (c.height > 1 && stride % pitchAlign != 0) {
                Err("CopyBufferToTexture: bytes per row (" + std::to_string(stride) + ") must be a multiple of " + std::to_string(pitchAlign) + " on this device");
                return;
            }
            if (c.bufferOffset + uint64_t(stride) * (c.height - 1) * c.depthOrLayers + uint64_t(stride) * (c.depthOrLayers - 1) + rowBytes > src->size) {
                Err("CopyBufferToTexture: reads past the end of the buffer");
                return;
            }
            m_inner->CopyBufferToTexture(s, d, c);
        }

        // The mirror of CopyBufferToTexture (Phase 2 task 6: invalid usage must produce an error
        // and never UB). Same region / pitch rules, plus: depth formats are refused (depth
        // readback goes through a sampled pass), and the DESTINATION write must fit the buffer.
        void CopyTextureToBuffer(TextureHandle s, BufferHandle d, const TextureCopy& c) override {
            if (m_inPass || m_inCompute) { Err("CopyTextureToBuffer: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* src = Find(m_dev.m_textures, s.value);
            const auto* dst = Find(m_dev.m_buffers, d.value);
            if (!src || !dst) { Err("CopyTextureToBuffer: source texture or destination buffer is not live"); return; }
            if (IsDepthFormat(src->desc.format)) { Err("CopyTextureToBuffer: depth/stencil formats are not supported (sample the depth into a colour target instead)"); return; }
            if (!HasFlag(src->desc.usage, TextureUsage::CopySrc)) { Err("CopyTextureToBuffer: texture lacks the CopySrc usage"); return; }
            if (!HasFlag(dst->usage, BufferUsage::CopyDst)) { Err("CopyTextureToBuffer: buffer lacks the CopyDst usage"); return; }
            if (c.mipLevel >= src->desc.mipLevels) { Err("CopyTextureToBuffer: mip level out of range"); return; }
            const uint32_t mw = std::max(1u, src->desc.width >> c.mipLevel), mh = std::max(1u, src->desc.height >> c.mipLevel);
            if (c.width == 0 || c.height == 0 || c.x + c.width > mw || c.y + c.height > mh) { Err("CopyTextureToBuffer: region outside the mip level"); return; }
            if (c.depthOrLayers == 0 || c.z + c.depthOrLayers > TextureSlices(src->desc)) { Err("CopyTextureToBuffer: slice range outside the texture"); return; }
            const uint32_t bpp = FormatBytes(src->desc.format);
            const uint32_t rowBytes = c.width * bpp;
            const uint32_t stride = c.bytesPerRow ? c.bytesPerRow : rowBytes;
            if (stride < rowBytes) { Err("CopyTextureToBuffer: bytesPerRow is smaller than one row"); return; }
            const uint32_t pitchAlign = std::max(1u, m_dev.GetCaps().copyRowPitchAlignment);
            if (c.height > 1 && stride % pitchAlign != 0) {
                Err("CopyTextureToBuffer: bytes per row (" + std::to_string(stride) + ") must be a multiple of " + std::to_string(pitchAlign) + " on this device");
                return;
            }
            if (c.bufferOffset + uint64_t(stride) * (c.height - 1) * c.depthOrLayers + uint64_t(stride) * (c.depthOrLayers - 1) + rowBytes > dst->size) { Err("CopyTextureToBuffer: writes past the end of the buffer"); return; }
            m_inner->CopyTextureToBuffer(s, d, c);
        }

        void GenerateMipmaps(TextureHandle t) override {
            if (m_inPass || m_inCompute) { Err("GenerateMipmaps: not allowed inside a render pass (or a compute pass)"); return; }
            const auto* tex = Find(m_dev.m_textures, t.value);
            if (!tex) { Err("GenerateMipmaps: not a live texture"); return; }
            const std::string w = Where("GenerateMipmaps", tex->desc.name);
            constexpr TextureUsage need = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst;
            if (!HasFlag(tex->desc.usage, need)) { Err(w + "texture needs the Sampled, CopySrc and CopyDst usages"); return; }
            if (tex->desc.mipLevels < 2) { Err(w + "texture has a single mip level"); return; }
            if (IsDepthFormat(tex->desc.format)) { Err(w + "depth textures cannot be mip-mapped this way"); return; }
            if (tex->desc.samples > 1) { Err(w + "multisampled textures have no mip chain"); return; }
            if (tex->desc.dimension == TextureViewDimension::D3) { Err(w + "3D textures have no mip chain in the RHI (the WebGPU downsample path is 2D)"); return; }
            m_inner->GenerateMipmaps(t);
        }

        void PushDebugGroup(const char* name) override { ++m_debugDepth; m_inner->PushDebugGroup(name); }
        void PopDebugGroup() override {
            if (m_debugDepth == 0) { Err("PopDebugGroup: no matching PushDebugGroup"); return; }
            --m_debugDepth;
            m_inner->PopDebugGroup();
        }
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override { m_inner->RecordNative(std::move(fn)); }

        // M0: a pipeline-statistics query that was never EndQuery-ed stops counting at the last
        // recorded command: reported here, the last point that still knows.
        ~ValidationCommandList() override {
            for (uint32_t pool : m_queryStats)
                m_dev.Report("a pipeline-statistics query on pool " + std::to_string(pool)
                             + " was begun but never ended (its counters stop at the last recorded command)");
        }

        private:
        void Err(const std::string& message) { m_dev.Report(message); }
        void Bad(const std::string& message) { m_passValid = false; Err(message); }
        std::set<uint32_t> m_queryStats; // pools with an open BeginQuery

        void ResetPassState() {
            m_pipeline = {};
            m_computePipeline = {};
            for (auto& g : m_bound) g = {};
            for (auto& v : m_vertexBuffers) v = {};
            m_indexBuffer = {};
            m_colorFormats.fill(Format::Undefined);
            m_depthFormat = Format::Undefined;
            m_colorCount = 0;
            m_samples = 1;
        }

        // True if the call may be forwarded. Outside a pass is an error; inside a pass that already
        // failed validation the call is dropped silently (the pass error was reported once).
        bool Active(const char* fn) {
            if (m_inCompute) { Err(std::string(fn) + ": a render pass is required (this is a compute pass)"); return false; }
            if (!m_inPass) { Err(std::string(fn) + ": must be called inside a render pass"); return false; }
            return m_passValid;
        }
        // Compute-pass analogue of Active().
        bool ComputeActive(const char* fn) {
            if (m_inPass) { Err(std::string(fn) + ": a compute pass is required (this is a render pass)"); return false; }
            if (!m_inCompute) { Err(std::string(fn) + ": must be called inside a compute pass"); return false; }
            return m_computePassValid;
        }
        // Bind groups are legal in both pass kinds.
        bool AnyPass(const char* fn) {
            if (m_inPass) return m_passValid;
            if (m_inCompute) return m_computePassValid;
            Err(std::string(fn) + ": must be called inside a render or compute pass");
            return false;
        }

        // DispatchIndirect: a COMPUTE pass, an Indirect-usage buffer holding three uint32 group counts.
        bool CheckDispatchArgs(BufferHandle argsBuffer, uint64_t offset) {
            const auto* buf = Find(m_dev.m_buffers, argsBuffer.value);
            if (!buf) { Err("DispatchIndirect: args buffer is not a live buffer"); return false; }
            if (!HasFlag(buf->usage, BufferUsage::Indirect)) { Err("DispatchIndirect: args buffer lacks the Indirect usage"); return false; }
            if (offset % 4 != 0) { Err("DispatchIndirect: offset must be a multiple of 4"); return false; }
            if (offset + sizeof(DispatchIndirectArgs) > buf->size) { Err("DispatchIndirect: args range runs past the end of the buffer"); return false; }
            return true;
        }

        // The shared checks of DrawIndirect / DrawIndexedIndirect (before the draw-state checks).
        bool CheckIndirectArgs(const char* fn, BufferHandle argsBuffer, uint64_t offset, uint64_t argsBytes) {
            if (m_inCompute) { Err(std::string(fn) + ": a render pass is required (this is a compute pass)"); return false; }
            if (!m_inPass) { Err(std::string(fn) + ": must be called inside a render pass"); return false; }
            if (!m_passValid) return false;
            if (!m_dev.GetCaps().indirectDraw) { Err(std::string(fn) + ": this device does not support indirect draws (caps.indirectDraw is false)"); return false; }
            const auto* buf = Find(m_dev.m_buffers, argsBuffer.value);
            if (!buf) { Err(std::string(fn) + ": args buffer is not a live buffer"); return false; }
            if (!HasFlag(buf->usage, BufferUsage::Indirect)) { Err(std::string(fn) + ": args buffer lacks the Indirect usage"); return false; }
            if (offset % 4 != 0) { Err(std::string(fn) + ": offset must be a multiple of 4"); return false; }
            if (offset + argsBytes > buf->size) { Err(std::string(fn) + ": args range runs past the end of the buffer"); return false; }
            return true;
        }

        bool CheckDraw(const char* fn, bool indexed) {
            if (!Active(fn)) return false;
            const std::string f = fn;
            const auto* pipe = Find(m_dev.m_pipelines, m_pipeline.value);
            if (!m_pipeline || !pipe) { Err(f + ": no (live) pipeline set"); return false; }
            const auto* layout = Find(m_dev.m_pipelineLayouts, pipe->desc.layout.value);
            if (!layout) { Err(f + ": the pipeline layout was destroyed"); return false; }
            for (uint32_t i = 0; i < layout->sets.size(); ++i) {
                if (!m_bound[i].group || !m_dev.m_bindGroups.count(m_bound[i].group.value)) { Err(f + ": bind group for set " + std::to_string(i) + " is not set"); return false; }
                if (m_bound[i].layout != layout->sets[i]) { Err(f + ": bind group in set " + std::to_string(i) + " was made for a different layout than the pipeline's"); return false; }
            }
            for (uint32_t s = 0; s < pipe->desc.vertexBuffers.size(); ++s)
                if (!m_vertexBuffers[s] || !m_dev.m_buffers.count(m_vertexBuffers[s].value)) { Err(f + ": vertex buffer for slot " + std::to_string(s) + " is not set"); return false; }
            if (indexed && !m_indexBuffer) { Err(f + ": no index buffer set"); return false; }
            // Every set matches the bound pipeline: NOW the inner backend may receive them
            // (SetBindGroup only stores; the forward is deferred to here, the first consistent
            // point, so no backend ever resolves state through the wrong pipeline).
            for (uint32_t i = 0; i < layout->sets.size(); ++i) ForwardBoundSet(i);
            return true;
        }

        struct Bound { BindGroupHandle group; BindLayoutHandle layout; std::vector<uint32_t> offsets; };

        // Hands set `i` to the inner list unless the inner list ALREADY holds exactly this binding.
        // "Exactly" means the group AND its dynamic offsets: the scene renderer binds ONE object-matrix
        // group and moves a dynamic offset per draw, so comparing the group handle alone froze every
        // draw on the first draw's offset - every object drew with the first object's transform (all the
        // demo shapes at the origin, the platformer's terrain stretched by a cloud sprite's matrix).
        void ForwardBoundSet(uint32_t i) {
            if (m_forwardedGroups[i] == m_bound[i].group && m_forwardedOffsets[i] == m_bound[i].offsets) return;
            m_inner->SetBindGroup(i, m_bound[i].group, m_bound[i].offsets);
            m_forwardedGroups[i] = m_bound[i].group;
            m_forwardedOffsets[i] = m_bound[i].offsets;
        }

        // Forget what the inner list holds (new submit / new pipeline): the next draw forwards every set again.
        void InvalidateForwarded() {
            std::fill(m_forwardedGroups.begin(), m_forwardedGroups.end(), BindGroupHandle{});
            for (auto& o : m_forwardedOffsets) o.clear();
        }

        ValidationDevice& m_dev;
        std::unique_ptr<ICommandList> m_inner;
        bool m_inPass = false, m_passValid = false;
        bool m_inCompute = false, m_computePassValid = false;
        int m_debugDepth = 0;

        PipelineHandle m_pipeline;
        ComputePipelineHandle m_computePipeline;
        std::array<Bound, kMaxBindGroups> m_bound{};
        std::array<BindGroupHandle, kMaxBindGroups> m_forwardedGroups{}; // what m_inner currently holds
        std::array<std::vector<uint32_t>, kMaxBindGroups> m_forwardedOffsets{}; // ...and with which dynamic offsets
        std::array<BufferHandle, kMaxVertexBuffers> m_vertexBuffers{};
        BufferHandle m_indexBuffer;
        IndexType m_indexType = IndexType::UInt32;
        uint64_t m_indexOffset = 0;
        std::array<Format, kMaxColorAttachments> m_colorFormats{};
        Format m_depthFormat = Format::Undefined;
        uint32_t m_colorCount = 0, m_samples = 1;
    };

    // =========================================================================================
    //  swapchain: registers the back buffer with the device so it can be used as an attachment
    // =========================================================================================
    class ValidationSwapchain final : public ISwapchain {
        public:
        ValidationSwapchain(ValidationDevice& device, std::unique_ptr<ISwapchain> inner) : m_dev(device), m_inner(std::move(inner)) {}
        ~ValidationSwapchain() override { Forget(); }

        std::optional<BackBuffer> Acquire() override {
            auto bb = m_inner->Acquire();
            if (!bb) { m_acquired = false; return bb; }
            if (bb->texture != m_tracked) {
                Forget();
                m_tracked = bb->texture;
                TextureDesc d;
                d.width = bb->width;
                d.height = bb->height;
                d.format = bb->format;
                d.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc;
                d.name = "swapchain.backbuffer";
                m_dev.m_textures[m_tracked.value] = {d, true};
            }
            m_acquired = true;
            return bb;
        }
        void Present() override {
            if (!m_acquired) { m_dev.Report("Present: no successful Acquire since the last Present"); return; }
            m_acquired = false;
            m_inner->Present();
        }
        void Resize(uint32_t w, uint32_t h) override { Forget(); m_acquired = false; m_inner->Resize(w, h); }
        void OnSurfaceLost() override { Forget(); m_acquired = false; m_inner->OnSurfaceLost(); }
        void OnSurfaceCreated() override { m_inner->OnSurfaceCreated(); }
        bool HasSurface() const override { return m_inner->HasSurface(); }
        Format GetFormat() const override { return m_inner->GetFormat(); }
        bool IsSrgbEncoded() const override { return m_inner->IsSrgbEncoded(); }

        private:
        void Forget() {
            if (m_tracked) m_dev.m_textures.erase(m_tracked.value);
            m_tracked = {};
        }
        ValidationDevice& m_dev;
        std::unique_ptr<ISwapchain> m_inner;
        TextureHandle m_tracked;
        bool m_acquired = false;
    };

    // =========================================================================================
    //  device
    // =========================================================================================
    ValidationDevice::ValidationDevice(std::unique_ptr<IDevice> inner, bool throwOnError) : m_inner(std::move(inner)), m_throw(throwOnError) {}
    ValidationDevice::~ValidationDevice() = default;

    void ValidationDevice::Report(const std::string& message) {
        // Command lists record on several threads and all report here. Recursive: the handler may call back in.
        std::lock_guard lock(m_reportMutex);
        m_errors.push_back(message);
        if (m_handler) m_handler(message);
        if (m_throw) throw rhi::Error(rhi::ErrorCode::ValidationFailed, "RHI validation: " + message);
    }

    BufferHandle ValidationDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        const std::string w = Where("CreateBuffer", d.name);
        if (d.size == 0) return Fail<BufferHandle>(w + "size is 0");
        if (!Any(d.usage)) return Fail<BufferHandle>(w + "no usage flags");
        if (initial.size() > d.size) return Fail<BufferHandle>(w + "initial data (" + std::to_string(initial.size()) + " B) is larger than the buffer");
        BufferHandle h = m_inner->CreateBuffer(d, initial);
        if (h) m_buffers[h.value] = {d.size, d.usage};
        return h;
    }

    TextureHandle ValidationDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        const std::string w = Where("CreateTexture", d.name);
        const DeviceCaps& caps = GetCaps();
        if (d.width == 0 || d.height == 0) return Fail<TextureHandle>(w + "size is zero");
        if (d.width > caps.maxTexture2D || d.height > caps.maxTexture2D) return Fail<TextureHandle>(w + "size exceeds maxTexture2D (" + std::to_string(caps.maxTexture2D) + ")");
        if (d.format == Format::Undefined) return Fail<TextureHandle>(w + "format is Undefined");
        if (!Any(d.usage)) return Fail<TextureHandle>(w + "no usage flags");
        if (d.mipLevels == 0) return Fail<TextureHandle>(w + "mipLevels is 0");
        if (!ValidSampleCount(d.samples) || !(caps.msaaMask & d.samples)) return Fail<TextureHandle>(w + "unsupported sample count " + std::to_string(d.samples));
        if (IsDepthFormat(d.format)) {
            if (HasFlag(d.usage, TextureUsage::RenderTarget)) return Fail<TextureHandle>(w + "a depth format must use DepthStencil, not RenderTarget");
            if (HasFlag(d.usage, TextureUsage::Storage)) return Fail<TextureHandle>(w + "a depth format cannot be a storage texture");
        } else if (HasFlag(d.usage, TextureUsage::DepthStencil)) {
            return Fail<TextureHandle>(w + "DepthStencil usage needs a depth format");
        }
        // R1: block-compressed formats are sample-only images gated on the device's compression
        // capabilities: no render targets / depth, no storage, no multisampling, 2D only. The
        // initial-data size below uses the block-based FormatBytesForExtent for them.
        if (IsCompressedFormat(d.format)) {
            if (IsBcFormat(d.format) && !caps.textureCompressionBC)
                return Fail<TextureHandle>(w + "the device does not support BC compressed textures (caps.textureCompressionBC is false)");
            if (IsAstcFormat(d.format) && !caps.textureCompressionASTC)
                return Fail<TextureHandle>(w + "the device does not support ASTC compressed textures (caps.textureCompressionASTC is false)");
            if (HasFlag(d.usage, TextureUsage::RenderTarget) || HasFlag(d.usage, TextureUsage::DepthStencil))
                return Fail<TextureHandle>(w + "a block-compressed format cannot be a render target or depth attachment");
            if (HasFlag(d.usage, TextureUsage::Storage)) return Fail<TextureHandle>(w + "a block-compressed format cannot be a storage texture");
            if (d.samples > 1) return Fail<TextureHandle>(w + "a block-compressed texture cannot be multisampled");
            if (d.dimension != TextureViewDimension::D2) return Fail<TextureHandle>(w + "block-compressed textures are 2D-only in the RHI");
        }
        // M0 dimension rules (the portable subset: sampling from cube / array / volume textures).
        if (d.dimension == TextureViewDimension::Cube) {
            if (d.arrayLayers == 0 || d.arrayLayers % 6 != 0) return Fail<TextureHandle>(w + "a cube texture needs a positive multiple of 6 array layers");
        } else if (d.dimension == TextureViewDimension::D2Array) {
            if (d.arrayLayers == 0) return Fail<TextureHandle>(w + "a 2D array texture needs at least one layer");
        } else if (d.dimension == TextureViewDimension::D3) {
            if (d.depth == 0) return Fail<TextureHandle>(w + "a 3D texture needs a positive depth");
        }
        if (d.samples > 1 && d.dimension != TextureViewDimension::D2) return Fail<TextureHandle>(w + "multisampling is 2D-only in the RHI");
        if (d.dimension != TextureViewDimension::D2 && (HasFlag(d.usage, TextureUsage::RenderTarget) || HasFlag(d.usage, TextureUsage::DepthStencil))) {
            return Fail<TextureHandle>(w + "render targets and depth attachments are 2D-only in the RHI (layers are sampled, not rendered into, until M3 adds render-to-layer)");
        }
        if (!initial.empty()) {
            if (d.samples > 1) return Fail<TextureHandle>(w + "a multisampled texture cannot have initial data");
            const size_t expected = size_t(FormatBytesForExtent(d.format, d.width, d.height)) * TextureSlices(d);
            if (initial.size() != expected) return Fail<TextureHandle>(w + "initial data is " + std::to_string(initial.size()) + " B, expected " + std::to_string(expected) + " B (" + std::to_string(TextureSlices(d)) + " slice(s)");
        }
        TextureHandle h = m_inner->CreateTexture(d, initial);
        if (h) m_textures[h.value] = {d, false};
        return h;
    }

    SamplerHandle ValidationDevice::CreateSampler(const SamplerDesc& d) {
        const std::string w = Where("CreateSampler", d.name);
        if (d.maxAnisotropy < 1.0f || d.maxAnisotropy > 16.0f) return Fail<SamplerHandle>(w + "maxAnisotropy must be in [1, 16]");
        if (d.maxAnisotropy > 1.0f && (d.minFilter != FilterMode::Linear || d.magFilter != FilterMode::Linear || d.mipFilter != FilterMode::Linear))
            return Fail<SamplerHandle>(w + "maxAnisotropy > 1 needs Linear min, mag AND mip filters (WebGPU forbids it otherwise; some Vulkan drivers silently override a Nearest filter)");
        SamplerHandle h = m_inner->CreateSampler(d);
        if (h) m_samplers[h.value] = true;
        return h;
    }

    ShaderHandle ValidationDevice::CreateShader(const ShaderDesc& d) {
        const std::string w = Where("CreateShader", d.name);
        if (!SingleStage(d.stage)) return Fail<ShaderHandle>(w + "stage must be exactly one of Vertex / Fragment / Compute");
        if (d.code.empty()) return Fail<ShaderHandle>(w + "code is empty");
        if (!d.entryPoint || !*d.entryPoint) return Fail<ShaderHandle>(w + "entry point is empty");
        if (d.stage == ShaderStage::Compute && !GetCaps().compute) return Fail<ShaderHandle>(w + "compute shaders are not supported by this device");
        ShaderHandle h = m_inner->CreateShader(d);
        if (h) m_shaders[h.value] = {d.stage};
        return h;
    }

    BindLayoutHandle ValidationDevice::CreateBindLayout(const BindLayoutDesc& d) {
        const std::string w = Where("CreateBindLayout", d.name);
        if (d.bindings.size() > kMaxBindingsPerGroup) return Fail<BindLayoutHandle>(w + "too many bindings");
        std::set<uint32_t> seen;
        uint32_t dynamicCount = 0;
        for (const BindingDesc& b : d.bindings) {
            const std::string bw = w + "binding " + std::to_string(b.binding) + ": ";
            if (b.binding >= kMaxBindingsPerGroup) return Fail<BindLayoutHandle>(bw + "index out of range");
            if (!seen.insert(b.binding).second) return Fail<BindLayoutHandle>(bw + "declared twice");
            if (!Any(b.visibility)) return Fail<BindLayoutHandle>(bw + "not visible to any shader stage");
            if (b.dynamicOffset) {
                if (!IsBufferBinding(b.type)) return Fail<BindLayoutHandle>(bw + "only buffer bindings can use a dynamic offset");
                ++dynamicCount;
            }
            if (b.type == BindingType::Sampler) {
                if (b.staticSampler && !m_samplers.count(b.staticSampler.value)) return Fail<BindLayoutHandle>(bw + "static sampler is not a live sampler");
            } else if (b.staticSampler) {
                return Fail<BindLayoutHandle>(bw + "a static sampler is only valid on Sampler bindings");
            }
            // ---- Phase 2 (bindless / descriptor indexing) ---------------------------------------
            if (b.updateAfterBind || b.partiallyBound || b.variableCount) {
                if (!GetCaps().bindless) return Fail<BindLayoutHandle>(bw + "descriptor-indexing flags need caps.bindless (this device has none)");
            }
            if (b.variableCount && b.count <= 1) return Fail<BindLayoutHandle>(bw + "a variableCount binding must be an array (count > 1)");
            if (b.type == BindingType::StorageTexture) {
                if (!GetCaps().storageTextures) return Fail<BindLayoutHandle>(bw + "this device has no storage textures (caps.storageTextures)");
                if (b.visibility != ShaderStage::Compute) return Fail<BindLayoutHandle>(bw + "storage textures are compute-only");
                if (b.count != 1) return Fail<BindLayoutHandle>(bw + "storage texture arrays are not supported");
                if (b.storageFormat != Format::RGBA8Unorm && b.storageFormat != Format::RGBA16Float && b.storageFormat != Format::RGBA32Float)
                    return Fail<BindLayoutHandle>(bw + "storage textures are limited to RGBA8Unorm / RGBA16Float / RGBA32Float");
            }
        }
        // variableCount must be the LAST binding, and at most one per set
        for (size_t i = 0; i < d.bindings.size(); ++i) {
            if (!d.bindings[i].variableCount) continue;
            if (i + 1 != d.bindings.size()) return Fail<BindLayoutHandle>(w + "the variableCount binding must be the last binding of the set");
        }
        BindLayoutHandle h = m_inner->CreateBindLayout(d);
        if (h) m_layouts[h.value] = {d, dynamicCount};
        return h;
    }

    PipelineLayoutHandle ValidationDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        const std::string w = Where("CreatePipelineLayout", d.name);
        if (d.sets.size() > kMaxBindGroups) return Fail<PipelineLayoutHandle>(w + "too many bind groups (max " + std::to_string(kMaxBindGroups) + ")");
        for (size_t i = 0; i < d.sets.size(); ++i)
            if (!m_layouts.count(d.sets[i].value)) return Fail<PipelineLayoutHandle>(w + "set " + std::to_string(i) + " is not a live bind layout");
        // M0: the push-constants ranges — the portable subset the GL / WebGPU emulation shares:
        // 4-byte aligned, inside caps.maxPushConstantsSize, non-overlapping.
        for (size_t i = 0; i < d.pushConstants.size(); ++i) {
            const auto& r = d.pushConstants[i];
            if (r.size == 0) return Fail<PipelineLayoutHandle>(w + "push-constant range " + std::to_string(i) + " is empty");
            if (r.offset % 4 != 0 || r.size % 4 != 0) return Fail<PipelineLayoutHandle>(w + "push-constant range " + std::to_string(i) + " is not 4-byte aligned");
            if (r.offset + r.size > GetCaps().maxPushConstantsSize)
                return Fail<PipelineLayoutHandle>(w + "push-constant range " + std::to_string(i) + " ends past caps.maxPushConstantsSize ("
                                                  + std::to_string(GetCaps().maxPushConstantsSize) + " B)");
            for (size_t j = i + 1; j < d.pushConstants.size(); ++j) {
                const auto& o = d.pushConstants[j];
                if (r.offset < o.offset + o.size && o.offset < r.offset + r.size)
                    return Fail<PipelineLayoutHandle>(w + "push-constant ranges " + std::to_string(i) + " and " + std::to_string(j) + " overlap");
            }
        }
        PipelineLayoutHandle h = m_inner->CreatePipelineLayout(d);
        if (h) m_pipelineLayouts[h.value] = {d.sets, d.pushConstants};
        return h;
    }

    BindGroupHandle ValidationDevice::CreateBindGroup(const BindGroupDesc& d) {
        const std::string w = Where("CreateBindGroup", d.name);
        const LayoutInfo* layout = Find(m_layouts, d.layout.value);
        if (!layout) return Fail<BindGroupHandle>(w + "layout is not a live bind layout");
        const DeviceCaps& caps = GetCaps();

        std::set<uint32_t> given;
        std::vector<const BindGroupEntry*> byBinding(kMaxBindingsPerGroup, nullptr);
        std::map<uint32_t, std::set<uint32_t>> arrayElements; // Phase 2: binding -> written elements
        for (const BindGroupEntry& e : d.entries) {
            const std::string ew = w + "binding " + std::to_string(e.binding) + ": ";
            const BindingDesc* bd = nullptr;
            for (const BindingDesc& b : layout->desc.bindings) if (b.binding == e.binding) bd = &b;
            if (!bd) return Fail<BindGroupHandle>(ew + "not part of the layout");
            const bool isArray = bd->count > 1; // includes the variableCount binding (count = declared max)
            if (!isArray) {
                if (!given.insert(e.binding).second) return Fail<BindGroupHandle>(ew + "given twice");
            } else {
                const uint32_t declared = d.variableCountEntries && bd->variableCount ? d.variableCountEntries : bd->count;
                if (e.arrayElement >= declared) {
                    return Fail<BindGroupHandle>(ew + "array element " + std::to_string(e.arrayElement) +
                                                 " is out of range (declared " + std::to_string(declared) + ")");
                }
                if (!arrayElements[e.binding].insert(e.arrayElement).second) {
                    return Fail<BindGroupHandle>(ew + "array element " + std::to_string(e.arrayElement) + " written twice");
                }
            }
            if (e.arrayElement != 0 && !isArray) return Fail<BindGroupHandle>(ew + "array element given for a non-array binding");
            switch (bd->type) {
                case BindingType::UniformBuffer:
                case BindingType::StorageBuffer: {
                    const BufferInfo* buf = Find(m_buffers, e.buffer.value);
                    if (!buf) return Fail<BindGroupHandle>(ew + "buffer is not live");
                    const BufferUsage need = bd->type == BindingType::UniformBuffer ? BufferUsage::Uniform : BufferUsage::Storage;
                    if (!HasFlag(buf->usage, need)) return Fail<BindGroupHandle>(ew + "buffer lacks the " + (need == BufferUsage::Uniform ? "Uniform" : "Storage") + " usage");
                    if (e.offset > buf->size || (e.size && e.offset + e.size > buf->size)) return Fail<BindGroupHandle>(ew + "range is outside the buffer");
                    if (e.offset % std::max(1u, caps.minUniformOffsetAlignment) != 0) return Fail<BindGroupHandle>(ew + "offset is not a multiple of the uniform offset alignment");
                    break;
                }
                case BindingType::SampledTexture: {
                    const TextureInfo* t = Find(m_textures, e.texture.value);
                    if (!t) return Fail<BindGroupHandle>(ew + "texture is not live");
                    if (!HasFlag(t->desc.usage, TextureUsage::Sampled)) return Fail<BindGroupHandle>(ew + "texture lacks the Sampled usage");
                    if (t->desc.dimension != bd->viewDimension) {
                        return Fail<BindGroupHandle>(ew + "the layout expects a " + ToString(bd->viewDimension) +
                                                     " texture but this one is " + ToString(t->desc.dimension));
                    }
                    break;
                }
                case BindingType::StorageTexture: {
                    const TextureInfo* t = Find(m_textures, e.texture.value);
                    if (!t) return Fail<BindGroupHandle>(ew + "texture is not live");
                    if (!HasFlag(t->desc.usage, TextureUsage::Storage)) return Fail<BindGroupHandle>(ew + "texture lacks the Storage usage");
                    if (t->desc.format != bd->storageFormat) return Fail<BindGroupHandle>(ew + "the layout declares a different storage format than the texture has");
                    if (t->desc.dimension != TextureViewDimension::D2 || t->desc.samples != 1) return Fail<BindGroupHandle>(ew + "storage textures must be single-sample 2D");
                    if (e.mipLevel >= std::max(1u, t->desc.mipLevels)) return Fail<BindGroupHandle>(ew + "mip level is out of range");
                    break;
                }
                case BindingType::Sampler:
                    if (bd->staticSampler) return Fail<BindGroupHandle>(ew + "this is a static sampler binding, it takes no entry");
                    if (!m_samplers.count(e.sampler.value)) return Fail<BindGroupHandle>(ew + "sampler is not live");
                    break;
            }
            byBinding[e.binding] = &e;
            given.insert(e.binding); // array bindings may repeat: one insert is enough for the completeness check
        }
        // Phase 2: the variableCount binding's real length is exactly what the entries describe
        for (const BindingDesc& b : layout->desc.bindings) {
            if (!b.variableCount) continue;
            const uint32_t declared = d.variableCountEntries ? d.variableCountEntries : b.count;
            const uint32_t written = static_cast<uint32_t>(arrayElements.count(b.binding) ? arrayElements[b.binding].size() : 0);
            if (written != declared) {
                return Fail<BindGroupHandle>(w + "the variableCount binding " + std::to_string(b.binding) +
                                             " fills " + std::to_string(written) + " entries but declares " + std::to_string(declared));
            }
        }
        BindGroupInfo info{d.layout, {}};
        for (const BindingDesc& b : layout->desc.bindings) {
            const bool isStatic = b.type == BindingType::Sampler && b.staticSampler;
            if (!isStatic && !given.count(b.binding)) return Fail<BindGroupHandle>(w + "missing entry for binding " + std::to_string(b.binding));
        }
        std::vector<const BindingDesc*> dynamics;
        for (const BindingDesc& b : layout->desc.bindings) if (b.dynamicOffset) dynamics.push_back(&b);
        std::sort(dynamics.begin(), dynamics.end(), [](auto* a, auto* b) { return a->binding < b->binding; });
        for (const BindingDesc* b : dynamics) {
            const BindGroupEntry* e = byBinding[b->binding];
            info.dynamics.push_back({e->buffer, e->offset, e->size});
        }
        BindGroupHandle h = m_inner->CreateBindGroup(d);
        if (h) {
            m_bindGroups[h.value] = std::move(info);
            if (d.transient && m_inner->GetAPI() == GraphicsAPI::Vulkan) m_transientGroups.push_back({h.value, m_inner->FrameIndex()});
        }
        return h;
    }

    PipelineHandle ValidationDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const std::string w = Where("CreateRenderPipeline", d.name);
        const DeviceCaps& caps = GetCaps();
        const ShaderInfo* vs = Find(m_shaders, d.vertex.value);
        if (!vs || vs->stage != ShaderStage::Vertex) return Fail<PipelineHandle>(w + "vertex shader is not a live vertex-stage shader");
        if (d.fragment) {
            const ShaderInfo* fs = Find(m_shaders, d.fragment.value);
            if (!fs || fs->stage != ShaderStage::Fragment) return Fail<PipelineHandle>(w + "fragment shader is not a live fragment-stage shader");
        } else if (!d.colorTargets.empty()) {
            return Fail<PipelineHandle>(w + "colour targets need a fragment shader");
        }
        if (!m_pipelineLayouts.count(d.layout.value)) return Fail<PipelineHandle>(w + "layout is not a live pipeline layout (use an empty one if there are no bindings)");
        if (d.colorTargets.empty() && d.depthStencil.format == Format::Undefined) return Fail<PipelineHandle>(w + "no colour target and no depth format");
        if (d.colorTargets.size() > kMaxColorAttachments || d.colorTargets.size() > caps.maxColorAttachments) return Fail<PipelineHandle>(w + "too many colour targets");
        for (size_t i = 0; i < d.colorTargets.size(); ++i) {
            const Format f = d.colorTargets[i].format;
            if (f == Format::Undefined || IsDepthFormat(f)) return Fail<PipelineHandle>(w + "colour target " + std::to_string(i) + " needs a colour format");
        }
        if (d.depthStencil.format != Format::Undefined && !IsDepthFormat(d.depthStencil.format)) return Fail<PipelineHandle>(w + "depth format is not a depth format");
        if (d.depthStencil.stencilTest && !HasStencil(d.depthStencil.format)) return Fail<PipelineHandle>(w + "stencilTest requires a depth format with stencil bits (Depth24Stencil8)");
        if (!ValidSampleCount(d.samples) || !(caps.msaaMask & d.samples)) return Fail<PipelineHandle>(w + "unsupported sample count");
        if (d.vertexBuffers.size() > kMaxVertexBuffers) return Fail<PipelineHandle>(w + "too many vertex buffers");
        std::set<uint32_t> locations;
        for (size_t s = 0; s < d.vertexBuffers.size(); ++s) {
            const VertexLayout& vl = d.vertexBuffers[s];
            if (vl.attributes.empty() || vl.stride == 0) return Fail<PipelineHandle>(w + "vertex buffer " + std::to_string(s) + " needs a stride and attributes");
            for (const VertexAttribute& a : vl.attributes) {
                if (a.offset + VertexFormatBytes(a.format) > vl.stride) return Fail<PipelineHandle>(w + "attribute " + std::to_string(a.location) + " extends past the stride");
                if (a.location >= kMaxVertexAttributes) return Fail<PipelineHandle>(w + "attribute location out of range");
                if (!locations.insert(a.location).second) return Fail<PipelineHandle>(w + "attribute location " + std::to_string(a.location) + " is used twice");
            }
        }
        PipelineHandle h = m_inner->CreateRenderPipeline(d);
        if (h) m_pipelines[h.value] = {d};
        return h;
    }

    ComputePipelineHandle ValidationDevice::CreateComputePipeline(const ComputePipelineDesc& d) {
        const std::string w = Where("CreateComputePipeline", d.name);
        if (!GetCaps().compute) return Fail<ComputePipelineHandle>(w + "compute is not supported by this device (caps.compute is false)");
        const ShaderInfo* cs = Find(m_shaders, d.shader.value);
        if (!cs || cs->stage != ShaderStage::Compute) return Fail<ComputePipelineHandle>(w + "shader is not a live compute-stage shader");
        if (!m_pipelineLayouts.count(d.layout.value)) return Fail<ComputePipelineHandle>(w + "layout is not a live pipeline layout");
        ComputePipelineHandle h = m_inner->CreateComputePipeline(d);
        if (h) m_computePipelines[h.value] = {d.layout};
        return h;
    }

    QueryPoolHandle ValidationDevice::CreateQueryPool(const QueryPoolDesc& d) {
        const std::string w = Where("CreateQueryPool", d.name);
        const bool supported = d.kind == QueryKind::Timestamps ? GetCaps().timestampQueries : GetCaps().pipelineStatistics;
        if (!supported) {
            const char* what = d.kind == QueryKind::Timestamps ? "GPU timestamps" : "pipeline statistics";
            return Fail<QueryPoolHandle>(w + "this device has no " + what + " queries (the caps say so)");
        }
        if (d.capacity == 0) return Fail<QueryPoolHandle>(w + "capacity 0 is not a pool");
        QueryPoolHandle h = m_inner->CreateQueryPool(d);
        if (h) m_queryPools[h.value] = QueryPoolInfo{d};
        return h;
    }

    std::vector<uint64_t> ValidationDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery, uint32_t count) {
        const QueryPoolInfo* p = Find(m_queryPools, h.value);
        if (!p) { Report("ResolveQueryPool: not a live query pool"); return {}; }
        return m_inner->ResolveQueryPool(h, firstQuery, count);
    }

    PipelineStats ValidationDevice::ResolveStats(QueryPoolHandle h) {
        const QueryPoolInfo* p = Find(m_queryPools, h.value);
        if (!p) { Report("ResolveStats: not a live query pool"); return {}; }
        return m_inner->ResolveStats(h);
    }

    void ValidationDevice::ResetQueryPool(QueryPoolHandle h) {
        const QueryPoolInfo* p = Find(m_queryPools, h.value);
        if (!p) { Report("ResetQueryPool: not a live query pool"); return; }
        m_inner->ResetQueryPool(h);
    }

    void ValidationDevice::ReadBufferAsync(BufferHandle h, uint64_t offset, uint64_t size,
                                           std::function<void(std::vector<std::byte>)> onReady) {
        const BufferInfo* b = Find(m_buffers, h.value);
        if (!b) {
            Report("ReadBufferAsync: not a live buffer");
            if (onReady) onReady({});
            return;
        }
        if (!GetCaps().asyncReadback) {
            Report("ReadBufferAsync: this device does not support the async readback (caps.asyncReadback is false)");
            if (onReady) onReady({});
            return;
        }
        const uint64_t requested = size ? size : (b->size >= offset ? b->size - offset : 0);
        if (offset > b->size || offset + requested > b->size) {
            Report("ReadBufferAsync: range outside the buffer");
            if (onReady) onReady({});
            return;
        }
        m_inner->ReadBufferAsync(h, offset, size, std::move(onReady));
    }

#define RHI_VALIDATE_DESTROY(Type, map, label)                                           \
    void ValidationDevice::Destroy(Type h) {                                               \
        if (!h) return;                                                                    \
        if (map.erase(h.value) == 0) { Report("Destroy(" label "): not a live handle (already destroyed?)"); return; } \
        m_inner->Destroy(h);                                                               \
    }
    RHI_VALIDATE_DESTROY(BufferHandle, m_buffers, "Buffer")
    RHI_VALIDATE_DESTROY(SamplerHandle, m_samplers, "Sampler")
    RHI_VALIDATE_DESTROY(ShaderHandle, m_shaders, "Shader")
    RHI_VALIDATE_DESTROY(BindLayoutHandle, m_layouts, "BindLayout")
    RHI_VALIDATE_DESTROY(PipelineLayoutHandle, m_pipelineLayouts, "PipelineLayout")
    RHI_VALIDATE_DESTROY(BindGroupHandle, m_bindGroups, "BindGroup")
    RHI_VALIDATE_DESTROY(PipelineHandle, m_pipelines, "Pipeline")
    RHI_VALIDATE_DESTROY(ComputePipelineHandle, m_computePipelines, "ComputePipeline")
    RHI_VALIDATE_DESTROY(QueryPoolHandle, m_queryPools, "QueryPool")
#undef RHI_VALIDATE_DESTROY

    void ValidationDevice::Destroy(TextureHandle h) {
        if (!h) return;
        const TextureInfo* t = Find(m_textures, h.value);
        if (!t) { Report("Destroy(Texture): not a live handle (already destroyed?)"); return; }
        if (t->external) { Report("Destroy(Texture): this is a swapchain back buffer, the swapchain owns it"); return; }
        m_textures.erase(h.value);
        m_inner->Destroy(h);
    }

    void ValidationDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        const BufferInfo* b = Find(m_buffers, h.value);
        if (!b) { Report("WriteBuffer: not a live buffer"); return; }
        if (!HasFlag(b->usage, BufferUsage::CopyDst)) { Report("WriteBuffer: buffer lacks the CopyDst usage"); return; }
        if (offset + data.size() > b->size) { Report("WriteBuffer: writes " + std::to_string(data.size()) + " B at offset " + std::to_string(offset) + " into a " + std::to_string(b->size) + " B buffer"); return; }
        if (offset % 4 != 0) { Report("WriteBuffer: offset " + std::to_string(offset) + " is not a multiple of 4"); return; }
        if (data.size() % 4 != 0 && offset + data.size() != b->size) {
            Report("WriteBuffer: a write must end on a 4-byte boundary or at the end of the buffer (padding it would overwrite the neighbouring bytes)");
            return;
        }
        m_inner->WriteBuffer(h, offset, data);
    }

    void ValidationDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        const TextureInfo* t = Find(m_textures, h.value);
        if (!t) { Report("WriteTexture: not a live texture"); return; }
        if (!HasFlag(t->desc.usage, TextureUsage::CopyDst)) { Report("WriteTexture: texture lacks the CopyDst usage"); return; }
        const size_t expected = size_t(FormatBytesForExtent(t->desc.format, t->desc.width, t->desc.height));
        if (data.size() != expected) { Report("WriteTexture: got " + std::to_string(data.size()) + " B, expected " + std::to_string(expected) + " (mip 0, tightly packed)"); return; }
        m_inner->WriteTexture(h, data);
    }

    // Phase 3 (streaming): one mip level - the size rule is the mip's own extent, tightly packed.
    void ValidationDevice::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        const TextureInfo* t = Find(m_textures, h.value);
        if (!t) { Report("WriteTextureMip: not a live texture"); return; }
        if (!HasFlag(t->desc.usage, TextureUsage::CopyDst)) { Report("WriteTextureMip: texture lacks the CopyDst usage"); return; }
        if (mip >= std::max(1u, t->desc.mipLevels)) { Report("WriteTextureMip: mip " + std::to_string(mip) + " does not exist (" + std::to_string(t->desc.mipLevels) + " levels)"); return; }
        const uint32_t width = std::max(1u, t->desc.width >> mip);
        const uint32_t height = std::max(1u, t->desc.height >> mip);
        const size_t expected = size_t(FormatBytesForExtent(t->desc.format, width, height));
        if (data.size() != expected) { Report("WriteTextureMip: got " + std::to_string(data.size()) + " B, expected " + std::to_string(expected) + " (mip " + std::to_string(mip) + ", tightly packed)"); return; }
        m_inner->WriteTextureMip(h, mip, data);
    }

    // Phase 3 (transient aliasing): forwarded; a transient texture is only valid THIS frame -
    // BeginRenderPass below checks the stamps when a transient image is used as an attachment.
    TextureHandle ValidationDevice::CreateTransientTexture(const TextureDesc& d) {
        const TextureHandle h = m_inner->CreateTransientTexture(d);
        if (h) {
            TextureInfo info{d, false};
            m_textures[h.value] = info;
            m_transientTextures[h.value] = m_inner->FrameIndex();
        }
        return h;
    }

    std::vector<std::byte> ValidationDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        const BufferInfo* b = Find(m_buffers, h.value);
        if (!b) { Report("ReadBufferSync: not a live buffer"); return {}; }
        if (!GetCaps().readback) { Report("ReadBufferSync: this device does not support readback (caps.readback is false)"); return {}; }
        const uint64_t requested = size ? size : (b->size >= offset ? b->size - offset : 0);
        if (offset > b->size || offset + requested > b->size) { Report("ReadBufferSync: range outside the buffer"); return {}; }
        return m_inner->ReadBufferSync(h, offset, size);
    }

    std::unique_ptr<ICommandList> ValidationDevice::CreateCommandList() {
        return std::make_unique<ValidationCommandList>(*this, m_inner->CreateCommandList());
    }

    std::unique_ptr<ISwapchain> ValidationDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        auto inner = m_inner->CreateSwapchain(window, desc);
        if (!inner) return nullptr;
        return std::make_unique<ValidationSwapchain>(*this, std::move(inner));
    }

    void ValidationDevice::BeginFrame() {
        // Phase 3: transient stamps older than frames-in-flight can no longer be created again -
        // prune so a long session does not grow the map (the cross-frame rule only needs recent frames).
        const uint64_t frame = m_inner->FrameIndex();
        for (auto it = m_transientTextures.begin(); it != m_transientTextures.end();) {
            if (frame > it->second + m_inner->FramesInFlight()) it = m_transientTextures.erase(it);
            else ++it;
        }
        if (m_inFrame) { Report("BeginFrame: the previous frame was not ended"); return; }
        m_inFrame = true;
        m_inner->BeginFrame();
        // The backend just recycled the frame slot: transient groups of frame N are gone from frame N + FramesInFlight on.
        const uint64_t now = m_inner->FrameIndex();
        const uint64_t lag = m_inner->FramesInFlight();
        size_t kept = 0;
        for (const TransientGroup& g : m_transientGroups) {
            if (g.frame + lag <= now) m_bindGroups.erase(g.value);
            else m_transientGroups[kept++] = g;
        }
        m_transientGroups.resize(kept);
    }

    void ValidationDevice::Submit(ICommandList& commands) {
        auto* list = dynamic_cast<ValidationCommandList*>(&commands);
        if (!list) { Report("Submit: the command list was not created by this device"); return; }
        if (list->InPass()) { Report("Submit: a render pass is still open"); return; }
        if (list->InComputePass()) { Report("Submit: a compute pass is still open"); return; }
        if (list->DebugDepth() != 0) { Report("Submit: unbalanced PushDebugGroup / PopDebugGroup"); return; }
        m_inner->Submit(list->Inner());
        list->ResetAfterSubmit();
    }

    void ValidationDevice::EndFrame() {
        if (!m_inFrame) { Report("EndFrame: no frame is open"); return; }
        m_inFrame = false;
        m_inner->EndFrame();
    }

    // Phase 4: the leak report from the VALIDATION tables. They carry the descriptor names the
    // backend record may not, and they see exactly what the caller created / destroyed, so the
    // report reads the same on every backend.
    std::vector<std::string> ValidationDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        for (const auto& [value, info] : m_buffers) {
            (void)info;
            out.push_back("buffer #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_textures) {
            out.push_back(std::string("texture '") + (info.desc.name ? info.desc.name : "") + "' #" + std::to_string(value)
                          + (info.external ? " (external)" : ""));
        }
        for (const auto& [value, live] : m_samplers) {
            if (live) out.push_back("sampler #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_shaders) {
            (void)info;
            out.push_back("shader #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_layouts) {
            out.push_back(std::string("bind layout '") + (info.desc.name ? info.desc.name : "") + "' #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_pipelineLayouts) {
            (void)info;
            out.push_back("pipeline layout #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_bindGroups) {
            (void)info;
            out.push_back("bind group #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_pipelines) {
            out.push_back(std::string("pipeline '") + (info.desc.name ? info.desc.name : "") + "' #" + std::to_string(value));
        }
        for (const auto& [value, info] : m_computePipelines) {
            (void)info;
            out.push_back("compute pipeline #" + std::to_string(value));
        }
        return out;
    }
}
