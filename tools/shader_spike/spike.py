"""Phase 1 spike: send shaders through every target and compare the resource layouts.

    python tools/shader_spike/spike.py             # needs slangc (spirv-cross for GLSL)
    python tools/shader_spike/spike.py --baseline  # no compiler: committed .spv vs hand-written files

Writes build/shader_spike/report.md. SPIR-V is the reference layout.
The checks are static: they do not render anything.
"""
import argparse, os, re, shutil, struct, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SH = ROOT / "shaders"
STAGES = (("vert", "vertMain", "vs"), ("frag", "fragMain", "ps"))

# ---- parsers: each returns ({(set, binding, kind)}, {vertex locations}) ----------------------

def parse_spirv(data):
    w = struct.unpack(f"<{len(data)//4}I", data)
    if w[0] != 0x07230203:
        raise ValueError("not SPIR-V")
    deco, types, variables, vertex_iface = {}, {}, [], set()
    i = 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xFFFF
        a = w[i+1:i+n]
        if n == 0:
            raise ValueError("corrupt SPIR-V")
        if op == 71:                               # OpDecorate
            deco.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else True
        elif op in (25, 26, 27, 28, 29, 30, 32):   # types
            types[a[0]] = (op, a[1:])
        elif op == 59:                             # OpVariable: type, id, storage class
            variables.append((a[0], a[1], a[2]))
        elif op == 15 and a[0] == 0:               # vertex OpEntryPoint
            j = 2
            while all((a[j] >> s) & 0xFF for s in (0, 8, 16, 24)):
                j += 1
            vertex_iface.update(a[j+1:])
        i += n
    res, locs = set(), set()
    for ptr, var, sc in variables:
        d = deco.get(var, {})
        if sc == 1 and var in vertex_iface and 30 in d:
            locs.add(d[30])
        if 34 not in d or 33 not in d:
            continue
        t = types[ptr][1][1]
        while types[t][0] in (28, 29):
            t = types[t][1][0]
        op, args = types[t]
        if op == 26: kind = "sampler"
        elif op == 25: kind = "texture"
        elif op == 27: kind = "combined"
        elif sc == 12 or 3 in deco.get(t, {}): kind = "storage"
        else: kind = "uniform"
        res.add((d[34], d[33], kind))
    return res, locs

def strip_comments(s):
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", s, flags=re.S)

def entry_attrs(src, entry, pattern):
    """Numbers matched by `pattern` on the entry's parameters, or in the structs they use."""
    m = re.search(rf"\b{entry}\w*\s*\(", src)
    if not m:
        return set()
    depth, i = 1, m.end()
    while i < len(src) and depth:
        depth += {"(": 1, ")": -1}.get(src[i], 0)
        i += 1
    params = src[m.end():i-1]
    found = set(re.findall(pattern, params))
    for name, body in re.findall(r"struct\s+(\w+)\s*\{(.*?)\}", src, re.S):
        if re.search(rf"\b{name}\b", params):
            found |= set(re.findall(pattern, body))
    return {int(x or 0) for x in found}

def parse_hlsl(src, entry=None):
    src = strip_comments(src)
    kinds = {"b": "uniform", "t": "texture", "s": "sampler", "u": "storage"}
    res = {(int(sp or 0), int(n), kinds[c]) for c, n, sp in
           re.findall(r"register\s*\(\s*([btsu])(\d+)\s*(?:,\s*space(\d+))?\s*\)", src)}
    return res, entry_attrs(src, entry, r":\s*TEXCOORD(\d*)") if entry else set()

def parse_wgsl(src, entry=None):
    src = strip_comments(src)
    res, depth = set(), set()
    for attrs, space, name, typ in re.findall(
            r"((?:@\w+\(\d+\)\s*){2,})var\s*(<[^>]*>)?\s*(\w+)\s*:\s*([\w<>, ]+)", src):
        a = dict(re.findall(r"@(\w+)\((\d+)\)", attrs))
        key = (int(a["group"]), int(a["binding"]))
        if "uniform" in space: kind = "uniform"
        elif "storage" in space: kind = "storage"
        elif typ.startswith("sampler"): kind = "sampler"
        else: kind = "texture"
        if typ.startswith("texture_depth"):
            depth.add(key)
        res.add(key + (kind,))
    locs = entry_attrs(src, entry, r"@location\((\d+)\)") if entry else set()
    return res, locs, depth

