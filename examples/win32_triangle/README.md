# win32_triangle — a triangle through RhiForge, in a raw Win32 window

No SDL, no GLFW: the window is made with the **raw Win32 window API** — `RegisterClassExW`,
`CreateWindowExW`, the message loop, `WM_SIZE` → swapchain resize, `WM_DESTROY` → quit. Everything
else is this package's RHI alone, exercised through the small public surface a windowed app needs:

| Step | What the example calls |
|---|---|
| describe the window | `rhi::SurfaceDesc` — `NativeHandles{Win32, hwnd, hinstance}` + a `pixelSize` hook + the two Vulkan instance extensions |
| wrap it | `rhi::MakeNativeWindow(desc)` → the `NativeWindow` every device/swapchain wants |
| create a device | `rhi::CreateDevice(D3D12 → D3D11 → Vulkan, config, window)` — the first backend that builds wins (`--renderer=` forces one) |
| swapchain | `device->CreateSwapchain(window, desc)`, `Acquire()`, `Present()`, `Resize(w, h)` |
| triangle | two HLSL shaders compiled **at runtime** by the D3D backends through `d3dcompiler_47.dll` (ships with Windows — no shader tools), `CreateRenderPipeline`, an `Upload` vertex buffer, `BeginRenderPass(clear) → SetPipeline → SetVertexBuffer → Draw(3)` |

## Build & run

```bat
cmake -S Rhiforge -B build
cmake --build build --config Release
build\bin\win32_triangle.exe
```

Keys: `Esc` quits. Flags: `--renderer=d3d12|d3d11|vulkan|opengl`, `--novsync`, `--no-validation`.

## Notes

- Validation is ON by default (`DeviceConfig::enableValidation`): RHI checks, the Vulkan
  validation layers and the D3D12 / D3D11 debug layers. `--no-validation` turns it off.
- The Vulkan fallback needs no extra code in the example: the window declares
  `VK_KHR_surface` + `VK_KHR_win32_surface`, and the backend creates the `VkSurfaceKHR` from the
  HWND itself (the direct-surface road).
- On a machine with no GPU device, the example prints each backend's typed
  `rhi::Error` and exits cleanly.
