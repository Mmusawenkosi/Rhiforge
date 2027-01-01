# GPU-driven renderer (Vulkan, Windows)

A compute shader frustum-culls every object and writes the indirect draws. One multi-draw call renders them,
reading base-color textures from an unsized (bindless) array. Models load through tinyGLTF and stb_image,
taken from `external/tinygltf` and `external/stb_image`. tinyGLTF is downloaded only when no copy is found.

```powershell
cmake -S . -B build -DRHIFORGE_BUILD_SLANG_COMPILER=ON -DRHIFORGE_BUILD_GPU_DRIVEN=ON
cmake --build build --target gpu_driven
./build/bin/gpu_driven                      # built-in textured cubes
./build/bin/gpu_driven path/to/model.glb 5  # a model, 5 x 5 x 5 copies
```

Limits: static meshes, base color only, no mipmaps, up to 255 images.
