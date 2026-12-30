#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""rhi-shaderc: one .slang file -> one .rshader pack for Vulkan, D3D11/12, OpenGL/GLES 3 and WebGPU.

    python rhi_shaderc.py tint.slang -o tint.rshader

SPIR-V is the reference layout: (set, binding) there is what the application sees. The other
outputs are rewritten to match it, and anything that cannot be matched is an error.

Pack format (little is parsed, so the C++ loader needs no JSON library):
    RSHADER 1
    res <set> <binding> <uniform|storage|texture|depth|sampler> <v|f|vf> <name>
    vin <location> <float1-4|uint1> <name>
    push <bytes>
    blob <spirv|hlsl|wgsl|glsl330|glsl300es> <all|vert|frag> <entry> <offset> <size>
    end
followed by the blob bytes; offsets count from the first byte after "end\\n".
"""
import argparse, os, re, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

class ShaderError(Exception):
    pass

def norm(name):
    """'material.albedo', 'material_albedo_0' -> 'material_albedo'."""
    return re.sub(r"[^0-9A-Za-z]+", "_", re.sub(r"(_\d+)+$", "", name)).strip("_")

# ---- SPIR-V reflection -----------------------------------------------------------------------

def reflect(data):
    """-> (resources, push or None, vertex inputs)."""
    if len(data) < 20 or len(data) % 4:
        raise ShaderError("not a SPIR-V binary")
    w = struct.unpack(f"<{len(data)//4}I", data)
    if w[0] != 0x07230203:
        raise ShaderError("not a SPIR-V binary")
    names, deco, mdeco, types, consts, variables, iface = {}, {}, {}, {}, {}, [], set()
    i = 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xFFFF
        if n == 0:
            raise ShaderError("corrupt SPIR-V")
        a = w[i+1:i+n]
        if op == 5:
            names[a[0]] = struct.pack(f"<{len(a)-1}I", *a[1:]).split(b"\0")[0].decode()
        elif op == 71:
            deco.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else True
        elif op == 72:
            mdeco.setdefault((a[0], a[1]), {})[a[2]] = a[3] if len(a) > 3 else True
        elif 19 <= op <= 32:
            types[a[0]] = (op, a[1:])
        elif op == 43:
            consts[a[1]] = a[2]
        elif op == 59:
            variables.append((a[0], a[1], a[2]))
        elif op == 15 and a[0] == 0:
            j = 2
            while all((a[j] >> s) & 0xFF for s in (0, 8, 16, 24)):
                j += 1
            iface.update(a[j+1:])
        i += n

    def size(t, matrix_stride=16):
        op, a = types[t]
        if op in (21, 22): return a[0] // 8
        if op == 23: return size(a[0]) * a[1]
        if op == 24: return matrix_stride * a[1]
        if op == 28: return deco.get(t, {}).get(6, size(a[0])) * consts[a[1]]
        if op == 30:
            return max((mdeco.get((t, k), {}).get(35, 0) + size(m, mdeco.get((t, k), {}).get(7, 16))
                        for k, m in enumerate(a)), default=0)
        raise ShaderError("unsupported type in the push constant block")

    resources, push, inputs = [], None, []
    for ptr, var, sc in variables:
        d, name = deco.get(var, {}), names.get(var, "")
        t = types[ptr][1][1]
        if sc == 9:
            push = {"name": norm(name), "size": (size(t) + 3) & ~3}
            continue
        if sc == 1 and var in iface and 30 in d:
            kind, args = types[t]
            scalar, count = (args[0], args[1]) if kind == 23 else (t, 1)
            if types[scalar][0] == 22: fmt = "float" + str(count)
            elif types[scalar][0] == 21 and not types[scalar][1][1] and count == 1: fmt = "uint1"
            else: raise ShaderError(f"vertex input '{name}': use float, float2-4 or uint")
            inputs.append((d[30], norm(name.split(".")[-1]), fmt))
        if 33 not in d:
            continue
        while types[t][0] in (28, 29):
            t = types[t][1][0]
        op = types[t][0]
        if op == 26: kind = "sampler"
        elif op == 25: kind = "texture"
        elif op == 27: raise ShaderError(f"'{name}': declare the texture and the sampler separately")
        elif sc == 12 or 3 in deco.get(t, {}): kind = "storage"
        else: kind = "uniform"
        resources.append({"set": d.get(34, 0), "binding": d[33], "kind": kind, "name": norm(name), "stages": ""})
    resources.sort(key=lambda r: (r["set"], r["binding"]))
    for key in ("name", None):
        seen = set()
        for r in resources:
            k = r[key] if key else (r["set"], r["binding"])
            if k in seen:
                raise ShaderError(f"two resources share {'the name' if key else '(set, binding)'} {k}")
            seen.add(k)
    return resources, push, sorted(inputs)

def varying_names(data):
    """{"vert": [(location, name)] the vertex stage writes, "frag": [...] the fragment stage reads}."""
    w = struct.unpack(f"<{len(data)//4}I", data)
    names, location, storage, iface = {}, {}, {}, {0: set(), 4: set()}  # models: vertex, fragment
    i = 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xFFFF
        a = w[i+1:i+n]
        if op == 5:
            names[a[0]] = struct.pack(f"<{len(a)-1}I", *a[1:]).split(b"\0")[0].decode()
        elif op == 71 and a[1] == 30:
            location[a[0]] = a[2]
        elif op == 59:
            storage[a[1]] = a[2]
        elif op == 15 and a[0] in iface:
            j = 2
            while all((a[j] >> s) & 0xFF for s in (0, 8, 16, 24)):
                j += 1
            iface[a[0]].update(a[j+1:])
        i += n
    def pick(model, storage_class):
        return sorted((location[v], norm(names.get(v, "").split(".")[-1]))
                      for v in iface[model] if v in location and storage.get(v) == storage_class)
    return {"vert": pick(0, 3), "frag": pick(4, 1)}

def varyings(data):
    """Locations the vertex stage writes and the fragment stage reads."""
    found = varying_names(data)
    return [sorted({loc for loc, _ in found[stage]}) for stage in ("vert", "frag")]

def fill_semantics(src, values, stage, entry):
    """D3D needs a semantic on every value passed between stages. Adds TEXCOORD<location> where
    there is none; semantics written in the source are kept."""
    wanted = set()
    if stage == "vert":
        m = re.search(rf"\b(\w+)\s+{entry}\s*\(", src)
        if m: wanted.add(m[1])
    else:
        m = re.search(rf"\b{entry}\s*\(([^)]*)\)", src)
        if m: wanted.update(re.findall(r"\w+", m[1]))
    def struct_body(s):
        if s[1] not in wanted:
            return s[0]
        def member(f):
            for location, name in values:
                got = norm(f[1])
                if got == name or got.endswith("_" + name):
                    return f"{f[1]} : TEXCOORD{location};"
            return f[0]
        return s[0][:s.start(2) - s.start()] + re.sub(r"\b(\w+)\s*;", member, s[2]) + s[0][s.end(2) - s.start():]
    return re.sub(r"struct\s+(\w+)\s*\{(.*?)\}\s*;", struct_body, src, flags=re.S)

def unmark_depth(data):
    """GLSL turns a depth image into sampler2DShadow, which textureLod/texture cannot read. When a
    module never does a comparison sample, describe its depth images as ordinary ones."""
    w = list(struct.unpack(f"<{len(data)//4}I", data))
    images, compares, i = [], False, 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xFFFF
        if op == 25: images.append(i + 4)          # OpTypeImage's Depth operand
        elif op in (89, 90, 93, 94, 97): compares = True
        i += n
    if not compares:
        for at in images:
            w[at] = 0
    return struct.pack(f"<{len(w)}I", *w)

def fix_wgsl_depth_levels(src):
    """WGSL takes an integer mip level for depth textures; Slang writes a float."""
    depth = dict(re.findall(r"var\s+(\w+)\s*:\s*(texture_depth\w*)", src))
    edits = []
    for m in re.finditer(r"\btextureSampleLevel\s*\(", src):
        args, start, level, i = [], m.end(), 1, m.end()
        while i < len(src) and level:
            level += {"(": 1, ")": -1}.get(src[i], 0)
            if level == 0 or (level == 1 and src[i] == ","):
                args.append((start, i))
                start = i + 1
            i += 1
        texture = src[args[0][0]:args[0][1]].strip(" ()") if args else ""
        if texture not in depth:
            continue
        index = 4 if "array" in depth[texture] else 3
        if index < len(args):
            a, b = args[index]
            edits.append((a, b, f" i32({src[a:b].strip()})"))
    for a, b, text in sorted(edits, reverse=True):
        src = src[:a] + text + src[b:]
    return src

def wgsl_interface(src, stage, entry):
    """Text spans holding the values `entry` writes (vert) or reads (frag)."""
    m = re.search(rf"\bfn\s+{entry}\w*\s*\(", src)
    if not m:
        raise ShaderError(f"WGSL: entry point '{entry}' not found")
    depth, i = 1, m.end()
    while i < len(src) and depth:
        depth += {"(": 1, ")": -1}.get(src[i], 0)
        i += 1
    if stage == "vert":
        result = re.match(r"\s*->\s*(\w+)", src[i:])
        spans, used = [], result[1] if result else ""
    else:
        spans, used = [(m.end(), i - 1)], src[m.end():i-1]
    for s in re.finditer(r"struct\s+(\w+)\s*\{(.*?)\}", src, re.S):
        if re.search(rf"\b{s[1]}\b", used):
            spans.append(s.span(2))
    return spans

# @location(n), any other attributes, then the member's name
WGSL_MEMBER = re.compile(r"@location\(\s*(\d+)\s*\)(?:\s*@\w+(?:\([^)]*\))?)*\s*(\w+)\s*:")

def fix_wgsl_inputs(src, inputs, vert):
    """Slang's WGSL may number vertex inputs 0, 1, 2... and drop [[vk::location]] gaps (7 becomes 3).
    Puts them back where SPIR-V, and therefore the application's vertex buffers, have them."""
    edits = []
    # "frag" asks for the spans an entry point READS, which for the vertex entry are its inputs
    for a, b in wgsl_interface(src, "frag", vert):
        previous = -1
        for m in WGSL_MEMBER.finditer(src, a, b):
            got = norm(m[2])
            hits = [loc for loc, name, _ in inputs if got == name or got.endswith("_" + name)]
            previous = hits[0] if hits else previous + 1  # unread inputs are not in SPIR-V
            edits.append((*m.span(1), str(previous)))
    for a, b, text in sorted(edits, reverse=True):
        src = src[:a] + text + src[b:]
    return src

