// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "RHI/FrameSpikeMeter.hpp"
#include "RHI/Device.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/webgl1/GL1Common.hpp"
#include "RHI/webgl1/GL1Convert.hpp"
#include "RHI/webgl1/GL1Reflect.hpp"
#include "RHI/webgl1/GL1State.hpp"

#include "RHI/NativeWindow.hpp"

namespace rhi::Gl1 {
    class GL1CommandList;
    class GL1Swapchain;

    // Throws std::runtime_error when the browser (or GL driver) offers no WebGL 1.0 context.
    std::unique_ptr<IDevice> CreateGL1Device(const DeviceConfig& config, NativeWindow& window);

    // The RHI device for WebGL 1.0 / OpenGL ES 2.0 - the last-resort browser renderer for devices
    // without WebGL 2 (old phones, locked-down corporate browsers). It implements the whole
    // IDevice contract; what ES 2.0 cannot do natively is emulated (see GL1Common.hpp), what it
    // cannot do at all is reported through DeviceCaps and refused at creation:
    //   no compute / storage buffers / indirect draws / MSAA / queries / 3D + array textures /
    //   integer vertex attributes. Optional features follow the extension string (instancing,
    //   depth textures, MRT, half-float, 32-bit indices, S3TC / ASTC, anisotropy).
    class GL1Device final : public IDevice {
        public:
        GL1Device(const DeviceConfig& config, NativeWindow& window);
        ~GL1Device() override;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::WebGL1; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;
        NativeDeviceHandles GetNativeHandles() const override;
        NativeTextureHandles GetTextureNative(TextureHandle texture) const override;
        bool IsEsClass() const override { return true; }

