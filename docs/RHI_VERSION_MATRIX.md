# RHI Vulkan Version Matrix (RHI-V1 … RHI-V4)

Section 4.1 of `TitanForge_RHI_Standalone_Plan.pdf`: ONE Vulkan backend that targets devices
from API 1.0 up to 1.4, enabling the highest feature set the physical device and the requested
API version allow, with every missing extension degrading gracefully via Caps.

## The decision core: `RHI/vulkan/VkVersionPlan.hpp`

Pure, header-only functions — no Vulkan calls, no device, no window (that is what makes the
matrix testable headless):

| Function | Role |
|---|---|
| `PackVersion(major, minor, patch)` / `VersionMajor/Minor/Patch` | VK-style packed versions |
| `ClampRequestedVersion(requested, loaderVersion)` | instance request = min(requested, loader, compiled headers); `0` = highest available |
| `PlanVersion(requested, DeviceProbe)` | THE decision: feature chain, extensions, tier, achieved version |

`DeviceProbe` flattens what the physical device reports: core feature structs
(`Vulkan11/12/13/14Features`) and the KHR-extension spellings (queried only when the
extension exists) into one struct. `VersionPlan` says which feature structs ride the
`vkCreateDevice` pNext chain (a driver is never handed a core-X struct for a version it does
not have), which device extensions to enable, which tier was chosen and what really came up.

## Request → achieved

- `DeviceConfig::requestedApiVersion` (packed via `rhi::MakeApiVersion(1, 2)`), `0` = highest
  the headers and loader agree on.
- Instance request clamped to `vkEnumerateInstanceVersion` (a 1.0 loader rejects a higher
  `apiVersion` outright; newer loaders ignore it — clamping keeps the achieved level honest).
- Physical-device scoring prefers devices that meet the request (`+4` over type score).
- Achieved level = `min(request, device)`; `Caps::apiVersion` reports it; `plan.meetsRequest`
  says whether the device satisfied the request (a below-request device still creates, and
  the caps tell the truth — degrade, never lie).

## Tiers

| Tier | When | Pass path | Barriers |
|---|---|---|---|
| Modern | Khronos roadmap profile (needs `vulkan_profiles.hpp`, 1.3+ device) | dynamic rendering | sync2 |
| Standard | core 1.3 (`Vulkan13Features` chain) | `vkCmdBeginRendering` | sync2 |
| Legacy | KHR extensions below core 1.3 (`VK_KHR_dynamic_rendering` + `VK_KHR_synchronization2`) | dynamic rendering | sync2 |
| Basic (render-pass fallback, RHI-V3) | no dynamic rendering in ANY spelling | cached `VkRenderPass` + `VkFramebuffer` | legacy 1.0 `vkCmdPipelineBarrier` |

The Basic tier no longer refuses to start (the old device-level throw is gone). On it:
- pipelines are created against a canonical render pass (Clear/Store spelling of the
  attachment config; load/store ops are not part of render-pass compatibility, so the
  pipelines draw legally inside every op-variant of the same key);
- colour MSAA resolve rides POST-PASS `vkCmdBlitImage` (multisample source -> single-sample
  destination), because subpass resolve attachments would break pipeline compatibility;
- depth resolve has no core-1.0 road, so `Caps::depthResolve` is false there and the
  renderer never requests it;
- extended dynamic state (dynamic stencil reference) rides
  `VK_EXT_extended_dynamic_state` when present, else the pipeline's static reference.

## Feature promotion map

| Capability | Core | KHR spelling below promotion | Caps |
|---|---|---|---|
| multiview / 16-bit storage | 1.1 | not requested | `multiview` / `storageInputOutput16` |
| shaderDrawParameters | 1.1 | `VK_KHR_shader_draw_parameters` | `indirectFirstInstance` |
| timeline semaphore | 1.2 | `VK_KHR_timeline_semaphore` | `timelineSemaphore` |
| descriptor indexing (bindless) | 1.2 | `VK_EXT_descriptor_indexing` + `VK_KHR_maintenance3` | `bindless` / `maxBindlessResources` |
| buffer device address (optional path) | 1.2 | `VK_KHR_buffer_device_address` | `bufferDeviceAddress` |
| drawIndirectCount / hostQueryReset | 1.2 | `VK_KHR_draw_indirect_count` / `VK_EXT_host_query_reset` | `indirectCount` |
| dynamic rendering / synchronization2 | 1.3 | the two KHR extensions | `dynamicRendering` / `synchronization2` |
| host image copy | 1.4 (`VK_KHR_maintenance5`/`6` enabled alongside) | `VK_EXT_host_image_copy` | `hostImageCopy` |
| extended dynamic state | 1.3 | `VK_EXT_extended_dynamic_state` | (pipeline-level: dynamic stencil reference) |

## Public API additions (RHI-V2)

- `IDevice::TimelineValue()` — the payload the next frame's submits signal.
- `IDevice::WaitTimeline(value)` — host join on the device timeline (the WaitIdle that does
  not waitIdle).
- `IDevice::BufferDeviceAddress(BufferHandle)` — the raw `VkBufferDeviceAddress` of a buffer
  created with the new `BufferUsage::ShaderDeviceAddress`; `0` when the caps say no.
- The raw `VkSemaphore` bits stay available through `GetNativeHandles()`.

## Native surfaces (RHI-V4)

`VulkanContext::TryCreateSurfaceFromNativeHandles()` creates the `VkSurfaceKHR` DIRECTLY from
`NativeWindow`'s handles — Win32, Xlib, Wayland, Android, Metal (`VK_EXT_metal_surface`) —
guarded by the `VK_USE_PLATFORM_*` defines CMake sets when the platform headers exist. The
`NativeWindow::CreateVulkanSurface` callback remains the escape hatch (and serves SDL
everywhere else). The Xlib macros (`Bool`/`None`/`Status`) are undef'd right after the Vulkan
include block — the platform headers collide with the RHI's own enum spellings.

## The matrix tests

- `tests/VulkanVersionMatrixTests.cpp` — the mock half (pure): every request 1.0–1.4 × every
  device level 1.0–1.4 × both KHR-availability variants; clamping; tier selection; caps
  mapping; the default-request flow. Runs everywhere (no device, no GPU, no SDK).
- `tests/VulkanBackendTests.cpp` — the real half: caps assertions on a live headless device,
  an explicit-request round trip (`1.3` honoured, `1.0` degrades and reports), the exposed
  timeline API, and a buffer-device-address round trip. Skips cleanly with no ICD; CI runs it
  against lavapipe.

Exit gate (plan 4.1): triangle + textured mesh + compute dispatch on real 1.0 / 1.2 / 1.3+
drivers remains the manual drill on lab hardware; the CI matrix covers the decisions via this
golden and the real device via `vulkan-validation` + `backend-smoke` jobs.
