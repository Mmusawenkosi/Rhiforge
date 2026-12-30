# Architecture

| Path | Job |
|---|---|
| `main.cpp` | Options, device, main loop, screenshot |
| `platform/` | The only SDL code (`PlatformSdl.cpp`), or the headless stub |
| `profile/FpsCounter.hpp` | Averaged frame rate |
| `render/` | Colour pipeline and the text overlay |
| `scenes/` | One file per feature, implementing `Scene`, listed in `Registry.cpp` |
| `test/` | PPM images, comparison, test runner |
| `references/` | Golden images |

**Frame:** poll, update, `BeginFrame`, acquire, scene, overlay, `Submit`, `Present`, `EndFrame`.

**Time:** windowed runs use a fixed 1/60 s step with an accumulator. Headless runs take exactly one
step per frame, so simulation does not depend on machine speed. Tests draw no overlay.

**Presentation:** the Software swapchain hands pixels to `SurfaceDesc::presentPixels`, which blits
them to the SDL window surface. Headless and Null runs render into their own texture.

**Threading:** one application thread; the rasterizer uses its own workers.

**Shaders:** C++ programs for Software; for GPU backends, the hand-written sources of
`win32_triangle` (not Slang yet, plan phase 3).

**Not written:** `instancing`, `textures`, `depth_shadow`, `compute`, `streaming`, `targets`, and `--seed`.