def fix_wgsl_locations(src, values, vert, frag):
    """WebGPU links the stages by location. Numbers each one as SPIR-V does, matching by name,
    then checks that everything the fragment stage reads is written."""
    edits = {}
    for stage, entry in (("vert", vert), ("frag", frag)):
        for a, b in wgsl_interface(src, stage, entry):
            for m in WGSL_MEMBER.finditer(src, a, b):
                got = norm(m[2])
                for location, name in values[stage]:
                    if got == name or got.endswith("_" + name):
                        edits[m.span(1)] = str(location)
    for (a, b), text in sorted(edits.items(), reverse=True):
        src = src[:a] + text + src[b:]
    spans = {stage: wgsl_interface(src, stage, entry) for stage, entry in (("vert", vert), ("frag", frag))}
    found = {stage: {int(m[1]) for a, b in spans[stage] for m in WGSL_MEMBER.finditer(src, a, b)} for stage in spans}
    if found["frag"] - found["vert"]:
        seen = "\n".join(f"{stage}: " + " | ".join(" ".join(src[a:b].split()) for a, b in spans[stage]) for stage in spans)
        raise ShaderError(f"WGSL: the fragment shader reads location(s) {sorted(found['frag'] - found['vert'])} "
                          f"that the vertex shader does not write. Slang emitted:\n{seen}")
    return src

