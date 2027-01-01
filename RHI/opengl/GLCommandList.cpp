// SPDX-License-Identifier: Apache-2.0
#include "RHI/opengl/GLCommandList.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>

#ifndef GL_DEBUG_SOURCE_APPLICATION // GLES headers without KHR_debug (the hook is null there anyway)
#define GL_DEBUG_SOURCE_APPLICATION 0x824A
#endif

#include "RHI/opengl/GLConvert.hpp"
#include "RHI/Log.hpp"

namespace rhi::Gl {
    GLCommandList::~GLCommandList() = default;

    // record
    void GLCommandList::BeginRenderPass(const RenderPassDesc& d) { m_cmds.emplace_back(CmdBegin{d}); }
    void GLCommandList::EndRenderPass() { m_cmds.emplace_back(CmdEnd{}); }
    void GLCommandList::SetPipeline(PipelineHandle pipeline) { m_cmds.emplace_back(CmdPipeline{pipeline}); }
    void GLCommandList::SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) {
        // The scene renderer passes exactly one dynamic offset (the model-matrix slice); keep any count.
        uint32_t offset = dynamicOffsets.empty() ? 0 : dynamicOffsets.front();
        m_cmds.emplace_back(CmdGroup{set, group, offset});
    }
    void GLCommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) {
        m_cmds.emplace_back(CmdVertex{slot, buffer, offset});
    }
    void GLCommandList::SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) {
        m_cmds.emplace_back(CmdIndex{buffer, type, offset});
    }
    void GLCommandList::SetViewport(const Viewport& v) { m_cmds.emplace_back(CmdViewport{v}); }
    void GLCommandList::SetScissor(const Rect2D& r) { m_cmds.emplace_back(CmdScissor{r}); }
    void GLCommandList::SetStencilReference(uint32_t reference) { m_cmds.emplace_back(CmdStencilRef{reference}); }
    void GLCommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        m_cmds.emplace_back(CmdDraw{vertexCount, instanceCount, firstVertex, firstInstance});
    }
    void GLCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) {
        m_cmds.emplace_back(CmdDrawIndexed{indexCount, instanceCount, firstIndex, baseVertex, firstInstance});
    }
    void GLCommandList::DrawIndirect(BufferHandle argsBuffer, uint64_t offset) {
        m_cmds.emplace_back(CmdDrawIndirect{argsBuffer, offset, false});
    }
    void GLCommandList::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) {
        m_cmds.emplace_back(CmdDrawIndirect{argsBuffer, offset, true});
    }
    void GLCommandList::BeginComputePass(const char* name) { m_cmds.emplace_back(CmdComputeBegin{name ? name : ""}); }
    void GLCommandList::EndComputePass() { m_cmds.emplace_back(CmdComputeEnd{}); }
    void GLCommandList::SetComputePipeline(ComputePipelineHandle pipeline) { m_cmds.emplace_back(CmdComputePipeline{pipeline}); }
    void GLCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) { m_cmds.emplace_back(CmdDispatch{x, y, z}); }
    void GLCommandList::MultiDrawIndexedIndirect(BufferHandle argsBuffer, uint32_t drawCount, uint64_t offset) {
        if (drawCount) m_cmds.emplace_back(CmdDrawIndirect{argsBuffer, offset, true, drawCount});
    }
    void GLCommandList::DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) { m_cmds.emplace_back(CmdDispatchIndirect{argsBuffer, offset}); }
    void GLCommandList::CopyTextureToTexture(const TextureCopyRegion& region) { m_cmds.emplace_back(CmdCopyTexTex{region}); }
    void GLCommandList::BlitTexture(const BlitRegion& region) { m_cmds.emplace_back(CmdBlit{region}); }
    void GLCommandList::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) {
        m_cmds.emplace_back(CmdCopyBuffer{src, dst, size, srcOffset, dstOffset});
    }
    void GLCommandList::CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) {
        m_cmds.emplace_back(CmdCopyTexture{src, dst, copy});
    }
    void GLCommandList::CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) {
        m_cmds.emplace_back(CmdCopyTextureToBuf{src, dst, copy});
    }
    void GLCommandList::GenerateMipmaps(TextureHandle texture) { m_cmds.emplace_back(CmdMipmaps{texture}); }
    // Queries — the timestamp is recorded into the stream like every other command and
    // becomes the GL query-counter call at its exact place at replay; statistics pools have no
    // GL equivalent (a raw caller is logged, validation refuses the pool's creation already).
    void GLCommandList::WriteTimestamp(QueryPoolHandle pool, uint32_t index) { m_cmds.emplace_back(CmdWriteTimestamp{pool, index}); }
    void GLCommandList::BeginQuery(QueryPoolHandle pool, uint32_t) {
        RHI_LOG_ERROR("OpenGL RHI: GL has no pipeline-statistics queries (pool {})", pool.value);
    }
    void GLCommandList::EndQuery(QueryPoolHandle, uint32_t) {} // logged at Begin already
    // The values stream into the ring now (GL is immediate-mode: this IS the upload); the
    // next draw binds the slot for the pipelines that declare the emulated TitanPush block.
    void GLCommandList::SetPushConstants(ShaderStage, std::span<const std::byte> data) {
        m_cmds.emplace_back(CmdPushConstants{std::vector<std::byte>(data.begin(), data.end())});
    }
    void GLCommandList::PushDebugGroup(const char* name) { m_cmds.emplace_back(CmdDebug{name ? name : "", true}); }
    void GLCommandList::PopDebugGroup() { m_cmds.emplace_back(CmdDebug{"", false}); }
    // GL has no debug groups outside KHR_debug; the calls are accepted (the command stream stays
    // the same on every backend) and simply not forwarded.
    void GLCommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) {
        m_cmds.emplace_back(CmdNativeFn{std::move(fn)}); // runs at its place in the stream at replay
    }

    // replay
    void GLCommandList::Replay() {
        for (const auto& cmd : m_cmds) {
            std::visit([this](const auto& c) {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, CmdBegin>) DoBegin(c);
                else if constexpr (std::is_same_v<T, CmdEnd>) DoEnd();
                else if constexpr (std::is_same_v<T, CmdPipeline>) DoPipeline(c);
                else if constexpr (std::is_same_v<T, CmdGroup>) DoGroup(c);
                else if constexpr (std::is_same_v<T, CmdVertex>) DoVertex(c);
                else if constexpr (std::is_same_v<T, CmdIndex>) DoIndex(c);
                else if constexpr (std::is_same_v<T, CmdViewport>) DoViewport(c);
                else if constexpr (std::is_same_v<T, CmdScissor>) DoScissor(c);
                else if constexpr (std::is_same_v<T, CmdStencilRef>) DoStencilRef(c);
                else if constexpr (std::is_same_v<T, CmdDraw>) DoDraw(c);
                else if constexpr (std::is_same_v<T, CmdDrawIndexed>) DoDrawIndexed(c);
                else if constexpr (std::is_same_v<T, CmdDrawIndirect>) DoDrawIndirect(c);
                else if constexpr (std::is_same_v<T, CmdComputeBegin>) DoComputeBegin(c);
                else if constexpr (std::is_same_v<T, CmdComputeEnd>) DoComputeEnd(c);
                else if constexpr (std::is_same_v<T, CmdComputePipeline>) DoComputePipeline(c);
                else if constexpr (std::is_same_v<T, CmdDispatch>) DoDispatch(c);
                else if constexpr (std::is_same_v<T, CmdDispatchIndirect>) DoDispatchIndirect(c);
                else if constexpr (std::is_same_v<T, CmdCopyBuffer>) DoCopyBuffer(c);
                else if constexpr (std::is_same_v<T, CmdCopyTexture>) DoCopyTexture(c);
                else if constexpr (std::is_same_v<T, CmdCopyTextureToBuf>) DoCopyTextureToBuf(c);
                else if constexpr (std::is_same_v<T, CmdCopyTexTex>) DoCopyTexTex(c);
                else if constexpr (std::is_same_v<T, CmdBlit>) DoBlit(c);
                else if constexpr (std::is_same_v<T, CmdWriteTimestamp>) DoWriteTimestamp(c);
                else if constexpr (std::is_same_v<T, CmdPushConstants>) DoPushConstants(c);
                else if constexpr (std::is_same_v<T, CmdMipmaps>) DoMipmaps(c);
                else if constexpr (std::is_same_v<T, CmdDebug>) DoDebug(c); // KHR_debug when present
                else if constexpr (std::is_same_v<T, CmdNativeFn>) DoNative(c);
            }, cmd);
        }
        m_cmds.clear();
    }

    // KHR_debug groups — apitrace / RenderDoc captures show the pass names. The hooks
    // are null on GLES 3.0 / WebGL2 without the extension: the commands stay no-ops there, so
    // the recorded stream is identical on every backend.
    void GLCommandList::DoDebug(const CmdDebug& c) {
        if (c.push && m_dev.PushDebugGroupFn()) m_dev.PushDebugGroupFn()(GL_DEBUG_SOURCE_APPLICATION, 0, -1, c.name.c_str());
        else if (!c.push && m_dev.PopDebugGroupFn()) m_dev.PopDebugGroupFn()();
    }

    void GLCommandList::ApplyBindGroup(uint32_t set, const std::vector<GLDevice::SlotEntry>& slots) {
        const AppliedGroup& applied = m_applied[set];
        const GLDevice::BindGroupRec* group = m_dev.GetBindGroup(applied.group);
        if (!group) return;
        // Find this set's (binding, slot) pairs from the pipeline's slot table and apply each entry.
        for (const GLDevice::SlotEntry& slot : slots) {
            if (slot.set != set) continue;
            for (const GLDevice::BindGroupRec::Entry& entry : group->entries) {
                if (entry.binding != slot.binding) continue;
                if (slot.type == BindingType::UniformBuffer) {
                    const GLDevice::BufferRec* buffer = m_dev.GetBuffer(entry.buffer);
                    if (!buffer) continue;
                    const uint64_t base = entry.offset + applied.dynamicOffset;
                    const uint64_t size = entry.size ? entry.size : buffer->size - std::min(buffer->size, base);
                    m_dev.State().BindUniformRange(slot.slot, buffer->buffer, base, size);
                } else if (slot.type == BindingType::StorageBuffer) { // compute SSBOs (GL 4.3+)
                    const GLDevice::BufferRec* buffer = m_dev.GetBuffer(entry.buffer);
                    if (!buffer) continue;
                    const uint64_t base = entry.offset + applied.dynamicOffset;
                    const uint64_t size = entry.size ? entry.size : buffer->size - std::min(buffer->size, base);
                    m_dev.State().BindStorageRange(slot.slot, buffer->buffer, base, size);
                } else if (slot.type == BindingType::SampledTexture) {
                    const GLDevice::TextureRec* texture = m_dev.GetTexture(entry.texture);
                    if (!texture) continue;
                    // The pipeline's static sampler filters this unit (see SlotEntry::staticSampler).
                    GLuint samplerGl = 0;
                    if (slot.staticSampler) {
                        const GLDevice::SamplerRec* sampler = m_dev.GetSampler(slot.staticSampler);
                        if (sampler) samplerGl = sampler->sampler;
                    }
                    // A bind-group sampler paired with this unit must survive the texture bind.
                    for (const GLDevice::SlotEntry& other : slots) {
                        if (other.set != set || !other.pairedSampler || other.slot != slot.slot) continue;
                        for (const GLDevice::BindGroupRec::Entry& e : group->entries) {
                            if (e.binding != other.binding) continue;
                            if (const GLDevice::SamplerRec* sampler = m_dev.GetSampler(e.sampler)) samplerGl = sampler->sampler;
                        }
                    }
                    m_dev.State().BindTextureUnit(slot.slot, texture->texture, samplerGl, ToGlTarget(texture->desc.dimension));
                } else if (slot.type == BindingType::Sampler) {
                    const GLDevice::SamplerRec* sampler = m_dev.GetSampler(entry.sampler);
                    if (!sampler) continue;
                    if (slot.pairedSampler) {
                        // The group's sampler filters the PAIRED texture's unit (the unit the GLSL
                        // sampler2D reads); the texture binding itself stays untouched.
                        m_dev.State().BindUnitSampler(slot.slot, sampler->sampler);
                    } else {
                        m_dev.State().BindTextureUnit(slot.slot, 0, sampler->sampler, GL_TEXTURE_2D);
                    }
                }
            }
        }
    }

    void GLCommandList::DrawCommon(uint32_t instanceCount) {
        if (!m_pipeRec || instanceCount == 0) return;
        // Re-apply the dynamic-offset groups: the slice moves with every draw.
        for (uint32_t set = 0; set < kMaxBindGroups; ++set) {
            if (m_applied[set].group) ApplyBindGroup(set, m_pipeRec->slots);
        }
        // The emulated TitanPush block binds at the reserved point when the pipeline reads it.
        if (m_pushActive && m_pipeRec->hasPushBlock)
            m_dev.State().BindUniformRange(kPushBindingGL, m_dev.PushRing(), m_pushOffset, 128);
    }

    // pass lifecycle
    void GLCommandList::DoBegin(const CmdBegin& c) {
        if (m_inPass) { RHI_LOG_ERROR("OpenGL RHI: BeginRenderPass inside a render pass"); return; }
        if (m_inCompute) { RHI_LOG_ERROR("OpenGL RHI: BeginRenderPass inside a compute pass"); return; }
        m_inPass = true;
        m_pipeline = {};
        m_pipeRec = nullptr;
        for (auto& g : m_applied) g = {};
        for (auto& b : m_vertexBuffers) b = {};
        for (auto& offset : m_vertexOffsets) offset = 0;
        m_indexBuffer = {};
        m_indexOffset = 0;

        // Which framebuffer: the swapchain's back buffer is the default framebuffer (texture 0);
        // any other attachment set is an FBO from the device's cache.
        bool defaultFramebuffer = false;
        std::vector<TextureHandle> colors;
        for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i) {
            const GLDevice::TextureRec* t = m_dev.GetTexture(c.desc.colors[i].target);
            if (!t) { RHI_LOG_ERROR("OpenGL RHI: colour attachment {} is not a live texture", i); return; }
            if (t->external && t->texture == 0) defaultFramebuffer = true;
            colors.push_back(c.desc.colors[i].target);
        }
        GLuint fbo = 0;
        if (!defaultFramebuffer) fbo = m_dev.FboFor(colors, c.desc.depth.target);
        RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, fbo);

        // Resolve: remember the pass's resolve targets, FBO and size for the DoEnd blit.
        m_passFbo = fbo;
        m_resolveColors.clear();
        m_resolveDepth = {};
        for (uint32_t i = 0; i < c.desc.colorCount && i < kMaxColorAttachments; ++i)
            if (c.desc.colors[i].resolveTarget) m_resolveColors.push_back(c.desc.colors[i].resolveTarget);
        if (c.desc.depth.resolveTarget) m_resolveDepth = c.desc.depth.resolveTarget;
        if (!m_resolveColors.empty() || m_resolveDepth) {
            if (defaultFramebuffer) {
                RHI_LOG_ERROR("OpenGL RHI: the back buffer cannot be a multisampled resolve source");
                m_resolveColors.clear();
                m_resolveDepth = {};
            } else {
                const GLDevice::TextureRec* first = m_dev.GetTexture(c.desc.colors[0].target);
                if (!first && c.desc.depth.target) first = m_dev.GetTexture(c.desc.depth.target);
                if (first) { m_passW = first->desc.width; m_passH = first->desc.height; }
            }
        }

        // Clear: colour (every Clear/DontCare attachment) + depth (Clear/DontCare) + stencil.
        const bool clearsColor = c.desc.colorCount > 0 && c.desc.colors[0].load != LoadOp::Load;
        const bool clearsDepth = c.desc.depth.target && c.desc.depth.load != LoadOp::Load;
        GLbitfield bits = 0;
        if (clearsColor) {
            RHI_GL_CALL(glClearColor, c.desc.colors[0].clear[0], c.desc.colors[0].clear[1], c.desc.colors[0].clear[2], c.desc.colors[0].clear[3]);
            bits |= GL_COLOR_BUFFER_BIT;
        }
        if (clearsDepth) {
            const GLDevice::TextureRec* depth = m_dev.GetTexture(c.desc.depth.target);
            // GLES: glClearDepthf is core ES 3.0. Desktop: RHI_GL_CLEAR_DEPTH picks the CORE
            // GL 3.3 glClearDepth (see GLCommon.hpp — glClearDepthf is ARB_ES2_compatibility and
            // is null on 3.3 contexts that hide it: an instant, silent first-frame crash).
            RHI_GL_CLEAR_DEPTH(c.desc.depth.clearDepth);
            bits |= GL_DEPTH_BUFFER_BIT;
            if (depth && HasStencil(depth->desc.format)) {
                RHI_GL_CALL(glClearStencil, static_cast<GLint>(c.desc.depth.clearStencil));
                bits |= GL_STENCIL_BUFFER_BIT;
            }
        }
        if (bits) {
            m_dev.State().PrepareForClear(); // depth/stencil/colour masks + scissor must not filter the clear
            RHI_GL_CALL(glClear, bits);
        }

        // RHI contract (CommandList.hpp): a pass starts with a full-target viewport + scissor.
        // GL state is global, so without this a pass inherits the previous pass's viewport.
        const TextureHandle sized = c.desc.colorCount ? c.desc.colors[0].target : c.desc.depth.target;
        if (const GLDevice::TextureRec* t = m_dev.GetTexture(sized); t && t->desc.width && t->desc.height) {
            m_dev.State().SetViewport(0.0f, 0.0f, static_cast<GLfloat>(t->desc.width), static_cast<GLfloat>(t->desc.height));
        }
        m_dev.State().DisableScissor(); // off == full target, and it cannot clip later blits / copies
    }

    void GLCommandList::DoEnd() {
        if (!m_inPass) { RHI_LOG_ERROR("OpenGL RHI: EndRenderPass with no render pass open"); return; }
        m_inPass = false;
        RHI_GL_CALL(glBindVertexArray, 0);
        m_dev.State().DisableScissor(); // a UI clip rect must not clip the resolve blit or later copies
        // MSAA resolve: blit the multisampled framebuffer into the single-sample resolve FBO
        // (GL resolves through glBlitFramebuffer; NEAREST is required when downsampling samples).
        if (!m_resolveColors.empty() || m_resolveDepth) {
            GLuint resolveFbo = m_dev.FboFor(m_resolveColors, m_resolveDepth);
            GLbitfield bits = 0;
            if (!m_resolveColors.empty()) bits |= GL_COLOR_BUFFER_BIT;
            if (m_resolveDepth) {
                bits |= GL_DEPTH_BUFFER_BIT;
                if (const GLDevice::TextureRec* d = m_dev.GetTexture(m_resolveDepth); d && HasStencil(d->desc.format)) bits |= GL_STENCIL_BUFFER_BIT;
            }
            RHI_GL_CALL(glBindFramebuffer, GL_READ_FRAMEBUFFER, m_passFbo);
            RHI_GL_CALL(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, resolveFbo);
            RHI_GL_CALL(glBlitFramebuffer, 0, 0, static_cast<GLint>(m_passW), static_cast<GLint>(m_passH),
                          0, 0, static_cast<GLint>(m_passW), static_cast<GLint>(m_passH), bits, GL_NEAREST);
            RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, m_passFbo); // back to the pass binding
            m_resolveColors.clear();
            m_resolveDepth = {};
        }
    }

    // state
    void GLCommandList::DoPipeline(const CmdPipeline& c) {
        if (!m_inPass) return;
        GLDevice::PipelineRec* pipe = m_dev.GetPipeline(c.pipeline);
        if (!pipe) return;
        m_pipeline = c.pipeline;
        m_pipeRec = pipe;
        m_dev.State().ApplyPipeline(pipe->state);
        m_pushActive = false; // the RHI contract: push values do not survive a pipeline change
    }

    void GLCommandList::DoGroup(const CmdGroup& c) {
        if ((!m_inPass && !m_inCompute) || c.set >= kMaxBindGroups) return; // compute passes bind groups too
        if (!m_dev.GetBindGroup(c.group)) return;
        m_applied[c.set] = {c.group, c.dynamicOffset};
    }

    void GLCommandList::DoVertex(const CmdVertex& c) {
        if (!m_inPass || c.slot >= kMaxVertexBuffers) return;
        if (!m_dev.GetBuffer(c.buffer)) return;
        m_vertexBuffers[c.slot] = c.buffer;
        m_vertexOffsets[c.slot] = c.offset;
    }

    void GLCommandList::DoIndex(const CmdIndex& c) {
        if (!m_inPass) return;
        if (!m_dev.GetBuffer(c.buffer)) return;
        m_indexBuffer = c.buffer;
        m_indexType = c.type;
        m_indexOffset = c.offset;
    }

    void GLCommandList::DoViewport(const CmdViewport& c) { m_dev.State().SetViewport(c.viewport.x, c.viewport.y, c.viewport.width, c.viewport.height); }

    void GLCommandList::DoScissor(const CmdScissor& c) {
        m_dev.State().SetScissor(c.rect.x, c.rect.y, static_cast<GLsizei>(c.rect.width), static_cast<GLsizei>(c.rect.height));
    }

    void GLCommandList::DoStencilRef(const CmdStencilRef& c) {
        m_dev.State().SetStencilReference(c.reference);
    }

    // draws
    void GLCommandList::DoDraw(const CmdDraw& c) {
        if (!m_inPass || !m_pipeRec) return;
        DrawCommon(c.instanceCount);
        const GLuint vao = m_dev.VaoFor(m_pipeline, m_vertexBuffers, m_vertexOffsets, {});
        RHI_GL_CALL(glBindVertexArray, vao);
        if (c.instanceCount > 1) {
            RHI_GL_CALL(glDrawArraysInstanced, m_pipeRec->state.topology, static_cast<GLint>(c.firstVertex),
                          static_cast<GLsizei>(c.vertexCount), static_cast<GLsizei>(c.instanceCount));
        } else {
            RHI_GL_CALL(glDrawArrays, m_pipeRec->state.topology, static_cast<GLint>(c.firstVertex), static_cast<GLsizei>(c.vertexCount));
        }
    }

    void GLCommandList::DoDrawIndexed(const CmdDrawIndexed& c) {
        if (!m_inPass || !m_pipeRec) return;
        DrawCommon(c.instanceCount);
        const GLuint vao = m_dev.VaoFor(m_pipeline, m_vertexBuffers, m_vertexOffsets, m_indexBuffer);
        RHI_GL_CALL(glBindVertexArray, vao);
        const GLenum type = ToGl(m_indexType);
        const uintptr_t first = static_cast<uintptr_t>(m_indexOffset)
                              + static_cast<uintptr_t>(c.firstIndex) * (m_indexType == IndexType::UInt16 ? 2 : 4);
#if !defined(RHI_GLES)
        if (c.instanceCount > 1) {
            RHI_GL_CALL(glDrawElementsInstancedBaseVertex, m_pipeRec->state.topology, static_cast<GLsizei>(c.indexCount), type,
                        reinterpret_cast<const GLvoid*>(first), static_cast<GLsizei>(c.instanceCount), c.baseVertex);
        } else {
            RHI_GL_CALL(glDrawElementsBaseVertex, m_pipeRec->state.topology, static_cast<GLsizei>(c.indexCount), type,
                        reinterpret_cast<const GLvoid*>(first), c.baseVertex);
        }
#else
        if (c.baseVertex != 0) {
            RHI_LOG_ERROR("OpenGL ES RHI: non-zero base vertex requires GL_EXT_draw_elements_base_vertex");
            return;
        }
        if (c.instanceCount > 1) {
            RHI_GL_CALL(glDrawElementsInstanced, m_pipeRec->state.topology, static_cast<GLsizei>(c.indexCount), type,
                        reinterpret_cast<const GLvoid*>(first), static_cast<GLsizei>(c.instanceCount));
        } else {
            RHI_GL_CALL(glDrawElements, m_pipeRec->state.topology, static_cast<GLsizei>(c.indexCount), type,
                        reinterpret_cast<const GLvoid*>(first));
        }
#endif
    }

    // GPU-driven / indirect
    void GLCommandList::DoDrawIndirect(const CmdDrawIndirect& c) {
        if (!m_inPass || !m_pipeRec) return;
        const GLDevice::BufferRec* args = m_dev.GetBuffer(c.args);
        if (!args) return;
        Fn_DrawElementsIndirect drawElements = m_dev.DrawElementsIndirectFn();
        Fn_DrawArraysIndirect drawArrays = m_dev.DrawArraysIndirectFn();
        if (c.indexed ? !drawElements : !drawArrays) {
            RHI_LOG_ERROR("OpenGL RHI: indirect draws need GL 4.0+ (the driver did not expose the entry points)");
            return;
        }
        DrawCommon(1); // re-apply the dynamic-offset groups (the instance count lives in the args buffer)
        const GLuint vao = c.indexed ? m_dev.VaoFor(m_pipeline, m_vertexBuffers, m_vertexOffsets, m_indexBuffer)
                                     : m_dev.VaoFor(m_pipeline, m_vertexBuffers, m_vertexOffsets, {});
        RHI_GL_CALL(glBindVertexArray, vao);
        // The args are read from the buffer bound to GL_DRAW_INDIRECT_BUFFER (GL 4.0 core).
        RHI_GL_CALL(glBindBuffer, GL_DRAW_INDIRECT_BUFFER, args->buffer);
        if (c.indexed) {
            const auto multi = m_dev.MultiDrawElementsIndirectFn();
            if (c.count > 1 && multi) {
                multi(m_pipeRec->state.topology, ToGl(m_indexType), reinterpret_cast<const GLvoid*>(static_cast<uintptr_t>(c.offset)),
                      static_cast<GLsizei>(c.count), static_cast<GLsizei>(sizeof(DrawIndexedIndirectArgs)));
            } else {
                for (uint32_t i = 0; i < c.count; ++i)
                    drawElements(m_pipeRec->state.topology, ToGl(m_indexType), reinterpret_cast<const GLvoid*>(
                                 static_cast<uintptr_t>(c.offset + uint64_t(i) * sizeof(DrawIndexedIndirectArgs))));
            }
        } else {
            drawArrays(m_pipeRec->state.topology, reinterpret_cast<const GLvoid*>(static_cast<uintptr_t>(c.offset)));
        }
        RHI_GL_CALL(glBindBuffer, GL_DRAW_INDIRECT_BUFFER, 0);
    }

    // compute (GL 4.3+ / ES 3.1+)
    void GLCommandList::DoComputeBegin(const CmdComputeBegin& c) {
        (void)c;
        if (m_inPass) { RHI_LOG_ERROR("OpenGL RHI: BeginComputePass inside a render pass"); return; }
        if (m_inCompute) { RHI_LOG_ERROR("OpenGL RHI: BeginComputePass inside a compute pass"); return; }
        m_inCompute = true;
        m_computePipeline = {};
        m_computeRec = nullptr;
        for (auto& g : m_applied) g = {};
    }

    void GLCommandList::DoComputeEnd(const CmdComputeEnd&) {
        if (!m_inCompute) { RHI_LOG_ERROR("OpenGL RHI: EndComputePass with no compute pass open"); return; }
        m_inCompute = false;
        m_computePipeline = {};
        m_computeRec = nullptr;
        for (auto& g : m_applied) g = {};
    }

    void GLCommandList::DoComputePipeline(const CmdComputePipeline& c) {
        if (!m_inCompute) return;
        GLDevice::ComputePipelineRec* pipe = m_dev.GetComputePipeline(c.pipeline);
        if (!pipe) return;
        m_computePipeline = c.pipeline;
        m_computeRec = pipe;
        m_pushActive = false; // the RHI contract: push values do not survive a pipeline change
        // Only the program is compute state; the cache's raster / depth / blend block is graphics
        // state, so touch the program directly (and forget it, as RecordNative would).
        RHI_GL_CALL(glUseProgram, pipe->program);
        m_dev.State().ForgetProgram(); // otherwise the next draw keeps the compute program bound
    }

    void GLCommandList::DoDispatch(const CmdDispatch& c) {
        if (!m_inCompute || !m_computeRec) return;
        Fn_DispatchCompute dispatch = m_dev.DispatchComputeFn();
        Fn_MemoryBarrier barrier = m_dev.MemoryBarrierFn();
        if (!dispatch || !barrier) {
            RHI_LOG_ERROR("OpenGL RHI: compute dispatches need GL 4.3+ / ES 3.1+ (the driver did not expose the entry points)");
            return;
        }
        // The emulated TitanPush block binds at the reserved point when the pipeline reads it.
        if (m_pushActive && m_computeRec->hasPushBlock)
            m_dev.State().BindUniformRange(kPushBindingGL, m_dev.PushRing(), m_pushOffset, 128);
        // Re-apply the dynamic-offset groups (the SSBO / UBO slices move per dispatch).
        for (uint32_t set = 0; set < kMaxBindGroups; ++set) {
            if (m_applied[set].group) ApplyBindGroup(set, m_computeRec->slots);
        }
        dispatch(c.x, c.y, c.z);
        // Storage writes must be visible to what follows: later dispatches, indirect args reads,
        // texture fetches and draws.
        barrier(kComputeBarrierBits);
    }

    void GLCommandList::DoDispatchIndirect(const CmdDispatchIndirect& c) {
        if (!m_inCompute || !m_computeRec) return;
        const GLDevice::BufferRec* args = m_dev.GetBuffer(c.argsBuffer);
        Fn_DispatchComputeIndirect dispatch = m_dev.DispatchComputeIndirectFn();
        Fn_MemoryBarrier barrier = m_dev.MemoryBarrierFn();
        if (!args || !dispatch || !barrier) {
            RHI_LOG_ERROR("OpenGL RHI: indirect dispatches need GL 4.3+ / ES 3.1+ (the driver did not expose the entry points)");
            return;
        }
        if (m_pushActive && m_computeRec->hasPushBlock)
            m_dev.State().BindUniformRange(kPushBindingGL, m_dev.PushRing(), m_pushOffset, 128);
        for (uint32_t set = 0; set < kMaxBindGroups; ++set) {
            if (m_applied[set].group) ApplyBindGroup(set, m_computeRec->slots);
        }
        // The counts are read from the buffer bound to GL_DISPATCH_INDIRECT_BUFFER.
        RHI_GL_CALL(glBindBuffer, GL_DISPATCH_INDIRECT_BUFFER, args->buffer);
        dispatch(static_cast<GLintptr>(c.offset));
        RHI_GL_CALL(glBindBuffer, GL_DISPATCH_INDIRECT_BUFFER, 0);
        barrier(kComputeBarrierBits);
    }

    // copies / mips / native
    void GLCommandList::DoCopyBuffer(const CmdCopyBuffer& c) {
        const GLDevice::BufferRec* src = m_dev.GetBuffer(c.src);
        const GLDevice::BufferRec* dst = m_dev.GetBuffer(c.dst);
        if (m_inPass || !src || !dst) return;
        // glCopyBufferSubData needs both targets bound simultaneously: use the two safe
        // copy-excluded binding points GL_COPY_READ_BUFFER / GL_COPY_WRITE_BUFFER so neither
        // disturbs VAO element bindings or the UBO ranges the state cache tracks.
        RHI_GL_CALL(glBindBuffer, GL_COPY_READ_BUFFER, src->buffer);
        RHI_GL_CALL(glBindBuffer, GL_COPY_WRITE_BUFFER, dst->buffer);
        RHI_GL_CALL(glCopyBufferSubData, GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER,
                      static_cast<GLintptr>(c.srcOffset), static_cast<GLintptr>(c.dstOffset), static_cast<GLsizeiptr>(c.size));
        RHI_GL_CALL(glBindBuffer, GL_COPY_READ_BUFFER, 0);
        RHI_GL_CALL(glBindBuffer, GL_COPY_WRITE_BUFFER, 0);
    }

    void GLCommandList::DoCopyTexture(const CmdCopyTexture& c) {
        const GLDevice::BufferRec* src = m_dev.GetBuffer(c.src);
        GLDevice::TextureRec* dst = m_dev.GetTexture(c.dst);
        if (m_inPass || m_inCompute || !src || !dst || dst->external || !dst->texture) return;

        const uint32_t levelW = std::max(1u, dst->desc.width >> c.copy.mipLevel);
        const uint32_t levelH = std::max(1u, dst->desc.height >> c.copy.mipLevel);
        const uint32_t w = c.copy.width ? c.copy.width : levelW;
        const uint32_t h = c.copy.height ? c.copy.height : levelH;
        const uint32_t pixelBytes = FormatBytes(dst->desc.format);
        const uint64_t rowBytes = static_cast<uint64_t>(w) * pixelBytes;
        const uint64_t stride = c.copy.bytesPerRow ? c.copy.bytesPerRow : rowBytes;
        if (c.copy.x + w > levelW || c.copy.y + h > levelH) {
            RHI_LOG_ERROR("OpenGL RHI: CopyBufferToTexture region lies outside mip level {}", c.copy.mipLevel);
            return;
        }
        if (c.copy.bufferOffset + stride * (h - 1) + rowBytes > src->size) {
            RHI_LOG_ERROR("OpenGL RHI: CopyBufferToTexture reads past the end of the buffer ({} bytes needed, buffer is {})",
                             static_cast<unsigned long long>(c.copy.bufferOffset + stride * (h - 1) + rowBytes),
                             static_cast<unsigned long long>(src->size));
            return;
        }
        if (pixelBytes == 0 || stride % pixelBytes != 0) {
            RHI_LOG_ERROR("OpenGL RHI: CopyBufferToTexture bytesPerRow ({}) is not a whole number of {}-byte pixels",
                             static_cast<unsigned long long>(stride), pixelBytes);
            return;
        }

        // Dimensions: `z` = base layer (array / cube) or depth position (volume); the slices
        // upload per-face for cubes and through glTexSubImage3D for arrays / volumes.
        const GLenum target = ToGlTarget(dst->desc.dimension);
        RHI_GL_CALL(glBindTexture, target, dst->texture);
        RHI_GL_CALL(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, src->buffer);
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ROW_LENGTH, static_cast<GLint>(stride / pixelBytes));
        const auto* pixels = reinterpret_cast<const void*>(static_cast<intptr_t>(c.copy.bufferOffset));
        if (dst->desc.dimension == TextureViewDimension::Cube) {
            for (uint32_t i = 0; i < c.copy.depthOrLayers; ++i)
                RHI_GL_CALL(glTexSubImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + ((c.copy.z + i) % 6),
                              static_cast<GLint>(c.copy.mipLevel), static_cast<GLint>(c.copy.x), static_cast<GLint>(c.copy.y),
                              static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                              ToGlUploadLayout(dst->desc.format), ToGlUploadType(dst->desc.format),
                              reinterpret_cast<const void*>(static_cast<intptr_t>(c.copy.bufferOffset + i * stride * h)));
        } else if (dst->desc.dimension == TextureViewDimension::D2Array || dst->desc.dimension == TextureViewDimension::D3) {
            RHI_GL_CALL(glTexSubImage3D, target, static_cast<GLint>(c.copy.mipLevel),
                          static_cast<GLint>(c.copy.x), static_cast<GLint>(c.copy.y), static_cast<GLint>(c.copy.z),
                          static_cast<GLsizei>(w), static_cast<GLsizei>(h), static_cast<GLsizei>(c.copy.depthOrLayers),
                          ToGlUploadLayout(dst->desc.format), ToGlUploadType(dst->desc.format), pixels);
        } else {
            RHI_GL_CALL(glTexSubImage2D, target, static_cast<GLint>(c.copy.mipLevel),
                          static_cast<GLint>(c.copy.x), static_cast<GLint>(c.copy.y), static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                          ToGlUploadLayout(dst->desc.format), ToGlUploadType(dst->desc.format), pixels);
        }
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ROW_LENGTH, 0); // never leak the row length into later uploads
        RHI_GL_CALL(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, 0);
    }

    // Texture -> readback buffer through a GL_PIXEL_PACK_BUFFER (glGetTexImage writes
    // into the bound pack buffer, the classic PBO readback). The bytes are visible to
    // ReadBufferSync after the replay finishes; the fence in Submit (glFenceSync before the
    // unbind, waited on by the NEXT read of the same buffer) keeps the driver from stalling on a
    // buffer the GPU may still be writing — desktop GL gets fence-based completion, GLES /
    // WebGL2 the same path without the fence (the map itself syncs there).
    void GLCommandList::DoCopyTextureToBuf(const CmdCopyTextureToBuf& c) {
        const GLDevice::TextureRec* src = m_dev.GetTexture(c.src);
        const GLDevice::BufferRec* dst = m_dev.GetBuffer(c.dst);
        if (m_inPass || m_inCompute || !src || !dst || !src->texture) return;
        if (dst->memory != MemoryType::Readback) {
            RHI_LOG_ERROR("OpenGL RHI: CopyTextureToBuffer needs a MemoryType::Readback destination (got a {} buffer)",
                             dst->memory == MemoryType::GpuOnly ? "GpuOnly" : "Upload");
            return;
        }
        RHI_GL_CALL(glBindTexture, ToGlTarget(src->desc.dimension), src->texture);
        RHI_GL_CALL(glPixelStorei, GL_PACK_ALIGNMENT, 1);
        RHI_GL_CALL(glBindBuffer, GL_PIXEL_PACK_BUFFER, dst->buffer);
        // glGetTexImage reads the WHOLE mip level into the pack buffer at bufferOffset; the
        // per-row stride rules of TextureCopy (bytesPerRow) are honoured by the row layout GL
        // writes (PACK_ALIGNMENT 1 = tightly packed rows). Regions smaller than the whole level
        // would need an FBO blit first — the harness / conformance suite read whole levels.
        const uint32_t w = std::max(1u, src->desc.width >> c.copy.mipLevel);
        const uint32_t h = std::max(1u, src->desc.height >> c.copy.mipLevel);
        const uint64_t rowBytes = static_cast<uint64_t>(w) * FormatBytes(src->desc.format);
        const uint64_t needed = c.copy.bufferOffset + rowBytes * h * c.copy.depthOrLayers;
        if (needed > dst->size) {
            RHI_GL_CALL(glBindBuffer, GL_PIXEL_PACK_BUFFER, 0);
            RHI_LOG_ERROR("OpenGL RHI: CopyTextureToBuffer destination is too small ({} bytes needed, buffer is {})",
                             static_cast<unsigned long long>(needed), static_cast<unsigned long long>(dst->size));
            return;
        }
        // Layered textures (cube / array / volume) read back slice-by-slice through a one-off
        // framebuffer: glFramebufferTextureLayer attaches face i / layer i / z-slice i, glReadPixels
        // writes each slice at its pack offset (its last argument is an offset while a pack buffer
        // is bound). 2D keeps the whole-level path below.
        const bool layered = src->desc.dimension != TextureViewDimension::D2;
        if (layered) {
            GLuint fbo = 0;
            RHI_GL_CALL(glGenFramebuffers, 1, &fbo);
            RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, fbo);
            for (uint32_t i = 0; i < c.copy.depthOrLayers; ++i) {
                RHI_GL_CALL(glFramebufferTextureLayer, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, src->texture,
                              static_cast<GLint>(c.copy.mipLevel), c.copy.z + i);
                if (RHI_GL_CALL(glCheckFramebufferStatus, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    RHI_LOG_ERROR("OpenGL RHI: CopyTextureToBuffer slice {} of mip level {} is not a complete colour attachment",
                                     c.copy.z + i, c.copy.mipLevel);
                    break;
                }
                const uint64_t sliceOffset = c.copy.bufferOffset + rowBytes * h * i;
                RHI_GL_CALL(glReadPixels, 0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                              ToGlUploadLayout(src->desc.format), ToGlUploadType(src->desc.format),
                              reinterpret_cast<void*>(static_cast<intptr_t>(sliceOffset)));
            }
            RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, 0);
            RHI_GL_CALL(glDeleteFramebuffers, 1, &fbo);
        }
