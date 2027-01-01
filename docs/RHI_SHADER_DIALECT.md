# Shader dialects

Slang is the source for every GPU shader. `rhi_slangc` (`-DRHIFORGE_BUILD_SLANG_COMPILER=ON`) compiles one
`.slang` file into one `.rshader` pack. SPIR-V is the reference layout: the `(set, binding)` there is what the
application sees. A target that cannot be made to match is left out with a warning, or fails with `--strict`.
The compiler never rewrites generated text.

| Target | Backends | Requirements |
|---|---|---|
| SPIR-V 1.4 | Vulkan | none |
| HLSL 5.1, optional DXIL | D3D11 / D3D12 | `: register(xB, spaceS)` and `: TEXCOORDn` in the source; no push constants |
| WGSL | WebGPU | vertex locations without gaps; no push constants |
| GLSL 330 / 300 es (430 / 310 es with storage) | OpenGL / GLES / WebGL2 | one sampler per texture |
| GLSL ES 1.00 | WebGL 1.0 | shaders with no resources only |

The Software backend uses hand-written C++ programs.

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

## Limits

- Push constants above 128 bytes fail the compile.
- Two resources sharing a `(set, binding)` fail the compile.
- Storage textures: compute only, write-only 2D (`WTexture2D`) in rgba8, rgba16f or rgba32f. Packs carry no
  OpenGL blob for them; Vulkan and OpenGL devices do not support them yet.
- Arrays: fixed-size arrays of sampled textures only, with no WGSL or OpenGL blob.
- `ParameterBlock`, unsized (bindless) arrays and buffer or sampler arrays are not supported.
