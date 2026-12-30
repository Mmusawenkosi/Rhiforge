# RHI-S5 — Slang dialect matrix: what every target language gets, and the features we rely on

*Status: documents the pipeline as implemented (rhi_shaderc.py + the ShaderPack runtime). This is
the plan's section 5 sub-milestone S5; the sub-milestones S1–S4 (unified compile API, golden
reflection tests, cook/CI integration, hot reload) live in `RHI/ShaderCompile.*`,
`tests/ShaderGoldenTests.cpp`, `tools/cook_all_shaders.py` + `.github/workflows/shaders.yml`, and
`ShaderProgram::Reload` respectively.*

Slang is the single source of truth for every GPU shader. `tools/rhi_shaderc.py` compiles one
`.slang` file once and produces one `.rshader` pack that carries every backend language; SPIR-V
is the reference, and the other targets are rewritten until they match it. Anything that cannot
be matched is a compile error, never a silent difference.

## The rule the whole pipeline enforces

**(set, binding) in SPIR-V is what the application sees.** Every other target is forced to the
same slots, and the reflection table in the pack describes all of them at once — which is why a
pack loaded on any backend yields identical bind groups and pipeline layouts.

| Target | Backend(s) | Produced via | Status |
|---|---|---|---|
| SPIR-V (profile 1.4) | Vulkan | slangc `-emit-spirv-directly`, entry-point names kept | primary path |
| HLSL 5.1 source | D3D11 / D3D12 | slangc `-target hlsl` + register rewrite + semantic fill; syntax-checked with `fxc` when present | shipped |
| WGSL | WebGPU | slangc `-target wgsl` + push-constant move + location repair | shipped |
| GLSL 330 / GLSL ES 300 | OpenGL / GLES / WebGL2 | slangc `-DTARGET_GL=1` → SPIR-V → spirv-cross with name-pinned varyings | shipped |
| HLSL (source fallback) | tools / older toolchains | the same HLSL blobs the D3D backends run | shipped |
| C++ software twins | Software backend | hand-maintained against Slang reflection (the plan's diff task) | tracked separately |

## Dialect differences the tooling papers over

These are the transformations a shader author never has to think about — they are listed here
because each one used to be (or could become) a silent cross-target bug:

- **Push constants.** SPIR-V carries a `push_constant` block; HLSL gets a `register(b<setCount>,
  space<setCount>)` constant buffer at the reserved last slot; WGSL gets `@group(<setCount>)
  @binding(0) var<uniform>`; GLSL gets the block renamed to `TitanPush*` so the GL backend finds
  it, and the slot order is stamped in a `titan-gl-slots:` comment. The portable limit is 128
  bytes and the tool enforces it at compile time.
- **Vertex inputs.** D3D needs a semantic on every value crossing the stage boundary: the tool
  stamps `TEXCOORD<location>` where none is written. WGSL's [[location]] numbering drifts when
  Slang compacts it; the tool renumbers every stage interface to SPIR-V's locations by NAME and
  fails when the fragment stage reads a location the vertex stage does not write. GLSL 330/ES 300
  link by NAME, so spirv-cross renames both sides to `rhi_v<location>`.
- **Depth textures.** GLSL turns an uncomparised depth image into `sampler2DShadow`, which
  `textureLod` cannot read: the tool rewrites the SPIR-V image's Depth operand to 0 for any
  module that never performs a comparison sample. WGSL takes an INTEGER mip level for depth
  textures while Slang writes a float; the tool wraps the argument in `i32(...)`.
- **Texture/sampler pairing.** D3D and WGSL fuse them; Vulkan splits them. GLSL gets
  `SPIRV_Cross_Combined<texture><sampler>` names, and a texture used with more than one sampler
  is a compile error.
- **Row order (V flip).** D3D and WebGPU put row 0 at the top; the tool defines `RHI_FLIP_V=1`
  for those targets and the `rhi.slang` helpers flip where the shader needs it. Sampling through
  `rhiUvFromNdc` / `rhiDepthFromNdc` (from `RHI/shaders/rhi.slang`) is the portable way; the
  matrices themselves follow `caps.clipYDown` / `caps.clipDepthZeroToOne`.
- **Vertex ID.** `RHI_VERTEX_ID` expands to `SV_VertexID` everywhere except GLSL, where
  `SV_VertexID` would lower to `gl_VertexID` and need `gl_BaseVertex` arithmetic that GL 3.3
  does not offer — there it is `SV_VulkanVertexID` (spirv-cross lowers it with the base applied).
- **Storage buffers.** SSBOs exist from GL 4.3 / ES 3.1: a shader that uses one emits NO GLSL
  blobs at all (the pack carries the other targets only) and the OpenGL backend refuses any
  `std430` source when `caps.storageBuffers` is false — the clustered-light twin degrades to the
  CPU path instead of failing the link.
- **WebGL 1.0.** The `TARGET_WEBGL1` road (webgl1_shaderc.py, GLSL ES 1.00) has no explicit-LOD
  fragment sampling, no depth texture type and only constant-bound loops: `rhi.slang` provides
  `RHI_SAMPLE_LEVEL0` / `RHI_DEPTH_TEXTURE2D` / `RHI_UNROLL` for the differences.

## Slang features the pipeline relies on

- **`[[vk::binding(set, binding)]]` / `[[vk::location(n)]]`** on every resource and stage
  interface: the explicit numbers ARE the portable layout; nothing is left to the compiler's
  allocation order. (`RHI` convention: bindings are hand-assigned per set, one set per logical
  block — frame, object, material, lights.)
- **`[shader("vertex")]` / `[shader("fragment")]`** entry points, compiled with
  `-fvk-use-entrypoint-name` so SPIR-V keeps the Slang names (the pack stores them per blob).
- **Separate `Texture2D` + `SamplerState`** declarations (never combined samplers): the split is
  what the reflection table names and what the WebGPU/OpenGL rewrites expect.
- **`ConstantBuffer<T>` / `StructuredBuffer<T>` / `DepthTexture2D`** — the subset Slang lowers
  identically to every target the RHI ships.
- **The `rhi.slang` portability helpers** (`rhiUvFromNdc`, `rhiDepthFromNdc`, `RHI_VERTEX_ID`,
  `RHI_SAMPLE_LEVEL0`, `RHI_FLIP_V`, `TARGET_GL`, `TARGET_WEBGL1`): the ONE sanctioned place a
  shader may branch on the backend dialect. A `#if` on a target in any other shader file is a
  review flag — put the difference in `rhi.slang` or in the tool instead.

## Limits and failures that fail loudly

- Push constants above 128 bytes: compile error (the portable floor across all five backends).
- Two resources sharing a name or a (set, binding): compile error (the runtime looks bindings up
  by name).
- A fragment stage reading an interface value the vertex stage does not write: compile error on
  every target (checked in SPIR-V, WGSL and the GLSL name link).
- A GLSL link that fails (glslangValidator, when installed): compile error — the same check the
  driver will do at pipeline creation.
- Anything the tool cannot express in a target's dialect: compile error, never a divergence.
