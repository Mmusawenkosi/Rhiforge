#!/usr/bin/env python3
"""compare.py base.json new.json [limit-percent]. Exit 1 if a median or p95 got slower by more than the limit."""
import json, sys

a, b = (json.load(open(p)) for p in sys.argv[1:3])
limit = float(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3] != "--median-only" else 5.0
for key in ("scene", "backend", "build", "width", "height", "count"):
    if a[key] != b[key]:
        sys.exit(f"not comparable: {key} is {a[key]} and {b[key]}")
slower = False
# CI (--median-only) judges frame time: the others can be microseconds, where jitter looks huge.
for metric in ("frame_ms",) if "--median-only" in sys.argv else ("frame_ms", "cpu_record_ms", "gpu_pass_ms"):
    if not a[metric] or not b[metric]:
        print(f"{metric}: not available")
        continue
    for q in ("median",) if "--median-only" in sys.argv else ("median", "p95"):
        change = 100 * (b[metric][q] / a[metric][q] - 1) if a[metric][q] else 0.0
        flag = change > limit
        slower |= flag
        print(f"{metric} {q}: {a[metric][q]:.4f} -> {b[metric][q]:.4f} ms ({change:+.1f}%){'  SLOWER' if flag else ''}")
sys.exit(1 if slower else 0)
