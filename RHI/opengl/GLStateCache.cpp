// SPDX-License-Identifier: Apache-2.0
#include "RHI/opengl/GLStateCache.hpp"

#include <cstring>

namespace rhi::Gl {

    void GLStateCache::Enable(GLenum cap, bool want) {
        if (want) {
            RHI_GL_CALL(glEnable, cap);
        } else {
            RHI_GL_CALL(glDisable, cap);
        }
    }

    void GLStateCache::ApplyRaster(const Pipeline& next) {
        if (next.cullMode != m_pipe.cullMode) {
            if (next.cullMode != GL_NONE) Enable(GL_CULL_FACE, true);
            else Enable(GL_CULL_FACE, false);
            RHI_GL_CALL(glCullFace, next.cullMode);
        }
        if (next.frontFace != m_pipe.frontFace) RHI_GL_CALL(glFrontFace, next.frontFace);
    }

    void GLStateCache::ApplyDepth(const Pipeline& next) {
        if (next.depthTest != m_pipe.depthTest) Enable(GL_DEPTH_TEST, next.depthTest);
        if (next.depthWrite != m_pipe.depthWrite) RHI_GL_CALL(glDepthMask, next.depthWrite ? GL_TRUE : GL_FALSE);
        if (next.depthFunc != m_pipe.depthFunc) RHI_GL_CALL(glDepthFunc, next.depthFunc);
    }

    void GLStateCache::ApplyStencil(const Pipeline& next) {
        if (next.stencilTest != m_pipe.stencilTest) Enable(GL_STENCIL_TEST, next.stencilTest);
        if (!next.stencilTest) return;
        if (next.stencilFrontFunc != m_pipe.stencilFrontFunc || next.stencilBackFunc != m_pipe.stencilBackFunc ||
            next.stencilRef != m_pipe.stencilRef || next.stencilReadMask != m_pipe.stencilReadMask) {
            // GL has no standalone reference: the funcs carry it (front and back separately)
            RHI_GL_CALL(glStencilFuncSeparate, GL_FRONT, next.stencilFrontFunc, next.stencilRef, next.stencilReadMask);
            RHI_GL_CALL(glStencilFuncSeparate, GL_BACK, next.stencilBackFunc, next.stencilRef, next.stencilReadMask);
        }
        if (next.stencilWriteMask != m_pipe.stencilWriteMask) RHI_GL_CALL(glStencilMask, next.stencilWriteMask);
        if (next.stencilFrontSFail != m_pipe.stencilFrontSFail || next.stencilFrontDPFail != m_pipe.stencilFrontDPFail ||
            next.stencilFrontDPPass != m_pipe.stencilFrontDPPass) {
            RHI_GL_CALL(glStencilOpSeparate, GL_FRONT, next.stencilFrontSFail, next.stencilFrontDPFail, next.stencilFrontDPPass);
        }
        if (next.stencilBackSFail != m_pipe.stencilBackSFail || next.stencilBackDPFail != m_pipe.stencilBackDPFail ||
            next.stencilBackDPPass != m_pipe.stencilBackDPPass) {
            RHI_GL_CALL(glStencilOpSeparate, GL_BACK, next.stencilBackSFail, next.stencilBackDPFail, next.stencilBackDPPass);
        }
    }

    void GLStateCache::SetStencilReference(GLuint reference) {
        if (reference == m_pipe.stencilRef || !m_pipe.stencilTest) return;
        RHI_GL_CALL(glStencilFuncSeparate, GL_FRONT, m_pipe.stencilFrontFunc, reference, m_pipe.stencilReadMask);
        RHI_GL_CALL(glStencilFuncSeparate, GL_BACK, m_pipe.stencilBackFunc, reference, m_pipe.stencilReadMask);
        m_pipe.stencilRef = reference;
    }

    void GLStateCache::ApplyBlend(const Pipeline& next) {
        if (next.blend != m_pipe.blend) Enable(GL_BLEND, next.blend);
        const bool blendChanged = next.blend && (next.srcColor != m_pipe.srcColor || next.dstColor != m_pipe.dstColor ||
                                                 next.colorOp != m_pipe.colorOp || next.srcAlpha != m_pipe.srcAlpha ||
                                                 next.dstAlpha != m_pipe.dstAlpha || next.alphaOp != m_pipe.alphaOp);
        if (blendChanged) {
            RHI_GL_CALL(glBlendFuncSeparate, next.srcColor, next.dstColor, next.srcAlpha, next.dstAlpha);
            RHI_GL_CALL(glBlendEquationSeparate, next.colorOp, next.alphaOp);
        }
        if (next.writeMask != m_pipe.writeMask) {
            RHI_GL_CALL(glColorMask, next.writeMask[0], next.writeMask[1], next.writeMask[2], next.writeMask[3]);
        }
    }

