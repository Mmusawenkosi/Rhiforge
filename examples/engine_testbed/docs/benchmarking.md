# Benchmarking

    testbed --bench draws --headless --backend software --count 5000 --out base.json
    python examples/engine_testbed/tools/compare.py base.json new.json 5

Defaults: 60 warm-up frames, 600 measured, overlay, vsync and validation off. Use a Release build.
Windowed runs include presentation; `--headless` leaves it out. Do not mix the two.

JSON keys: scene, backend, build, width, height, warmup, count (0 = scene default),
memory_used_bytes (0 where unreported), and `frame_ms`, `cpu_record_ms`, `gpu_pass_ms`, each with
samples, median, p95, p99, max, or null.

**Noise:** repeat each run five times and compare typical ones. p95 can jump widely on a busy or
virtual machine. Record commit, compiler and driver yourself; the JSON does not yet.
