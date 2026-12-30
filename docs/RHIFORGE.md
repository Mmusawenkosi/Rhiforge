# RhiForge - standalone RHI library

Status of turning `RHI/` into a library with no dependency on the TitanForge engine.
Plan: `docs/Plan the RHI as a standalone library.pdf`. Production-readiness context: `docs/TitanForge_RHI_Production_Readiness.pdf`.

## Decisions

| Topic | Decision |
|---|---|
| Name | **RhiForge** |
| Licence | **Apache-2.0** (`RHI/LICENSE`, `RHI/NOTICE`, an `SPDX-License-Identifier` line on every source file) |
| Namespace | **`rhi`** (was `Titan::RHI`). Internal helper namespaces keep their names under it: `rhi::Vk`, `rhi::Gl`, `rhi::Gl1`, `rhi::Dx12`, `rhi::Dx11`, `rhi::Wgpu`, `rhi::Null`, `rhi::VK`, `rhi::GL`, `rhi::WebGPU` |
| Logging | one sink, `rhi::SetLogSink(...)`; default stdout / stderr; macros `RHI_LOG_TRACE/INFO/WARN/ERROR` (`RHI/Log.hpp`) |
| Compiler minimums | **to be decided later.** Today the library needs C++20; `<format>` is used when present and a built-in formatter otherwise |

## Progress

Phase numbers follow `docs/Plan the RHI as a standalone library.pdf`.

