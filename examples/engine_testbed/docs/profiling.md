# Profiling

`--bench` records, per frame: total wall time, CPU time to record the scene, and GPU time of the scene
pass (from timestamps, read four frames later). `gpu_pass_ms: null` means the backend has no
timestamps. On Software, "GPU" time is the CPU rasterizing.

`--trace t.json` writes a Chrome trace; open it at https://ui.perfetto.dev. Frames are laid end to end.

Not done yet: named scopes per thread, draw and upload counters, the on-screen frame graph, Tracy.
