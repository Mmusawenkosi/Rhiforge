// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "RHI/FrameSpikeMeter.hpp"
#include "RHI/BlobCache.hpp"
#include "RHI/Device.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/opengl/GLCommon.hpp"
#include "RHI/opengl/GLStateCache.hpp"

#include "RHI/NativeWindow.hpp"

namespace rhi::Gl {
    class GLCommandList;
    class GLSwapchain;

    // Throws std::runtime_error if no usable GL context can be created on the window (the legacy
    // renderer's context loop: ES 3.2 -> 3.0 on mobile / browser, 3.3 core on desktop).
    std::unique_ptr<IDevice> CreateGLDevice(const DeviceConfig& config, NativeWindow& window);

    // The OpenGL / OpenGL ES RHI device.
    //
    //   * Bind groups are emulated: a group is a list of {binding, UBO range | texture | sampler}
    //     applied through the state cache (glBindBufferRange / texture units) at SetBindGroup time.
    //   * Pipelines are linked programs: the pipeline owns the program plus a raster / depth /
    //     blend / vertex-layout block that SetPipeline diffs against the state cache.
    //   * Slot assignment (GL 3.3 / ES 3.0 have no layout(binding=)) is done after link by parsing
    //     the GLSL sources for `layout(std140) uniform NAME { ... }` blocks and
    //     `uniform sampler2D NAME;` declarations, in declaration order: the K-th UBO block of the
    //     sources is the K-th UniformBuffer binding of the pipeline layout (same for samplers),
    //     exactly the reflection the .tshader pack formalizes.
    //   * GL objects are destroyed immediately on Destroy(): the GL spec deletes an in-use object
    //     only once nothing references it, so no deferred queue is needed (FramesInFlight() == 1).
    // Entry points above the 3.3 / ES 3.0 baseline, loaded at device creation (null = unsupported;
    // caps reports false, so the RHI never calls through a null pointer).
    struct GlHooks {
        Fn_DrawArraysIndirect drawArraysIndirect = nullptr;
        Fn_DrawElementsIndirect drawElementsIndirect = nullptr;
        Fn_MultiDrawElementsIndirect multiDrawElementsIndirect = nullptr;
        Fn_DispatchCompute dispatchCompute = nullptr;
        Fn_DispatchComputeIndirect dispatchComputeIndirect = nullptr;
        Fn_MemoryBarrier memoryBarrier = nullptr;
        Fn_GetProgramResourceIndex getProgramResourceIndex = nullptr;
        Fn_ShaderStorageBlockBinding shaderStorageBlockBinding = nullptr;
        // Context-loss polling and KHR_debug.
        Fn_PushDebugGroup pushDebugGroup = nullptr;
        Fn_PopDebugGroup popDebugGroup = nullptr;
        Fn_ObjectLabel objectLabel = nullptr;
        Fn_GetGraphicsResetStatus getGraphicsResetStatus = nullptr;
        // Query objects (GL 3.3 core; null on the ES 3.0 baseline).
        Fn_GenQueries genQueries = nullptr;
        Fn_DeleteQueries deleteQueries = nullptr;
        Fn_QueryCounter queryCounter = nullptr;
        Fn_GetQueryObjectui64v getQueryObjectui64v = nullptr;
    };

    class GLDevice final : public IDevice {
        public:
        explicit GLDevice(const DeviceConfig& config, NativeWindow& window);
        ~GLDevice() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::OpenGL; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;
        NativeDeviceHandles GetNativeHandles() const override;
    NativeTextureHandles GetTextureNative(TextureHandle texture) const override;