VARYING = r"^[ \t]*(?:layout\s*\([^)]*\)\s*)?(?:(?:flat|smooth|noperspective|centroid)\s+)*{}\s+(?:(?:lowp|mediump|highp)\s+)?\w+\s+(\w+)"

def check_glsl_link(vert, frag):
    """GLSL 330 / ES 300 link the two stages by NAME."""
    written = set(re.findall(VARYING.format("out"), vert, re.M))
    missing = [n for n in re.findall(VARYING.format("in"), frag, re.M) if n not in written]
    if missing:
        raise ShaderError(f"OpenGL: the fragment shader reads {', '.join(missing)}, which the vertex shader does not write")

def set_count(resources):
    return max((r["set"] + 1 for r in resources), default=0)

# ---- HLSL ------------------------------------------------------------------------------------

REGISTER = re.compile(r"(\w+)((?:\s*\[[^\]]*\])?\s*:\s*)register\s*\(\s*([btsu])\d+\s*(?:,\s*space\d+\s*)?\)")

def fix_hlsl(src, resources, push, inputs, stage, entry):
    """Registers become (class + binding, space set); vertex semantics become TEXCOORD<location>."""
    by_name = {r["name"]: r for r in resources}
    used = set()

    def register(m):
        name = norm(m[1])
        if push and name == push["name"]:
            binding, space = 0, set_count(resources)
        elif name in by_name:
            binding, space = by_name[name]["binding"], by_name[name]["set"]
            used.add(name)
        else:
            raise ShaderError(f"HLSL: cannot match '{m[1]}' to a SPIR-V resource")
        return f"{m[1]}{m[2]}register({m[3]}{binding}, space{space})"

    out, count = REGISTER.subn(register, src)
    if count != len(re.findall(r":\s*register\s*\(", src)):
        raise ShaderError("HLSL: found a register clause in a form the tool does not understand")
    if stage == "vert" and inputs:
        out = fix_semantics(out, inputs, entry)
    return out, used

