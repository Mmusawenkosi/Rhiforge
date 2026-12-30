# Rhiforge

A **render hardware interface** for C++20: one API over **Vulkan, Direct3D 12 / 11, OpenGL 3.3 /
OpenGL ES 3, WebGL 1 and WebGPU**, plus two always-there backends — **Software** (a CPU
rasterizer: no GPU, no driver) and **Null** (a headless device that runs the whole API contract on
the CPU, for tests and CI).

Rhiforge is its own library: it configures, builds, tests, installs and ships on its own, with no
dependency on any engine or parent project. The public headers live as `<RHI/Device.hpp>`,
`<RHI/CommandList.hpp>`, `<RHI/Descriptors.hpp>`, ... and include no platform or backend header,
so a consumer needs no graphics SDK.

```
Rhiforge/
├── CMakeLists.txt        the standalone project: options, dependency discovery, the backend switches
├── RHI/                  the library: sources, public headers, the shader pack, tools, cmake modules
├── tests/                the unit tests (16 suites: conformance, per-backend logic, golden reflection, ...)
├── examples/
│   └── win32_triangle/   a triangle in a raw Win32 window (RegisterClassExW / CreateWindowExW — no SDL)
└── external/             optional vendored dependencies (glad, wgpu-native, GoogleTest, VMA — see below)
```

## Requirements

- CMake ≥ 3.20, a C++20 compiler
- Per backend (all optional except Software / Null):
  - **Vulkan** — the Vulkan SDK. `find_package(Vulkan)` links `Vulkan::Vulkan` (the SDK's headers
    + loader). On Windows the SDK under `C:\VulkanSDK\<version>` is located automatically, newest
    first; the `VULKAN_SDK` environment variable always wins.
  - **D3D11 / D3D12** — the Windows SDK (ships with Visual Studio / Build Tools).
  - **OpenGL** — a GL loader: a glad checkout (`src/glad.c` glad1 or `src/gl.c` glad2, plus
    `include/`) in `external/glad`.
  - **WebGPU** — wgpu-native in `external/webgpu-native` (`include/` + `lib/`). CMake downloads
    the release matching your compiler (MSVC or MinGW) when it is missing. On by default on
    desktop; its DLL is copied next to every executable.

## Build & test

```bat
cmake -S . -B build
cmake --build build -j
ctest --test-dir build
```

Backends default to what the machine offers — under Windows: **D3D12 + D3D11 + Software + Null**
(with Vulkan joining when the SDK is found). Force any of them:

```bat
cmake -S . -B build -D RHI_BACKEND_VULKAN=ON -D RHI_BACKEND_OPENGL=ON
```

| Option | Default | Meaning |
|---|---|---|
| `RHIFORGE_BUILD_SHARED` | `OFF` | a shared library (DLL / .so) instead of static |
| `RHIFORGE_BUILD_TESTS` | `ON` | the unit tests (GoogleTest from `external/`, else fetched) |
| `RHIFORGE_BUILD_EXAMPLES` | `ON` | `win32_triangle` and `hello_rhi` |
| `RHIFORGE_INSTALL` | `ON` | install rules + the CMake package |
| `RHI_BACKEND_<API>` | per platform | `VULKAN`, `OPENGL`, `WEBGL1`, `WEBGPU`, `D3D12`, `D3D11`, `SOFTWARE` |

Without any `external/` copies the tests' GoogleTest is fetched automatically, so the project
configures and builds on a fresh machine; with the copies in `external/` it builds fully offline.

## The triangle

```bat
build\bin\win32_triangle.exe     [--renderer=d3d12|d3d11|vulkan] [--novsync]
```

A raw Win32 window (the `RegisterClassExW` / `CreateWindowExW` / message-loop API — no windowing
library), `rhi::SurfaceDesc` → `rhi::MakeNativeWindow`, a device fallback chain
(D3D12 → D3D11 → Vulkan), a swapchain, an HLSL triangle shader compiled at runtime by the D3D
backends (`d3dcompiler_47.dll` ships with Windows — no shader tools), and the full frame loop
(`BeginFrame → Acquire → render pass → SetPipeline → Draw(3) → Present → EndFrame`). Validation is
on; `Esc` quits.

## Using Rhiforge from your project

```cmake
add_subdirectory(path/to/Rhiforge)            # the top-level CMakeLists.txt
target_link_libraries(app PRIVATE RhiForge::rhi)
```

or install and find it:

```bat
cmake --install build --prefix <install-dir>
```
```cmake
find_package(RhiForge CONFIG REQUIRED)
target_link_libraries(app PRIVATE RhiForge::rhi)
```

Every `RHI_HAS_<API>` compile definition propagates to consumers, so a header sees the same set
of backends the library was built with; `rhi::AvailableApis()` answers at runtime.

## Library docs

`RHI/SurfaceDesc.hpp` (describing a window without subclassing anything), `RHI/Version.hpp` (the
version's single source of truth), and a comment block at the top of every public header
explaining what it guarantees and what validation catches. The 16 test suites in `tests/` double
as executable documentation for each subsystem.
