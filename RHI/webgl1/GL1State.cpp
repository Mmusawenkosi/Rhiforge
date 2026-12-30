// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgl1/GL1State.hpp"

namespace rhi::Gl1 {
    void GL1State::Enable(GLenum cap, bool want) {
        if (want) { RHI_GL_CALL(glEnable, cap); }
        else { RHI_GL_CALL(glDisable, cap); }
    }

    void GL1State::ApplyPipeline(const Pipeline& next) {
        if (next.program == m_pipe.program) ++m_skips;
        else RHI_GL_CALL(glUseProgram, next.program);

        if (next.cullMode != m_pipe.cullMode) {
            Enable(GL_CULL_FACE, next.cullMode != GL_NONE);
            if (next.cullMode != GL_NONE) RHI_GL_CALL(glCullFace, next.cullMode);
        } else {
            ++m_skips;
        }
        if (next.frontFace != m_pipe.frontFace) RHI_GL_CALL(glFrontFace, next.frontFace);

        if (next.depthTest != m_pipe.depthTest) Enable(GL_DEPTH_TEST, next.depthTest);
        if (next.depthWrite != m_pipe.depthWrite) RHI_GL_CALL(glDepthMask, next.depthWrite ? GL_TRUE : GL_FALSE);
        if (next.depthFunc != m_pipe.depthFunc) RHI_GL_CALL(glDepthFunc, next.depthFunc);

        if (next.stencilTest != m_pipe.stencilTest) Enable(GL_STENCIL_TEST, next.stencilTest);
        if (next.stencilTest) {
            if (next.stencilFrontFunc != m_pipe.stencilFrontFunc || next.stencilBackFunc != m_pipe.stencilBackFunc ||
                next.stencilRef != m_pipe.stencilRef || next.stencilReadMask != m_pipe.stencilReadMask) {
                RHI_GL_CALL(glStencilFuncSeparate, GL_FRONT, next.stencilFrontFunc, static_cast<GLint>(next.stencilRef), next.stencilReadMask);
                RHI_GL_CALL(glStencilFuncSeparate, GL_BACK, next.stencilBackFunc, static_cast<GLint>(next.stencilRef), next.stencilReadMask);
            }
            if (next.stencilWriteMask != m_pipe.stencilWriteMask) RHI_GL_CALL(glStencilMask, next.stencilWriteMask);
            if (next.stencilFrontSFail != m_pipe.stencilFrontSFail || next.stencilFrontDPFail != m_pipe.stencilFrontDPFail ||
                next.stencilFrontDPPass != m_pipe.stencilFrontDPPass)
                RHI_GL_CALL(glStencilOpSeparate, GL_FRONT, next.stencilFrontSFail, next.stencilFrontDPFail, next.stencilFrontDPPass);
            if (next.stencilBackSFail != m_pipe.stencilBackSFail || next.stencilBackDPFail != m_pipe.stencilBackDPFail ||
                next.stencilBackDPPass != m_pipe.stencilBackDPPass)
                RHI_GL_CALL(glStencilOpSeparate, GL_BACK, next.stencilBackSFail, next.stencilBackDPFail, next.stencilBackDPPass);
        }

        if (next.blend != m_pipe.blend) Enable(GL_BLEND, next.blend);
        if (next.blend && (next.srcColor != m_pipe.srcColor || next.dstColor != m_pipe.dstColor || next.colorOp != m_pipe.colorOp ||
                           next.srcAlpha != m_pipe.srcAlpha || next.dstAlpha != m_pipe.dstAlpha || next.alphaOp != m_pipe.alphaOp)) {
            RHI_GL_CALL(glBlendFuncSeparate, next.srcColor, next.dstColor, next.srcAlpha, next.dstAlpha);
            RHI_GL_CALL(glBlendEquationSeparate, next.colorOp, next.alphaOp);
        }
        if (next.writeMask != m_pipe.writeMask)
            RHI_GL_CALL(glColorMask, next.writeMask[0], next.writeMask[1], next.writeMask[2], next.writeMask[3]);
        m_pipe = next;
    }

