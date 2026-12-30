# RHI P2: modern features

The plan gates each item. This is where each one stands.

| Item | Gate in the plan | State |
|---|---|---|
| Bindless on D3D12 (SM 6.6) | "once Vulkan bindless is consumed by a pass" | **Not started, by design.** Vulkan has `caps.bindless`, but no renderer pass or `scene_renderer` code uses it, so there is nothing for a D3D12 version to match. |
| Ray tracing / mesh shaders / VRS | "only after a single renderer consumer exists" | **Not started, by design.** `caps.rayTracing` / `caps.meshShaders` are probes; no pass consumes them. |
| HDR10 presentation, DXGI | none | **Done** (below). |
| HDR10 presentation, Vulkan | none | Already in the backend (`SwapchainDesc::colorSpace = Hdr10`, `caps.hdr10Output`). |

When a renderer pass starts using Vulkan's bindless tables, mirror them on D3D12 with SM 6.6
`ResourceDescriptorHeap` (D3D12 FL 12_0+; needs DXC, not FXC).

## HDR10 on D3D12

`SwapchainDesc::colorSpace = ColorSpace::Hdr10` now works on D3D12:

- the swapchain is `R10G10B10A2_UNORM` (new `Format::RGB10A2Unorm`) in the
  `RGB_FULL_G2084_NONE_P2020` colour space, with HDR10 mastering metadata;
- it is used only when the display Windows reports for the window is in **HDR mode**; otherwise the
  swapchain is rebuilt as the usual 8-bit one, exactly like Vulkan's fallback. Check
  `swapchain->GetFormat()` (or `IsHdr10()` on the D3D12 swapchain) to see which you got;
- the colour space is re-applied after every resize;
- `caps.hdr10Output` means "DXGI 1.6 is present", not "the display is HDR".

**The renderer must do the encoding.** With an HDR10 swapchain the pixels you write are PQ-encoded
Rec.2020, not sRGB. No TitanForge pass does that yet (nothing requests `Hdr10` today), so turning it
on needs an output pass that tone-maps and applies the ST2084 curve. `Format::RGB10A2Unorm` was added
to every backend's format tables (Vulkan, D3D12, OpenGL, WebGPU); WebGL1 does not support it.

Not covered: HDR on WebGPU / OpenGL (no portable API), and display-brightness queries.
