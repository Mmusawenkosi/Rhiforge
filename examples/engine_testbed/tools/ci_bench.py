#!/usr/bin/env python3
"""ci_bench.py run <testbed> <outdir> [runs]     benchmark every scene, keep the middle run
   ci_bench.py compare <base> <head> [limit%]    exit 1 if a scene's median got slower"""
import json, os, subprocess, sys

if sys.argv[1] == "run":
    exe, out = sys.argv[2], sys.argv[3]
    runs = int(sys.argv[4]) if len(sys.argv) > 4 else 5
    os.makedirs(out, exist_ok=True)
    scenes = subprocess.run([exe, "--list"], capture_output=True, text=True, check=True).stdout.split()
    for scene in scenes:
        results = []
        for _ in range(runs):
            path = os.path.join(out, scene + ".json")
            subprocess.run([exe, "--headless", "--backend", "software", "--bench", scene, "--frames", "200", "--out", path],
                           check=True, stdout=subprocess.DEVNULL)
            results.append(json.load(open(path)))
        results.sort(key=lambda r: r["frame_ms"]["median"])
        json.dump(results[len(results) // 2], open(path, "w"), indent=2)
        print(f"{scene}: {results[len(results) // 2]['frame_ms']['median']:.3f} ms")
else:
    base, head = sys.argv[2], sys.argv[3]
    limit = sys.argv[4] if len(sys.argv) > 4 else "15"
    tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "compare.py")
    failed = False
    for name in sorted(os.listdir(head)):
        if not os.path.exists(os.path.join(base, name)):
            print(f"== {name}: new, nothing to compare")
            continue
        print(f"== {name}", flush=True)
        code = subprocess.run([sys.executable, tool, os.path.join(base, name), os.path.join(head, name), limit, "--median-only"]).returncode
        failed |= code != 0
    sys.exit(1 if failed else 0)
