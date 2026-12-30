// SPDX-License-Identifier: Apache-2.0
// Software backend - shaders are C++ programs, looked up by NAME.
//
// A CPU rasterizer has no GPU compiler behind it, and interpreting SPIR-V / HLSL / GLSL / WGSL would be a project of its
// own. So the Software device resolves ShaderDesc::name (+ stage) in a registry of C++ programs; the bytes in
// ShaderDesc::code and the ShaderLanguage are ignored (any non-empty blob is fine). The engine's shaders
// (unlit, sprite2d, lit, ...) ship pre-registered (SwShaders*.cpp, RegisterBuiltinPrograms()); an application adds its own:
//
//     using namespace rhi::Software;
//     RegisterProgram("my_tint", VertexProgram{[](const ResourceAccess& res, const VertexInput& in, VertexOutput& out) {
//         out.position = LoadMat4(res.Buffer(0, 0)) * in.attribute[0];
//         out.varying[0] = in.attribute[1];
//     }});
//     RegisterProgram("my_tint", FragmentProgram{[](const ResourceAccess&, const FragmentInput& in, FragmentOutput& out) {
//         out.color[0] = in.varying[0];
//     }});
//
// then CreateShader({.stage = Vertex, .code = <any bytes>, .name = "my_tint"}). Programs run concurrently on the
// rasterizer's worker threads: they must be stateless (read only what the arguments give them).
//
// Conventions (WebGPU's, which is what the portable RHI contract is written in): clip space x / y in [-w, w] with Y UP,
// depth in [0, w]; framebuffer origin top-left; UV origin top-left (texel row 0 is v = 0).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "RHI/Types.hpp"
#include "RHI/software/SwMath.hpp"

namespace rhi::Software {
    inline constexpr uint32_t kMaxVaryings = 8;           // interpolants between the vertex and the fragment stage
    inline constexpr uint32_t kMaxAttributeLocations = 16; // == rhi::kMaxVertexAttributes
    inline constexpr uint32_t kMaxOutputs = 8;             // == rhi::kMaxColorAttachments

    // One texture lookup. In a fragment program fill ddx / ddy (FragmentInput carries the varying derivatives) and the
    // mip level follows from them like on a GPU; a vertex or compute program sets explicitLod instead.
    struct SampleParams {
        Vec2 uv;
        float layer = 0;           // array layer (D2Array) / face (Cube)
        Vec2 ddx, ddy;             // d(uv)/d(pixel x), d(uv)/d(pixel y)
        float lodBias = 0;
        bool explicitLod = false;  // true: use `lod` as is (no derivatives)
        float lod = 0;
    };

    // What a program sees of the bound resources: the pipeline layout's (set, binding) addressing, exactly as the GPU
    // shaders declare it (e.g. [[vk::binding(0, 1)]] -> Buffer(1, 0)).
    class ResourceAccess {
        public:
        virtual ~ResourceAccess() = default;
        // The bytes of the uniform / storage buffer bound at (set, binding) with the draw's dynamic offset already
        // applied; `size` (optional) gets the visible byte count. nullptr = nothing bound.
        virtual std::byte* Buffer(uint32_t set, uint32_t binding, uint64_t* size = nullptr, uint32_t arrayElement = 0) const = 0;
        // Filtered lookup through the sampler bound at samplerBinding (a layout's static sampler or a bind-group entry).
        // Depth textures return the depth in .x. Unbound -> opaque magenta (the usual "missing texture" tell).
        virtual Vec4 Sample(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding,
                            const SampleParams& params, uint32_t arrayElement = 0) const = 0;
        // Comparison sample of a depth texture (a shadow map): the fraction of the 2x2 footprint whose stored depth is
        // >= reference (bilinear PCF, like a hardware comparison sampler with LessEqual).
        virtual float SampleDepthCompare(uint32_t textureSet, uint32_t textureBinding, uint32_t samplerSet, uint32_t samplerBinding, Vec2 uv,
                                         float layer, float reference, uint32_t arrayElement = 0) const = 0;
        // texelFetch / Load: unfiltered texel (x, y) of `mip` (clamped to the image).
        virtual Vec4 Fetch(uint32_t set, uint32_t textureBinding, int32_t x, int32_t y, uint32_t mip = 0, uint32_t layer = 0,
                           uint32_t arrayElement = 0) const = 0;
        // Size of `mip` of the texture at (set, textureBinding); false if nothing is bound.
        virtual bool TextureSize(uint32_t set, uint32_t textureBinding, uint32_t mip, uint32_t* width, uint32_t* height,
                                 uint32_t arrayElement = 0) const = 0;
        // The push-constant block (the last SetPushConstants bytes); nullptr / 0 when none was set.
        virtual const std::byte* PushConstants(uint32_t* size = nullptr) const = 0;
    };

