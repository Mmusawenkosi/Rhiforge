// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "RHI/Handle.hpp"
#include "RHI/Types.hpp"

namespace rhi {
    // `name` fields must point at storage that outlives the call (string literals in practice).
    // They label objects in validation messages and GPU debuggers.

    struct BufferDesc {
        uint64_t size = 0;
        BufferUsage usage = BufferUsage::None;
        MemoryType memory = MemoryType::GpuOnly;
        const char* name = "";
    };

    struct TextureDesc {
        uint32_t width = 0, height = 0;
        uint32_t mipLevels = 1;
        Format format = Format::Undefined;
        TextureUsage usage = TextureUsage::None;
        uint32_t samples = 1;
        // M0 dimension support: Cube needs arrayLayers % 6 == 0 (6 = one cube, 12 = a cube array);
        // D3 uses `depth` as the volume's third size. initialData covers every layer / slice.
        TextureViewDimension dimension = TextureViewDimension::D2;
        uint32_t arrayLayers = 1;  // D2Array / Cube / CubeArray: number of 2D slices (cube: multiples of 6)
        uint32_t depth = 0;        // D3 only: the volume depth
        const char* name = "";
    };
    // The copy / upload slice count of a texture: array layers for 2D-array / cube, depth for a
    // volume, 1 for a plain 2D texture.
    constexpr uint32_t TextureSlices(const TextureDesc& d) {
        switch (d.dimension) {
            case TextureViewDimension::D2: return 1;
            case TextureViewDimension::D2Array:
            case TextureViewDimension::Cube: return d.arrayLayers;
            case TextureViewDimension::D3: return d.depth;
        }
        return 1;
    }

    struct SamplerDesc {
        FilterMode minFilter = FilterMode::Linear, magFilter = FilterMode::Linear, mipFilter = FilterMode::Linear;
        AddressMode addressU = AddressMode::Repeat, addressV = AddressMode::Repeat;
        float maxAnisotropy = 1.0f;
        const char* name = "";
    };

    // Phase 1: specialization constants (Vulkan: vk::SpecializationMapEntry on the stage info;
    // WebGPU / GL / Null have no mechanism and ignore them — a pipeline variant per constant set
    // stays the portable alternative there). One constant = one 32-bit slot: bool/int/uint carry
    // their value in uintValue (bool 0/1, int its bit pattern), float in floatValue.
    struct SpecializationConstant {
        uint32_t constantId = 0;
        enum class Type : uint8_t { Bool, Int, UInt, Float } type = Type::Float;
        uint32_t uintValue = 0;
        float floatValue = 0.0f;
    };

    struct ShaderDesc {
        ShaderStage stage = ShaderStage::None; // exactly one stage
        ShaderLanguage language = ShaderLanguage::SPIRV;
        std::span<const std::byte> code;       // SPIR-V words / WGSL or GLSL text, as bytes
        const char* entryPoint = "main";
        const char* name = "";
        // Phase 1: baked into every pipeline this shader module is used in (the Vulkan backend
        // attaches them at pipeline creation; the module itself stays reusable).
        std::vector<SpecializationConstant> constants;
    };

