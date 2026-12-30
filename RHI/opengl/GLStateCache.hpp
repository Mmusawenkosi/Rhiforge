// SPDX-License-Identifier: Apache-2.0
#pragma once

// The GL backend's state cache: SetPipeline diffs against this so redundant GL calls vanish,
// as docs/RHI_ARCHITECTURE.md §6 promises ("RenderPipeline = linked program + VAO layout +
// raster/depth/blend block. SetPipeline diffs against a state cache").
//
// The fake-GL tests assert exactly which gl* calls each RHI call produces, so a missing diff
// (a redundant call going through) is a test failure, not just a performance loss.

#include <array>
#include <cstdint>

#include "RHI/opengl/GLCommon.hpp"
#include "RHI/opengl/GLConvert.hpp"

namespace rhi::Gl {
    class GLStateCache {
        public:
            // Everything GL has that the RHI sets. Defaults are GL's own defaults, so a fresh
            // context needs no calls to reach them.
            struct Pipeline {
                GLuint program = 0;
                GLenum topology = GL_TRIANGLES;
                GLenum cullMode = GL_NONE;
                GLenum frontFace = GL_CCW;
                bool depthTest = false;
                bool depthWrite = true;
                GLenum depthFunc = GL_LESS;
                // Stencil (M0): one reference for both faces, separate front/back test state.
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
                // VAO attribute state (one attribute table, as in the vertex layout)
                std::array<GLuint, 16> attribEnabled{};   // 0 = not set up by any pipeline
                std::array<GLint, 16> attribSize{};
                std::array<GLenum, 16> attribType{};
                std::array<GLboolean, 16> attribNormalized{};
                std::array<GLuint, 16> attribOffset{};
                std::array<GLuint, 16> attribDivisor{};
                GLsizei stride = 0;
                uint32_t attribCount = 0;
            };

            // Emits the GL calls that move the context from the cached state to `next`.
            void ApplyPipeline(const Pipeline& next);

            // glClear is filtered by the depth / stencil / colour write masks and the scissor test.
            // A pipeline that left depthWrite off (UI, text, transparent sprites) would turn the NEXT
            // pass's depth clear into a silent no-op and last frame's depth would pollute the sort.
            // Called right before glClear: it makes the masks / scissor clear-friendly, and only emits
            // GL calls when the cached state actually differs (a default context emits none).
            void PrepareForClear();
            void DisableScissor();

            // M0 stencil: a new reference re-issues the (front/back) stencil funcs with it; GL has
            // no standalone reference call, the func carries the ref.
            void SetStencilReference(GLuint reference);

            // Bind-group application (UBO / SSBO ranges + texture units). Kept here so the cache can
            // skip re-binding the same range / texture. `target` is the texture's own binding target
            // (a cube binds to GL_TEXTURE_CUBE_MAP, an array to GL_TEXTURE_2D_ARRAY, ...).
            void BindUniformRange(GLuint binding, GLuint buffer, GLuint64 offset, GLuint64 size);
            void BindStorageRange(GLuint binding, GLuint buffer, GLuint64 offset, GLuint64 size); // GL 4.3+ SSBOs
            void BindTextureUnit(GLuint unit, GLuint texture, GLuint sampler, GLenum target);
            // Sampler-only update for a unit whose texture binding stays untouched (a paired
            // non-static Sampler binding filters its texture's unit with the group's sampler).
            void BindUnitSampler(GLuint unit, GLuint sampler);

            // Scissor / viewport: scissor must be re-issued per pass (GL scissors persist,
            // the RHI resets pass state like WebGPU does).
            void SetScissor(GLint x, GLint y, GLsizei w, GLsizei h);
            void SetViewport(GLfloat x, GLfloat y, GLfloat w, GLfloat h);

            // The cache forgets what a RecordNative callback (the ImGui GL backend) may have
            // changed behind its back: the program, UBO ranges, texture / sampler bindings and the
            // viewport / scissor. Raster / depth / blend state is NOT forgotten: imgui_impl_opengl3
            // pushes and restores its own GL state, so the pipeline block survives.
            void OnRecordNative();
            void Reset(); // full reset: the context was destroyed / a test wants a clean slate

            // ---- Phase 5: skip counters ------------------------------------------------------------------
            // GL calls this frame's diffs avoided (redundant binds, state already correct). Reset
            // per frame by BeginFrameCounters(); the stats overlay reads SkipsThisFrame().
            void BeginFrameCounters() { m_skipsThisFrame = 0; }
            uint32_t SkipsThisFrame() const { return m_skipsThisFrame; }

            // ---- inspection (the fake GL tests read these directly)
            const Pipeline& Current() const { return m_pipe; }

        private:
        void Enable(GLenum cap, bool want);
        void ApplyBlend(const Pipeline& next);
        void ApplyDepth(const Pipeline& next);
        void ApplyStencil(const Pipeline& next);
        void ApplyRaster(const Pipeline& next);
        void ApplyAttribs(const Pipeline& next);

            Pipeline m_pipe;
            uint32_t m_skipsThisFrame = 0; // Phase 5: GL calls the diffs skipped this frame

            // Bind-group state (set index -> binding state)
            std::array<GLuint, 16> m_boundUboBinding{};      // binding -> buffer, 0 = unbound
            std::array<GLuint64, 16> m_boundUboOffset{};
            std::array<GLuint64, 16> m_boundUboSize{};
            std::array<GLuint, 16> m_boundSsboBinding{};     // the SSBO namespace has its own indices
            std::array<GLuint64, 16> m_boundSsboOffset{};
            std::array<GLuint64, 16> m_boundSsboSize{};
        std::array<GLuint, 16> m_boundTexture{};        // unit -> texture, 0 = unbound
        std::array<GLenum, 16> m_boundTextureTarget{}; // unit -> the target it is bound to (2D / cube / array / 3D)
        std::array<GLuint, 16> m_boundSampler{};        // unit -> sampler object
            GLint m_scissor[4] = {0, 0, 0, 0};
            bool m_scissorSet = false;
            GLfloat m_viewport[4] = {0, 0, 0, 0};
            bool m_viewportSet = false;
    };
}