def fix_semantics(src, inputs, entry):
    m = re.search(rf"\b{entry}\s*\(", src)
    if not m:
        raise ShaderError(f"HLSL: entry point '{entry}' not found")
    depth, end = 1, m.end()
    while end < len(src) and depth:
        depth += {"(": 1, ")": -1}.get(src[end], 0)
        end += 1
    params = src[m.end():end-1]
    spans = [(m.end(), end - 1)]
    for s in re.finditer(r"struct\s+(\w+)\s*\{(.*?)\}\s*;", src, re.S):
        if re.search(rf"\b{s[1]}\b", params):
            spans.append(s.span(2))
    found, edits = set(), []
    for begin, stop in spans[1:]:  # struct members, in declaration order
        previous = -1
        for f in re.finditer(r"\b(\w+)(\s*:\s*\w+)?\s*;", src[begin:stop]):
            if f[2] and f[2].split(":")[1].strip().upper().startswith("SV_"):
                continue
            member = norm(f[1])
            hit = next((loc for loc, name, _ in inputs if member == name or member.endswith("_" + name)), None)
            # An input the shader never reads is not in SPIR-V: it follows the one declared before it.
            previous = previous + 1 if hit is None else hit
            edits.append((begin + f.end(1), begin + (f.end(2) if f[2] else f.end(1)), f" : TEXCOORD{previous}"))
            if hit is not None:
                found.add(hit)
    for begin, stop in spans[:1]:  # parameters written straight in the signature
        # a member or parameter name, with or without a semantic after it
        for f in re.finditer(r"\b(\w+)(\s*:\s*\w+)?(?=\s*(?:[;,)]|$))", src[begin:stop]):
            member = norm(f[1])
            for location, name, _ in inputs:
                if member == name or member.endswith("_" + name):
                    edits.append((begin + f.end(1), begin + f.end(), f" : TEXCOORD{location}"))
                    found.add(location)
    missing = [n for loc, n, _ in inputs if loc not in found]
    if missing:
        seen = " | ".join(" ".join(src[a:b].split()) for a, b in spans)
        raise ShaderError(f"HLSL: vertex inputs not found: {', '.join(missing)}. Slang emitted: {seen}")
    for begin, stop, text in sorted(edits, reverse=True):
        src = src[:begin] + text + src[stop:]
    return src

