# GPU-driven renderer (Windows)

A compute shader frustum-culls every object and writes its indirect draw arguments. Vulkan and D3D12
use a multi-draw call and texture array when supported. OpenGL 4.3 and D3D11 bind one base-color
texture at a time and multi-draw all objects that use it (D3D11 has no core multi-draw call, so the
RHI issues the indirect draws in a loop). WebGPU and other devices draw one object at a time.
Press F2 to switch backend; each backend gets a new window.
Models load through the TinyGLTF v3 C API;
stb_image decodes their textures. The dependencies are taken from `external/tinygltf` and
`external/stb_image`, or downloaded when no copy is found.

```powershell
cmake -S . -B build -DRHIFORGE_BUILD_SLANG_COMPILER=ON -DRHIFORGE_BUILD_GPU_DRIVEN=ON
cmake --build build --target gpu_driven
./build/bin/gpu_driven                      # built-in textured cubes
./build/bin/gpu_driven path/to/model.glb 5  # a model, 5 x 5 x 5 copies
./build/bin/gpu_driven path/to/model.glb 5 d3d12
./build/bin/gpu_driven path/to/model.glb 5 opengl
./build/bin/gpu_driven path/to/model.glb 5 webgpu
```

The backend argument defaults to Vulkan; `vulkan`, `d3d12`, `d3d11`, `opengl`, and `webgpu` are
available when enabled in the build. Use the right mouse button to look, WASD to fly, Q/E to move
down/up, and Shift to move faster. The title shows the current backend and FPS.

Limits: static meshes, base color only, and no mipmaps. The texture-array path supports up to
256 images, further limited by the device; other backends bind textures per draw.