    // The attribute setup is issued for every enabled attribute of the new pipeline; attributes the
    // old pipeline enabled and the new one does not are disabled. The VAO (bound by the command
    // list when it binds the mesh's VAO) holds the storage; glVertexAttribPointer binds the
    // currently-bound GL_ARRAY_BUFFER as the source, so the mesh VBO must be bound while applying.
    void GLStateCache::ApplyAttribs(const Pipeline& next) {
        for (uint32_t i = 0; i < 16; ++i) {
            const bool was = m_pipe.attribEnabled[i] != 0;
            const bool now = i < next.attribCount && next.attribEnabled[i] != 0;
            if (!was && !now) continue;
            if (was && !now) {
                RHI_GL_CALL(glDisableVertexAttribArray, i);
                continue;
            }
            if (!was && now) RHI_GL_CALL(glEnableVertexAttribArray, i);
            // Pointer state itself lives in the mesh's VAO (captured at mesh upload time);
            // SetVertexBuffer binds that VAO. Only enable/disable is pipeline state.
        }
    }

    void GLStateCache::ApplyPipeline(const Pipeline& next) {
        // Phase 5: count the pipeline-block skips (each unchanged field = one GL call avoided).
        if (next.program == m_pipe.program) ++m_skipsThisFrame;
        else RHI_GL_CALL(glUseProgram, next.program);
        if (next.cullMode == m_pipe.cullMode && next.frontFace == m_pipe.frontFace) ++m_skipsThisFrame;
        if (next.depthTest == m_pipe.depthTest && next.depthWrite == m_pipe.depthWrite && next.depthFunc == m_pipe.depthFunc) ++m_skipsThisFrame;
        if (next.blend == m_pipe.blend && next.srcColor == m_pipe.srcColor && next.dstColor == m_pipe.dstColor && next.colorOp == m_pipe.colorOp
            && next.srcAlpha == m_pipe.srcAlpha && next.dstAlpha == m_pipe.dstAlpha && next.alphaOp == m_pipe.alphaOp
            && next.writeMask == m_pipe.writeMask) ++m_skipsThisFrame;
        if (next.stencilTest == m_pipe.stencilTest && next.stencilRef == m_pipe.stencilRef &&
            next.stencilReadMask == m_pipe.stencilReadMask && next.stencilWriteMask == m_pipe.stencilWriteMask &&
            next.stencilFrontFunc == m_pipe.stencilFrontFunc && next.stencilBackFunc == m_pipe.stencilBackFunc &&
            next.stencilFrontSFail == m_pipe.stencilFrontSFail && next.stencilFrontDPFail == m_pipe.stencilFrontDPFail &&
            next.stencilFrontDPPass == m_pipe.stencilFrontDPPass && next.stencilBackSFail == m_pipe.stencilBackSFail &&
            next.stencilBackDPFail == m_pipe.stencilBackDPFail && next.stencilBackDPPass == m_pipe.stencilBackDPPass) ++m_skipsThisFrame;
        ApplyRaster(next);
        ApplyDepth(next);
        ApplyStencil(next);
        ApplyBlend(next);
        ApplyAttribs(next);
        m_pipe = next;
    }

    void GLStateCache::BindUniformRange(GLuint binding, GLuint buffer, GLuint64 offset, GLuint64 size) {
        if (size == 0) return; // a zero-size range is GL_INVALID_VALUE on some drivers: skip it
        if (m_boundUboBinding[binding] == buffer && m_boundUboOffset[binding] == offset && m_boundUboSize[binding] == size) {
            ++m_skipsThisFrame;
            return;
        }
        m_boundUboBinding[binding] = buffer;
        m_boundUboOffset[binding] = offset;
        m_boundUboSize[binding] = size;
        RHI_GL_CALL(glBindBufferRange, GL_UNIFORM_BUFFER, binding, buffer, offset, size);
    }

    void GLStateCache::BindStorageRange(GLuint binding, GLuint buffer, GLuint64 offset, GLuint64 size) {
        if (size == 0) return;
        if (m_boundSsboBinding[binding] == buffer && m_boundSsboOffset[binding] == offset && m_boundSsboSize[binding] == size) {
            ++m_skipsThisFrame;
            return;
        }
        m_boundSsboBinding[binding] = buffer;
        m_boundSsboOffset[binding] = offset;
        m_boundSsboSize[binding] = size;
        RHI_GL_CALL(glBindBufferRange, GL_SHADER_STORAGE_BUFFER, binding, buffer, offset, size);
    }