    // ---- bindings -----------------------------------------------------------------------------
    struct BindingDesc {
        uint32_t binding = 0;
        BindingType type = BindingType::UniformBuffer;
        ShaderStage visibility = ShaderStage::Vertex | ShaderStage::Fragment;
        bool dynamicOffset = false;        // buffers only: the offset is given at SetBindGroup time
        SamplerHandle staticSampler;       // Sampler bindings only: baked into the layout (no BindGroup entry)
        TextureSampleType sampleType = TextureSampleType::Float; // SampledTexture only (Depth for shadow maps)
        TextureViewDimension viewDimension = TextureViewDimension::D2; // SampledTexture only: must match the texture's dimension
        // Phase 2 (bindless / descriptor indexing; needs caps.bindless on Vulkan):
        //  * updateAfterBind - the descriptor SET may be rewritten while the GPU reads it (the
        //    global texture table updates mid-frame without a pipeline stall),
        //  * partiallyBound  - array entries may stay unbound; reads return a null descriptor
        //    (Vulkan robustness2 rules), so tables can be sized to the maximum and filled lazily,
        //  * variableCount   - an ARRAY binding whose real length is given per BIND GROUP
        //    (BindGroupDesc::variableCountEntries); the shader declares the maximum. Must be the
        //    LAST binding of the set, and array-capable types only (validation enforces both).
        bool updateAfterBind = false;
        bool partiallyBound = false;
        bool variableCount = false;
        // Phase 2: declared ARRAY size (default 1 = a single descriptor, as before). The shader
        // declares the same max; a variableCount binding's real length narrows per bind group.
        uint32_t count = 1;
        Format storageFormat = Format::RGBA8Unorm; // StorageTexture only: the texel format the shader declares
    };
    struct BindLayoutDesc {
        std::vector<BindingDesc> bindings;
        const char* name = "";
    };
    struct PipelineLayoutDesc {
        std::vector<BindLayoutHandle> sets; // set index == position
        // M0: push constants / root constants — small, frequently-changing per-draw data carried
        // in the layout. Vulkan maps a range onto its native push constants; GL and WebGPU emulate
        // the block (a reserved UBO binding / a reserved dynamic-offset uniform group the backend
        // binds automatically), so the PORTABLE subset is: non-overlapping ranges, 4-byte aligned,
        // within caps.maxPushConstantsSize. The shader declares the block under the name TitanPush
        // (a GLSL uniform block / a WGSL array<vec4f, 8> in the reserved uniform group).
        struct PushConstantRange {
            ShaderStage stages = ShaderStage::Vertex | ShaderStage::Fragment;
            uint32_t offset = 0, size = 0;
        };
        std::vector<PushConstantRange> pushConstants;
        const char* name = "";
    };
    struct BindGroupEntry {
        uint32_t binding = 0;
        BufferHandle buffer;        // UniformBuffer / StorageBuffer
        uint64_t offset = 0;
        uint64_t size = 0;          // 0 = from offset to the end of the buffer
        TextureHandle texture;      // SampledTexture
        SamplerHandle sampler;      // Sampler (non-static)
        uint32_t arrayElement = 0;  // Phase 2: which element of the binding's array this writes
        uint32_t mipLevel = 0;      // StorageTexture: the one mip level the shader writes
            // (kept LAST so the positional aggregate initializations above stay valid)
    };
    struct BindGroupDesc {
        BindLayoutHandle layout;
        std::vector<BindGroupEntry> entries;
        const char* name = "";
        // Phase 2: the real array length of the layout's variableCount binding (1..declared
        // max; 0 = the declared maximum). The entries vector carries exactly this many elements
        // for that binding (validation checks).
        uint32_t variableCountEntries = 0;
        // Hint: this group is only used during the frame it was created in. The Vulkan backend then
        // reclaims it in bulk when that frame's slot comes around again (one pool reset instead of
        // a free per set) and the handle goes stale at that point - using it in a later frame is a
        // bug (the validation layer reports it). Destroy() is optional there and only valid within that
        // window; on backends without a bulk path (GL, WebGPU, Null) this is a normal group and
        // Destroy() is still required.
        bool transient = false;
    };