    void GL1State::PrepareForClear() {
        if (!m_pipe.depthWrite) { RHI_GL_CALL(glDepthMask, GL_TRUE); m_pipe.depthWrite = true; }
        if (m_pipe.stencilWriteMask != 0xFFFFFFFFu) { RHI_GL_CALL(glStencilMask, 0xFFFFFFFFu); m_pipe.stencilWriteMask = 0xFFFFFFFFu; }
        const std::array<GLboolean, 4> all{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
        if (m_pipe.writeMask != all) { RHI_GL_CALL(glColorMask, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); m_pipe.writeMask = all; }
        if (m_scissorSet) { Enable(GL_SCISSOR_TEST, false); m_scissorSet = false; }
    }

    void GL1State::DisableScissor() {
        if (!m_scissorSet) return;
        Enable(GL_SCISSOR_TEST, false);
        m_scissorSet = false;
    }

    void GL1State::SetScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
        if (m_scissorSet && m_scissor[0] == x && m_scissor[1] == y && m_scissor[2] == w && m_scissor[3] == h) { ++m_skips; return; }
        m_scissor[0] = x; m_scissor[1] = y; m_scissor[2] = w; m_scissor[3] = h;
        m_scissorSet = true;
        Enable(GL_SCISSOR_TEST, true);
        RHI_GL_CALL(glScissor, x, y, w, h); // a zero-size rect is legal: it culls everything
    }

    void GL1State::SetViewport(GLfloat x, GLfloat y, GLfloat w, GLfloat h) {
        if (m_viewportSet && m_viewport[0] == x && m_viewport[1] == y && m_viewport[2] == w && m_viewport[3] == h) { ++m_skips; return; }
        m_viewport[0] = x; m_viewport[1] = y; m_viewport[2] = w; m_viewport[3] = h;
        m_viewportSet = true;
        RHI_GL_CALL(glViewport, x, y, w, h);
    }

    void GL1State::SetStencilReference(GLuint reference) {
        if (reference == m_pipe.stencilRef || !m_pipe.stencilTest) return;
        RHI_GL_CALL(glStencilFuncSeparate, GL_FRONT, m_pipe.stencilFrontFunc, static_cast<GLint>(reference), m_pipe.stencilReadMask);
        RHI_GL_CALL(glStencilFuncSeparate, GL_BACK, m_pipe.stencilBackFunc, static_cast<GLint>(reference), m_pipe.stencilReadMask);
        m_pipe.stencilRef = reference;
    }

    void GL1State::UseProgram(GLuint program) {
        if (m_pipe.program == program) { ++m_skips; return; }
        RHI_GL_CALL(glUseProgram, program);
        m_pipe.program = program;
    }

