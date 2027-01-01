# Architecture

## Rules

1. Nothing above the RHI includes a graphics API or platform header.
2. Resources are typed handles (index + generation), never raw pointers. A stale handle is caught, not a crash.
3. Backends only know buffers, textures, pipelines and commands.

## Model

The API is shaped like WebGPU: immutable pipelines, explicit bind groups and command lists. Vulkan and
D3D12 express this cheaply; OpenGL, D3D11 and WebGL emulate it by recording commands and replaying them on submit.

| Part | Where |
|---|---|
| Public API | `RHI/Device.hpp`, `CommandList.hpp`, `Descriptors.hpp`, `Types.hpp`, `Caps.hpp` |
| Handles and lifetime | `Handle.hpp`, `HandlePool.hpp`, `DeferredDeletion.hpp`, `RetireQueue.hpp` |
| Validation | `Validation.*`, a decorator over any backend; a bad call is reported and not forwarded |
| Backend selection | `DeviceFactory.cpp` |
| Backends | `vulkan/`, `d3d12/`, `d3d11/`, `opengl/`, `webgl1/`, `webgpu/`, `software/`, `null/` |

Callers branch on `DeviceCaps`, not on the backend. A feature a device lacks is reported as unsupported.

## Vulkan notes

- **Uploads** go through a persistent staging ring into one upload batch per frame, retired by fences.
  No upload path waits for the device to idle.
- **Barriers** are automatic and tracked per texture subresource and per buffer. The decisions are pure
  functions in `VkSyncLogic`, tested without a device.
- **Version support** is described in [RHI_VERSION_MATRIX.md](RHI_VERSION_MATRIX.md).

## Related

[Threading](RHI_THREADING.md) · [Shaders](RHI_SHADER_DIALECT.md) · [D3D11](D3D11_BACKEND.md) ·
[Software](SOFTWARE_BACKEND.md) · [Testing](testing.md)