    // ---- pipeline state -----------------------------------------------------------------------
    struct VertexAttribute {
        uint32_t location = 0;
        VertexFormat format = VertexFormat::Float32x3;
        uint32_t offset = 0;
    };
    struct VertexLayout { // one per vertex buffer slot
        uint32_t stride = 0;
        VertexStep step = VertexStep::PerVertex;
        std::vector<VertexAttribute> attributes;
    };
    struct PrimitiveState {
        PrimitiveTopology topology = PrimitiveTopology::TriangleList;
        CullMode cull = CullMode::Back;
        FrontFace frontFace = FrontFace::CCW;
    };
    // Stencil test state for ONE facing (front or back). The op says what happens to the stencil
    // value: failOp = the stencil TEST failed, depthFailOp = stencil passed but the depth test
    // failed, passOp = both passed. Masks apply to the compared / written bits; the reference
    // value lives on DepthStencilState (one value for both faces - the portable subset, since
    // WebGPU and GL have a single stencil reference) and can be changed per command list.
    struct StencilFaceState {
        CompareOp compare = CompareOp::Always;
        StencilOp failOp = StencilOp::Keep;
        StencilOp depthFailOp = StencilOp::Keep;
        StencilOp passOp = StencilOp::Keep;
    };
    struct DepthStencilState {
        Format format = Format::Undefined; // Undefined = no depth attachment
        bool depthWrite = false;
        CompareOp depthCompare = CompareOp::Always;
        // Stencil test (M0): requires a format WITH stencil (Depth24Stencil8; validation
        // refuses anything else). stencilReference is the pipeline's initial reference;
        // ICommandList::SetStencilReference changes it while recording.
        bool stencilTest = false;
        StencilFaceState stencilFront, stencilBack;
        uint32_t stencilReadMask = 0xFFFFFFFFu, stencilWriteMask = 0xFFFFFFFFu;
        uint32_t stencilReference = 0;
    };
    struct ColorTargetState {
        Format format = Format::Undefined;
        bool blendEnable = false;
        BlendFactor srcColor = BlendFactor::One, dstColor = BlendFactor::Zero;
        BlendOp colorOp = BlendOp::Add;
        BlendFactor srcAlpha = BlendFactor::One, dstAlpha = BlendFactor::Zero;
        BlendOp alphaOp = BlendOp::Add;
        ColorWriteMask writeMask = ColorWriteMask::All;
    };
    struct RenderPipelineDesc {
        ShaderHandle vertex, fragment;
        PipelineLayoutHandle layout;
        std::vector<VertexLayout> vertexBuffers;
        PrimitiveState primitive;
        DepthStencilState depthStencil;
        std::vector<ColorTargetState> colorTargets;
        uint32_t samples = 1;
        const char* name = "";
    };

    // ---- render pass & copies -----------------------------------------------------------------
    struct ColorAttachment {
        TextureHandle target;
        // M0 MSAA resolve: when the target is multisampled, EndRenderPass averages it into this
        // single-sample texture (validation: live, RenderTarget usage, samples 1, same format).
        TextureHandle resolveTarget;
        LoadOp load = LoadOp::Clear;
        StoreOp store = StoreOp::Store;
        std::array<float, 4> clear{0.0f, 0.0f, 0.0f, 1.0f}; // as the target stores it: the renderer converts sRGB -> linear
    };
    struct DepthAttachment {
        TextureHandle target;               // null = no depth
        // M0: depth resolve from a multisampled depth attachment. Capability-gated:
        // caps.depthResolve (Vulkan / GL / D3D12 yes; WebGPU has no depth resolve in core, Null records only).
        TextureHandle resolveTarget;
        LoadOp load = LoadOp::Clear;
        StoreOp store = StoreOp::Store;
        float clearDepth = 1.0f;
        uint32_t clearStencil = 0;          // M0: stencil bits written by LoadOp::Clear on a stencil-capable depth format
        // R4 (CSM): the first array LAYER this pass renders into (0 for a plain 2D depth
        // target, i for cascade i of a D2Array shadow map). Backends that cannot address a
        // single layer render into the whole array's first layer and say so in their caps.
        uint32_t baseLayer = 0;
    };
    struct RenderPassDesc {
        std::array<ColorAttachment, kMaxColorAttachments> colors{};
        uint32_t colorCount = 0;
        DepthAttachment depth;
        const char* name = "";
    };
    struct TextureCopy {
        uint64_t bufferOffset = 0;
        uint32_t bytesPerRow = 0; // 0 = tightly packed
        uint32_t mipLevel = 0;
        uint32_t x = 0, y = 0;
        // M0 layers / volume copies (WebGPU's model): for D2 / D2Array / Cube, `z` is the base
        // array layer and depthOrLayers the layer count; for D3, `z` is the depth position and
        // depthOrLayers the slice count.
        uint32_t z = 0;
        uint32_t width = 0, height = 0;
        uint32_t depthOrLayers = 1;
    };