    void GLStateCache::BindTextureUnit(GLuint unit, GLuint texture, GLuint sampler, GLenum target) {
        if (m_boundTexture[unit] == texture && m_boundTextureTarget[unit] == target && m_boundSampler[unit] == sampler) {
            ++m_skipsThisFrame;
            return;
        }
        if (m_boundTexture[unit] != texture || m_boundTextureTarget[unit] != target) {
            RHI_GL_CALL(glActiveTexture, GL_TEXTURE0 + unit);
            RHI_GL_CALL(glBindTexture, target, texture);
            m_boundTexture[unit] = texture;
            m_boundTextureTarget[unit] = target;
        }
        BindUnitSampler(unit, sampler);
    }

    void GLStateCache::BindUnitSampler(GLuint unit, GLuint sampler) {
        if (m_boundSampler[unit] == sampler) {
            ++m_skipsThisFrame;
            return;
        }
        RHI_GL_CALL(glBindSampler, unit, sampler);
        m_boundSampler[unit] = sampler;
    }

    void GLStateCache::PrepareForClear() {
        if (!m_pipe.depthWrite) {
            RHI_GL_CALL(glDepthMask, GL_TRUE);
            m_pipe.depthWrite = true;
        }
        if (m_pipe.stencilWriteMask != 0xFFFFFFFFu) {
            RHI_GL_CALL(glStencilMask, 0xFFFFFFFFu);
            m_pipe.stencilWriteMask = 0xFFFFFFFFu;
        }
        const std::array<GLboolean, 4> all{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
        if (m_pipe.writeMask != all) {
            RHI_GL_CALL(glColorMask, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            m_pipe.writeMask = all;
        }
        // A scissor left over from a previous pass (a UI clip rect) would shrink the clear too.
        // Drop it; the RHI re-issues the scissor per pass, and m_scissorSet = false forces that.
        if (m_scissorSet) {
            Enable(GL_SCISSOR_TEST, false);
            m_scissorSet = false;
        }
    }

    void GLStateCache::DisableScissor() {
        if (!m_scissorSet) return;
        Enable(GL_SCISSOR_TEST, false);
        m_scissorSet = false;
    }

    void GLStateCache::SetScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
        if (m_scissorSet && m_scissor[0] == x && m_scissor[1] == y && m_scissor[2] == w && m_scissor[3] == h) {
            ++m_skipsThisFrame;
            return;
        }
        m_scissor[0] = x; m_scissor[1] = y; m_scissor[2] = w; m_scissor[3] = h;
        m_scissorSet = true;
        Enable(GL_SCISSOR_TEST, w > 0 && h > 0);
        RHI_GL_CALL(glScissor, x, y, w, h);
    }

    void GLStateCache::SetViewport(GLfloat x, GLfloat y, GLfloat w, GLfloat h) {
        if (m_viewportSet && m_viewport[0] == x && m_viewport[1] == y && m_viewport[2] == w && m_viewport[3] == h) {
            ++m_skipsThisFrame;
            return;
        }
        m_viewport[0] = x; m_viewport[1] = y; m_viewport[2] = w; m_viewport[3] = h;
        m_viewportSet = true;
        RHI_GL_CALL(glViewport, x, y, w, h);
    }

    void GLStateCache::OnRecordNative() {
        // imgui_impl_opengl3 changes the program, UBO ranges, texture / sampler bindings, viewport
        // and scissor, then restores nothing it did not touch. Forget exactly those.
        m_boundUboBinding.fill(0);
        m_boundUboOffset.fill(0);
        m_boundUboSize.fill(0);
        m_boundSsboBinding.fill(0);
        m_boundSsboOffset.fill(0);
        m_boundSsboSize.fill(0);
        m_boundTexture.fill(0);
        m_boundSampler.fill(0);
        m_scissorSet = false;
        m_viewportSet = false;
        m_pipe.program = 0; // the next SetPipeline re-issues glUseProgram
    }

    void GLStateCache::Reset() {
        m_pipe = {};
        m_boundUboBinding.fill(0);
        m_boundUboOffset.fill(0);
        m_boundUboSize.fill(0);
        m_boundSsboBinding.fill(0);
        m_boundSsboOffset.fill(0);
        m_boundSsboSize.fill(0);
        m_boundTexture.fill(0);
        m_boundSampler.fill(0);
        m_scissorSet = false;
        m_viewportSet = false;
    }
}