# ---- WGSL ------------------------------------------------------------------------------------

WGSL_VAR = re.compile(r"((?:@\w+\(\d+\)\s*)*)var(\s*<[^>]*>)?\s+(\w+)(\s*:\s*)([\w<>]+)")

def fix_wgsl(src, resources, push):
    """Moves push constants to their reserved group, checks every binding, marks depth textures."""
    by_name = {r["name"]: r for r in resources}
    pushed = []

    def var(m):
        attrs = dict(re.findall(r"@(\w+)\((\d+)\)", m[1]))
        name = norm(m[3])
        if push and name == push["name"]:
            pushed.append(name)
            return f"@group({set_count(resources)}) @binding(0) var<uniform> {m[3]}{m[4]}{m[5]}"
        if "binding" in attrs:
            r = by_name.get(name)
            if not r or (int(attrs["group"]), int(attrs["binding"])) != (r["set"], r["binding"]):
                raise ShaderError(f"WGSL: '{m[3]}' is not where SPIR-V puts it")
            if m[5].startswith("texture_depth"):
                r["kind"] = "depth"
        return m[0]

    out = WGSL_VAR.sub(var, src)
    if push and not pushed:
        raise ShaderError("WGSL: push constant block not found")
    return fix_wgsl_depth_levels(out)

# ---- GLSL ------------------------------------------------------------------------------------

BLOCK = re.compile(r"\buniform\s+(\w+)(\s*\{[^{}]*\}\s*)(\w+)\s*;")
SAMPLER = re.compile(r"\buniform\s+(?:(?:lowp|mediump|highp)\s+)?[iu]?sampler\w+\s+(\w+)")

def fix_glsl(stages, resources, push, warn):
    """`stages` = {"vert": src, "frag": src} with the GL reflection's names. Renames the push block
    to the name the GL backend looks up and stamps the slot order it binds by."""
    out, blocks, samplers = {}, {}, []
    for stage, src in stages.items():
        def block(m):
            if push and norm(m[3]) == push["name"]:
                return f"uniform TitanPush{m[2]}{m[3]};"
            blocks[norm(m[3])] = m[1]
            return m[0]
        out[stage] = BLOCK.sub(block, src)
        if push and re.search(rf"\buniform\s+\w+\s+{push['name']}\w*\s*;", out[stage]):
            raise ShaderError("GLSL: push constants were not emitted as a uniform block")
        samplers += [s for s in SAMPLER.findall(src) if s not in samplers]

    slot_blocks, slot_samplers = [], []
    sampler_names = [r["name"] for r in resources if r["kind"] == "sampler"]
    for r in resources:
        if r["kind"] == "uniform":
            if r["name"] in blocks:
                slot_blocks.append(blocks[r["name"]])
            else:
                warn(f"OpenGL: uniform block '{r['name']}' is unused; later blocks may bind to the wrong slot")
        elif r["kind"] in ("texture", "depth"):
            pairs = {f"SPIRV_Cross_Combined{r['name']}{s}" for s in sampler_names}
            hits = [s for s in samplers if norm(s) in {norm(p) for p in pairs}]
            if len(hits) > 1:
                raise ShaderError(f"OpenGL: texture '{r['name']}' is used with more than one sampler")
            if hits:
                slot_samplers.append(hits[0])
            else:
                warn(f"OpenGL: texture '{r['name']}' is unused or only fetched; check its slot")
    line = "\n// titan-gl-slots:"
    if slot_blocks: line += " blocks=" + ",".join(slot_blocks)
    if slot_samplers: line += " samplers=" + ",".join(slot_samplers)
    return {k: v + line + "\n" for k, v in out.items()}