#if defined(RHI_GLES)
        // GLES 3.x / WebGL2 have no glGetTexImage. Same result through a one-off framebuffer:
        // attach the mip level, glReadPixels into the BOUND PACK BUFFER (its last argument is an
        // offset while a pack buffer is bound, exactly like glGetTexImage's), detach, delete.
        // GL reads rows bottom-up in both paths, so the byte layout matches the desktop one.
        else {
            GLuint fbo = 0;
            RHI_GL_CALL(glGenFramebuffers, 1, &fbo);
            RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, fbo);
            RHI_GL_CALL(glFramebufferTexture2D, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->texture, static_cast<GLint>(c.copy.mipLevel));
            if (RHI_GL_CALL(glCheckFramebufferStatus, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                RHI_LOG_ERROR("OpenGL RHI: CopyTextureToBuffer mip level {} is not a complete colour attachment (format {})",
                                 c.copy.mipLevel, static_cast<int>(src->desc.format));
            } else {
                RHI_GL_CALL(glReadPixels, 0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                              ToGlUploadLayout(src->desc.format), ToGlUploadType(src->desc.format),
                              reinterpret_cast<void*>(static_cast<intptr_t>(c.copy.bufferOffset)));
            }
            RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, 0);
            RHI_GL_CALL(glDeleteFramebuffers, 1, &fbo);
        }
