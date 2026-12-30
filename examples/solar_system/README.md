# Solar system

Eight planets on real J2000 orbits (starting at today's date), the major moons, Saturn's rings and
the asteroid and Kuiper belts. One instanced draw through RhiForge's WebGPU backend.

## Browser (emsdk 4.0.10 or newer)

Set `EMSDK` to your emsdk folder for the terminal session (PowerShell), then use the presets:

```
$env:EMSDK = 'C:\emsdk'
cmake --preset web-release
cmake --build --preset web-release
cmake --build build-web --target serve
```

Then open http://localhost:8080/solar_system.html.

## Desktop

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DRHIFORGE_BUILD_SOLAR=ON
cmake --build build --target solar_system
```