# ---- compile ---------------------------------------------------------------------------------

def find_tool(name, override):
    if override:
        return override
    sdk = os.environ.get("VULKAN_SDK")
    for d in ([Path(sdk) / "Bin", Path(sdk) / "bin"] if sdk else []):
        hit = shutil.which(name, path=str(d))
        if hit:
            return hit
    hit = shutil.which(name)
    if not hit:
        raise ShaderError(f"{name} not found: install the Vulkan SDK or pass --{name}")
    return hit

def run(cmd, output):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    log = (p.stdout + p.stderr).strip()
    if p.returncode or not output.exists():
        raise ShaderError(log or f"{cmd[0]} failed")  # slangc's own text names the file and line
    if log:
        print(log, file=sys.stderr)
    return output.read_bytes()

def check(cmd, label):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if p.returncode:
        raise ShaderError(f"{label} check failed:\n{(p.stdout + p.stderr).strip()}")

def optional_tool(name, beside):
    """A validator, or None. Looks next to slangc, on PATH, then in the Windows SDK (fxc)."""
    hit = shutil.which(name, path=str(Path(beside).parent)) or shutil.which(name)
    if not hit and name == "fxc":
        kits = Path(os.environ.get("ProgramFiles(x86)", "C:/none")) / "Windows Kits/10/bin"
        found = sorted(kits.glob("*/x64/fxc.exe"))
        hit = str(found[-1]) if found else None
    return hit

def compile_pack(src, tools, vert, frag, includes=(), defines=()):
    slangc, cross = tools["slangc"], tools["spirv-cross"]
    entries = {"vert": vert, "frag": frag}
    both = ["-entry", vert, "-entry", frag]
    here = Path(__file__).resolve().parent
    # rhi.slang: ../RHI/shaders in the source tree, next to the tool once installed
    library = here if (here / "rhi.slang").exists() else here.parent / "RHI" / "shaders"
    common = [x for i in (*includes, library) for x in ("-I", i)] + [f"-D{d}" for d in defines]
    flip = "-DRHI_FLIP_V=1"  # D3D and WebGPU put row 0 of a render target at the top
    spirv = ["-target", "spirv", "-profile", "spirv_1_4", "-emit-spirv-directly", "-fvk-use-entrypoint-name"]
    warn = lambda text: print(f"{src}: warning: {text}", file=sys.stderr)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        spv = run([slangc, src, *common, *spirv, *both, "-o", tmp / "a.spv"], tmp / "a.spv")
        resources, push, inputs = reflect(spv)
        if push and push["size"] > 128:
            raise ShaderError(f"push constants are {push['size']} bytes; the portable limit is 128")
        pair = f"{vert},{frag}"  # both entry points of a one-module blob
        blobs = [("spirv", "all", pair, spv)]

        by_name = {r["name"]: r for r in resources}
        for stage, entry in entries.items():
            f = tmp / f"{stage}.hlsl"
            text = run([slangc, src, *common, flip, "-target", "hlsl", "-entry", entry, "-o", f], f).decode()
            text, used = fix_hlsl(text, resources, push, inputs, stage, entry)
            text = fill_semantics(text, varying_names(spv)[stage], stage, entry)
            if tools.get("fxc"):  # the compiler the D3D backends use: fail now, not at launch
                f.write_text(text)
                check([tools["fxc"], "/nologo", "/T", ("vs" if stage == "vert" else "ps") + "_5_1",
                       "/E", entry, "/Fo", tmp / f"{stage}.cso", f], "D3D")
            for name in used:
                by_name[name]["stages"] += stage[0]
            blobs.append(("hlsl", stage, entry, text.encode()))

        f = tmp / "a.wgsl"
        text = run([slangc, src, *common, flip, "-target", "wgsl", *both, "-o", f], f).decode()
        text = fix_wgsl_locations(fix_wgsl(text, resources, push), varying_names(spv), vert, frag)
        text = fix_wgsl_inputs(text, inputs, vert)
        blobs.append(("wgsl", "all", pair, text.encode()))

        gl = run([slangc, src, *common, "-DTARGET_GL=1", *spirv, *both, "-o", tmp / "gl.spv"], tmp / "gl.spv")
        gl_resources, gl_push, _ = reflect(gl)
        written, read = varyings(gl)
        (tmp / "gl.spv").write_bytes(unmark_depth(gl))
        if set(read) - set(written):
            raise ShaderError(f"the fragment shader reads location(s) {sorted(set(read) - set(written))} "
                              "that the vertex shader does not write")
        # The same name on both sides, chosen by location, or the GL program does not link.
        renames = {stage: [x for loc in locs for x in ("--rename-interface-variable", way, str(loc), f"rhi_v{loc}")]
                   for stage, way, locs in (("vert", "out", written), ("frag", "in", read))}
        targets = [("glsl330", ["--no-es", "--version", "330", "--no-420pack-extension"]),
                   ("glsl300es", ["--es", "--version", "300"])]
        if any(r["kind"] == "storage" for r in gl_resources):
            print(f"note: {Path(src).name}: storage buffers need OpenGL 4.3 / ES 3.1, so no GLSL in this pack "
                  "(OpenGL uses its own lit shader)")
            targets = []
        for label, flags in targets:
            stages = {}
            for stage, entry in entries.items():
                f = tmp / f"{label}.{stage}"
                stages[stage] = run([cross, tmp / "gl.spv", "--entry", entry, "--stage", stage, *flags,
                                     "--remove-unused-variables", "--glsl-emit-push-constant-as-ubo", *renames[stage],
                                     "--output", f], f).decode()
            check_glsl_link(stages["vert"], stages["frag"])
            finished = fix_glsl(stages, gl_resources, gl_push, warn)
            if tools.get("glslang"):  # compile and link both stages, as the driver will
                for stage, text in finished.items():
                    (tmp / f"{label}.{stage}").write_text(text)
                check([tools["glslang"], "-l", tmp / f"{label}.vert", tmp / f"{label}.frag"], label)
            for stage, text in finished.items():
                blobs.append((label, stage, "main", text.encode()))
    for r in resources:
        r["stages"] = r["stages"] or "vf"
    return pack(resources, push, inputs, blobs)