        BufferHandle CreateBuffer(const BufferDesc&, std::span<const std::byte> initialData = {}) override;
        TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initialData = {}) override;
        SamplerHandle CreateSampler(const SamplerDesc&) override;
        ShaderHandle CreateShader(const ShaderDesc&) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc&) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc&) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc&) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc&) override; // always {}: no compute in ES 2.0

        void Destroy(BufferHandle h) override { Retire(m_buffers, h); }
        void Destroy(TextureHandle h) override { Retire(m_textures, h); }
        void Destroy(SamplerHandle h) override { Retire(m_samplers, h); }
        void Destroy(ShaderHandle h) override { Retire(m_shaders, h); }
        void Destroy(BindLayoutHandle h) override { Retire(m_bindLayouts, h); }
        void Destroy(PipelineLayoutHandle h) override { Retire(m_pipelineLayouts, h); }
        void Destroy(BindGroupHandle h) override { Retire(m_bindGroups, h); }
        void Destroy(PipelineHandle h) override { Retire(m_pipelines, h); }
        void Destroy(ComputePipelineHandle) override {}

        void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle, std::span<const std::byte> data) override;
        void WriteTextureMip(TextureHandle, uint32_t mip, std::span<const std::byte> data) override;
        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;
        DeviceStats GetStats() const override;

        // Context loss: polled once per frame (Emscripten: emscripten_is_webgl_context_lost) and
        // injectable for tests; same sticky contract as the other backends.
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

        // ---- backend-internal (command list, swapchain) ---------------------------------------------
        NativeWindow& GetWindow() const { return m_window; }
        GL1State& State() { return m_state; }
        const Gl1Features& Features() const { return m_features; }

        struct BufferRec {
            GLuint buffer = 0;                  // GL object for Vertex / Index buffers (0 = CPU-only)
            GLenum target = GL_ARRAY_BUFFER;    // ARRAY or ELEMENT_ARRAY (a WebGL buffer keeps ONE target forever)
            uint64_t size = 0;
            BufferUsage usage = BufferUsage::None;
            MemoryType memory = MemoryType::GpuOnly;
            bool hasShadow = false;             // CPU copy kept: Uniform (the UBO emulation), CopySrc, Readback, Index without OES_element_index_uint
            std::vector<std::byte> shadow;
            uint64_t version = 1;               // bumped by every write: the uniform uploader's fast path
            // 32-bit index buffers on a context without OES_element_index_uint: a derived 16-bit GL buffer
            GLuint index16 = 0;
            uint64_t index16Version = 0;
            bool index16Valid = false;          // false: an index >= 65536 exists, draws are refused
        };
        struct TextureRec {
            GLuint texture = 0;                 // texture object (0 = renderbuffer / default framebuffer)
            GLuint renderbuffer = 0;            // depth / stencil attachment that is never sampled
            GLenum target = GL_TEXTURE_2D;
            TextureDesc desc;
            Gl1TexFormat format;
            uint32_t levels = 1;                // levels actually allocated (NPOT collapses to 1)
            bool npot = false;
            bool external = false;              // the default framebuffer
            // Sampler parameter shadow (WebGL 1.0 has no sampler objects): what GL currently holds.
            GLenum appliedMin = 0, appliedMag = 0, appliedWrapS = 0, appliedWrapT = 0;
            float appliedAniso = 1.0f;
        };
        struct SamplerRec {
            FilterMode minFilter = FilterMode::Linear, magFilter = FilterMode::Linear, mipFilter = FilterMode::Linear;
            AddressMode addressU = AddressMode::Repeat, addressV = AddressMode::Repeat;
            float maxAnisotropy = 1.0f;
        };
        struct ShaderRec { ShaderStage stage = ShaderStage::Vertex; std::string source; };
        struct BindLayoutRec { BindLayoutDesc desc; };
        struct PipelineLayoutRec { PipelineLayoutDesc desc; };
        struct BindGroupRec {
            BindLayoutHandle layout;
            struct Entry {
                uint32_t binding = 0;
                BufferHandle buffer;
                uint64_t offset = 0, size = 0;
                TextureHandle texture;
                SamplerHandle sampler;
            };
            std::vector<Entry> entries;
        };
        // One (set, binding) of the pipeline layout mapped onto its GL resource after link.
        struct SlotEntry {
            uint32_t set = 0, binding = 0;
            BindingType type = BindingType::UniformBuffer;
            uint32_t unit = 0;                  // SampledTexture / Sampler: the texture unit
            int32_t block = -1;                 // UniformBuffer: index into PipelineRec::blocks (-1: the program does not declare it)
            SamplerHandle staticSampler;        // SampledTexture: the layout's static sampler for this unit
            bool pairedSampler = false;         // Sampler binding that overrides the previous SampledTexture's sampler
            bool dynamic = false;               // UniformBuffer with a dynamic offset (consumes one offset per set, in binding order)
        };
        // Per-program upload state of one uniform block: what GL's uniforms currently hold.
        struct BlockState {
            UniformBlock block;                 // members carry their link-time locations
            std::vector<std::byte> last;        // the bytes last uploaded (size = block.size)
            bool valid = false;
            uint32_t sourceBuffer = 0;          // fast path: same buffer + offset + version -> nothing to do
            uint64_t sourceOffset = 0, sourceVersion = 0;
        };
        struct AttribPlan {
            uint32_t location = 0, slot = 0;
            GLint size = 4;
            GLenum type = GL_FLOAT;
            GLboolean normalized = GL_FALSE;
            uint32_t offset = 0;
            GLuint divisor = 0;
            GLsizei stride = 0;
        };
        struct PipelineRec {
            GLuint program = 0;
            GL1State::Pipeline state;
            std::vector<SlotEntry> slots;
            std::vector<BlockState> blocks;
            std::vector<VertexLayout> vertexLayouts;
            std::vector<AttribPlan> attribs;
            uint32_t usedAttribMask = 0;
            bool usesVertexId = false;
            uint32_t vertexIdLocation = 0;
            int32_t pushBlock = -1;             // index of the TitanPush block in `blocks` (-1: none)
        };

        BufferRec* GetBuffer(BufferHandle h) { return m_buffers.Get(h); }
        TextureRec* GetTexture(TextureHandle h) { return m_textures.Get(h); }
        SamplerRec* GetSampler(SamplerHandle h) { return m_samplers.Get(h); }
        PipelineRec* GetPipeline(PipelineHandle h) { return m_pipelines.Get(h); }
        BindGroupRec* GetBindGroup(BindGroupHandle h) { return m_bindGroups.Get(h); }

        // FBO cache: attachment set -> framebuffer (offscreen passes). The default framebuffer is bound directly.
        GLuint FboFor(const std::vector<TextureHandle>& colors, TextureHandle depth);
        // The ring of float ids 0..N-1 the gl_VertexID emulation reads (grown on demand; 0 on failure).
        GLuint VertexIdBuffer(uint32_t count);
        // The internal fullscreen program of BlitTexture (compiled on first use; 0 on failure).
        GLuint BlitProgram(GLint& uvTransformLocation);
        GLuint BlitTriangleBuffer();

        // Applies a sampler's filter / wrap state to `rec` (which must be bound on the active unit).
        void ApplySampling(TextureRec& rec, const SamplerRec* sampler);
        // Uploads one block's members into GL uniforms from `data` (std140 bytes, `available` of them).
        void UploadBlock(PipelineRec& pipe, BlockState& state, const std::byte* data, uint64_t available);

        TextureHandle RegisterBackBuffer(const TextureDesc& desc);
        void UnregisterBackBuffer(TextureHandle h) { m_textures.Free(h); }
        // The swapchain reports how long it sat blocked in SwapBuffers, so a vsync wait is not counted as CPU work.
        void NotePresentWait(double ms) { m_spikes.NotePresent(ms); }

        uint32_t MaxVertexAttribs() const { return m_maxVertexAttribs; }
        // Uploads (sub = true: a region) one mip level / cube face of `rec`; whole levels only for compressed formats.
        bool UploadLevel(TextureRec& rec, uint32_t level, uint32_t face, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         const void* data, size_t bytes, bool sub);
        // The GL buffer + GL index type to draw `rec` with: a 32-bit buffer on a context without
        // OES_element_index_uint resolves to its derived 16-bit copy. Returns 0 when the draw must be skipped.
        GLuint ResolveIndexBuffer(BufferRec& rec, IndexType type, GLenum& glType);

        private:
        template <typename Tag, typename T>
        void Retire(HandlePool<Tag, T>& pool, Handle<Tag> h) {
            std::optional<T> rec = pool.Take(h);
            if (!rec) return;
            DeleteNow(*rec);
            AfterDelete(h);
        }
        void DeleteNow(const BufferRec& r);
        void DeleteNow(const TextureRec& r);
        void DeleteNow(const SamplerRec&) {}
        void DeleteNow(const ShaderRec&) {}
        void DeleteNow(const BindLayoutRec&) {}
        void DeleteNow(const PipelineLayoutRec&) {}
        void DeleteNow(const BindGroupRec&) {}
        void DeleteNow(const PipelineRec& r);
        void AfterDelete(Handle<TextureTag>) { DropFbos(); }
        template <typename OtherTag>
        void AfterDelete(Handle<OtherTag>) {}
        void DropFbos();

        void CreateContext(bool vsync);
        void FillCaps();
        bool AllocateTexture(TextureRec& rec, std::span<const std::byte> initial);
        void RebuildIndex16(BufferRec& rec);
        bool AssignProgramSlots(PipelineRec& rec, const PipelineLayoutRec* layout, const ShaderReflection& refl);

        NativeWindow& m_window;
        bool m_contextLost = false;
        uint64_t m_frameIndex = 0;
        uint32_t m_maxVertexAttribs = 8;
        uint32_t m_vertexIdCapacity = 0;
        GLuint m_vertexIdBuffer = 0;
        GLuint m_blitProgram = 0, m_blitTriangle = 0;
        GLint m_blitUvLocation = -1;
        DeviceCaps m_caps;
        Gl1Features m_features;
        std::string m_extensions, m_vendor, m_renderer, m_version;

        HandlePool<BufferTag, BufferRec> m_buffers;
        HandlePool<TextureTag, TextureRec> m_textures;
        HandlePool<SamplerTag, SamplerRec> m_samplers;
        HandlePool<ShaderTag, ShaderRec> m_shaders;
        HandlePool<BindLayoutTag, BindLayoutRec> m_bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRec> m_pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRec> m_bindGroups;
        HandlePool<PipelineTag, PipelineRec> m_pipelines;

        struct FboRec { GLuint fbo = 0; std::vector<GLuint> ownedRenderbuffers; };
        std::map<std::vector<uint32_t>, FboRec> m_fbos;

        GL1State m_state;
        FrameSpikeMeter m_spikes; // logs frames whose CPU time ran over budget
    };
}
