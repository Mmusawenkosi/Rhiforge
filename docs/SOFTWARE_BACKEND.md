# Software (CPU rasterizer) RHI backend

`GraphicsAPI::Software` renders entirely on the CPU: no GPU, no driver, no window API. It exists as the last-resort
fallback (VMs, CI runners, remote desktops, broken drivers), as a deterministic reference for golden images, and as a
backend you can step through in a debugger. Select it with `--renderer=software`; it is last in the automatic fallback
chain and in the F2 backend cycle. `TITAN_ENABLE_SOFTWARE` (CMake, default ON) builds it; it has no dependencies beyond
`std::thread`.

## Layout (`RHI/software/`)

| File | What |
|---|---|
| `SwDevice.*` | `IDevice`: resources, pipelines, queries, command list (records a `CommandStream`, like the Null backend), `CreateSoftwareDevice` |
| `SwExecutor.*` / `SwBound.cpp` | The "GPU": runs a command stream at `Submit()`; passes, copies, blits, mips, compute, queries; bind-group resolution |
| `SwDraw.cpp` | Draw pipeline: vertex fetch + shade, assembly, clipping, raster, depth/stencil, blend |
| `SwTexSample.*`, `SwFormat.*` | Filtered sampling, mip selection, texel codecs |
| `SwSwapchain.*` | One CPU texture; `Present()` calls `NativeWindow::PresentPixels` |
| `SoftwareShader.hpp` | **Public** shader-program API (below) |
| `SwShadersCore.cpp`, `SwShadersLit.cpp` | C++ twins of the engine's shaders |

## Shaders are C++ programs, looked up by name

There is no shader compiler or interpreter. `CreateShader` resolves `ShaderDesc::name` (+ stage) in a registry of C++
programs; the bytes in `ShaderDesc::code` and the `ShaderLanguage` are ignored (the engine passes a placeholder blob).
The engine's own shaders are pre-registered; add your own with `rhi::Software::RegisterProgram` (see the header for a
complete example). Programs address resources by the same `(set, binding)` the GPU shaders declare, receive analytic
derivatives for fragment programs, and must be stateless (they run on worker threads).

**Keeping the twins honest:** `shaders/slang/*.slang` stays the source of truth. A change to a `.slang` file needs
the same change in `SwShaders*.cpp`.

### Ported / not ported

Ported: `unlit`, `unlit_instanced`, `sprite2d`, `sprite2d_msdf`, `imgui`, `depth`, `post`, `bloom_extract`,
`bloom_blur`, `light2d`, `lit`, `lit_instanced`.
Not ported yet: `lit_clustered` (Forward+), `gbuffer`, `deferred_light`. Until they are, the device reports
`caps.compute = caps.storageBuffers = false` (set `TITAN_SW_COMPUTE=1` to opt in when you register your own compute
programs) so the renderer never selects the clustered path; a deferred frame reports "unavailable" and falls back.

## Conventions and caps

WebGPU conventions: clip Y up, depth 0..w (`clipDepthZeroToOne`, `!clipYDown`), framebuffer and UV origin top-left, front
face = winding as it appears on screen. `msaaMask == 1` (single sample), no BC/ASTC, no 3D textures, no storage textures.
Swapchain format defaults to `BGRA8Unorm`; sRGB formats are encoded on write.

## Rasterizer notes

* Edge functions in 24.8 fixed point, top-left fill rule (adjacent triangles never gap or double-cover; tested).
* Perspective-correct varyings; derivatives are exact per triangle, so mip selection matches a GPU's.
* Near/far + guard-band clipping in homogeneous space.
* Draws are split into screen bands and run on a worker pool; each band replays the draw's triangles in order, so the
  result is bit-identical to a serial run (tested). `TITAN_SW_THREADS=n` sets the thread count (default: cores, max 16).
* Lines and points are 1-pixel screen-space quads, not the GPU diamond-exit rule.
* Fragment programs run once per pixel (no helper lanes); `fwidth` of a value that is not a varying (MSDF) is taken by
  finite differences.

## Presenting

`SwSwapchain::Present()` calls `NativeWindow::PresentPixels(pixels, w, h, rowBytes, bgra)`. `SDLWindow` implements it with
the window surface (`SDL_GetWindowSurface` / `SDL_UpdateWindowSurface`), valid for a window created for the Software API.
Headless (no window) the frame stays readable via `SoftwareSwapchain::FrontBuffer()` or `CopyTextureToBuffer`.

## Performance

**Internal resolution.** The swapchain renders smaller than the window and scales the frame up (GPU-scaled through
`SDL_Renderer`, else a threaded CPU bilinear filter). By default it adapts to hold 30 fps, starting at 0.5 per axis and
never below 0.25. `--sw-scale=0.5` (or `TITAN_SW_SCALE`) fixes it, `--sw-fps=60` (`TITAN_SW_FPS`) changes the target,
`TITAN_SW_MIN_SCALE` the floor. UI is drawn at the internal resolution too.

**Build flags.** The backend's sources are compiled with `-O3` even in Debug (`TITAN_SOFTWARE_OPTIMIZE`, GCC / Clang
GNU driver only); at `-O0` it is unusably slow.

**Shading cost** (one core of the development sandbox, `-O2`, 1280x720, trilinear sRGB texture into RGBA16F with depth):
about 69 ms per full-screen layer (13 Mpixel/s), 2.4x faster than the first version. These are not i7-7500U figures.
Shadows in `lit` use four bilinear comparison taps (the GPU shader takes nine filtered samples).

## Tests

`tests/SoftwareBackendTests.cpp` (target `SoftwareBackendTests`): rasterization rules, culling, depth, scissor,
threaded == serial, built-in `unlit` through the engine's three bind-group layouts with derivative-driven mip selection,
pipeline statistics, rejection of unknown shaders, compute. Also in `FactoryTests` and `BackendSmokeTests`.