    // ---- vertex stage -------------------------------------------------------------------------------------
    struct VertexInput {
        uint32_t vertexIndex = 0;    // the index value for indexed draws (baseVertex applied), else the running vertex number
        uint32_t instanceIndex = 0;  // firstInstance + instance
        // By attribute LOCATION, expanded to float4: missing components follow the GPU rule (0, 0, 0, 1); Unorm8x4 is
        // divided by 255; UInt32 carries its bits in .x (std::bit_cast<uint32_t>(attribute[n].x)).
        Vec4 attribute[kMaxAttributeLocations];
    };
    struct VertexOutput {
        Vec4 position;                 // SV_Position / gl_Position, clip space
        Vec4 varying[kMaxVaryings];    // interpolated (perspective-correct) into FragmentInput::varying
    };

    // ---- fragment stage -----------------------------------------------------------------------------------
    struct FragmentInput {
        Vec4 fragCoord;                // x, y = pixel centre in framebuffer pixels, z = depth, w = 1 / clip.w
        bool frontFacing = true;
        uint32_t primitiveId = 0;
        Vec4 varying[kMaxVaryings];
        Vec4 ddx[kMaxVaryings];        // per-pixel derivatives of the varyings (analytic, exact for the triangle)
        Vec4 ddy[kMaxVaryings];
    };
    struct FragmentOutput {
        Vec4 color[kMaxOutputs];       // SV_Target0..7 (linear; sRGB targets encode on write)
        float depth = 0;               // only read when the program declares writesDepth
        bool discard = false;
    };

    // ---- compute stage ------------------------------------------------------------------------------------
    // The program is called ONCE PER WORKGROUP and loops over its own local invocations (it knows its local size).
    struct ComputeInput {
        uint32_t groupId[3] = {0, 0, 0};
        uint32_t groupCount[3] = {1, 1, 1};
    };

    using VertexFn = std::function<void(const ResourceAccess&, const VertexInput&, VertexOutput&)>;
    using FragmentFn = std::function<void(const ResourceAccess&, const FragmentInput&, FragmentOutput&)>;
    using ComputeFn = std::function<void(const ResourceAccess&, const ComputeInput&)>;

    struct VertexProgram {
        VertexFn fn;
        uint32_t varyings = kMaxVaryings; // how many varying[] slots fn writes (interpolation cost scales with it)
    };
    struct FragmentProgram {
        FragmentFn fn;
        uint32_t varyings = kMaxVaryings; // how many varying[] slots fn reads
        bool mayDiscard = false;          // sets output.discard: depth / stencil writes then wait for the shader
        bool writesDepth = false;         // sets output.depth (disables the early depth test too)
        bool usesDerivatives = true;      // reads ddx / ddy or samples with derivatives (false skips computing them)
        uint32_t derivativeMask = 0xFFu;  // bit k: ddx[k] / ddy[k] are read (the rasterizer computes only those; a smaller mask is a speed-up)
    };
    struct ComputeProgram {
        ComputeFn fn;
    };

    // Registers (or replaces) the program called `name` for its stage. Thread-safe. The names the engine's
    // scene_renderer asks for ("unlit", "sprite2d", "lit", ...) are registered by RegisterBuiltinPrograms().
    void RegisterProgram(const std::string& name, VertexProgram program);
    void RegisterProgram(const std::string& name, FragmentProgram program);
    void RegisterProgram(const std::string& name, ComputeProgram program);

    std::optional<VertexProgram> FindVertexProgram(const std::string& name);
    std::optional<FragmentProgram> FindFragmentProgram(const std::string& name);
    std::optional<ComputeProgram> FindComputeProgram(const std::string& name);

    // Idempotent; the device calls it, tests may too.
    void RegisterBuiltinPrograms();
}
