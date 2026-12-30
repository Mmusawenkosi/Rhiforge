# RhiForge Testbed

A small application for testing, profiling and benchmarking engine features.
**Steps 1 to 3, and part of 4:** FPS counter, golden-image tests, Bench mode, and the scenes
`clear_triangle`, `draws`, `fill` and `churn`. GPU backends are selectable but not yet verified.

## Quick start (from the repository root)

    cmake -S . -B build -DRHIFORGE_BUILD_TESTBED=ON -DCMAKE_BUILD_TYPE=Release
    cmake --build build --config Release --target testbed
    build/bin/testbed

With Visual Studio the program is in `build/bin/Release/`.

## Options

| Option | Meaning |
|---|---|
| `--backend software\|null\|vulkan\|d3d12\|d3d11\|opengl\|webgpu` | Default `software`. `null` draws nothing |
| `--size WxH` | Window or image size, default 1280x720 |
| `--headless` | No window; 120 frames unless `--frames` is given |
| `--frames N` | Stop after N frames |
| `--vsync` | Cap to the display, if the video driver supports it |
| `--sw-scale S` | Software render scale, default 1; 0 = adaptive |
| `--no-overlay` | Hide the on-screen counter |
| `--validation` | RHI validation; any error makes the exit code non-zero |
| `--screenshot f.ppm` | Save the last frame |

| `--bench scene` | Measure, see [benchmarking](docs/benchmarking.md) and [profiling](docs/profiling.md) |
| `--list`, `--scene name` | List scenes, choose one |
| `--test all\|name` | Golden-image tests, see [testing](docs/testing.md) |

Escape quits.

## FPS counter

Shown on screen and in the window title: average FPS and milliseconds per frame over
half a second. Compare numbers only from Release builds with the same size and scale.
The counter's own draw is included; use `--no-overlay` to leave it out.

See [building](docs/building.md), [architecture](docs/architecture.md), [testing](docs/testing.md)
and [adding a scene](docs/adding-a-scene.md).
