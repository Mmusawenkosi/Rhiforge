# Building

Needs CMake and a C++20 compiler. The testbed needs `RHI_BACKEND_SOFTWARE=ON` (the default) and a static `rhi`.

| CMake option | Default | Meaning |
|---|---|---|
| `RHIFORGE_BUILD_TESTBED` | OFF | Build the testbed (needs `RHIFORGE_BUILD_EXAMPLES=ON`) |
| `TESTBED_WITH_SDL` | ON | OFF builds a headless-only binary with no SDL |

**SDL3:** `external/SDL3/` is used if it has a `CMakeLists.txt`; otherwise `release-3.2.0` is downloaded.

**Linux:** install the X11 or Wayland development packages before configuring, as SDL's Linux README lists.

**Smoke tests:** `ctest --test-dir build -C Release -R testbed`

**Troubleshooting**
- `built without SDL`: reconfigure with `-DTESTBED_WITH_SDL=ON`, or pass `--headless`.
- No window on a remote or CI machine: use `--headless`.