| Phase | What | State |
|---|---|---|
| 0 | Identity, licence, `tools/check_rhi_boundary.py` ratchet (+ CI step), baseline | done |
| - | Namespace `Titan::RHI` -> `rhi` across the engine, tests and tools | done |
| 1 | `GraphicsAPI`, `GpuInfo` (+ `GpuInfo.cpp`) moved to `RHI/`; forwarding headers at the old `core/renderer/` paths | done |
| 2 | `RHI/Log.hpp/.cpp`; every `TITAN_CORE_*` in `RHI/` replaced; engine installs a bridge to spdlog in `CreateRenderer` | done |
| 3 | `rhi::NativeWindow`, `rhi::SurfaceDesc` + `rhi::MakeNativeWindow()`, `Extent2D` / `GLContextDesc` moved in; `Titan::Window` *is a* `rhi::NativeWindow`; GL loader global -> `thread_local` | done |
| 4 | Unused `FileSystem*` removed from `CreateDevice`; fake-GL header supplied by the test target | done |
| 5 | **One factory, typed errors**: `rhi::CreateDevice` is the only device factory (the engine's hand-written switch is gone); `IsApiAvailable` / `AvailableApis`; `RHI_HAS_*` availability (`RHI/Config.hpp`); `rhi::Error` + `ErrorCode` on every creation failure; default validation handler logs through the sink | done (see below) |
| 6 | Build system and packaging: `RHI/CMakeLists.txt` (options `RHI_BACKEND_*`, static / shared, install + `RhiForgeConfig.cmake`), `RHI/Export.hpp` (`RHI_API`), `RHI/Version.hpp`, public-header audit, internal macros renamed `TITAN_*` -> `RHI_*`, `RHI/README.md`, `RHI/examples/hello_rhi.cpp` | **partly done** (see below) |
| 7 | Examples, standalone CI job, versioning | planned |

### Phase 6 in detail

**Done and checked by compiling and running** (static *and* shared / hidden-visibility builds, the exact source list from `RHI/CMakeLists.txt`):

* `RHI_API` export macro; the shared library exports only the public API - 7 test suites (102 tests) link and pass against a `-fvisibility=hidden` build.
* `tools/check_rhi_public_headers.py` (in CI): the 26 public headers each compile alone and leak no graphics-API, platform, backend or engine header.
* Every library test builds with **only the `RHI/` folder** on the include path; the engine-specific checks (`Titan::Window` is a `rhi::NativeWindow`) moved to `tests/EngineWindowTests.cpp`.
* Macros: `TITAN_GL_CALL`, `TITAN_VKF`, `TITAN_GLES`, `TITAN_VALIDATE_DESTROY`, `TITAN_RHI_FLAGS`, `TITAN_GL_CLEAR_DEPTH` -> `RHI_*`; the compile definitions `TITAN_RHI_GL_FAKE(_HEADER)`, `TITAN_USE_VULKAN_PROFILES`, `TITAN_WGPU_FAKE_TESTS`, `TITAN_WGPU_CANVAS_SUFFIX_NAMES` -> `RHI_*` (the user-facing CMake *option* `TITAN_USE_VULKAN_PROFILES` keeps its name). Only `Config.hpp`'s mapping of the engine's `TITAN_ENABLE_*` switches remains.

**Written but NOT run** (no CMake was available while writing it): `RHI/CMakeLists.txt` and `RHI/cmake/RhiForgeConfig.cmake.in`. Its source lists were cross-checked against the engine's build (44 files, none missing, none extra) and its content was emulated with a compiler, but CMake itself has not parsed it. It is **not wired into the engine build**, so it cannot break it. First run on a real machine: `cmake -S RHI -B build-rhi -DRHI_BUILD_TESTS=ON` (Null only), then turn backends on one at a time.

**Not done, on purpose**

* **`include/rhi/` layout and `<rhi/...>` include paths.** Moving ~110 files rewrites every `#include "RHI/..."` in the engine; do it once the CMake above has been built successfully, in one mechanical commit.
* **Removing the Null-only factory copy in `titan_rhi`.** It goes away when the engine links the RHI's own CMake target. Until then `CreateRenderer` detects the wrong link and says so (Phase 5).
* **Backend dependency discovery** for glad and WebGPU in static installs: the consumer must supply the same `glad` / `webgpu` targets. A shared build avoids this.

### Phase 5 in detail

* **One factory.** `rhi::CreateDevice(api, config, window)` is what everything calls; `core/renderer/RendererFactory.cpp` keeps only what is engine-specific (which ImGui backend rides on each API, and how `RendererConfig` maps to `DeviceConfig`). Validation wrapping and its logging moved into the library.
* **Availability.** `RHI_HAS_VULKAN`, `_OPENGL`, `_WEBGL1`, `_WEBGPU`, `_D3D12`, `_D3D11` (always defined, 1 or 0; `RHI_HAS_NULL` is always 1). Until the standalone CMake defines them directly, the engine's `TITAN_ENABLE_*` switches are mapped onto them in `RHI/Config.hpp`. At runtime: `rhi::IsApiAvailable(api)`, `rhi::AvailableApis()`.
* **Errors.** Anything that makes a device, swapchain or surface impossible throws `rhi::Error` (a `std::runtime_error`) with an `ErrorCode`: `BackendNotBuilt`, `NoCompatibleDevice`, `WindowRequired`, `DeviceCreationFailed`, `SwapchainFailed`, `OutOfMemory`, `ShaderCompileFailed`, `ValidationFailed`. Hot-path calls do not throw for ordinary bad input; they return invalid handles and the validation layer says why (see `RHI/Error.hpp`).
* **Behaviour kept on purpose.** The engine still passes `pipelineCachePath` to Vulkan only. The D3D12 / D3D11 / GL backends can persist a cache too (each derives its own file name) but that has never run from the engine, so it stays off until someone tests it.
* **Known transitional hazard (goes away in Phase 6).** `titan_rhi` still carries a second, Null-only copy of the factory. An executable that links `titan_rhi` *before* `titan_engine` would get it. `CreateRenderer` detects exactly this and fails with a message that names the cause instead of reporting every backend as missing.

### Deliberately not done yet

* **Native Vulkan surface creation** from `NativeHandles` (Win32 / Xlib / Wayland / Metal / Android). Vulkan still gets its surface from the `createVulkanSurface` hook, which is how SDL and GLFW users supply it. Needs the Vulkan headers to build and test.
* **Vulkan adapter enumeration** (the plan lists it under runtime queries). Same reason.
* **Runtime injection of the GL function table.** The fake GL is still a compile-time seam (`RHI_GL_CALL`); only its header path moved out of the library.
* **`TITAN_*` -> `RHI_*`** for the remaining configuration and helper macros (Phase 6, together with the CMake that defines them).

Run `python3 tools/check_rhi_boundary.py --report` for the live list of what still couples the library to the engine.

## Engine compatibility

`core/renderer/GraphicsAPI.hpp` and `core/renderer/GpuInfo.hpp` remain as thin forwarding headers, so engine code that says
`Titan::GraphicsAPI` / `Titan::GpuInfo` keeps working. They disappear when the library is extracted.
