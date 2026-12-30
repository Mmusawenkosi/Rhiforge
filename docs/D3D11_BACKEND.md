# The Direct3D 11 RHI backend (`RHI/d3d11/`)

Windows-only, `TITAN_ENABLE_D3D11` (ON by default on Windows; links `d3d11 dxgi d3dcompiler`).
It is the broad-compatibility Direct3D path: GPUs and drivers that have no usable D3D12 or Vulkan
(old iGPUs, some VMs / RDP sessions, locked-down machines). Select it with `--renderer=d3d11`;
`TITAN_D3D11_*` environment switches are listed below. The F2 cycle and the startup / device-loss
fallback lists run `Vulkan -> OpenGL -> WebGPU -> D3D12 -> D3D11 -> WebGL1`.

## Verification status (read this first)

Authored without a Windows SDK, GPU or CMake in the environment, so:

| What | Status |
|---|---|
| `D3D11Convert.hpp`, `D3D11BindingPlan.hpp` (tables, slot plan, HLSL register remap) | **Unit-tested and passing** on Linux/g++ (`D3D11ConvertTests`, `D3D11BindingPlanTests`) |
| Remap run over all 30 real `shaders/d3d12/rhi/*.hlsl` files with the real scene layouts | Every register of the scene shaders maps, 0 unmapped |
| `TShaderPack` d3d11 -> d3d12 manifest fallback | Test added (`Phase7Tests`), run and passing in isolation |
| The five backend `.cpp` files | Type-checked (`-fsyntax-only -Wall -Wextra`) against the REAL RHI headers and a stub of the D3D11 / DXGI / Win32 surface I wrote independently. This proves C++ correctness and that `D3D11Device` implements every `IDevice` pure virtual; it does **not** prove SDK semantics |
| Behaviour on a real driver | **Not run.** `D3D11SmokeTests` (WARP, debug layer, both constant-buffer paths) is written for exactly this: run it first on Windows |
| `RendererFactory.cpp`, `UIBackendD3D11.cpp` | Edited mirroring the D3D12 blocks; not compilable in the authoring environment (no glm / imgui) |

Expect a first-compile round of small SDK-signature fixes, exactly like the D3D12 backend had.

## Architecture: what differs from D3D12 and how it is handled

* **Immediate context, no queues / fences / barriers / descriptor heaps.** A command list
  *records* a plain-data command vector on any thread (the GL backend's pattern);
  `Submit` *replays* it on the immediate context under `DeviceImpl::ctxMutex`. Deferred contexts
  are deliberately not used. Recordings hold handles, never pointers, so a resource destroyed
  before submit just skips its commands.
* **No register spaces.** The HLSL 5.1 files the D3D12 backend compiles are reused unchanged:
  `PlanBindings` hands every `(set, binding)` a flat slot per class (cbuffer / SRV / UAV /
  sampler) and `RemapHlslRegisters` rewrites `register(t0, space2)` -> `register(t3)` in the text
  before `D3DCompile` (SM5.0; SM4.x on feature level 10). Comments / strings are untouched; a
  register the layout does not bind gets a unique spill slot and a warning. Push constants follow
  the D3D12 convention (`register(b<i>, space<sets.size()>)`), one reserved dynamic cbuffer each.
  DXBC passed on the `SPIRV` language tag is used as-is (slots must already be flat).
  `.tshader` manifests need no edits: `d3d11` falls back to the pack's `d3d12` entry; an explicit
  `d3d11 hlsl ...` line overrides it.
* **Dynamic uniform offsets.** With constant-buffer offsetting + partial update (11.1 runtime
  features) buffers are bound with `*SetConstantBuffers1` and updated in 16-byte-aligned ranges
  against a CPU shadow. Otherwise the bound range is copied into a per-slot scratch cbuffer
  per draw (also lifts the 64 KB cbuffer limit). `TITAN_D3D11_CB_COPY=1` forces the fallback.
* **Uploads are queue-ordered by construction**: `UpdateSubresource` runs in command order on the
  one context, so writes are visible to any list submitted after them, including commands
  recorded before the write (the RHI contract, tested by `BufferWriteAfterRecordingIsSeenByThatList`).
* **Hazards.** All SRVs/UAVs are unbound at pass begin, all targets at pass end (the RHI resets
  state per pass anyway), and blits / mip generation use single-mip views so a mip is never
  sampled and rendered at once.
* **Fullscreen internals** (one VS + three PS): colour/depth blits with source rects, mip
  generation (blit chain), MSAA depth resolve (`Texture2DMS.Load` -> `SV_Depth`). Colour MSAA
  uses `ResolveSubresource`.
* **Buffer <-> texture copies** have no D3D11 equivalent: they go through a transient staging
  resource and a CPU hop (correct, synchronous). Prefer `WriteTexture` for uploads.
* **Swapchain**: DXGI flip-model (blit-model fallback), `B8G8R8A8_UNORM` (as-is colour regime,
  `IsSrgbEncoded() == false`), one RTV on buffer 0 (the runtime rotates surfaces behind it),
  tearing when vsync is off and the OS supports it. `FramesInFlight()` is 3.
* **Threading**: creation and writes are safe from worker threads (the context mutex); command
  recording is lock-free.

## Capability summary

Feature level 11_0+: compute, storage buffers, indirect draw / dispatch (+ firstInstance),
typed-UAV storage textures (only when the driver supports the stores for RGBA8 / 16F / 32F),
timestamps, BC1-BC7, MSAA masks probed from the device, `copyRowPitchAlignment = 1`,
`depthResolve`, `memoryBudget` via DXGI. Feature level 10_x: graphics only (SM4.x profiles; the
clustered-lighting shader will not compile there and the renderer's caps gates apply).
Not offered: pipeline-statistics queries, bindless, async compute, ASTC, HDR10.

## Known limits / deliberate choices

* Storage buffers are `StructuredBuffer<uint>` (stride 4) unless also `Indirect`, then raw
  (`ByteAddressBuffer`) with `DRAWINDIRECT_ARGS` (D3D11 cannot combine structured + indirect args).
  A compute shader needing another struct stride must use raw access.
* A GPU copy *into* a direct-bound uniform buffer bypasses its CPU shadow: rewrite such a buffer
  whole from the CPU afterwards.
* Blit / `GenerateMipmaps` are plain 2D colour (blit also 2D depth, mip 0 destination); arrays,
  cubes and 3D textures are not blitted.
* `RecordNative` runs at its place in the stream with the immediate context in
  `NativeCommandContext::commandBuffer`; the callback owns any state it changes.
* D3D11 has no pipeline cache of its own; compiled DXBC is cached in `pipelineCachePath + ".d3d11"`.

## Switches

| | |
|---|---|
| `--renderer=d3d11` | pick the backend |
| `--d3d11-debug` / `TITAN_D3D11_DEBUG=1` | create the device with the debug layer (also on when validation is on; falls back silently when Graphics Tools is missing) |
| `TITAN_D3D11_CB_COPY=1` | force the copy-based dynamic-offset constant-buffer path |
| `TITAN_D3D11_ALLOW_WARP=1` | allow the software adapter when no hardware device exists (used by the smoke tests) |

## Tests

`D3D11ConvertTests`, `D3D11BindingPlanTests` (OS-independent) · `D3D11SmokeTests` (Windows: WARP,
both constant-buffer paths: caps, upload ordering, texture round trip, clear, HLSL + dynamic
offsets, compute, mip generation, timestamps, device loss, zero debug-layer errors) ·
`BackendSmoke` gains a `d3d11` instance · `Phase7Tests` covers the manifest fallback.
