// SPDX-License-Identifier: Apache-2.0
#pragma once

// The WebGL 1.0 backend's state cache. Same job as RHI/opengl/GLStateCache (SetPipeline diffs the
// raster / depth / blend block so redundant GL calls vanish) plus what WebGL 1.0 has no object for:
//   * vertex attribute pointers (there is NO vertex array object in the portable subset, so every
//     draw re-states its attributes - diffed here so an unchanged mesh costs zero GL calls),
//   * texture units, the bound program, framebuffer and element buffer.

#include <array>
#include <cstdint>

#include "RHI/webgl1/GL1Common.hpp"

namespace rhi::Gl1 {
    class GL1State {
        public:
        struct Pipeline {
            GLuint program = 0;
            GLenum topology = GL_TRIANGLES;
            GLenum cullMode = GL_NONE;
            GLenum frontFace = GL_CCW;
            bool depthTest = false;
            bool depthWrite = true;
            GLenum depthFunc = GL_LESS;
            bool stencilTest = false;
            GLenum stencilFrontFunc = GL_ALWAYS, stencilBackFunc = GL_ALWAYS;
            GLuint stencilRef = 0;
            GLuint stencilReadMask = 0xFFFFFFFFu, stencilWriteMask = 0xFFFFFFFFu;
            GLenum stencilFrontSFail = GL_KEEP, stencilFrontDPFail = GL_KEEP, stencilFrontDPPass = GL_KEEP;
            GLenum stencilBackSFail = GL_KEEP, stencilBackDPFail = GL_KEEP, stencilBackDPPass = GL_KEEP;
            bool blend = false;
            GLenum srcColor = GL_ONE, dstColor = GL_ZERO, colorOp = GL_FUNC_ADD;
            GLenum srcAlpha = GL_ONE, dstAlpha = GL_ZERO, alphaOp = GL_FUNC_ADD;
            std::array<GLboolean, 4> writeMask{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
        };

        // One generic vertex attribute as last stated to GL.
        struct Attrib {
            bool enabled = false;
            GLuint buffer = 0;
            uint64_t offset = 0;
            GLsizei stride = 0;
            GLint size = 0;
            GLenum type = GL_FLOAT;
            GLboolean normalized = GL_FALSE;
            GLuint divisor = 0;
        };
        static constexpr uint32_t kMaxAttribs = 16;

        void ApplyPipeline(const Pipeline& next);
        void PrepareForClear();
        void DisableScissor();
        void SetScissor(GLint x, GLint y, GLsizei w, GLsizei h);
        void SetViewport(GLfloat x, GLfloat y, GLfloat w, GLfloat h);
        void SetStencilReference(GLuint reference);

        void UseProgram(GLuint program);
        void BindFramebuffer(GLuint fbo);
        void BindArrayBuffer(GLuint buffer);
        void BindElementBuffer(GLuint buffer);
        // Binds `texture` to `unit` (glActiveTexture + glBindTexture, only when it changed).
        void BindTexture(GLuint unit, GLuint texture, GLenum target);
        // Makes `unit` the active texture unit (texture parameters apply to the texture bound there).
        void SelectUnit(GLuint unit);
        // Object death: GL recycles names, so the cache must not remember a deleted object as bound.
        void ForgetTexture(GLuint texture);
        void ForgetBuffer(GLuint buffer);
        void ForgetFramebuffer(GLuint fbo);
        // Sets one attribute's pointer (+ divisor + enable) when it differs from what GL holds.
        // `instancedArrays`: the context has ANGLE_instanced_arrays (the divisor call exists).
        void SetAttrib(GLuint location, GLuint buffer, uint64_t offset, GLsizei stride, GLint size, GLenum type,
                       GLboolean normalized, GLuint divisor, bool instancedArrays);
        // Disables every enabled attribute NOT in `usedMask` (bit n = location n).
        void DisableUnusedAttribs(uint32_t usedMask);

        void OnRecordNative();   // a native callback may have changed anything: forget it all
        void Reset();

        void BeginFrameCounters() { m_skips = 0; }
        uint32_t SkipsThisFrame() const { return m_skips; }
        const Pipeline& Current() const { return m_pipe; }
        const Attrib& AttribAt(uint32_t i) const { return m_attribs[i]; }
        GLuint BoundProgram() const { return m_pipe.program; }

        private:
        void Enable(GLenum cap, bool want);

        Pipeline m_pipe;
        uint32_t m_skips = 0;
        GLuint m_framebuffer = 0;
        GLuint m_arrayBuffer = 0, m_elementBuffer = 0;
        GLuint m_activeUnit = 0;
        std::array<GLuint, 16> m_boundTexture{};
        std::array<GLenum, 16> m_boundTarget{};
        std::array<Attrib, kMaxAttribs> m_attribs{};
        bool m_attribsUnknown = false; // after a native callback the GL enable bits are unknown
        GLint m_scissor[4] = {0, 0, 0, 0};
        bool m_scissorSet = false;
        GLfloat m_viewport[4] = {0, 0, 0, 0};
        bool m_viewportSet = false;
    };
}
