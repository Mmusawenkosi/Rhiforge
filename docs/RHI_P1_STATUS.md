# RHI P1: production hardening

| Item | State | Check |
|---|---|---|
| MSAA resolve | D3D12 gained colour and depth resolve; WebGPU depth resolve is a fullscreen pass (Depth32Float only). | `D3D12Smoke.MultisampledColourAndDepthResolve` (depth values are not read back) |
| Timestamps | D3D12 now resolves queries into its readback buffer. | `D3D12Smoke.TimestampsAreResolved` |
| Shader / PSO cache | D3D12 (bytecode + PSO blobs), GL (program binaries), Vulkan (existing). | `P1Tests`, `D3D12Smoke.ShaderAndPipelineCacheSurvivesADeviceRestart` |
| Residency and streaming | Base-colour textures drop / regain mips against the VRAM budget. | `P1Tests` (math only) |
| Multi-queue compute on D3D12 | Done, with the compute support it needed (below). | `D3D12Smoke.AsyncComputeWritesAStorageBufferThatGraphicsThenCopies` |
| Storage textures | `BindingType::StorageTexture`: D3D12 (UAV) and WebGPU. Vulkan, OpenGL and WebGL1 report `caps.storageTextures = false` and refuse the layout. | `D3D12Smoke.ComputeWritesAStorageTextureThatGraphicsThenCopies`, `WgpuBackendDevice.StorageTexturesAndComputeVisibleStorageBuffers` |
| WebGPU depth resolve | Depth32Float, by a fullscreen pass. | `WgpuBackendDevice.DepthResolveRunsAsAFullscreenPassAfterTheScenePass` |

## Readback policy

| Backend | `Readback` + `ReadBufferSync` | `ReadBufferAsync` |
|---|---|---|
| Vulkan, D3D12, OpenGL | Yes. Call `WaitIdle` (or wait for the frame) first. | No |
| WebGPU native | Yes; blocks while pumping events. | Yes |
| WebGPU browser | No (`caps.readback` false). | Yes |

Never read back inside the frame loop: use readback for tools, tests and screenshots.

## D3D12 compute and the async queue

D3D12 compute was a stub: its root signature had push constants only and no bind group reached it.
Now:

- One root-signature builder serves graphics and compute. A `StorageBuffer` binding visible to
  `ShaderStage::Compute` is a **UAV** (HLSL `u#`); any other storage buffer stays an SRV (`t#`).
- Compute bind groups, push constants and `SetBindGroup` before `SetComputePipeline` all work.
- A GPU-written buffer (`BufferUsage::Storage`, `GpuOnly`) is tracked like a texture: explicit states,
  barriers resolved at submit, a UAV barrier after each dispatch that bound one.
- `CreateCommandList(QueueType::AsyncCompute)` + `SubmitToQueue` use a real compute queue
  (`caps.asyncCompute`). Like Vulkan, the list does **not** wait for graphics work already submitted;
  the next graphics submit and `EndFrame` wait for it on the GPU. State fixups for a compute list run on
  the direct queue first, because a compute queue cannot do transitions into graphics-only states.
- A compute-queue list refuses `BeginRenderPass` / `SetPipeline`, and samples textures in
  `NON_PIXEL_SHADER_RESOURCE` only.

## Limits

- Indirect dispatch (`DispatchIndirect`, `caps.dispatchIndirect`) now works on Vulkan, D3D12 (`ExecuteIndirect`), WebGPU and OpenGL 4.3+. The args buffer needs `BufferUsage::Indirect`; on D3D12 a buffer a previous dispatch wrote is moved UAV -> INDIRECT_ARGUMENT inside the list. Validation used to reject every `DispatchIndirect` (it checked it like a draw); fixed.

## Storage textures

`BindingType::StorageTexture` is a **write-only** image written by a compute shader (HLSL
`RWTexture2D`, WGSL `texture_storage_2d<fmt, write>`). The portable subset:

- texture usage `Storage`; 2D, single sample; format `RGBA8Unorm`, `RGBA16Float` or `RGBA32Float`
  (the layout declares it in `BindingDesc::storageFormat`; the bind group picks one mip with
  `BindGroupEntry::mipLevel`);
- compute visibility only; gated by `caps.storageTextures` (validation enforces all of this).

D3D12 makes one typed UAV per mip and tracks the texture like any other (UAV state, fixups on the
direct queue). WebGPU binds a single-mip view. Not yet: Vulkan (its per-subresource layout tracking
needs a General-layout path), OpenGL (`glBindImageTexture` plus slot parsing) and WebGL1 (no compute).

Also changed: a compute-visible `StorageBuffer` is read-write on WebGPU too (it was always read-only).

- Streaming covers base-colour textures only (not normal / ORM maps). The CPU image must stay loaded.
- GL and WebGPU report no VRAM budget: they stream only after `SetTextureBudget`.
- The GL cache needs `glGetProgramBinary`; without it pipelines compile as before.
- Caches are written when the device is destroyed, beside `pipelineCachePath` (`.d3d12`, `.gl`).
