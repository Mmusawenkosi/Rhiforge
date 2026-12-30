# Testing

    testbed --test all --backend software
    testbed --test clear_triangle --backend null
    ctest --test-dir build -C Release -R testbed

Each scene runs for 30 fixed steps at 320x180 with validation on and no overlay, on a new device.

| Result | Meaning |
|---|---|
| PASS | No RHI errors, and every pixel is within the tolerance of the reference |
| FAIL | An error, a missing reference, or a differing pixel. Exit code 1 |
| SKIP | Unsupported, or nothing to compare (Null draws no pixels). Never counted as a pass |

On failure, `<scene>.actual.ppm` and, if there was a reference, `<scene>.diff.ppm` (differences in
red) are written to `--out`, default `testbed-output/`.

**Tolerance:** 2 per channel by default (`--tolerance`). Raise it only with a written reason.

**GPU backends:** they are compared with the Software references. Inspect any difference before
changing the tolerance.

**Updating references:** `testbed --test <scene> --update-references`, Software only. Look at the new
image before committing it, and say in the commit why it changed.

**Self-check:** `--corrupt-pixel` damages one pixel; the run must fail. CTest runs this too.

Buffer comparison arrives with the first compute scene.

## Internal shader checks

`--test mipmaps`, `blit` and `depth_resolve` (all included in `--test all`) assert exact pixel values,
with no reference images. They cover the operations for which backends run their own shaders; which
shader runs depends on the backend, and some use a driver function instead.

| Check | Proves |
|---|---|
| `mipmaps` | Every level of a 64x64 pattern, including real filtering of a 1-pixel checkerboard |
| `blit` | Scaling, source and destination rectangles, orientation, nothing written outside |
| `depth_resolve` | A resolved 4x depth buffer accepts and rejects a later draw correctly |

Not covered: linear-filtered blits and depth-texture blits.

## Expected device

`tools/run_lavapipe_tests.ps1` also runs `testbed --test all --backend vulkan` on lavapipe against
the Software references, then repeats it with `--corrupt-pixel`, which must fail. It needs a build
with `-DRHIFORGE_BUILD_TESTBED=ON`.

Set `TITAN_EXPECT_DEVICE` to part of a device name (for example `llvmpipe`) and `VulkanBackendTests`
fails on any other device, and fails instead of skipping when there is none.
The testbed's GPU tests honour it too, and `tools/run_lavapipe_tests.ps1` sets it.

## Capability reports

`testbed --gpu-info --backend vulkan` prints the full report. `python tools/compare_caps.py --mesa C:\mesa`
saves it for your GPU and for lavapipe in `docs/capabilities/`, with the differences in `comparison.md`.

## CI

`.github/workflows/ci.yml` builds with GCC, Clang and MSVC, runs the portable tests under sanitizers,
runs the Vulkan tests and golden images on lavapipe, and runs `D3D12SmokeTests` on WARP.
`TITAN_D3D12_WARP=1` forces WARP on any machine.
