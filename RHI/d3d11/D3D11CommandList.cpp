// SPDX-License-Identifier: Apache-2.0
// D3D11 command list: recording (plain data) and replay on the immediate context.

#include "RHI/d3d11/D3D11CommandList.hpp"

#include <algorithm>
#include <cstring>

#include "RHI/d3d11/D3D11Shared.hpp"
#include "RHI/Log.hpp"

namespace rhi::Dx11 {
    // ---- recording ----------------------------------------------------------------------------------
    void D3D11CommandList::BeginRenderPass(const RenderPassDesc& desc) {
        m_commands.push_back(Cmd::BeginPass{desc, desc.name ? desc.name : ""});
    }
    void D3D11CommandList::EndRenderPass() { m_commands.push_back(Cmd::EndPass{}); }
    void D3D11CommandList::SetPipeline(PipelineHandle pipeline) { m_commands.push_back(Cmd::SetPipeline{pipeline}); }
    void D3D11CommandList::SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) {
        Cmd::SetBindGroup c;
        c.set = set;
        c.group = group;
        c.offsetCount = static_cast<uint32_t>((std::min<size_t>)(dynamicOffsets.size(), kMaxDynamicOffsets));
        for (uint32_t i = 0; i < c.offsetCount; ++i) c.offsets[i] = dynamicOffsets[i];
        m_commands.push_back(c);
    }
    void D3D11CommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) { m_commands.push_back(Cmd::SetVertexBuffer{slot, buffer, offset}); }
    void D3D11CommandList::SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) { m_commands.push_back(Cmd::SetIndexBuffer{buffer, type, offset}); }
    void D3D11CommandList::SetViewport(const Viewport& viewport) { m_commands.push_back(Cmd::SetViewport{viewport}); }
    void D3D11CommandList::SetScissor(const Rect2D& rect) { m_commands.push_back(Cmd::SetScissor{rect}); }
    void D3D11CommandList::SetStencilReference(uint32_t reference) { m_commands.push_back(Cmd::SetStencilRef{reference}); }
    void D3D11CommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        m_commands.push_back(Cmd::Draw{vertexCount, instanceCount, firstVertex, firstInstance});
    }
    void D3D11CommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) {
        m_commands.push_back(Cmd::DrawIndexed{indexCount, instanceCount, firstIndex, baseVertex, firstInstance});
    }
    void D3D11CommandList::DrawIndirect(BufferHandle argsBuffer, uint64_t offset) { m_commands.push_back(Cmd::DrawIndirect{argsBuffer, offset, false}); }
    void D3D11CommandList::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) { m_commands.push_back(Cmd::DrawIndirect{argsBuffer, offset, true}); }
    void D3D11CommandList::DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) { m_commands.push_back(Cmd::DispatchIndirect{argsBuffer, offset}); }
    void D3D11CommandList::BeginComputePass(const char* name) { m_commands.push_back(Cmd::BeginCompute{name ? name : ""}); }
    void D3D11CommandList::EndComputePass() { m_commands.push_back(Cmd::EndCompute{}); }
    void D3D11CommandList::SetComputePipeline(ComputePipelineHandle pipeline) { m_commands.push_back(Cmd::SetComputePipeline{pipeline}); }
    void D3D11CommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) { m_commands.push_back(Cmd::Dispatch{x, y, z}); }
    void D3D11CommandList::CopyTextureToTexture(const TextureCopyRegion& region) { m_commands.push_back(Cmd::CopyTextureToTexture{region}); }
    void D3D11CommandList::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) {
        m_commands.push_back(Cmd::CopyBuffer{src, dst, size, srcOffset, dstOffset});
    }
    void D3D11CommandList::CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) { m_commands.push_back(Cmd::CopyBufferToTexture{src, dst, copy}); }
    void D3D11CommandList::CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) { m_commands.push_back(Cmd::CopyTextureToBuffer{src, dst, copy}); }
    void D3D11CommandList::GenerateMipmaps(TextureHandle texture) { m_commands.push_back(Cmd::GenerateMipmaps{texture}); }
    void D3D11CommandList::BlitTexture(const BlitRegion& region) { m_commands.push_back(Cmd::Blit{region}); }
    void D3D11CommandList::SetPushConstants(ShaderStage stages, std::span<const std::byte> data) {
        Cmd::PushConstants c;
        c.stages = stages;
        c.size = static_cast<uint32_t>((std::min<size_t>)(data.size(), kMaxPushBytes));
        if (c.size) std::memcpy(c.data.data(), data.data(), c.size);
        m_commands.push_back(c);
    }
    void D3D11CommandList::WriteTimestamp(QueryPoolHandle pool, uint32_t index) { m_commands.push_back(Cmd::WriteTimestamp{pool, index}); }
    void D3D11CommandList::PushDebugGroup(const char* name) { m_commands.push_back(Cmd::PushGroup{name ? name : ""}); }
    void D3D11CommandList::PopDebugGroup() { m_commands.push_back(Cmd::PopGroup{}); }
    void D3D11CommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) { m_commands.push_back(Cmd::Native{std::move(fn)}); }

    // ---- replay ---------------------------------------------------------------------------------------
    namespace {
        std::wstring Widen(const std::string& s) {
            if (s.empty()) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
            if (n <= 1) return {};
            std::wstring out(static_cast<size_t>(n - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
            return out;
        }

        struct SetState {
            BindGroupHandle group;
            std::array<uint32_t, kMaxDynamicOffsets> dynamic{};
            uint32_t dynamicCount = 0;
            bool dirty = false;
        };

        class Replayer {
            public:
            explicit Replayer(D3D11Device& device) : m_dev(device), m_impl(device.Impl()), m_ctx(device.Impl().ctx.Get()) {}

            ~Replayer() {
                while (m_openGroups-- > 0) EndEvent(); // an unbalanced PushDebugGroup must not leak into the next list
                if (m_passEvent) EndEvent();
                // m_srvHigh is per list: without this, a texture sampled here (the shadow map) stays bound
                // on the immediate context and collides with it as a render target in the next list.
                UnbindShaderResources();
            }

            // ---- render pass ------------------------------------------------------------------------
            void operator()(const Cmd::BeginPass& c) {
                UnbindShaderResources(); // nothing sampled may still be bound when it becomes a target
                if (!c.name.empty()) { BeginEvent(c.name); m_passEvent = true; }
                m_resolve = c.desc;
                ID3D11RenderTargetView* rtvs[kMaxColorAttachments] = {};
                uint32_t width = 0, height = 0;
                for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i) {
                    TextureRec* t = m_impl.Texture(c.desc.colors[i].target);
                    if (!t || !t->rtv) continue;
                    rtvs[i] = t->rtv.Get();
                    if (!width) { width = t->width; height = t->height; }
                }
                ID3D11DepthStencilView* dsv = nullptr;
                TextureRec* depth = m_impl.Texture(c.desc.depth.target);
                if (depth) {
                    dsv = m_impl.TextureDsv(*depth, c.desc.depth.baseLayer);
                    if (!width) { width = depth->width; height = depth->height; }
                }
                m_ctx->OMSetRenderTargets(c.desc.colorCount, rtvs, dsv);
                for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i) {
                    const ColorAttachment& a = c.desc.colors[i];
                    if (rtvs[i] && a.load != LoadOp::Load) m_ctx->ClearRenderTargetView(rtvs[i], a.clear.data()); // DontCare clears too (deterministic)
                }
                if (dsv && c.desc.depth.load != LoadOp::Load) {
                    UINT flags = D3D11_CLEAR_DEPTH;
                    if (depth->format == Format::Depth24Stencil8) flags |= D3D11_CLEAR_STENCIL;
                    m_ctx->ClearDepthStencilView(dsv, flags, c.desc.depth.clearDepth, static_cast<UINT8>(c.desc.depth.clearStencil));
                }
                const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
                const D3D11_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
                m_ctx->RSSetViewports(1, &vp);
                m_ctx->RSSetScissorRects(1, &scissor);
                m_inRenderPass = true;
                ResetPassState();
            }

            void operator()(const Cmd::EndPass&) {
                m_ctx->OMSetRenderTargets(0, nullptr, nullptr); // release the targets before resolving / sampling them
                for (uint32_t i = 0; i < m_resolve.colorCount && i < kMaxColorAttachments; ++i) {
                    const ColorAttachment& a = m_resolve.colors[i];
                    TextureRec* src = m_impl.Texture(a.target);
                    TextureRec* dst = m_impl.Texture(a.resolveTarget);
                    if (src && dst && src->samples > 1 && dst->samples == 1)
                        m_ctx->ResolveSubresource(dst->resource.Get(), 0, src->resource.Get(), 0, static_cast<DXGI_FORMAT>(ToDxgiFormat11(src->format)));
                }
                TextureRec* ds = m_impl.Texture(m_resolve.depth.target);
                TextureRec* dd = m_impl.Texture(m_resolve.depth.resolveTarget);
                if (ds && dd && ds->samples > 1) ResolveDepth(*ds, *dd);
                if (m_passEvent) { EndEvent(); m_passEvent = false; }
                m_inRenderPass = false;
                m_pipe = nullptr;
            }

            // ---- state ---------------------------------------------------------------------------------
            void operator()(const Cmd::SetPipeline& c) {
                PipelineRec* p = m_impl.Pipeline(c.pipeline);
                m_pipe = p;
                m_computeActive = false;
                if (!p) return;
                m_ctx->IASetInputLayout(p->inputLayout.Get());
                m_ctx->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(p->topology));
                m_ctx->VSSetShader(p->vs.Get(), nullptr, 0);
                m_ctx->PSSetShader(p->ps.Get(), nullptr, 0); // null for depth-only pipelines
                m_ctx->RSSetState(p->raster.Get());
                m_stencilRef = p->stencilReference; // the pipeline's initial reference (Vulkan / WebGPU semantics)
                m_ctx->OMSetDepthStencilState(p->depthStencil.Get(), m_stencilRef);
                const float blendFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                m_ctx->OMSetBlendState(p->blend.Get(), blendFactor, 0xFFFFFFFFu);
                BindPipelineConstants(*p);
                MarkAllSetsDirty();
                m_vertexDirty = true;
            }

            void operator()(const Cmd::SetBindGroup& c) {
                if (c.set >= kMaxBindGroups) return;
                SetState& s = m_sets[c.set];
                s.group = c.group;
                s.dynamic = c.offsets;
                s.dynamicCount = c.offsetCount;
                s.dirty = true;
            }

            void operator()(const Cmd::SetVertexBuffer& c) {
                if (c.slot >= kMaxVertexBuffers) return;
                m_vertexBuffers[c.slot] = c.buffer;
                m_vertexOffsets[c.slot] = c.offset;
                m_vertexDirty = true;
            }

            void operator()(const Cmd::SetIndexBuffer& c) {
                BufferRec* b = m_impl.Buffer(c.buffer);
                if (!b) { m_indexBound = false; return; }
                m_ctx->IASetIndexBuffer(b->buffer.Get(), c.type == IndexType::UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, static_cast<UINT>(c.offset));
                m_indexBound = true;
            }

            void operator()(const Cmd::SetViewport& c) {
                const D3D11_VIEWPORT vp{c.viewport.x, c.viewport.y, c.viewport.width, c.viewport.height, c.viewport.minDepth, c.viewport.maxDepth};
                m_ctx->RSSetViewports(1, &vp);
            }

            void operator()(const Cmd::SetScissor& c) {
                const D3D11_RECT r{c.rect.x, c.rect.y, c.rect.x + static_cast<LONG>(c.rect.width), c.rect.y + static_cast<LONG>(c.rect.height)};
                m_ctx->RSSetScissorRects(1, &r);
            }

            void operator()(const Cmd::SetStencilRef& c) {
                m_stencilRef = c.reference;
                if (m_pipe && m_pipe->depthStencil) m_ctx->OMSetDepthStencilState(m_pipe->depthStencil.Get(), m_stencilRef);
            }

            void operator()(const Cmd::PushConstants& c) {
                m_pushStages = c.stages;
                m_pushSize = c.size;
                std::memcpy(m_pushData.data(), c.data.data(), c.size);
                m_havePush = true;
                if (m_pipe) ApplyPushConstants(*m_pipe, c.stages);
            }

            // ---- draws -----------------------------------------------------------------------------------
            void operator()(const Cmd::Draw& c) {
                if (!PrepareDraw()) return;
                m_ctx->DrawInstanced(c.vertexCount, c.instanceCount, c.firstVertex, c.firstInstance);
            }

            void operator()(const Cmd::DrawIndexed& c) {
                if (!PrepareDraw() || !m_indexBound) return;
                m_ctx->DrawIndexedInstanced(c.indexCount, c.instanceCount, c.firstIndex, c.baseVertex, c.firstInstance);
            }

            void operator()(const Cmd::DrawIndirect& c) {
                BufferRec* args = m_impl.Buffer(c.args);
                if (!args || !Any(args->usage & BufferUsage::Indirect) || !PrepareDraw()) return;
                if (c.indexed) {
                    if (!m_indexBound) return;
                    m_ctx->DrawIndexedInstancedIndirect(args->buffer.Get(), static_cast<UINT>(c.offset));
                } else {
                    m_ctx->DrawInstancedIndirect(args->buffer.Get(), static_cast<UINT>(c.offset));
                }
            }

            // ---- compute ---------------------------------------------------------------------------------
            void operator()(const Cmd::BeginCompute& c) {
                UnbindShaderResources();
                if (!c.name.empty()) { BeginEvent(c.name); m_passEvent = true; }
                m_computeActive = true;
                m_pipe = nullptr;
                ResetPassState();
            }

            void operator()(const Cmd::EndCompute&) {
                UnbindComputeResources();
                m_ctx->CSSetShader(nullptr, nullptr, 0);
                if (m_passEvent) { EndEvent(); m_passEvent = false; }
                m_computeActive = false;
                m_pipe = nullptr;
            }

            void operator()(const Cmd::SetComputePipeline& c) {
                PipelineRec* p = m_impl.ComputePipeline(c.pipeline);
                m_pipe = p;
                m_computeActive = true;
                if (!p) return;
                m_ctx->CSSetShader(p->cs.Get(), nullptr, 0);
                BindPipelineConstants(*p);
                MarkAllSetsDirty();
            }

            void operator()(const Cmd::Dispatch& c) {
                if (!m_pipe || !m_pipe->compute) return;
                FlushBindings();
                m_ctx->Dispatch(c.x, c.y, c.z);
            }

            void operator()(const Cmd::DispatchIndirect& c) {
                BufferRec* args = m_impl.Buffer(c.args);
                if (!m_pipe || !m_pipe->compute || !args) return;
                FlushBindings();
                m_ctx->DispatchIndirect(args->buffer.Get(), static_cast<UINT>(c.offset));
            }

            // ---- copies -----------------------------------------------------------------------------------
            void operator()(const Cmd::CopyBuffer& c) {
                BufferRec* src = m_impl.Buffer(c.src);
                BufferRec* dst = m_impl.Buffer(c.dst);
                if (!src || !dst || c.size == 0 || c.srcOffset + c.size > src->size || c.dstOffset + c.size > dst->size) return;
                const D3D11_BOX box{static_cast<UINT>(c.srcOffset), 0, 0, static_cast<UINT>(c.srcOffset + c.size), 1, 1};
                // NOTE: a GPU copy INTO a direct-bound uniform buffer bypasses its CPU shadow (see WriteBuffer):
                // such a buffer must be rewritten in whole by the CPU afterwards.
                m_ctx->CopySubresourceRegion(dst->buffer.Get(), 0, static_cast<UINT>(c.dstOffset), 0, 0, src->buffer.Get(), 0, &box);
            }

            void operator()(const Cmd::CopyTextureToTexture& c) {
                const TextureCopyRegion& r = c.region;
                TextureRec* src = m_impl.Texture(r.src);
                TextureRec* dst = m_impl.Texture(r.dst);
                if (!src || !dst) return;
                const uint32_t sw = (std::max)(1u, src->width >> r.srcMip), sh = (std::max)(1u, src->height >> r.srcMip);
                const uint32_t w = r.width ? r.width : sw - r.srcX, h = r.height ? r.height : sh - r.srcY;
                const UINT srcSub = CalcSubresource11(r.srcMip, 0, src->mipLevels), dstSub = CalcSubresource11(r.dstMip, 0, dst->mipLevels);
                const bool whole = r.srcX == 0 && r.srcY == 0 && r.dstX == 0 && r.dstY == 0 && w == sw && h == sh;
                if (whole || src->samples > 1 || IsDepthFormat(src->format)) { // depth / MSAA copies must cover the subresource
                    m_ctx->CopySubresourceRegion(dst->resource.Get(), dstSub, 0, 0, 0, src->resource.Get(), srcSub, nullptr);
                } else {
                    const D3D11_BOX box{r.srcX, r.srcY, 0, r.srcX + w, r.srcY + h, 1};
                    m_ctx->CopySubresourceRegion(dst->resource.Get(), dstSub, r.dstX, r.dstY, 0, src->resource.Get(), srcSub, &box);
                }
            }

            void operator()(const Cmd::CopyBufferToTexture& c) { CopyBufferToTexture(c); }
            void operator()(const Cmd::CopyTextureToBuffer& c) { CopyTextureToBuffer(c); }

            void operator()(const Cmd::GenerateMipmaps& c) {
                TextureRec* t = m_impl.Texture(c.texture);
                if (!t || t->mipLevels < 2) return;
                if (t->dimension != TextureViewDimension::D2 || t->samples > 1 || IsDepthFormat(t->format) || IsCompressedFormat(t->format)) {
                    RHI_LOG_WARN("D3D11: GenerateMipmaps '{}': only plain 2D colour textures are supported", t->name);
                    return;
                }
                for (uint32_t mip = 1; mip < t->mipLevels; ++mip) Blit(*t, mip - 1, {}, *t, mip, {}, FilterMode::Linear);
            }

            void operator()(const Cmd::Blit& c) {
                TextureRec* src = m_impl.Texture(c.region.src);
                TextureRec* dst = m_impl.Texture(c.region.dst);
                if (src && dst) Blit(*src, c.region.srcMip, c.region.srcRect, *dst, c.region.dstMip, c.region.dstRect, c.region.filter);
            }

            // ---- queries / markers / native ---------------------------------------------------------------
            void operator()(const Cmd::WriteTimestamp& c) {
                QueryPoolRec* pool = m_impl.QueryPool(c.pool);
                if (!pool || c.index >= pool->capacity) return;
                m_ctx->End(pool->queries[c.index].Get());
                pool->writtenFrame[c.index] = m_dev.FrameIndex() + 1;
            }

            void operator()(const Cmd::PushGroup& c) { BeginEvent(c.name); ++m_openGroups; }
            void operator()(const Cmd::PopGroup&) {
                if (m_openGroups > 0) { --m_openGroups; EndEvent(); }
            }

            void operator()(const Cmd::Native& c) {
                if (!c.fn) return;
                NativeCommandContext native;
                native.api = GraphicsAPI::D3D11;
                native.commandBuffer = m_ctx; // the immediate context; the callback runs at its place in the stream
                native.inRenderPass = m_inRenderPass;
                c.fn(native);
            }

            private:
            // ---- events -----------------------------------------------------------------------------------
            void BeginEvent(const std::string& name) {
                if (m_impl.annotation) m_impl.annotation->BeginEvent(Widen(name).c_str());
            }
            void EndEvent() {
                if (m_impl.annotation) m_impl.annotation->EndEvent();
            }

            // ---- binding helpers ---------------------------------------------------------------------------
            void BindCb(ShaderStage stages, uint32_t slot, ID3D11Buffer* buffer) {
                if (Any(stages & ShaderStage::Vertex)) m_ctx->VSSetConstantBuffers(slot, 1, &buffer);
                if (Any(stages & ShaderStage::Fragment)) m_ctx->PSSetConstantBuffers(slot, 1, &buffer);
                if (Any(stages & ShaderStage::Compute)) m_ctx->CSSetConstantBuffers(slot, 1, &buffer);
            }

            void BindCbRange(ShaderStage stages, uint32_t slot, ID3D11Buffer* buffer, UINT firstConstant, UINT numConstants) {
                ID3D11DeviceContext1* c1 = m_impl.ctx1.Get();
                if (Any(stages & ShaderStage::Vertex)) c1->VSSetConstantBuffers1(slot, 1, &buffer, &firstConstant, &numConstants);
                if (Any(stages & ShaderStage::Fragment)) c1->PSSetConstantBuffers1(slot, 1, &buffer, &firstConstant, &numConstants);
                if (Any(stages & ShaderStage::Compute)) c1->CSSetConstantBuffers1(slot, 1, &buffer, &firstConstant, &numConstants);
            }

            void BindSrv(ShaderStage stages, uint32_t slot, ID3D11ShaderResourceView* view) {
                if (Any(stages & ShaderStage::Vertex)) { m_ctx->VSSetShaderResources(slot, 1, &view); m_srvHigh[0] = (std::max)(m_srvHigh[0], slot + 1); }
                if (Any(stages & ShaderStage::Fragment)) { m_ctx->PSSetShaderResources(slot, 1, &view); m_srvHigh[1] = (std::max)(m_srvHigh[1], slot + 1); }
                if (Any(stages & ShaderStage::Compute)) { m_ctx->CSSetShaderResources(slot, 1, &view); m_srvHigh[2] = (std::max)(m_srvHigh[2], slot + 1); }
            }

            void BindSampler(ShaderStage stages, uint32_t slot, ID3D11SamplerState* sampler) {
                if (Any(stages & ShaderStage::Vertex)) m_ctx->VSSetSamplers(slot, 1, &sampler);
                if (Any(stages & ShaderStage::Fragment)) m_ctx->PSSetSamplers(slot, 1, &sampler);
                if (Any(stages & ShaderStage::Compute)) m_ctx->CSSetSamplers(slot, 1, &sampler);
            }

            void UnbindShaderResources() {
                ID3D11ShaderResourceView* nulls[D3D11Abi::kMaxSrvSlots] = {};
                if (m_srvHigh[0]) m_ctx->VSSetShaderResources(0, m_srvHigh[0], nulls);
                if (m_srvHigh[1]) m_ctx->PSSetShaderResources(0, m_srvHigh[1], nulls);
                if (m_srvHigh[2]) m_ctx->CSSetShaderResources(0, m_srvHigh[2], nulls);
                m_srvHigh = {};
                UnbindComputeUavs();
            }

            void UnbindComputeUavs() {
                if (!m_uavHigh) return;
                ID3D11UnorderedAccessView* nulls[64] = {};
                m_ctx->CSSetUnorderedAccessViews(0, (std::min)(m_uavHigh, 64u), nulls, nullptr);
                m_uavHigh = 0;
            }

            void UnbindComputeResources() {
                ID3D11ShaderResourceView* nulls[D3D11Abi::kMaxSrvSlots] = {};
                if (m_srvHigh[2]) m_ctx->CSSetShaderResources(0, m_srvHigh[2], nulls);
                m_srvHigh[2] = 0;
                UnbindComputeUavs();
            }

            void ResetPassState() {
                m_pipe = nullptr;
                for (SetState& s : m_sets) s = {};
                m_vertexBuffers = {};
                m_vertexOffsets = {};
                m_vertexDirty = false;
                m_indexBound = false;
                m_layoutWarned = false;
            }

            void MarkAllSetsDirty() {
                for (SetState& s : m_sets) s.dirty = s.group.IsValid();
            }

            // Static samplers and the push-constant cbuffers bind once per pipeline.
            void BindPipelineConstants(const PipelineRec& p) {
                for (const StaticSamplerBinding& s : p.staticSamplers) BindSampler(s.stages, s.slot, s.state.Get());
                for (size_t i = 0; i < p.plan.push.size(); ++i) BindCb(p.plan.push[i].stages, p.plan.push[i].slot, m_impl.PushBuffer(static_cast<uint32_t>(i)));
                if (m_havePush) ApplyPushConstants(p, ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute);
            }

            void ApplyPushConstants(const PipelineRec& p, ShaderStage stages) {
                for (size_t i = 0; i < p.plan.push.size(); ++i) {
                    const PlannedPush& range = p.plan.push[i];
                    if (!Any(range.stages & stages)) continue;
                    ID3D11Buffer* buffer = m_impl.PushBuffer(static_cast<uint32_t>(i));
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (!buffer || FAILED(m_ctx->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) continue; // DISCARD renames: earlier draws keep their values
                    std::memset(mapped.pData, 0, kPushBufferBytes);
                    if (range.offset < m_pushSize) {
                        const uint32_t n = (std::min)({range.size, m_pushSize - range.offset, kPushBufferBytes});
                        std::memcpy(mapped.pData, m_pushData.data() + range.offset, n);
                    }
                    m_ctx->Unmap(buffer, 0);
                }
            }

            // ---- bind groups -> flat slots ------------------------------------------------------------------
            void FlushBindings() {
                if (!m_pipe) return;
                for (uint32_t s = 0; s < kMaxBindGroups; ++s) {
                    if (!m_sets[s].dirty) continue;
                    m_sets[s].dirty = false;
                    if (m_sets[s].group.IsValid()) ApplyGroup(s, *m_pipe);
                }
            }

            void ApplyGroup(uint32_t set, const PipelineRec& pipe) {
                const SetState& state = m_sets[set];
                BindGroupRec* group = m_impl.BindGroup(state.group);
                BindLayoutRec* layout = group ? m_impl.BindLayout(group->layout) : nullptr;
                if (!group || !layout) return;
                if (set < pipe.sets.size() && !(pipe.sets[set] == group->layout)) {
                    if (!m_layoutWarned) {
                        m_layoutWarned = true;
                        RHI_LOG_WARN("D3D11: bind group '{}' (set {}) does not match pipeline '{}''s layout - skipped", group->name, set, pipe.name);
                    }
                    return;
                }
                // Dynamic offsets are consumed in ascending binding order (WebGPU / Vulkan).
                std::array<uint32_t, 16> dynamicBindings{};
                uint32_t dynamicCount = 0;
                for (const BindingDesc& b : layout->bindings)
                    if (b.dynamicOffset && dynamicCount < dynamicBindings.size()) dynamicBindings[dynamicCount++] = b.binding;
                std::sort(dynamicBindings.begin(), dynamicBindings.begin() + dynamicCount);
                const auto dynamicOffsetOf = [&](uint32_t binding) -> uint64_t {
                    for (uint32_t i = 0; i < dynamicCount; ++i)
                        if (dynamicBindings[i] == binding) return i < state.dynamicCount ? state.dynamic[i] : 0;
                    return 0;
                };

                for (const PlannedBinding& pb : pipe.plan.bindings) {
                    if (pb.set != set) continue;
                    for (const BindGroupEntry& e : group->entries) {
                        if (e.binding != pb.binding) continue;
                        switch (pb.type) {
                            case BindingType::UniformBuffer: BindUniform(pb, e, dynamicOffsetOf(pb.binding)); break;
                            case BindingType::StorageBuffer: BindStorageBuffer(pb, e, dynamicOffsetOf(pb.binding)); break;
                            case BindingType::SampledTexture: {
                                TextureRec* t = m_impl.Texture(e.texture);
                                if (t && t->srv) BindSrv(pb.stages, pb.slot + (std::min)(e.arrayElement, pb.count - 1), t->srv.Get());
                                break;
                            }
                            case BindingType::StorageTexture: {
                                TextureRec* t = m_impl.Texture(e.texture);
                                if (t && e.mipLevel < t->uavs.size()) BindUav(pb.slot, t->uavs[e.mipLevel].Get());
                                break;
                            }
                            case BindingType::Sampler:
                                if (!pb.staticSampler.IsValid()) {
                                    SamplerRec* s = m_impl.Sampler(e.sampler);
                                    if (s) BindSampler(pb.stages, pb.slot, s->state.Get());
                                }
                                break;
                        }
                    }
                }
            }

            void BindUav(uint32_t slot, ID3D11UnorderedAccessView* view) {
                m_ctx->CSSetUnorderedAccessViews(slot, 1, &view, nullptr);
                m_uavHigh = (std::max)(m_uavHigh, slot + 1);
            }

            void BindUniform(const PlannedBinding& pb, const BindGroupEntry& e, uint64_t dynamicOffset) {
                BufferRec* b = m_impl.Buffer(e.buffer);
                if (!b || !b->buffer) return;
                const uint64_t offset = e.offset + dynamicOffset;
                if (offset >= b->size) return;
                uint64_t size = e.size ? e.size : b->size - e.offset;
                size = (std::min)({size, b->size - offset, uint64_t(D3D11Abi::kMaxConstantBufferBytes)});
                if (m_impl.cbDirect && b->constantDirect) {
                    // Offsets / sizes ride in 16-byte constants and must be multiples of 16 constants (256 bytes).
                    const uint64_t span = (std::min)(AlignUp11(size, 256), b->allocSize - offset);
                    BindCbRange(pb.stages, pb.slot, b->buffer.Get(), static_cast<UINT>(offset / 16), static_cast<UINT>((std::min<uint64_t>)(span / 16, 4096)));
                    return;
                }
                // Legacy runtime: copy the range into a per-slot scratch constant buffer (in command order).
                ID3D11Buffer* scratch = m_impl.ScratchCb(pb.slot, static_cast<uint32_t>(size));
                if (!scratch) return;
                const D3D11_BOX box{static_cast<UINT>(offset), 0, 0, static_cast<UINT>(offset + size), 1, 1};
                m_ctx->CopySubresourceRegion(scratch, 0, 0, 0, 0, b->buffer.Get(), 0, &box);
                BindCb(pb.stages, pb.slot, scratch);
            }

            void BindStorageBuffer(const PlannedBinding& pb, const BindGroupEntry& e, uint64_t dynamicOffset) {
                BufferRec* b = m_impl.Buffer(e.buffer);
                if (!b) return;
                const uint64_t offset = e.offset + dynamicOffset;
                if (pb.cls == SlotClass::Uav) {
                    if (ID3D11UnorderedAccessView* uav = m_impl.BufferUav(*b, offset, e.size)) BindUav(pb.slot, uav);
                } else if (ID3D11ShaderResourceView* srv = m_impl.BufferSrv(*b, offset, e.size)) {
                    BindSrv(pb.stages, pb.slot, srv);
                }
            }

            bool PrepareDraw() {
                if (!m_pipe || m_pipe->compute || m_computeActive) return false;
                FlushBindings();
                if (m_vertexDirty) {
                    for (uint32_t slot = 0; slot < kMaxVertexBuffers; ++slot) {
                        BufferRec* b = m_impl.Buffer(m_vertexBuffers[slot]);
                        ID3D11Buffer* buffer = b ? b->buffer.Get() : nullptr;
                        const UINT stride = m_pipe->strides[slot], offset = static_cast<UINT>(m_vertexOffsets[slot]);
                        m_ctx->IASetVertexBuffers(slot, 1, &buffer, &stride, &offset);
                    }
                    m_vertexDirty = false;
                }
                return true;
            }

            // ---- internal fullscreen draws -----------------------------------------------------------------
            // Binds the shared fullscreen pipeline (the caller has run EnsureInternal) and sets the viewport; the
            // caller sets the targets, the source and its constants.
            void BeginFullscreen(ID3D11PixelShader* ps, ID3D11DepthStencilState* depthState, uint32_t width, uint32_t height) {
                const InternalGfx& g = m_impl.internal;
                m_ctx->IASetInputLayout(nullptr);
                m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                m_ctx->VSSetShader(g.fullscreenVs.Get(), nullptr, 0);
                m_ctx->PSSetShader(ps, nullptr, 0);
                m_ctx->RSSetState(g.raster.Get());
                m_ctx->OMSetBlendState(g.noBlend.Get(), nullptr, 0xFFFFFFFFu);
                m_ctx->OMSetDepthStencilState(depthState, 0);
                const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
                const D3D11_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
                m_ctx->RSSetViewports(1, &vp);
                m_ctx->RSSetScissorRects(1, &scissor);
                m_pipe = nullptr; // the context no longer holds the pipeline the replay thinks it does
            }

            void ResolveDepth(TextureRec& src, TextureRec& dst) {
                ID3D11DepthStencilView* dsv = m_impl.TextureDsv(dst, 0);
                if (!src.srv || !dsv || !m_impl.EnsureInternal()) return;
                UnbindShaderResources();
                const InternalGfx& g = m_impl.internal;
                BeginFullscreen(g.resolveDepthPs.Get(), g.depthAlways.Get(), dst.width, dst.height);
                m_ctx->OMSetRenderTargets(0, nullptr, dsv);
                ID3D11ShaderResourceView* srv = src.srv.Get();
                m_ctx->PSSetShaderResources(1, 1, &srv); // t1: the MSAA depth source
                m_ctx->Draw(3, 0);
                ID3D11ShaderResourceView* none = nullptr;
                m_ctx->PSSetShaderResources(1, 1, &none);
                m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            }

            void Blit(TextureRec& src, uint32_t srcMip, Rect2D srcRect, TextureRec& dst, uint32_t dstMip, Rect2D dstRect, FilterMode filter) {
                const bool depth = IsDepthFormat(src.format);
                ID3D11ShaderResourceView* srv = m_impl.TextureSrvMip(src, srcMip);
                ID3D11RenderTargetView* rtv = depth ? nullptr : m_impl.TextureRtvMip(dst, dstMip);
                ID3D11DepthStencilView* dsv = depth ? m_impl.TextureDsv(dst, 0) : nullptr;
                if (!srv || (!rtv && !dsv)) {
                    RHI_LOG_WARN("D3D11: BlitTexture '{}' -> '{}': the source needs a sampled 2D texture and the destination a render-target / depth 2D texture", src.name, dst.name);
                    return;
                }
                const uint32_t sw = (std::max)(1u, src.width >> srcMip), sh = (std::max)(1u, src.height >> srcMip);
                const uint32_t dw = (std::max)(1u, dst.width >> dstMip), dh = (std::max)(1u, dst.height >> dstMip);
                if (srcRect.width == 0 || srcRect.height == 0) srcRect = {0, 0, sw, sh};
                if (dstRect.width == 0 || dstRect.height == 0) dstRect = {0, 0, dw, dh};
                if (!m_impl.EnsureInternal()) return;
                UnbindShaderResources(); // a stale full-chain SRV of this texture would be force-unbound by the runtime (a hazard warning)
                const InternalGfx& gi = m_impl.internal;
                BeginFullscreen(depth ? gi.blitDepthPs.Get() : gi.blitPs.Get(), depth ? gi.depthAlways.Get() : gi.depthOff.Get(), dw, dh);

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(m_ctx->Map(gi.paramsCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
                const float uv[4] = {static_cast<float>(srcRect.x) / sw, static_cast<float>(srcRect.y) / sh,
                                     static_cast<float>(srcRect.width) / sw, static_cast<float>(srcRect.height) / sh};
                std::memcpy(mapped.pData, uv, sizeof(uv));
                m_ctx->Unmap(gi.paramsCb.Get(), 0);

                const D3D11_VIEWPORT vp{static_cast<float>(dstRect.x), static_cast<float>(dstRect.y), static_cast<float>(dstRect.width), static_cast<float>(dstRect.height), 0.0f, 1.0f};
                const D3D11_RECT scissor{dstRect.x, dstRect.y, dstRect.x + static_cast<LONG>(dstRect.width), dstRect.y + static_cast<LONG>(dstRect.height)};
                m_ctx->RSSetViewports(1, &vp);
                m_ctx->RSSetScissorRects(1, &scissor);
                m_ctx->OMSetRenderTargets(rtv ? 1 : 0, &rtv, dsv);
                ID3D11Buffer* cb = gi.paramsCb.Get();
                ID3D11SamplerState* sampler = (filter == FilterMode::Linear && !depth) ? gi.linearClamp.Get() : gi.pointClamp.Get();
                m_ctx->PSSetConstantBuffers(0, 1, &cb);
                m_ctx->PSSetShaderResources(0, 1, &srv);
                m_ctx->PSSetSamplers(0, 1, &sampler);
                m_ctx->Draw(3, 0);
                ID3D11ShaderResourceView* none = nullptr;
                m_ctx->PSSetShaderResources(0, 1, &none);
                m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            }

            // ---- buffer <-> texture copies (D3D11 has no direct path) ----------------------------------------
            struct CopyGeometry {
                uint32_t mipW, mipH, w, h, blockW, blockH, blocksX, rows, slices;
                uint64_t blockBytes, rowBytes, pitch, sliceBytes, exactBytes;
            };

            static bool MakeGeometry(const TextureRec& t, const TextureCopy& cp, CopyGeometry& g) {
                g.mipW = (std::max)(1u, t.width >> cp.mipLevel);
                g.mipH = (std::max)(1u, t.height >> cp.mipLevel);
                if (cp.x >= g.mipW || cp.y >= g.mipH) return false;
                g.w = cp.width ? cp.width : g.mipW - cp.x;
                g.h = cp.height ? cp.height : g.mipH - cp.y;
                g.blockW = FormatBlockWidth(t.format);
                g.blockH = FormatBlockHeight(t.format);
                g.blockBytes = FormatBytesForExtent(t.format, g.blockW, g.blockH);
                g.blocksX = (g.w + g.blockW - 1) / g.blockW;
                g.rows = (g.h + g.blockH - 1) / g.blockH;
                g.slices = (std::max)(1u, cp.depthOrLayers);
                g.rowBytes = g.blocksX * g.blockBytes;
                g.pitch = cp.bytesPerRow ? cp.bytesPerRow : g.rowBytes;
                g.sliceBytes = g.pitch * g.rows;
                g.exactBytes = (g.slices - 1) * g.sliceBytes + (g.rows - 1) * g.pitch + g.rowBytes;
                return g.pitch >= g.rowBytes;
            }

            void CopyBufferToTexture(const Cmd::CopyBufferToTexture& c) {
                BufferRec* src = m_impl.Buffer(c.src);
                TextureRec* dst = m_impl.Texture(c.dst);
                CopyGeometry g{};
                if (!src || !dst || dst->samples > 1 || IsDepthFormat(dst->format) || !MakeGeometry(*dst, c.copy, g)) return;
                if (c.copy.bufferOffset + g.exactBytes > src->size) {
                    RHI_LOG_WARN("D3D11: CopyBufferToTexture '{}': the buffer is too small for the copy", dst->name);
                    return;
                }
                // The bytes must be on the CPU to feed UpdateSubresource: a staging copy (or the staging buffer itself).
                ComPtr<ID3D11Buffer> temp;
                ID3D11Buffer* readable = src->buffer.Get();
                uint64_t base = c.copy.bufferOffset;
                if (src->memory != MemoryType::Readback) {
                    D3D11_BUFFER_DESC bd{};
                    bd.ByteWidth = static_cast<UINT>(g.exactBytes);
                    bd.Usage = D3D11_USAGE_STAGING;
                    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    if (FAILED(m_impl.device->CreateBuffer(&bd, nullptr, &temp))) return;
                    const D3D11_BOX box{static_cast<UINT>(c.copy.bufferOffset), 0, 0, static_cast<UINT>(c.copy.bufferOffset + g.exactBytes), 1, 1};
                    m_ctx->CopySubresourceRegion(temp.Get(), 0, 0, 0, 0, src->buffer.Get(), 0, &box);
                    readable = temp.Get();
                    base = 0;
                }
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(m_ctx->Map(readable, 0, D3D11_MAP_READ, 0, &mapped))) return;
                const auto* bytes = static_cast<const std::byte*>(mapped.pData) + base;
                const uint32_t right = (std::min)(c.copy.x + g.blocksX * g.blockW, g.mipW);
                const uint32_t bottom = (std::min)(c.copy.y + g.rows * g.blockH, g.mipH);
                if (dst->dimension == TextureViewDimension::D3) {
                    const D3D11_BOX box{c.copy.x, c.copy.y, c.copy.z, right, bottom, c.copy.z + g.slices};
                    m_ctx->UpdateSubresource(dst->resource.Get(), CalcSubresource11(c.copy.mipLevel, 0, dst->mipLevels), &box, bytes,
                                             static_cast<UINT>(g.pitch), static_cast<UINT>(g.sliceBytes));
                } else {
                    const bool whole = c.copy.x == 0 && c.copy.y == 0 && right == g.mipW && bottom == g.mipH;
                    const D3D11_BOX box{c.copy.x, c.copy.y, 0, right, bottom, 1};
                    for (uint32_t s = 0; s < g.slices; ++s)
                        m_ctx->UpdateSubresource(dst->resource.Get(), CalcSubresource11(c.copy.mipLevel, c.copy.z + s, dst->mipLevels), whole ? nullptr : &box,
                                                 bytes + s * g.sliceBytes, static_cast<UINT>(g.pitch), 0);
                }
                m_ctx->Unmap(readable, 0);
            }

            void CopyTextureToBuffer(const Cmd::CopyTextureToBuffer& c) {
                TextureRec* src = m_impl.Texture(c.src);
                BufferRec* dst = m_impl.Buffer(c.dst);
                CopyGeometry g{};
                if (!src || !dst || src->samples > 1 || src->dimension == TextureViewDimension::D3 || !MakeGeometry(*src, c.copy, g)) return;
                if (c.copy.bufferOffset + g.exactBytes > dst->size) {
                    RHI_LOG_WARN("D3D11: CopyTextureToBuffer '{}': the buffer is too small for the copy", src->name);
                    return;
                }
                ComPtr<ID3D11Texture2D> srcTex;
                if (FAILED(src->resource.As(&srcTex))) return;
                D3D11_TEXTURE2D_DESC sd{};
                srcTex->GetDesc(&sd);
                D3D11_TEXTURE2D_DESC td{};
                td.Width = g.mipW; td.Height = g.mipH; td.MipLevels = 1; td.ArraySize = g.slices;
                td.Format = sd.Format; td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Texture2D> staging;
                if (FAILED(m_impl.device->CreateTexture2D(&td, nullptr, &staging))) return;
                for (uint32_t s = 0; s < g.slices; ++s) // whole mip subresources: depth formats cannot be copied in part
                    m_ctx->CopySubresourceRegion(staging.Get(), s, 0, 0, 0, srcTex.Get(), CalcSubresource11(c.copy.mipLevel, c.copy.z + s, src->mipLevels), nullptr);

                std::vector<std::byte> out(g.slices * g.sliceBytes);
                for (uint32_t s = 0; s < g.slices; ++s) {
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (FAILED(m_ctx->Map(staging.Get(), s, D3D11_MAP_READ, 0, &mapped))) return;
                    for (uint32_t r = 0; r < g.rows; ++r) {
                        const auto* row = static_cast<const std::byte*>(mapped.pData) + uint64_t(c.copy.y / g.blockH + r) * mapped.RowPitch + uint64_t(c.copy.x / g.blockW) * g.blockBytes;
                        std::memcpy(out.data() + s * g.sliceBytes + r * g.pitch, row, g.rowBytes);
                    }
                    m_ctx->Unmap(staging.Get(), s);
                }
                if (dst->memory == MemoryType::Readback) {
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (FAILED(m_ctx->Map(dst->buffer.Get(), 0, D3D11_MAP_READ_WRITE, 0, &mapped))) return;
                    std::memcpy(static_cast<std::byte*>(mapped.pData) + c.copy.bufferOffset, out.data(), g.exactBytes);
                    m_ctx->Unmap(dst->buffer.Get(), 0);
                } else if (!dst->constantDirect) {
                    const D3D11_BOX box{static_cast<UINT>(c.copy.bufferOffset), 0, 0, static_cast<UINT>(c.copy.bufferOffset + g.exactBytes), 1, 1};
                    m_ctx->UpdateSubresource(dst->buffer.Get(), 0, &box, out.data(), 0, 0);
                }
            }

            D3D11Device& m_dev;
            DeviceImpl& m_impl;
            ID3D11DeviceContext* m_ctx;

            RenderPassDesc m_resolve{};
            bool m_inRenderPass = false;
            bool m_computeActive = false;
            bool m_passEvent = false;
            uint32_t m_openGroups = 0;
            PipelineRec* m_pipe = nullptr;
            uint32_t m_stencilRef = 0;
            std::array<SetState, kMaxBindGroups> m_sets{};
            std::array<BufferHandle, kMaxVertexBuffers> m_vertexBuffers{};
            std::array<uint64_t, kMaxVertexBuffers> m_vertexOffsets{};
            bool m_vertexDirty = false;
            bool m_indexBound = false;
            bool m_layoutWarned = false;
            std::array<uint32_t, 3> m_srvHigh{};   // VS / PS / CS highest bound SRV slot + 1
            uint32_t m_uavHigh = 0;
            std::array<std::byte, kMaxPushBytes> m_pushData{};
            uint32_t m_pushSize = 0;
            ShaderStage m_pushStages = ShaderStage::None;
            bool m_havePush = false;
        };
    }

    void D3D11CommandList::Replay() {
        Replayer replayer(m_dev);
        for (const Command& command : m_commands) std::visit(replayer, command);
        m_commands.clear();
    }
}
