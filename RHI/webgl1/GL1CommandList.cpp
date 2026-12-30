// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgl1/GL1CommandList.hpp"

#include <algorithm>
#include <cstring>

#include "RHI/Log.hpp"

namespace rhi::Gl1 {
    namespace {
        constexpr uint32_t kPushSourceBuffer = 0xFFFFFFFFu; // BlockState::sourceBuffer marker for the push block
    }

    void GL1CommandList::Refuse(const char* what) {
        RHI_LOG_ERROR("WebGL1 RHI: {} is not available in WebGL 1.0 (check DeviceCaps before recording it)", what);
    }

    // ---- recording ---------------------------------------------------------------------------------
    void GL1CommandList::BeginRenderPass(const RenderPassDesc& d) { m_cmds.emplace_back(CmdBegin{d}); }
    void GL1CommandList::EndRenderPass() { m_cmds.emplace_back(CmdEnd{}); }
    void GL1CommandList::SetPipeline(PipelineHandle p) { m_cmds.emplace_back(CmdPipeline{p}); }
    void GL1CommandList::SetBindGroup(uint32_t set, BindGroupHandle g, std::span<const uint32_t> dyn) {
        CmdGroup c{set, g, {}, static_cast<uint32_t>(std::min<size_t>(dyn.size(), 4))};
        for (uint32_t i = 0; i < c.dynamicCount; ++i) c.dynamicOffsets[i] = dyn[i];
        m_cmds.emplace_back(c);
    }
    void GL1CommandList::SetVertexBuffer(uint32_t slot, BufferHandle b, uint64_t o) { m_cmds.emplace_back(CmdVertex{slot, b, o}); }
    void GL1CommandList::SetIndexBuffer(BufferHandle b, IndexType t, uint64_t o) { m_cmds.emplace_back(CmdIndex{b, t, o}); }
    void GL1CommandList::SetViewport(const Viewport& v) { m_cmds.emplace_back(CmdViewport{v}); }
    void GL1CommandList::SetScissor(const Rect2D& r) { m_cmds.emplace_back(CmdScissor{r}); }
    void GL1CommandList::SetStencilReference(uint32_t r) { m_cmds.emplace_back(CmdStencilRef{r}); }
    void GL1CommandList::Draw(uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) { m_cmds.emplace_back(CmdDraw{v, i, fv, fi}); }
    void GL1CommandList::DrawIndexed(uint32_t n, uint32_t i, uint32_t fi, int32_t bv, uint32_t finst) { m_cmds.emplace_back(CmdDrawIndexed{n, i, fi, bv, finst}); }
    void GL1CommandList::CopyTextureToTexture(const TextureCopyRegion& r) { m_cmds.emplace_back(CmdCopyTexTex{r}); }
    void GL1CommandList::BlitTexture(const BlitRegion& r) { m_cmds.emplace_back(CmdBlit{r}); }
    void GL1CommandList::CopyBuffer(BufferHandle s, BufferHandle d, uint64_t n, uint64_t so, uint64_t dof) { m_cmds.emplace_back(CmdCopyBuffer{s, d, n, so, dof}); }
    void GL1CommandList::CopyBufferToTexture(BufferHandle s, TextureHandle d, const TextureCopy& c) { m_cmds.emplace_back(CmdCopyBufToTex{s, d, c}); }
    void GL1CommandList::CopyTextureToBuffer(TextureHandle s, BufferHandle d, const TextureCopy& c) { m_cmds.emplace_back(CmdCopyTexToBuf{s, d, c}); }
    void GL1CommandList::GenerateMipmaps(TextureHandle t) { m_cmds.emplace_back(CmdMipmaps{t}); }
    void GL1CommandList::SetPushConstants(ShaderStage, std::span<const std::byte> data) {
        m_cmds.emplace_back(CmdPushConstants{std::vector<std::byte>(data.begin(), data.end())});
    }
    void GL1CommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) { m_cmds.emplace_back(CmdNativeFn{std::move(fn)}); }

    // ---- replay ------------------------------------------------------------------------------------
    void GL1CommandList::Replay() {
        for (const Cmd& cmd : m_cmds) {
            std::visit([this](const auto& c) {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, CmdBegin>) DoBegin(c);
                else if constexpr (std::is_same_v<T, CmdEnd>) DoEnd();
                else if constexpr (std::is_same_v<T, CmdPipeline>) DoPipeline(c);
                else if constexpr (std::is_same_v<T, CmdGroup>) DoGroup(c);
                else if constexpr (std::is_same_v<T, CmdVertex>) { if (c.slot < kMaxVertexBuffers) { m_vertexBuffers[c.slot] = c.buffer; m_vertexOffsets[c.slot] = c.offset; } }
                else if constexpr (std::is_same_v<T, CmdIndex>) { m_indexBuffer = c.buffer; m_indexType = c.type; m_indexOffset = c.offset; }
                else if constexpr (std::is_same_v<T, CmdViewport>) {
                    if (!m_inPass) return;
                    m_dev.State().SetViewport(c.viewport.x, c.viewport.y, c.viewport.width, c.viewport.height);
                } else if constexpr (std::is_same_v<T, CmdScissor>) {
                    if (!m_inPass) return;
                    m_dev.State().SetScissor(c.rect.x, c.rect.y, static_cast<GLsizei>(c.rect.width), static_cast<GLsizei>(c.rect.height));
                } else if constexpr (std::is_same_v<T, CmdStencilRef>) m_dev.State().SetStencilReference(c.reference);
                else if constexpr (std::is_same_v<T, CmdDraw>) DoDraw(c);
                else if constexpr (std::is_same_v<T, CmdDrawIndexed>) DoDrawIndexed(c);
                else if constexpr (std::is_same_v<T, CmdCopyBuffer>) DoCopyBuffer(c);
                else if constexpr (std::is_same_v<T, CmdCopyBufToTex>) DoCopyBufToTex(c);
                else if constexpr (std::is_same_v<T, CmdCopyTexToBuf>) DoCopyTexToBuf(c);
                else if constexpr (std::is_same_v<T, CmdCopyTexTex>) DoCopyTexTex(c);
                else if constexpr (std::is_same_v<T, CmdBlit>) DoBlit(c);
                else if constexpr (std::is_same_v<T, CmdPushConstants>) {
                    m_pushData.fill(std::byte{0});
                    std::memcpy(m_pushData.data(), c.data.data(), std::min<size_t>(c.data.size(), m_pushData.size()));
                    ++m_pushVersion;
                    m_pushActive = true;
                } else if constexpr (std::is_same_v<T, CmdMipmaps>) DoMipmaps(c);
                else if constexpr (std::is_same_v<T, CmdNativeFn>) DoNative(c);
            }, cmd);
        }
        m_cmds.clear();
    }

    // ---- pass lifecycle ----------------------------------------------------------------------------
    void GL1CommandList::DoBegin(const CmdBegin& c) {
        if (m_inPass) { RHI_LOG_ERROR("WebGL1 RHI: BeginRenderPass inside a render pass"); return; }
        m_inPass = true;
        m_pipeline = {};
        m_pipeRec = nullptr;
        for (AppliedGroup& g : m_applied) g = {};
        m_vertexBuffers.fill({});
        m_vertexOffsets.fill(0);
        m_indexBuffer = {};
        m_pushActive = false;

        bool defaultFramebuffer = false;
        std::vector<TextureHandle> colors;
        for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i) {
            const GL1Device::TextureRec* t = m_dev.GetTexture(c.desc.colors[i].target);
            if (!t) { RHI_LOG_ERROR("WebGL1 RHI: colour attachment {} is not a live texture", i); m_inPass = false; return; }
            if (c.desc.colors[i].resolveTarget) RHI_LOG_ERROR("WebGL1 RHI: MSAA resolve does not exist; resolveTarget ignored");
            if (t->external && t->texture == 0) defaultFramebuffer = true;
            colors.push_back(c.desc.colors[i].target);
        }
        GLuint fbo = 0;
        if (!defaultFramebuffer) fbo = m_dev.FboFor(colors, c.desc.depth.target);
        m_dev.State().BindFramebuffer(fbo);

        const bool clearsColor = c.desc.colorCount > 0 && c.desc.colors[0].load != LoadOp::Load;
        const bool clearsDepth = c.desc.depth.target && c.desc.depth.load != LoadOp::Load;
        GLbitfield bits = 0;
        if (clearsColor) {
            RHI_GL_CALL(glClearColor, c.desc.colors[0].clear[0], c.desc.colors[0].clear[1], c.desc.colors[0].clear[2], c.desc.colors[0].clear[3]);
            bits |= GL_COLOR_BUFFER_BIT;
        }
        if (clearsDepth) {
            const GL1Device::TextureRec* depth = m_dev.GetTexture(c.desc.depth.target);
            RHI_GL_CALL(glClearDepthf, c.desc.depth.clearDepth); // ES 2.0 core
            bits |= GL_DEPTH_BUFFER_BIT;
            if (depth && HasStencil(depth->desc.format)) {
                RHI_GL_CALL(glClearStencil, static_cast<GLint>(c.desc.depth.clearStencil));
                bits |= GL_STENCIL_BUFFER_BIT;
            }
        }
        if (bits) {
            m_dev.State().PrepareForClear();
            RHI_GL_CALL(glClear, bits);
        }
        // The RHI contract: a pass starts with a full-target viewport and no scissor.
        const TextureHandle sized = c.desc.colorCount ? c.desc.colors[0].target : c.desc.depth.target;
        if (const GL1Device::TextureRec* t = m_dev.GetTexture(sized); t && t->desc.width && t->desc.height)
            m_dev.State().SetViewport(0.0f, 0.0f, static_cast<GLfloat>(t->desc.width), static_cast<GLfloat>(t->desc.height));
        m_dev.State().DisableScissor();
    }

    void GL1CommandList::DoEnd() {
        if (!m_inPass) { RHI_LOG_ERROR("WebGL1 RHI: EndRenderPass outside a render pass"); return; }
        m_inPass = false;
    }

    void GL1CommandList::DoPipeline(const CmdPipeline& c) {
        if (!m_inPass) return;
        GL1Device::PipelineRec* rec = m_dev.GetPipeline(c.pipeline);
        if (!rec) { RHI_LOG_ERROR("WebGL1 RHI: SetPipeline with a dead pipeline handle"); m_pipeRec = nullptr; return; }
        m_pipeline = c.pipeline;
        m_pipeRec = rec;
        m_dev.State().ApplyPipeline(rec->state);
    }

    void GL1CommandList::DoGroup(const CmdGroup& c) {
        if (!m_inPass || c.set >= kMaxBindGroups) return;
        AppliedGroup& g = m_applied[c.set];
        g.group = c.group;
        g.offsets = c.dynamicOffsets;
        g.count = c.dynamicCount;
    }

    // ---- binding resolution ------------------------------------------------------------------------
    void GL1CommandList::ApplyBindGroup(uint32_t set) {
        const AppliedGroup& applied = m_applied[set];
        const GL1Device::BindGroupRec* group = m_dev.GetBindGroup(applied.group);
        if (!group || !m_pipeRec) return;

        struct UnitBind { TextureHandle texture; SamplerHandle sampler; bool used = false; };
        std::array<UnitBind, 16> units{};
        int32_t lastTextureUnit = -1;
        uint32_t dynamicIndex = 0;

        for (const GL1Device::SlotEntry& slot : m_pipeRec->slots) {
            if (slot.set != set) continue;
            const GL1Device::BindGroupRec::Entry* entry = nullptr;
            for (const auto& e : group->entries) if (e.binding == slot.binding) { entry = &e; break; }
            uint32_t dynamicOffset = 0;
            if (slot.type == BindingType::UniformBuffer && slot.dynamic) dynamicOffset = dynamicIndex < applied.count ? applied.offsets[dynamicIndex++] : 0;
            if (!entry) continue;

            if (slot.type == BindingType::UniformBuffer) {
                if (slot.block < 0) continue; // the program does not declare this block
                GL1Device::BufferRec* buf = m_dev.GetBuffer(entry->buffer);
                if (!buf) continue;
                if (!buf->hasShadow) {
                    if (!m_warnedNoShadow) { RHI_LOG_ERROR("WebGL1 RHI: a uniform buffer without the Uniform usage was bound; ES 2.0 uniforms come from CPU memory"); m_warnedNoShadow = true; }
                    continue;
                }
                const uint64_t offset = entry->offset + dynamicOffset;
                if (offset >= buf->size) continue;
                uint64_t available = buf->size - offset;
                if (entry->size) available = std::min<uint64_t>(available, entry->size);
                GL1Device::BlockState& bs = m_pipeRec->blocks[static_cast<size_t>(slot.block)];
                if (bs.valid && bs.sourceBuffer == entry->buffer.value && bs.sourceOffset == offset && bs.sourceVersion == buf->version) continue;
                m_dev.UploadBlock(*m_pipeRec, bs, buf->shadow.data() + offset, available);
                bs.sourceBuffer = entry->buffer.value; bs.sourceOffset = offset; bs.sourceVersion = buf->version;
            } else if (slot.type == BindingType::SampledTexture) {
                if (slot.unit >= units.size()) continue;
                units[slot.unit] = {entry->texture, slot.staticSampler, true};
                lastTextureUnit = static_cast<int32_t>(slot.unit);
            } else if (slot.type == BindingType::Sampler && slot.pairedSampler && lastTextureUnit >= 0) {
                units[static_cast<size_t>(lastTextureUnit)].sampler = entry->sampler;
            }
        }

        for (uint32_t unit = 0; unit < units.size(); ++unit) {
            if (!units[unit].used) continue;
            GL1Device::TextureRec* tex = m_dev.GetTexture(units[unit].texture);
            if (!tex || !tex->texture) { m_dev.State().BindTexture(unit, 0, GL_TEXTURE_2D); continue; }
            m_dev.State().BindTexture(unit, tex->texture, tex->target);
            m_dev.State().SelectUnit(unit);
            m_dev.ApplySampling(*tex, m_dev.GetSampler(units[unit].sampler));
        }
    }

    bool GL1CommandList::PrepareDraw(int64_t baseVertex, uint32_t firstInstance, uint32_t vertexIdCount) {
        if (!m_inPass || !m_pipeRec) return false;
        for (uint32_t set = 0; set < kMaxBindGroups; ++set)
            if (m_applied[set].group) ApplyBindGroup(set); // dynamic offsets move per draw; unchanged blocks cost nothing

        if (m_pipeRec->pushBlock >= 0 && m_pushActive) {
            GL1Device::BlockState& bs = m_pipeRec->blocks[static_cast<size_t>(m_pipeRec->pushBlock)];
            if (!(bs.valid && bs.sourceBuffer == kPushSourceBuffer && bs.sourceVersion == m_pushVersion)) {
                m_dev.UploadBlock(*m_pipeRec, bs, m_pushData.data(), m_pushData.size());
                bs.sourceBuffer = kPushSourceBuffer; bs.sourceOffset = 0; bs.sourceVersion = m_pushVersion;
            }
        }

        GL1State& state = m_dev.State();
        for (const GL1Device::AttribPlan& a : m_pipeRec->attribs) {
            GL1Device::BufferRec* vb = a.slot < kMaxVertexBuffers ? m_dev.GetBuffer(m_vertexBuffers[a.slot]) : nullptr;
            if (!vb || !vb->buffer) return false; // an unbound vertex buffer: WebGL would reject the draw (INVALID_OPERATION)
            const int64_t shift = a.divisor ? static_cast<int64_t>(firstInstance) * a.stride : baseVertex * a.stride;
            const int64_t offset = static_cast<int64_t>(m_vertexOffsets[a.slot]) + a.offset + shift;
            if (offset < 0) { RHI_LOG_ERROR("WebGL1 RHI: a negative baseVertex reaches before the start of vertex buffer slot {}", a.slot); return false; }
            state.SetAttrib(a.location, vb->buffer, static_cast<uint64_t>(offset), a.stride, a.size, a.type, a.normalized, a.divisor,
                            m_dev.Features().instancedArrays);
        }
        uint32_t mask = m_pipeRec->usedAttribMask;
        if (m_pipeRec->usesVertexId) {
            const GLuint ids = m_dev.VertexIdBuffer(vertexIdCount);
            if (!ids) { RHI_LOG_ERROR("WebGL1 RHI: a draw without vertex buffers is too large for the gl_VertexID emulation"); return false; }
            state.SetAttrib(m_pipeRec->vertexIdLocation, ids, 0, 4, 1, GL_FLOAT, GL_FALSE, 0, false);
            mask |= 1u << m_pipeRec->vertexIdLocation;
        }
        state.DisableUnusedAttribs(mask);
        return true;
    }

    void GL1CommandList::DoDraw(const CmdDraw& c) {
        if (c.vertexCount == 0 || c.instanceCount == 0) return;
        if (c.instanceCount > 1 && !m_dev.Features().instancedArrays) { Refuse("instanced drawing (ANGLE_instanced_arrays is missing)"); return; }
        if (!PrepareDraw(0, c.firstInstance, c.firstVertex + c.vertexCount)) return;
        const GLenum mode = m_pipeRec->state.topology;
        if (c.instanceCount > 1 || c.firstInstance > 0)
            RHI_GL_CALL(glDrawArraysInstanced, mode, static_cast<GLint>(c.firstVertex), static_cast<GLsizei>(c.vertexCount), static_cast<GLsizei>(c.instanceCount));
        else
            RHI_GL_CALL(glDrawArrays, mode, static_cast<GLint>(c.firstVertex), static_cast<GLsizei>(c.vertexCount));
    }

    void GL1CommandList::DoDrawIndexed(const CmdDrawIndexed& c) {
        if (c.indexCount == 0 || c.instanceCount == 0) return;
        if (c.instanceCount > 1 && !m_dev.Features().instancedArrays) { Refuse("instanced drawing (ANGLE_instanced_arrays is missing)"); return; }
        GL1Device::BufferRec* ib = m_dev.GetBuffer(m_indexBuffer);
        if (!ib) return;
        GLenum glType = GL_UNSIGNED_SHORT;
        const GLuint glBuffer = m_dev.ResolveIndexBuffer(*ib, m_indexType, glType);
        if (!glBuffer) return;
        if (!PrepareDraw(c.baseVertex, c.firstInstance, 0)) return;
        m_dev.State().BindElementBuffer(glBuffer);
        const bool narrowed = m_indexType == IndexType::UInt32 && glType == GL_UNSIGNED_SHORT;
        const uint64_t indexBytes = narrowed ? 2u : IndexBytes(m_indexType);
        const uint64_t base = narrowed ? m_indexOffset / 2 : m_indexOffset; // the derived buffer holds half-size indices
        const uint64_t byteOffset = base + static_cast<uint64_t>(c.firstIndex) * indexBytes;
        const GLvoid* ptr = reinterpret_cast<const GLvoid*>(static_cast<uintptr_t>(byteOffset));
        const GLenum mode = m_pipeRec->state.topology;
        if (c.instanceCount > 1 || c.firstInstance > 0)
            RHI_GL_CALL(glDrawElementsInstanced, mode, static_cast<GLsizei>(c.indexCount), glType, ptr, static_cast<GLsizei>(c.instanceCount));
        else
            RHI_GL_CALL(glDrawElements, mode, static_cast<GLsizei>(c.indexCount), glType, ptr);
    }

    // ---- copies ------------------------------------------------------------------------------------
    void GL1CommandList::DoCopyBuffer(const CmdCopyBuffer& c) {
        GL1Device::BufferRec* src = m_dev.GetBuffer(c.src);
        GL1Device::BufferRec* dst = m_dev.GetBuffer(c.dst);
        if (!src || !dst) return;
        if (!src->hasShadow) { RHI_LOG_ERROR("WebGL1 RHI: CopyBuffer needs a CopySrc buffer: ES 2.0 cannot read a GPU buffer back"); return; }
        if (c.srcOffset + c.size > src->size || c.dstOffset + c.size > dst->size) return;
        if (dst->hasShadow) std::memmove(dst->shadow.data() + c.dstOffset, src->shadow.data() + c.srcOffset, static_cast<size_t>(c.size));
        ++dst->version;
        if (dst->buffer) {
            if (dst->target == GL_ELEMENT_ARRAY_BUFFER) m_dev.State().BindElementBuffer(dst->buffer); else m_dev.State().BindArrayBuffer(dst->buffer);
            RHI_GL_CALL(glBufferSubData, dst->target, static_cast<GLintptr>(c.dstOffset), static_cast<GLsizeiptr>(c.size), src->shadow.data() + c.srcOffset);
        }
    }

    void GL1CommandList::DoCopyBufToTex(const CmdCopyBufToTex& c) {
        GL1Device::BufferRec* src = m_dev.GetBuffer(c.src);
        GL1Device::TextureRec* dst = m_dev.GetTexture(c.dst);
        if (!src || !dst || !dst->texture) return;
        if (!src->hasShadow) { RHI_LOG_ERROR("WebGL1 RHI: CopyBufferToTexture needs a CopySrc buffer"); return; }
        if (dst->format.compressed) { RHI_LOG_ERROR("WebGL1 RHI: partial uploads into compressed textures are not supported"); return; }
        const TextureCopy& t = c.copy;
        if (t.mipLevel >= dst->levels) return;
        const uint32_t levelW = std::max(1u, dst->desc.width >> t.mipLevel), levelH = std::max(1u, dst->desc.height >> t.mipLevel);
        const uint32_t w = t.width ? t.width : levelW, h = t.height ? t.height : levelH;
        const uint32_t bpp = FormatBytes(dst->desc.format);
        const uint64_t rowBytes = static_cast<uint64_t>(w) * bpp;
        const uint64_t pitch = t.bytesPerRow ? t.bytesPerRow : rowBytes;
        if (t.bufferOffset + pitch * (h - 1) + rowBytes > src->size) return;
        const std::byte* base = src->shadow.data() + t.bufferOffset;
        std::vector<std::byte> packed;
        const void* data = base;
        if (pitch != rowBytes) { // no UNPACK_ROW_LENGTH in WebGL 1.0: repack tightly on the CPU
            packed.resize(static_cast<size_t>(rowBytes * h));
            for (uint32_t row = 0; row < h; ++row) std::memcpy(packed.data() + row * rowBytes, base + row * pitch, static_cast<size_t>(rowBytes));
            data = packed.data();
        }
        m_dev.UploadLevel(*dst, t.mipLevel, t.z, t.x, t.y, w, h, data, static_cast<size_t>(rowBytes * h), true);
    }

    GLuint GL1CommandList::BindReadFramebuffer(TextureHandle texture) {
        const GL1Device::TextureRec* t = m_dev.GetTexture(texture);
        if (!t) return ~0u;
        const GLuint fbo = (t->external && t->texture == 0) ? 0u : m_dev.FboFor({texture}, {});
        m_dev.State().BindFramebuffer(fbo);
        return fbo;
    }

    void GL1CommandList::DoCopyTexToBuf(const CmdCopyTexToBuf& c) {
        GL1Device::TextureRec* src = m_dev.GetTexture(c.src);
        GL1Device::BufferRec* dst = m_dev.GetBuffer(c.dst);
        if (!src || !dst || !dst->hasShadow) { RHI_LOG_ERROR("WebGL1 RHI: CopyTextureToBuffer needs a texture and a Readback buffer"); return; }
        const TextureCopy& t = c.copy;
        const Format f = src->desc.format;
        const bool rgba8 = f == Format::RGBA8Unorm || f == Format::RGBA8Srgb || f == Format::BGRA8Unorm || f == Format::BGRA8Srgb;
        const bool rgba32f = f == Format::RGBA32Float && m_dev.Features().colorBufferFloat;
        if (!(rgba8 || rgba32f) || t.mipLevel != 0 || src->desc.dimension != TextureViewDimension::D2) {
            RHI_LOG_ERROR("WebGL1 RHI: CopyTextureToBuffer reads RGBA8 / RGBA32F level-0 2D textures only (gl.readPixels)");
            return;
        }
        const uint32_t w = t.width ? t.width : src->desc.width, h = t.height ? t.height : src->desc.height;
        const uint32_t bpp = FormatBytes(f);
        const uint64_t rowBytes = static_cast<uint64_t>(w) * bpp;
        const uint64_t pitch = t.bytesPerRow ? t.bytesPerRow : rowBytes;
        if (t.bufferOffset + pitch * (h - 1) + rowBytes > dst->size) return;
        if (BindReadFramebuffer(c.src) == ~0u) return;
        RHI_GL_CALL(glPixelStorei, GL_PACK_ALIGNMENT, 1);
        std::vector<std::byte> tight(static_cast<size_t>(rowBytes * h));
        RHI_GL_CALL(glReadPixels, static_cast<GLint>(t.x), static_cast<GLint>(t.y), static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                      GL_RGBA, rgba32f ? static_cast<GLenum>(GL_FLOAT) : static_cast<GLenum>(GL_UNSIGNED_BYTE), tight.data());
        for (uint32_t row = 0; row < h; ++row)
            std::memcpy(dst->shadow.data() + t.bufferOffset + row * pitch, tight.data() + row * rowBytes, static_cast<size_t>(rowBytes));
        ++dst->version;
    }

    void GL1CommandList::DoCopyTexTex(const CmdCopyTexTex& c) {
        GL1Device::TextureRec* src = m_dev.GetTexture(c.region.src);
        GL1Device::TextureRec* dst = m_dev.GetTexture(c.region.dst);
        if (!src || !dst || !dst->texture) return;
        if (src->desc.format != dst->desc.format || IsDepthFormat(src->desc.format) || src->format.compressed) {
            RHI_LOG_ERROR("WebGL1 RHI: CopyTextureToTexture copies same-format colour textures only (glCopyTexSubImage2D)");
            return;
        }
        if (c.region.srcMip != 0 || c.region.dstMip >= dst->levels) { RHI_LOG_ERROR("WebGL1 RHI: CopyTextureToTexture reads mip 0 of the source only"); return; }
        const uint32_t w = c.region.width ? c.region.width : src->desc.width, h = c.region.height ? c.region.height : src->desc.height;
        if (BindReadFramebuffer(c.region.src) == ~0u) return;
        m_dev.State().BindTexture(0, dst->texture, dst->target);
        RHI_GL_CALL(glCopyTexSubImage2D, dst->target == GL_TEXTURE_CUBE_MAP ? static_cast<GLenum>(GL_TEXTURE_CUBE_MAP_POSITIVE_X) : static_cast<GLenum>(GL_TEXTURE_2D),
                      static_cast<GLint>(c.region.dstMip), static_cast<GLint>(c.region.dstX), static_cast<GLint>(c.region.dstY),
                      static_cast<GLint>(c.region.srcX), static_cast<GLint>(c.region.srcY), static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    }

    void GL1CommandList::DoBlit(const CmdBlit& c) {
        GL1Device::TextureRec* src = m_dev.GetTexture(c.region.src);
        GL1Device::TextureRec* dst = m_dev.GetTexture(c.region.dst);
        if (!src || !dst || !src->texture) return;
        if (IsDepthFormat(src->desc.format) || IsDepthFormat(dst->desc.format) || src->format.compressed || dst->format.compressed ||
            c.region.srcMip != 0 || c.region.dstMip != 0) {
            RHI_LOG_ERROR("WebGL1 RHI: BlitTexture blits level-0 colour textures only (there is no glBlitFramebuffer; it is a draw)");
            return;
        }
        GLint uvLoc = -1;
        const GLuint program = m_dev.BlitProgram(uvLoc);
        if (!program) return;

        const bool dstDefault = dst->external && dst->texture == 0;
        m_dev.State().BindFramebuffer(dstDefault ? 0u : m_dev.FboFor({c.region.dst}, {}));
        const Rect2D sr = c.region.srcRect.width ? c.region.srcRect : Rect2D{0, 0, src->desc.width, src->desc.height};
        const Rect2D dr = c.region.dstRect.width ? c.region.dstRect : Rect2D{0, 0, dst->desc.width, dst->desc.height};
        // Rect rows follow the OpenGL backend's convention exactly (top-origin rect -> GL row = H - (y + h)).
        const float sy0 = static_cast<float>(static_cast<int32_t>(src->desc.height) - (sr.y + static_cast<int32_t>(sr.height)));
        const int32_t dy0 = static_cast<int32_t>(dst->desc.height) - (dr.y + static_cast<int32_t>(dr.height));

        GL1State::Pipeline blit;
        blit.program = program;
        blit.depthWrite = false;
        m_dev.State().ApplyPipeline(blit);
        m_dev.State().DisableScissor();
        m_dev.State().SetViewport(static_cast<float>(dr.x), static_cast<float>(dy0), static_cast<float>(dr.width), static_cast<float>(dr.height));

        GL1Device::SamplerRec sampler;
        sampler.minFilter = sampler.magFilter = c.region.filter;
        sampler.mipFilter = FilterMode::Nearest;
        sampler.addressU = sampler.addressV = AddressMode::ClampToEdge;
        m_dev.State().BindTexture(0, src->texture, src->target);
        m_dev.State().SelectUnit(0);
        m_dev.ApplySampling(*src, &sampler);
        const float uv[4] = {static_cast<float>(sr.width) / static_cast<float>(src->desc.width), static_cast<float>(sr.height) / static_cast<float>(src->desc.height),
                             static_cast<float>(sr.x) / static_cast<float>(src->desc.width), sy0 / static_cast<float>(src->desc.height)};
        RHI_GL_CALL(glUniform4fv, uvLoc, 1, uv);
        m_dev.State().SetAttrib(0, m_dev.BlitTriangleBuffer(), 0, 8, 2, GL_FLOAT, GL_FALSE, 0, m_dev.Features().instancedArrays);
        m_dev.State().DisableUnusedAttribs(1u);
        RHI_GL_CALL(glDrawArrays, GL_TRIANGLES, 0, 3);
        m_pipeRec = nullptr; // the cache holds the blit state now: the next SetPipeline re-applies its own
    }

    void GL1CommandList::DoMipmaps(const CmdMipmaps& c) {
        GL1Device::TextureRec* t = m_dev.GetTexture(c.texture);
        if (!t || !t->texture) return;
        if (t->levels <= 1 || t->format.compressed) return; // NPOT / single-level textures have nothing to generate (WebGL 1.0 forbids it on NPOT)
        m_dev.State().BindTexture(0, t->texture, t->target);
        RHI_GL_CALL(glGenerateMipmap, t->target);
    }

    void GL1CommandList::DoNative(const CmdNativeFn& c) {
        if (!c.fn) return;
        NativeCommandContext ctx;
        ctx.api = GraphicsAPI::WebGL1;
        ctx.inRenderPass = m_inPass;
        c.fn(ctx);
        m_dev.State().OnRecordNative();
    }
}