def parse_glsl(src):
    """Uniform blocks and samplers in DECLARATION order (what the GL backend binds by)."""
    src = strip_comments(src)
    blocks = re.findall(r"\buniform\s+(\w+)\s*\{", src)
    samplers = re.findall(r"\buniform\s+(?:(?:lowp|mediump|highp)\s+)?[iu]?sampler\w+\s+(\w+)", src)
    return blocks, samplers

def diff(label, want, got):
    """`want` is the reference. Returns report lines (empty = match)."""
    out = []
    if want - got: out.append(f"- {label}: missing {sorted(want - got)}")
    if got - want: out.append(f"- {label}: unexpected {sorted(got - want)}")
    return out

# ---- baseline: committed blobs against the hand-written twins --------------------------------

def baseline(report):
    for name in ("unlit", "lit"):
        report.append(f"\n## {name} (committed .spv vs hand-written)")
        ref, refloc = parse_spirv((SH / f"vulkan/rhi/{name}.spv").read_bytes())
        report.append(f"- reference (set, binding, kind): {sorted(ref)}")
        report.append(f"- vertex locations: {sorted(refloc)}")
        hres, hloc = set(), set()
        for stage, _, p in STAGES:
            r, l = parse_hlsl((SH / f"d3d12/rhi/{name}.{stage}.hlsl").read_text(), f"{p}Main")
            hres |= r; hloc |= l if stage == "vert" else set()
        wsrc = (SH / f"webgpu/{name}.wgsl").read_text()
        wres, wloc, wdepth = parse_wgsl(wsrc, "vs_main")
        for label, res, loc in (("HLSL", hres, hloc), ("WGSL", wres, wloc)):
            d = diff(label + " bindings", ref, res) + diff(label + " vertex locations", refloc, loc)
            report.extend(d or [f"- {label}: MATCH"])
        if wdepth:
            report.append(f"- WGSL declares depth textures at {sorted(wdepth)}; SPIR-V/Slang output must too")

# ---- the real spike --------------------------------------------------------------------------

def run(cmd):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    return p.returncode == 0, (p.stdout + p.stderr).strip()

def find_tool(name, override=None):
    if override:
        return override
    sdk = os.environ.get("VULKAN_SDK")
    for d in ([Path(sdk) / "Bin", Path(sdk) / "bin"] if sdk else []):
        hit = shutil.which(name, path=str(d))
        if hit:
            return hit
    return shutil.which(name)

def step(report, label, cmd, output):
    output.unlink(missing_ok=True)
    ok, log = run(cmd)
    ok = ok and output.exists()
    if not ok:
        report.append(f"- **{label}: FAILED**\n```\n{log[:1500]}\n```")
    return ok

def validate(report, label, cmd):
    ok, log = run(cmd)
    report.append(f"- {label}: ok" if ok else f"- **{label}: REJECTED**\n```\n{log[:1500]}\n```")