def pack(resources, push, inputs, blobs):
    head, body = ["RSHADER 1"], b""
    head += [f"res {r['set']} {r['binding']} {r['kind']} {r['stages']} {r['name']}" for r in resources]
    head += [f"vin {loc} {fmt} {name}" for loc, name, fmt in inputs]
    if push:
        head.append(f"push {push['size']}")
    for target, stage, entry, data in blobs:
        head.append(f"blob {target} {stage} {entry} {len(body)} {len(data)}")
        body += data
    return ("\n".join(head) + "\nend\n").encode() + body

def main():
    ap = argparse.ArgumentParser(prog="rhi-shaderc")
    ap.add_argument("source", type=Path)
    ap.add_argument("-o", "--output", type=Path, required=True)
    ap.add_argument("--vert", default="vertMain")
    ap.add_argument("--frag", default="fragMain")
    ap.add_argument("-I", dest="includes", action="append", default=[])
    ap.add_argument("-D", dest="defines", action="append", default=[])
    ap.add_argument("--slangc")
    ap.add_argument("--spirv-cross")
    a = ap.parse_args()
    try:
        tools = {"slangc": find_tool("slangc", a.slangc), "spirv-cross": find_tool("spirv-cross", a.spirv_cross)}
        tools["glslang"] = optional_tool("glslangValidator", tools["slangc"])
        tools["fxc"] = optional_tool("fxc", tools["slangc"])
        data = compile_pack(a.source.resolve(), tools, a.vert, a.frag, a.includes, a.defines)
        a.output.parent.mkdir(parents=True, exist_ok=True)
        a.output.write_bytes(data)
    except ShaderError as e:
        print(f"{a.source.resolve()}: error: {e}", file=sys.stderr)
        sys.exit(1)

if __name__ == "__main__":
    main()