        BufferHandle CreateBuffer(const BufferDesc&, std::span<const std::byte> initialData = {}) override;
        TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initialData = {}) override;
        SamplerHandle CreateSampler(const SamplerDesc&) override;
        ShaderHandle CreateShader(const ShaderDesc&) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc&) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc&) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc&) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc&) override;

        void Destroy(BufferHandle h) override { Retire(m_buffers, h); }
        void Destroy(TextureHandle h) override { Retire(m_textures, h); }

        // The native GL texture name of a texture (0 for the default framebuffer / invalid handles).
        // For interop, CPU readback and the parity harness; no ownership transfer.
        uint32_t GetNativeTextureHandle(TextureHandle h) {
            TextureRec* rec = m_textures.Get(h);
            return rec ? rec->texture : 0;
        }
        void Destroy(SamplerHandle h) override { Retire(m_samplers, h); }
        void Destroy(ShaderHandle h) override { Retire(m_shaders, h); }
        void Destroy(BindLayoutHandle h) override { Retire(m_bindLayouts, h); }
        void Destroy(PipelineLayoutHandle h) override { Retire(m_pipelineLayouts, h); }
        void Destroy(BindGroupHandle h) override { Retire(m_bindGroups, h); }
        void Destroy(PipelineHandle h) override { Retire(m_pipelines, h); }
        void Destroy(ComputePipelineHandle h) override { Retire(m_computePipelines, h); }
        void Destroy(QueryPoolHandle h) override { Retire(m_queryPools, h); }

        // Query pools. Timestamps are glQueryCounter(GL_TIMESTAMP) — GL 3.3 core, the exact
        // point-write WriteTimestamp means. Pipeline statistics have no GL equivalent
        // (caps.pipelineStatistics stays false; validation refuses such a pool's creation).
        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery = 0, uint32_t count = 0) override;
        void ResetQueryPool(QueryPoolHandle h) override;

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        void WriteTextureMip(TextureHandle, uint32_t mip, std::span<const std::byte> data) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;
        DeviceStats GetStats() const override;

        // Loss / leak diagnostics
        // GL context loss (a driver reset): BeginFrame polls glGetGraphicsResetStatus when the
        // extension is present; a reset turns into the same sticky-loss contract as the other
        // backends (frames skipped until the renderer is rebuilt).
        bool IsDeviceLost() const override { return m_contextLost; }
        void InjectDeviceLossForTesting() override { m_contextLost = true; }
        std::vector<std::string> DescribeLiveResources() const override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void EndFrame() override;
        void WaitIdle() override;

        uint32_t FramesInFlight() const override { return 1; }
        uint64_t FrameIndex() const override { return m_frameIndex; }
        bool IsEsClass() const override { return m_gles; } // The ES-class caps rule (IDevice)

        // backend-internal (command list, swapchain, UI backend)
        NativeWindow& GetWindow() const { return m_window; }
        GLStateCache& State() { return m_state; }
        bool IsGLES() const { return m_gles; }
        // KHR_debug entry points (null when the extension is absent).
        Fn_PushDebugGroup PushDebugGroupFn() const { return m_glPushDebugGroup; }
        Fn_PopDebugGroup PopDebugGroupFn() const { return m_glPopDebugGroup; }
        Fn_ObjectLabel ObjectLabelFn() const { return m_glObjectLabel; }
        // The point-write the command list replays WriteTimestamp with.
        Fn_QueryCounter QueryCounterFn() const { return m_glQueryCounter; }

        struct BufferRec {
            GLuint buffer = 0;
            GLenum target = GL_ARRAY_BUFFER;
            uint64_t size = 0;
            BufferUsage usage = BufferUsage::None;
            MemoryType memory = MemoryType::GpuOnly;
        };
        struct TextureRec {
            GLuint texture = 0;             // 0 = the window's default framebuffer
            TextureDesc desc;
            bool external = false;          // the default framebuffer: owned by the window, never deleted
        };
        struct SamplerRec { GLuint sampler = 0; };
        struct ShaderRec { GLuint shader = 0; ShaderStage stage = ShaderStage::Vertex; std::string source; };
        struct BindLayoutRec { BindLayoutDesc desc; };
        struct PipelineLayoutRec { PipelineLayoutDesc desc; };
        struct BindGroupRec {
            BindLayoutHandle layout;
            struct Entry {
                uint32_t binding = 0;
                BufferHandle buffer;
                uint64_t offset = 0, size = 0; // dynamic UBO: offset from the group + the per-draw offset
                TextureHandle texture;
                SamplerHandle sampler;
            };
            std::vector<Entry> entries;
        };
        // One (set, binding) of the pipeline layout mapped onto its GL slot after link.
        struct SlotEntry {
            uint32_t set = 0, binding = 0;
            BindingType type = BindingType::UniformBuffer;
            uint32_t slot = 0; // UBO binding point / texture unit
            // SampledTexture slots only: the layout's static sampler that must filter this unit
            // (GL has no descriptor sets — the Sampler binding's object has to be bound to the
            // SAME texture unit the shader's sampler2D reads, not to its own slot). Null = none.
            SamplerHandle staticSampler;
            // Non-static Sampler bindings only: true when the binding shares the paired
            // SampledTexture's unit (the bind group's sampler replaces the static one there),
            // false when it owns its unit (standalone sampler, no texture in its set).
            bool pairedSampler = false;
        };
        struct PipelineRec {
            GLuint program = 0;
            GLStateCache::Pipeline state; // the block SetPipeline diffs against the cache
            std::vector<SlotEntry> slots; // the pipeline layout flattened onto GL slots
            std::vector<VertexLayout> vertexLayouts; // for the VAO cache
            bool hasPushBlock = false; // The program declares the TitanPush block (kPushBindingGL)
        };
        // Compute pipelines share the program/slot model (no raster / vertex block).
        struct ComputePipelineRec {
            GLuint program = 0;
            std::vector<SlotEntry> slots;
            bool hasPushBlock = false; // Dispatches bind the emulated TitanPush ring as draws do
        };
        // One GL query object per slot of a timestamps pool.
        struct QueryPoolRec {
            QueryPoolDesc desc;
            std::vector<GLuint> queries; // one GL query per slot
        };

        BufferRec* GetBuffer(BufferHandle h) { return m_buffers.Get(h); }
        TextureRec* GetTexture(TextureHandle h) { return m_textures.Get(h); }
        SamplerRec* GetSampler(SamplerHandle h) { return m_samplers.Get(h); }
        ShaderRec* GetShader(ShaderHandle h) { return m_shaders.Get(h); }
        PipelineRec* GetPipeline(PipelineHandle h) { return m_pipelines.Get(h); }
        ComputePipelineRec* GetComputePipeline(ComputePipelineHandle h) { return m_computePipelines.Get(h); }
        QueryPoolRec* GetQueryPool(QueryPoolHandle h) { return m_queryPools.Get(h); }
        BindGroupRec* GetBindGroup(BindGroupHandle h) { return m_bindGroups.Get(h); }
        BindLayoutRec* GetBindLayout(BindLayoutHandle h) { return m_bindLayouts.Get(h); }
        PipelineLayoutRec* GetPipelineLayout(PipelineLayoutHandle h) { return m_pipelineLayouts.Get(h); }

        // the dynamically loaded entry points above the 3.3 baseline (null when unsupported)
        // The command list reads these for indirect draws and compute dispatches; caps reports
        // false when a pointer is missing, so a null call can never happen through the RHI.
        Fn_DrawArraysIndirect DrawArraysIndirectFn() const { return m_glDrawArraysIndirect; }
        Fn_DrawElementsIndirect DrawElementsIndirectFn() const { return m_glDrawElementsIndirect; }
        Fn_MultiDrawElementsIndirect MultiDrawElementsIndirectFn() const { return m_glMultiDrawElementsIndirect; }
        Fn_DispatchCompute DispatchComputeFn() const { return m_glDispatchCompute; }
        Fn_DispatchComputeIndirect DispatchComputeIndirectFn() const { return m_glDispatchComputeIndirect; }
        Fn_MemoryBarrier MemoryBarrierFn() const { return m_glMemoryBarrier; }
        uint32_t GlMajor() const { return m_glMajor; }
        uint32_t GlMinor() const { return m_glMinor; }

        // VAO cache: (pipeline, vertex buffers, index buffer) -> one configured VAO
        // GL captures vertex attrib pointers AND the element buffer binding in the VAO, so a mesh
        // drawn with a pipeline gets one VAO, configured on first use and reused after.
        GLuint VaoFor(PipelineHandle pipeline, const std::vector<BufferHandle>& vertex,
                       const std::vector<uint64_t>& vertexOffsets, BufferHandle index);

        // FBO cache: offscreen render-pass attachments -> one framebuffer
        // The window's default framebuffer cannot be attached to an FBO, so passes into the
        // swapchain's back buffer render directly (binding 0). Every other attachment set gets an
        // FBO, created on first use and reused while the same textures are attached.
        GLuint FboFor(const std::vector<TextureHandle>& colors, TextureHandle depth);

        // Push constants: the streaming uniform buffer the emulated TitanPush block reads
        // (256-byte slots, written by SetPushConstants at replay, bound at kPushBindingGL).
        GLuint PushRing();

        // The swapchain registers the default framebuffer as texture handle 0's object (external).
        TextureHandle RegisterBackBuffer(const TextureDesc& desc);
        void UnregisterBackBuffer(TextureHandle h) { m_textures.Free(h); }
        // The swapchain reports how long it sat blocked in SwapBuffers, so a vsync wait is not counted as CPU work.
        void NotePresentWait(double ms) { m_spikes.NotePresent(ms); }

        private:
        template <typename Tag, typename T>
        void Retire(HandlePool<Tag, T>& pool, Handle<Tag> h) {
            std::optional<T> rec = pool.Take(h);
            if (!rec) return;
            DeleteNow(*rec);
            DropVaosTouching(h);
        }

        void DeleteNow(const BufferRec& r);
        void DeleteNow(const TextureRec& r);
        void DeleteNow(const SamplerRec& r);
        void DeleteNow(const ShaderRec& r);
        void DeleteNow(const BindLayoutRec&) {}
        void DeleteNow(const PipelineLayoutRec&) {}
        void DeleteNow(const BindGroupRec&) {}
        void DeleteNow(const PipelineRec& r);
        void DeleteNow(const ComputePipelineRec& r);
        void DeleteNow(const QueryPoolRec& r); // deletes the pool's GL query objects

        // VAO / FBO caches must drop entries whose objects died. Only buffers, pipelines and
        // textures can appear in a cache key; the other handle kinds do nothing.
        void DropVaosTouching(Handle<BufferTag>) { m_vaos.clear(); }
        void DropVaosTouching(Handle<PipelineTag>) { m_vaos.clear(); }
        void DropVaosTouching(Handle<TextureTag>) { m_fbos.clear(); } // a texture may be an attachment
        template <typename OtherTag>
        void DropVaosTouching(Handle<OtherTag>) {} // samplers / shaders / layouts / groups

        void CreateContext(bool vsync);
        void SetupDebugOutput();
        void ReportGlErrors(const char* operation);
        void FillCaps();
        void UploadTextureLevel0(TextureRec& rec, std::span<const std::byte> data, uint32_t level, uint32_t width, uint32_t height);
        void BindBufferTemp(GLenum target, GLuint buffer);
        // Shared by CreateRenderPipeline / CreateComputePipeline: assigns the (set, binding) pairs of
        // the pipeline layout onto GL's UBO binding points, SSBO binding points and texture units
        // (declaration-order convention, see ParseGlSlots) and tells the program where each lives.
        bool AssignProgramSlots(GLuint program, const PipelineLayoutRec* layout, const std::vector<std::string>& sources,
                                std::vector<SlotEntry>& outSlots);

        // Push constants: the streaming uniform buffer the emulated TitanPush block reads
        // (256-byte slots, written by SetPushConstants at replay, bound at kPushBindingGL).
        // (declaration moved next to FboFor: the command list calls it)
        GLuint m_pushRing = 0;

        NativeWindow& m_window;
        bool m_debugValidation = false;
        bool m_gles = false;
        bool m_contextLost = false;     // A GL driver reset was seen (sticky)
        uint32_t m_glMajor = 0, m_glMinor = 0;
        uint64_t m_frameIndex = 0;
        DeviceCaps m_caps;
        Fn_DrawArraysIndirect m_glDrawArraysIndirect = nullptr;
        Fn_DrawElementsIndirect m_glDrawElementsIndirect = nullptr;
        Fn_MultiDrawElementsIndirect m_glMultiDrawElementsIndirect = nullptr;
        Fn_DispatchCompute m_glDispatchCompute = nullptr;
        Fn_DispatchComputeIndirect m_glDispatchComputeIndirect = nullptr;
        Fn_MemoryBarrier m_glMemoryBarrier = nullptr;
        Fn_GetProgramResourceIndex m_glGetProgramResourceIndex = nullptr;
        Fn_ShaderStorageBlockBinding m_glShaderStorageBlockBinding = nullptr;
        // KHR_debug entry points (null on GLES 3.0 / WebGL2 without the extension).
        Fn_PushDebugGroup m_glPushDebugGroup = nullptr;
        Fn_PopDebugGroup m_glPopDebugGroup = nullptr;
        Fn_ObjectLabel m_glObjectLabel = nullptr;
        Fn_DebugMessageCallback m_glDebugMessageCallback = nullptr;
        // glGetGraphicsResetStatus (ARB_robustness / GLES); null = no loss detection.
        Fn_GetGraphicsResetStatus m_glGetGraphicsResetStatus = nullptr;

        HandlePool<BufferTag, BufferRec> m_buffers;
        HandlePool<TextureTag, TextureRec> m_textures;
        HandlePool<SamplerTag, SamplerRec> m_samplers;
        HandlePool<ShaderTag, ShaderRec> m_shaders;
        HandlePool<BindLayoutTag, BindLayoutRec> m_bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRec> m_pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRec> m_bindGroups;
        HandlePool<PipelineTag, PipelineRec> m_pipelines;
        HandlePool<ComputePipelineTag, ComputePipelineRec> m_computePipelines;
        HandlePool<QueryPoolTag, QueryPoolRec> m_queryPools;
        // Query entry points (GL 3.3 core; null keeps caps.timestampQueries false)
        Fn_GenQueries m_glGenQueries = nullptr;
        Fn_DeleteQueries m_glDeleteQueries = nullptr;
        Fn_QueryCounter m_glQueryCounter = nullptr;

        // Program binaries (GL 4.1 / ARB_get_program_binary). All null = no cache.
        using Fn_GetProgramBinary = void (*)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
        using Fn_ProgramBinary = void (*)(GLuint, GLenum, const void*, GLsizei);
        using Fn_ProgramParameteri = void (*)(GLuint, GLenum, GLint);
        Fn_GetProgramBinary m_glGetProgramBinary = nullptr;
        Fn_ProgramBinary m_glProgramBinary = nullptr;
        Fn_ProgramParameteri m_glProgramParameteri = nullptr;
        BlobCache m_programCache;
        std::string m_programCachePath;
        uint64_t m_programCacheIdentity = 0;
        void OpenProgramCache(const std::string& basePath);
        GLuint LoadCachedProgram(uint64_t key); // 0 = not cached, or the driver refused it
        void StoreProgram(uint64_t key, GLuint program);
        void HintRetrievable(GLuint program);
        Fn_GetQueryObjectui64v m_glGetQueryObjectui64v = nullptr;

        // VAO cache (keys are handle values; entries vanish when any handle is destroyed)
        struct VaoKey {
            uint32_t pipeline = 0;
            std::vector<uint32_t> vertices;
            std::vector<uint64_t> vertexOffsets;
            uint32_t index = 0;
        };
        struct VaoKeyLess {
            bool operator()(const VaoKey& a, const VaoKey& b) const {
                if (a.pipeline != b.pipeline) return a.pipeline < b.pipeline;
                if (a.vertices != b.vertices) return a.vertices < b.vertices;
                if (a.vertexOffsets != b.vertexOffsets) return a.vertexOffsets < b.vertexOffsets;
                return a.index < b.index;
            }
        };
        std::map<VaoKey, GLuint, VaoKeyLess> m_vaos;

        // FBO cache: color texture ids (+ depth) -> framebuffer
        std::map<std::vector<uint32_t>, GLuint> m_fbos;

        GLStateCache m_state;
        FrameSpikeMeter m_spikes; // logs frames whose CPU time ran over budget
    };
}