def spike(src, out, tools, report):
    name = src.stem
    report.append(f"\n## {name}")
    out.mkdir(parents=True, exist_ok=True)
    entries = ["-entry", "vertMain", "-entry", "fragMain"]
    spv_flags = ["-target", "spirv", "-profile", "spirv_1_4", "-emit-spirv-directly", "-fvk-use-entrypoint-name"]
    spv = out / f"{name}.spv"
    if not step(report, "SPIR-V", [tools["slangc"], src, *spv_flags, *entries, "-o", spv], spv):
        return
    ref, refloc = parse_spirv(spv.read_bytes())
    report.append(f"- reference (set, binding, kind): {sorted(ref)}")
    report.append(f"- vertex locations: {sorted(refloc)}")
    if tools["spirv-val"]:
        checked = spv
        if tools["spvfix"]:
            checked = out / f"{name}.fixed.spv"
            run([tools["spvfix"], spv, checked])
        validate(report, "spirv-val", [tools["spirv-val"], "--target-env", "vulkan1.2", checked])

    # HLSL, one file per stage, compiled by fxc exactly as the D3D backends would (SM 5.1).
    hres, hloc, complete = set(), set(), True
    for stage, entry, p in STAGES:
        f = out / f"{name}.{stage}.hlsl"
        if not step(report, f"HLSL {stage}", [tools["slangc"], src, "-target", "hlsl", "-entry", entry, "-o", f], f):
            complete = False
            continue
        r, l = parse_hlsl(f.read_text(), entry)
        hres |= r; hloc |= l if stage == "vert" else set()
        if tools["fxc"]:
            validate(report, f"fxc {stage}", [tools["fxc"], "/nologo", "/T", f"{p}_5_1", "/E", entry,
                                              "/Fo", out / f"{name}.{stage}.cso", f])
    if complete:
        d = diff("HLSL registers", ref, hres) + diff("HLSL TEXCOORD locations", refloc, hloc)
        report.extend(d or ["- HLSL layout: MATCH"])

    wgsl = out / f"{name}.wgsl"
    if step(report, "WGSL", [tools["slangc"], src, "-target", "wgsl", *entries, "-o", wgsl], wgsl):
        wres, wloc, wdepth = parse_wgsl(wgsl.read_text(), "vertMain")
        d = diff("WGSL bindings", ref, wres) + diff("WGSL locations", refloc, wloc)
        report.extend(d or ["- WGSL layout: MATCH"])
        hand = SH / f"webgpu/{name}.wgsl"
        if hand.exists():
            need = parse_wgsl(hand.read_text())[2]
            if need - wdepth:
                report.append(f"- **WGSL: {sorted(need - wdepth)} must be texture_depth_* (pipeline layout says Depth)**")
        if tools["naga"]:
            validate(report, "naga", [tools["naga"], wgsl])

    if not tools["spirv-cross"]:
        report.append("- GLSL: SKIPPED (no spirv-cross)")
        return
    glspv = out / f"{name}.gl.spv"
    if not step(report, "SPIR-V (TARGET_GL)",
                [tools["slangc"], src, *spv_flags, "-DTARGET_GL=1", *entries, "-o", glspv], glspv):
        return
    for label, flags in (("330", ["--no-es", "--version", "330", "--no-420pack-extension"]),
                         ("300es", ["--es", "--version", "300"])):
        blocks, samplers = [], []
        for stage, entry, _ in STAGES:
            f = out / f"{name}.{label}.{stage}"
            if not step(report, f"GLSL {label} {stage}",
                        [tools["spirv-cross"], glspv, "--entry", entry, "--stage", stage, *flags,
                         "--remove-unused-variables", "--output", f], f):
                continue
            b, s = parse_glsl(f.read_text())
            blocks += [x for x in b if x not in blocks]
            samplers += [x for x in s if x not in samplers]
            if tools["glslangValidator"]:
                validate(report, f"glslang {label} {stage}", [tools["glslangValidator"], "-S", stage, f])
        nu = sum(k == "uniform" for *_, k in ref)
        nt = sum(k == "texture" for *_, k in ref)
        report.append(f"- GLSL {label}: blocks in declaration order {blocks} ({len(blocks)} of {nu})")
        report.append(f"- GLSL {label}: samplers in declaration order {samplers} ({len(samplers)} of {nt})")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline", action="store_true")
    ap.add_argument("--slangc"); ap.add_argument("--spirv-cross"); ap.add_argument("--spvfix")
    ap.add_argument("--out", type=Path, default=ROOT / "build/shader_spike")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    report = ["# Shader spike report"]
    if a.baseline:
        baseline(report)
    else:
        tools = {n: find_tool(n) for n in ("spirv-val", "naga", "fxc", "glslangValidator")}
        tools["slangc"] = find_tool("slangc", a.slangc)
        tools["spirv-cross"] = find_tool("spirv-cross", a.spirv_cross)
        tools["spvfix"] = find_tool("titan_spvfix", a.spvfix)
        if not tools["slangc"]:
            sys.exit("slangc not found: install the Vulkan SDK or pass --slangc")
        report.append(f"\nslangc version: {run([tools['slangc'], '-v'])[1]}")
        report.append("Tools not found (checks skipped): " + (", ".join(k for k, v in tools.items() if not v) or "none"))
        for src in (SH / "vulkan/rhi/unlit.slang", SH / "vulkan/rhi/lit.slang", HERE / "probe.slang"):
            spike(src, a.out / src.stem, tools, report)
    path = a.out / ("baseline.md" if a.baseline else "report.md")
    text = "\n".join(report) + "\n"
    path.write_text(text, encoding="utf-8")
    print(text)
    print(f"written: {path}")

if __name__ == "__main__":
    main()