    void GL1State::BindFramebuffer(GLuint fbo) {
        if (m_framebuffer == fbo) { ++m_skips; return; }
        RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, fbo);
        m_framebuffer = fbo;
    }

    void GL1State::BindArrayBuffer(GLuint buffer) {
        if (m_arrayBuffer == buffer) { ++m_skips; return; }
        RHI_GL_CALL(glBindBuffer, GL_ARRAY_BUFFER, buffer);
        m_arrayBuffer = buffer;
    }

    void GL1State::BindElementBuffer(GLuint buffer) {
        if (m_elementBuffer == buffer) { ++m_skips; return; }
        RHI_GL_CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, buffer);
        m_elementBuffer = buffer;
    }

    void GL1State::BindTexture(GLuint unit, GLuint texture, GLenum target) {
        if (unit >= m_boundTexture.size()) return;
        if (m_boundTexture[unit] == texture && m_boundTarget[unit] == target) { ++m_skips; return; }
        if (m_activeUnit != unit) { RHI_GL_CALL(glActiveTexture, GL_TEXTURE0 + unit); m_activeUnit = unit; }
        RHI_GL_CALL(glBindTexture, target, texture);
        m_boundTexture[unit] = texture;
        m_boundTarget[unit] = target;
    }

    void GL1State::SelectUnit(GLuint unit) {
        if (m_activeUnit == unit) return;
        RHI_GL_CALL(glActiveTexture, GL_TEXTURE0 + unit);
        m_activeUnit = unit;
    }

    void GL1State::ForgetTexture(GLuint texture) {
        for (size_t i = 0; i < m_boundTexture.size(); ++i)
            if (m_boundTexture[i] == texture) { m_boundTexture[i] = 0; m_boundTarget[i] = 0; }
    }

    void GL1State::ForgetBuffer(GLuint buffer) {
        if (m_arrayBuffer == buffer) m_arrayBuffer = 0;
        if (m_elementBuffer == buffer) m_elementBuffer = 0;
        for (Attrib& a : m_attribs) if (a.buffer == buffer) { a.buffer = ~0u; a.offset = ~0ull; } // dangling: restate on next use
    }

    void GL1State::ForgetFramebuffer(GLuint fbo) {
        if (m_framebuffer == fbo) m_framebuffer = 0;
    }

    void GL1State::SetAttrib(GLuint location, GLuint buffer, uint64_t offset, GLsizei stride, GLint size, GLenum type,
                             GLboolean normalized, GLuint divisor, bool instancedArrays) {
        if (location >= kMaxAttribs) return;
        Attrib& a = m_attribs[location];
        if (!a.enabled) {
            RHI_GL_CALL(glEnableVertexAttribArray, location);
            a.enabled = true;
        }
        if (a.buffer == buffer && a.offset == offset && a.stride == stride && a.size == size && a.type == type && a.normalized == normalized) {
            ++m_skips;
        } else {
            BindArrayBuffer(buffer);
            RHI_GL_CALL(glVertexAttribPointer, location, size, type, normalized, stride, reinterpret_cast<const GLvoid*>(static_cast<uintptr_t>(offset)));
            a.buffer = buffer; a.offset = offset; a.stride = stride; a.size = size; a.type = type; a.normalized = normalized;
        }
        if (a.divisor != divisor && instancedArrays) {
            RHI_GL_CALL(glVertexAttribDivisor, location, divisor);
            a.divisor = divisor;
        }
    }

    void GL1State::DisableUnusedAttribs(uint32_t usedMask) {
        const bool unknown = m_attribsUnknown;
        m_attribsUnknown = false;
        for (uint32_t i = 0; i < kMaxAttribs; ++i) {
            if (usedMask & (1u << i)) continue;
            if (!unknown && !m_attribs[i].enabled) continue;
            RHI_GL_CALL(glDisableVertexAttribArray, i);
            m_attribs[i].enabled = false;
        }
    }

    void GL1State::OnRecordNative() {
        // A native callback (an external renderer) may rebind anything: forget bindings, attributes,
        // viewport, scissor and the program; raster state is assumed restored by the callback.
        m_framebuffer = ~0u;
        m_arrayBuffer = ~0u;
        m_elementBuffer = ~0u;
        m_activeUnit = ~0u;
        m_boundTexture.fill(~0u);
        m_boundTarget.fill(0);
        for (Attrib& a : m_attribs) { a = Attrib{}; a.buffer = ~0u; a.offset = ~0ull; a.stride = -1; a.size = -1; } // unknown: restate every pointer
        m_attribsUnknown = true; // and the enable bits too: the next draw disables everything it does not use
        m_scissorSet = false;
        m_viewportSet = false;
        m_pipe.program = ~0u;
    }

    void GL1State::Reset() {
        m_pipe = {};
        m_framebuffer = 0;
        m_arrayBuffer = m_elementBuffer = 0;
        m_activeUnit = 0;
        m_boundTexture.fill(0);
        m_boundTarget.fill(0);
        m_attribs.fill(Attrib{});
        m_attribsUnknown = false;
        m_scissorSet = false;
        m_viewportSet = false;
    }
}