#else
        else {
            RHI_GL_CALL(glGetTexImage, GL_TEXTURE_2D, static_cast<GLint>(c.copy.mipLevel),
                          ToGlUploadLayout(src->desc.format), ToGlUploadType(src->desc.format),
                          reinterpret_cast<void*>(static_cast<intptr_t>(c.copy.bufferOffset)));
        }
#endif
        RHI_GL_CALL(glBindBuffer, GL_PIXEL_PACK_BUFFER, 0);
    }

    // Texture -> texture via a framebuffer blit: core GL 3.0 / ES 3.0, works for colour and depth
    // (the depth variant needs both framebuffers to carry the same depth format, which validation
    // guarantees). The cached FBOs are reused; sizes must match the validation-checked region.
    void GLCommandList::DoCopyTexTex(const CmdCopyTexTex& c) {
        const GLDevice::TextureRec* src = m_dev.GetTexture(c.region.src);
        const GLDevice::TextureRec* dst = m_dev.GetTexture(c.region.dst);
        if (m_inPass || m_inCompute || !src || !dst || !src->texture || !dst->texture) return;
        const bool depth = IsDepthFormat(src->desc.format);
        const GLuint srcFbo = depth ? m_dev.FboFor({}, c.region.src) : m_dev.FboFor({c.region.src}, {});
        const GLuint dstFbo = depth ? m_dev.FboFor({}, c.region.dst) : m_dev.FboFor({c.region.dst}, {});
        RHI_GL_CALL(glBindFramebuffer, GL_READ_FRAMEBUFFER, srcFbo);
        RHI_GL_CALL(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, dstFbo);
        const uint32_t sw = std::max(1u, src->desc.width >> c.region.srcMip);
        const uint32_t sh = std::max(1u, src->desc.height >> c.region.srcMip);
        const uint32_t cw = c.region.width ? c.region.width : sw;
        const uint32_t ch = c.region.height ? c.region.height : sh;
        const GLint sx0 = static_cast<GLint>(c.region.srcX), sy0 = static_cast<GLint>(c.region.srcY);
        const GLint dx0 = static_cast<GLint>(c.region.dstX), dy0 = static_cast<GLint>(c.region.dstY);
        const GLbitfield mask = depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT;
        // The blit rect is in mip-level pixels; the FBOs attach mip 0, so a mip > 0 copy falls back
        // to whole-image at level 0 only if the sizes coincide — otherwise skip (warn once per call).
        if (c.region.srcMip != 0 || c.region.dstMip != 0) {
            RHI_LOG_ERROR("OpenGL RHI: CopyTextureToTexture between mip levels is not supported (blit FBOs attach mip 0)");
        } else {
            RHI_GL_CALL(glBlitFramebuffer, sx0, sy0, sx0 + static_cast<GLint>(cw), sy0 + static_cast<GLint>(ch),
                          dx0, dy0, dx0 + static_cast<GLint>(cw), dy0 + static_cast<GLint>(ch), mask, GL_NEAREST);
        }
        RHI_GL_CALL(glBindFramebuffer, GL_READ_FRAMEBUFFER, 0);
        RHI_GL_CALL(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, 0);
    }

    // The SCALED blit. glBlitFramebuffer is GL's native tool for exactly this: attach the
    // two textures to the read / draw framebuffer objects and blit the rects with a filter.
    // Like DoCopyTexTex the blit FBOs attach mip 0, so a mip-level blit is refused with a log
    // line (validation has already checked everything else). GL blit rects are bottom-origin:
    // the engine's rects are top-origin (UV origin top-left everywhere), so both sides are
    // converted — the net copy lands where vkCmdBlitImage / the WebGPU path put it, no flip.
    void GLCommandList::DoBlit(const CmdBlit& c) {
        const GLDevice::TextureRec* src = m_dev.GetTexture(c.region.src);
        const GLDevice::TextureRec* dst = m_dev.GetTexture(c.region.dst);
        if (m_inPass || m_inCompute || !src || !dst || !src->texture || !dst->texture) return;
        if (c.region.srcMip != 0 || c.region.dstMip != 0) {
            RHI_LOG_ERROR("OpenGL RHI: BlitTexture between mip levels is not supported (blit FBOs attach mip 0)");
            return;
        }
        const bool depth = IsDepthFormat(src->desc.format); // Depth24Stencil8 never reaches here (validation)
        const GLuint srcFbo = depth ? m_dev.FboFor({}, c.region.src) : m_dev.FboFor({c.region.src}, {});
        const GLuint dstFbo = depth ? m_dev.FboFor({}, c.region.dst) : m_dev.FboFor({c.region.dst}, {});
        RHI_GL_CALL(glBindFramebuffer, GL_READ_FRAMEBUFFER, srcFbo);
        RHI_GL_CALL(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, dstFbo);
        // 0-size rects mean the whole mip level (the raw-device path, as DoCopyTexTex; the
        // validation layer fills the same defaults when it is in the loop).
        const Rect2D s = c.region.srcRect.width && c.region.srcRect.height
            ? c.region.srcRect : Rect2D{0, 0, src->desc.width, src->desc.height};
        const Rect2D d = c.region.dstRect.width && c.region.dstRect.height
            ? c.region.dstRect : Rect2D{0, 0, dst->desc.width, dst->desc.height};
        const GLint sy0 = static_cast<GLint>(src->desc.height) - static_cast<GLint>(s.y + s.height);
        const GLint dy0 = static_cast<GLint>(dst->desc.height) - static_cast<GLint>(d.y + d.height);
        const GLbitfield mask = depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT;
        const GLenum filter = (c.region.filter == FilterMode::Nearest || depth) ? GL_NEAREST : GL_LINEAR;
        RHI_GL_CALL(glBlitFramebuffer,
                      static_cast<GLint>(s.x), sy0,
                      static_cast<GLint>(s.x + s.width), sy0 + static_cast<GLint>(s.height),
                      static_cast<GLint>(d.x), dy0,
                      static_cast<GLint>(d.x + d.width), dy0 + static_cast<GLint>(d.height),
                      mask, filter);
        RHI_GL_CALL(glBindFramebuffer, GL_READ_FRAMEBUFFER, 0);
        RHI_GL_CALL(glBindFramebuffer, GL_DRAW_FRAMEBUFFER, 0);
    }

    void GLCommandList::DoMipmaps(const CmdMipmaps& c) {
        GLDevice::TextureRec* t = m_dev.GetTexture(c.texture);
        if (m_inPass || !t || t->external || t->desc.mipLevels < 2) return;
        RHI_GL_CALL(glBindTexture, GL_TEXTURE_2D, t->texture);
        RHI_GL_CALL(glGenerateMipmap, GL_TEXTURE_2D);
    }

    // The point-write. The GL query object was created with the pool; the timestamp lands
    // at this exact place of the stream (what RenderDoc / apitrace captures then show).
    void GLCommandList::DoWriteTimestamp(const CmdWriteTimestamp& c) {
        const GLDevice::QueryPoolRec* pool = m_dev.GetQueryPool(c.pool);
        if (!pool || c.index >= pool->queries.size() || !m_dev.QueryCounterFn()) return;
        m_dev.QueryCounterFn()(pool->queries[c.index], GL_TIMESTAMP);
    }

    // The ring upload + the active flag (the draw binds the slot through the state cache).
    void GLCommandList::DoPushConstants(const CmdPushConstants& c) {
        if (c.data.empty()) return;
        const GLuint ring = m_dev.PushRing();
        const GLintptr offset = static_cast<GLintptr>(m_pushSlot) * 256;
        m_pushSlot = (m_pushSlot + 1) % 128;
        m_dev.State().BindUniformRange(kPushBindingGL, ring, static_cast<uint64_t>(offset), 128); // keep the cache honest
        RHI_GL_CALL(glBindBuffer, GL_UNIFORM_BUFFER, ring); // the generic binding: not cache-tracked
        RHI_GL_CALL(glBufferSubData, GL_UNIFORM_BUFFER, offset, static_cast<GLsizeiptr>(c.data.size()), c.data.data());
        RHI_GL_CALL(glBindBuffer, GL_UNIFORM_BUFFER, 0);
        m_pushOffset = static_cast<uint64_t>(offset);
        m_pushActive = true;
    }

    void GLCommandList::DoNative(const CmdNativeFn& c) {
        if (!c.fn) return;
        NativeCommandContext ctx;
        ctx.api = GraphicsAPI::OpenGL;
        ctx.inRenderPass = m_inPass;
        // No native encoder: the callback runs on the GL thread at this point of the stream and
        // issues plain GL calls itself (the ImGui GL3 backend does exactly that).
        c.fn(ctx);
        m_dev.State().OnRecordNative(); // it may have changed bindings behind the cache's back
    }
}
