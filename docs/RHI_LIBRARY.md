# RhiForge

A render hardware interface for C++20: **one API over Vulkan, Direct3D 12, Direct3D 11, OpenGL / OpenGL ES, WebGL 1 and WebGPU.**
Apache-2.0. It originated in the TitanForge engine and is being separated into a standalone library
(status: `docs/RHIFORGE.md`).

```cpp
#include <RHI/Device.hpp>

rhi::DeviceConfig config;
config.enableValidation = true;                       // misuse is reported, not undefined behaviour
auto device = rhi::CreateDevice(rhi::GraphicsAPI::Vulkan, config, window);   // throws rhi::Error if it cannot
```

A complete, runnable version that needs no window and no GPU is `examples/hello_rhi.cpp`.

## Build

```
cmake -S . -B build -DRHIFORGE_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build
```

The Null backend (a headless device that runs the full API contract on the CPU) is always built. Switch real backends on
with `-DRHI_BACKEND_VULKAN=ON`, `_OPENGL`, `_WEBGL1`, `_WEBGPU`, `_D3D12`, `_D3D11`; each needs its own SDK
(see the comments in `CMakeLists.txt`). `-DRHI_BUILD_SHARED=ON` builds a DLL / .so that exports only the public API.

Use it from another project:

```cmake
add_subdirectory(Rhiforge)                              # or: find_package(RhiForge CONFIG REQUIRED) after installing
target_link_libraries(app PRIVATE RhiForge::rhi)
```

The directory holding the sources must be called `RHI` (the headers are included as `<RHI/Device.hpp>`).

## The pieces

| You want to | Use |
|---|---|
| know which backends exist | `RHI_HAS_VULKAN` ... (compile time), `rhi::AvailableApis()`, `rhi::IsApiAvailable(api)` (run time) |
| create a device | `rhi::CreateDevice(api, config, window)` |
| give it a window | derive from `rhi::NativeWindow`, **or** fill a `rhi::SurfaceDesc` and call `rhi::MakeNativeWindow()` - no subclass needed |
| react to a failure | catch `rhi::Error` (a `std::runtime_error`); `error.Code()` says why: `BackendNotBuilt`, `NoCompatibleDevice`, `WindowRequired`, `DeviceCreationFailed`, `SwapchainFailed`, `OutOfMemory`, `ShaderCompileFailed`, `ValidationFailed` |
| see what the library says | `rhi::SetLogSink(...)`; one sink, default stdout / stderr; validation messages go there unless `DeviceConfig::validationHandler` is set |
| test without a GPU | `GraphicsAPI::None` - the Null backend |

Error policy: creating a device / swapchain / surface throws. Everything on the hot path (buffers, textures, pipelines,
recording, submitting) does **not** throw for ordinary bad input - it returns an invalid handle and the validation layer says why.

## What is checked on every change

* `tools/check_rhi_boundary.py` - the library must not depend on the engine (no engine includes, no `Titan` identifiers, no new `TITAN_*` macros).
* `tools/check_rhi_public_headers.py` - every public header compiles on its own and leaks no graphics-API, platform or backend header.
* The unit tests, which run with no GPU, no window system and no engine.
