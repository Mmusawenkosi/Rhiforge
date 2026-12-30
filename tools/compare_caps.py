#!/usr/bin/env python3
"""Roadmap 2.4: save the Vulkan capability report of your GPU and of lavapipe, and compare them.

    python tools/compare_caps.py --mesa C:\\mesa

Needs a build with -DRHIFORGE_BUILD_TESTBED=ON. Run from a normal (not Administrator) shell:
the Vulkan loader ignores VK_DRIVER_FILES in an elevated process.
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path


def parse(text):
    """-> (header fields, {section: {name: value}})."""
    header, sections, current = {}, {}, None
    started = False
    for line in text.splitlines():
        if line.startswith("===== GPU"):
            started = True
        elif not started or not line.strip() or line.strip().startswith("Legend:"):
            continue
        elif match := re.match(r"  -- (.+?)(?: \(.*\))? --$", line):
            current = sections.setdefault(match[1], {})
        elif current is None:
            key, _, value = line.partition(":")
            header[key.strip()] = value.strip()
        elif match := re.match(r"    \[([+-])\]([* ]) (.+)$", line):
            current[match[3]] = "yes" if match[1] == "+" else "no"
        elif " : " in line:
            key, _, value = line.strip().partition(" : ")
            current[key] = value
        else:
            current[line.strip()] = "yes"  # the plain extension list
    return header, sections


def compare(gpu_text, lava_text):
    (gpu_head, gpu), (lava_head, lava) = parse(gpu_text), parse(lava_text)
    cell = lambda v: str(v).replace("|", "\\|")
    out = ["# Capabilities: GPU compared with lavapipe", "",
           "Written by `tools/compare_caps.py`. Only differences are listed.", "",
           "| | GPU | lavapipe |", "|---|---|---|"]
    for key in ("Device", "API", "Driver", "Type", "Features", "Extensions"):
        out.append(f"| {key} | {cell(gpu_head.get(key, '-'))} | {cell(lava_head.get(key, '-'))} |")
    names = list(gpu) + [s for s in lava if s not in gpu]
    for section in names:
        a, b = gpu.get(section, {}), lava.get(section, {})
        rows = [(k, a.get(k, "-"), b.get(k, "-")) for k in list(a) + [k for k in b if k not in a]
                if a.get(k, "-") != b.get(k, "-")]
        if not rows:
            continue
        out += ["", f"## {section} ({len(rows)} differences)", "", "| Name | GPU | lavapipe |", "|---|---|---|"]
        out += [f"| {cell(k)} | {cell(x)} | {cell(y)} |" for k, x, y in rows]
    return "\n".join(out) + "\n"


def report(testbed, driver_manifest):
    env = dict(os.environ)
    for name in ("VK_DRIVER_FILES", "VK_ICD_FILENAMES", "TITAN_EXPECT_DEVICE"):
        env.pop(name, None)
    if driver_manifest:
        env["VK_DRIVER_FILES"] = str(driver_manifest)
    run = subprocess.run([str(testbed), "--gpu-info", "--backend", "vulkan"], env=env,
                         capture_output=True, text=True, encoding="utf-8", errors="replace")
    start = run.stdout.find("===== GPU")
    if run.returncode or start < 0:
        sys.exit(f"testbed --gpu-info failed (exit {run.returncode}):\n{run.stdout}\n{run.stderr}")
    return run.stdout[start:]


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("--mesa", required=True, type=Path, help="folder mesa-dist-win was extracted into")
    args.add_argument("--build", default="build", type=Path)
    args.add_argument("--out", default="docs/capabilities", type=Path)
    o = args.parse_args()

    manifest = o.mesa / "x64" / "lvp_icd.x86_64.json"
    if not manifest.is_file():
        sys.exit(f"no lavapipe driver manifest at {manifest}")
    found = [p for n in ("testbed.exe", "testbed") for p in o.build.rglob(n) if p.is_file()]
    if not found:
        sys.exit(f"testbed not found under {o.build}: configure with -DRHIFORGE_BUILD_TESTBED=ON and build")
    testbed = max(found, key=lambda p: p.stat().st_mtime).resolve()

    gpu, lava = report(testbed, None), report(testbed, manifest.resolve())
    gpu_name, lava_name = parse(gpu)[0].get("Device", ""), parse(lava)[0].get("Device", "")
    if "llvmpipe" not in lava_name:
        sys.exit(f"the lavapipe run used '{lava_name}'. Is this shell elevated?")
    if "llvmpipe" in gpu_name:
        sys.exit("the GPU run also used llvmpipe: no real Vulkan GPU driver was found")

    o.out.mkdir(parents=True, exist_ok=True)
    for name, text in (("gpu.txt", gpu), ("lavapipe.txt", lava), ("comparison.md", compare(gpu, lava))):
        (o.out / name).write_text(text, encoding="utf-8")
    print(f"{gpu_name}  vs  {lava_name}\nWritten to {o.out}: gpu.txt, lavapipe.txt, comparison.md")


if __name__ == "__main__":
    main()
