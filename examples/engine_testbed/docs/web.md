# Web build

Needs emsdk 4.0.10 or newer (see `docs/EMSDK_INSTALL.md`).

    emcmake cmake -S . -B build-web -DRHIFORGE_BUILD_TESTBED=ON -DRHIFORGE_BUILD_SOLAR=OFF -DRHI_BACKEND_WEBGL1=ON
    cmake --build build-web --target testbed
    python -m http.server 8080 --directory build-web/bin

Open http://localhost:8080/testbed.html, or `?backend=webgl1&scene=draws`. The default is WebGPU.

The browser drives the loop (`requestAnimationFrame`), so FPS is capped at the display refresh;
`--vsync` cannot turn that off. Software, tests and Bench mode are desktop only.