    // ---- GPU-driven / indirect draw args -------------------------------------------------------
    // Packed EXACTLY like the native argument structures (Vulkan VkDrawIndirectCommand /
    // VkDrawIndexedIndirectCommand, WebGPU drawIndirect / drawIndexedIndirect), so one buffer
    // works everywhere and a compute pass can write the args on the GPU later. Offsets into the
    // args buffer are multiples of 4; one DrawIndirect command consumes sizeof(DrawIndirectArgs)
    // bytes, one DrawIndexedIndirect sizeof(DrawIndexedIndirectArgs).
    //
    // firstInstance selects where the instanced vertex stream starts (the InstanceRing), which is
    // what makes batched GPU-driven draws work: the instance data is a vertex stream, so the CPU
    // (today) or a cull compute pass (later) only fills these structs. Note firstInstance > 0 in
    // an INDIRECT draw needs caps.indirectFirstInstance (Vulkan: shaderDrawParameters enabled,
    // WebGPU: the indirect-first-instance feature); the plain DrawIndexed always has it.
    struct DrawIndirectArgs {
        uint32_t vertexCount = 0;
        uint32_t instanceCount = 1;
        uint32_t firstVertex = 0;
        uint32_t firstInstance = 0;
    };
    static_assert(sizeof(DrawIndirectArgs) == 16);
    struct DrawIndexedIndirectArgs {
        uint32_t indexCount = 0;
        uint32_t instanceCount = 1;
        uint32_t firstIndex = 0;
        int32_t baseVertex = 0;
        uint32_t firstInstance = 0;
    };
    static_assert(sizeof(DrawIndexedIndirectArgs) == 20);
    // Phase 2: device-side dispatch args (vkCmdDispatchIndirect's VkDispatchIndirectCommand).
    struct DispatchIndirectArgs {
        uint32_t x = 1, y = 1, z = 1; // group counts
    };
    static_assert(sizeof(DispatchIndirectArgs) == 12);

    // ---- compute -------------------------------------------------------------------------------
    struct ComputePipelineDesc {
        ShaderHandle shader; // a ShaderStage::Compute shader (caps.compute must be true)
        PipelineLayoutHandle layout;
        const char* name = "";
    };

    // ---- queries (M0: GPU timestamps + pipeline statistics) --------------------------------------
    enum class QueryKind : uint8_t {
        Timestamps,         // WriteTimestamp per slot; ResolveQueryPool returns nanoseconds
        PipelineStatistics,  // BeginQuery/EndQuery per slot; ResolveQueryPool returns the counter
                             // vector below, five values per slot
    };
    // One slot's pipeline-statistics counters. ResolveQueryPool returns them as
    // kPipelineStatsCounters values per slot, in this field order, slot after slot.
    struct PipelineStats {
        uint64_t inputVertices = 0;         // vertices fed to the assembler
        uint64_t inputPrimitives = 0;       // primitives fed to the assembler
        uint64_t vertexInvocations = 0;     // vertex shader invocations
        uint64_t fragmentInvocations = 0;   // fragment shader invocations
        uint64_t computeInvocations = 0;    // compute shader invocations
    };
    inline constexpr uint32_t kPipelineStatsCounters = 5;
    struct QueryPoolDesc {
        QueryKind kind = QueryKind::Timestamps;
        uint32_t capacity = 8; // query slots (indices 0..capacity-1); 0 is refused by validation
        const char* name = "";
    };

    // ---- texture -> texture --------------------------------------------------------------------
    // One region between two textures of the SAME format and sample count (validation enforces
    // both — the portable common denominator of vkCmdCopyImage / WebGPU copyTextureToTexture /
    // glBlitFramebuffer). Outside a render pass only.
    struct TextureCopyRegion {
        TextureHandle src;
        TextureHandle dst;
        uint32_t srcMip = 0, dstMip = 0;
        uint32_t srcX = 0, srcY = 0;
        uint32_t dstX = 0, dstY = 0;
        uint32_t width = 0, height = 0; // 0 = the full (mip-level) source image
    };

    // One SCALED region copy between two single-sample 2D textures of the SAME format: the
    // source rect is stretched / shrunk into the destination rect, filtered Linear or Nearest.
    // The portable common denominator of vkCmdBlitImage / glBlitFramebuffer / WebGPU's render
    // path: 2D only, single sample (resolve first), no stencil formats (Depth24Stencil8 is
    // refused — no API blits stencil bits), depth blits must use Nearest. A rect with zero
    // size means the whole mip level. Outside a render pass only.
    struct BlitRegion {
        TextureHandle src;
        TextureHandle dst;
        uint32_t srcMip = 0, dstMip = 0;
        Rect2D srcRect{};  // x, y, width, height in the source mip level (0 size = the whole level)
        Rect2D dstRect{};  // the same for the destination
        FilterMode filter = FilterMode::Linear;
    };
}
