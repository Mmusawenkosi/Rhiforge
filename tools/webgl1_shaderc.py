#!/usr/bin/env python3
"""shaders/slang/*.slang (with TARGET_WEBGL1) -> *_es1.vert|frag (GLSL ES 1.00).

slangc makes SPIR-V, SPIRV-Cross makes GLSL ES 1.00, and this tool rewrites that into the binding
convention of RHI/webgl1/GL1Reflect.hpp. A family is written only if every stage converts cleanly;
otherwise its existing files stay (the fallback) and a warning says why.

    python tools/webgl1_shaderc.py [--slangc PATH] [--spirv-cross PATH] [--strict]
"""
import argparse, re, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[0]
sys.path.insert(0, str(HERE))
import rhi_shaderc as rhi

# (base, instanced variants): one family shares a texture / uniform-block order.
FAMILIES = [("unlit", ["unlit_instanced"]), ("lit", ["lit_instanced"]), ("imgui", []), ("ui_msdf", []),
            ("sprite2d", []), ("sprite2d_msdf", []), ("light2d", []), ("post", []), ("depth", [])]
VERTEX_ID_LOCATION = 15

# Valid in newer GLSL, not in ES 1.00 (or not on every WebGL 1.0 device).
FORBIDDEN = [(r"\bfor\s*\(\s*;", "a loop without a constant bound (use [ForceUnroll])"), (r"\bwhile\s*\(", "a while loop"),
             (r"\b(?:texture|textureLod|texelFetch|textureGrad)\s*\(", "a GLSL 3 texture call"),
             (r"\b(?:transpose|inverse|trunc|round)\s*\(", "a function missing from ES 1.00"),
             (r"\b(?:uint|uvec\d)\b", "unsigned integers"), (r"\bgl_VertexID\b", "gl_VertexID"),
             (r"\blayout\s*\(", "a layout qualifier")]

PRECISION = """#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
"""

# fwidth 2.857 keeps MSDF text legible (distPx * 0.35); zero derivatives make lit use the vertex normal.
DERIVATIVES = """#ifdef GL_OES_standard_derivatives
#extension GL_OES_standard_derivatives : enable
#define titan_dFdx(v) dFdx(v)
#define titan_dFdy(v) dFdy(v)
#define titan_fwidth(v) fwidth(v)
#else
#define titan_dFdx(v) ((v) * 0.0)
#define titan_dFdy(v) ((v) * 0.0)
#define titan_fwidth(v) ((v) * 0.0 + 2.857)
#endif
"""

def block_name(type_name):
    return re.sub(r"(_std140)?(_\d+)*$", "", type_name)

def unwrap_arrays(src):
    """Newer SPIRV-Cross emits `struct _Array_std140_x_N { T data[N]; };` for array members of a
    uniform block. Turn each such member back into `T name[N];` and drop the `.data` accesses."""
    wrapper = re.compile(r"(?ms)^struct\s+(_Array_\w+)\s*\{\s*(\w+)\s+data\[(\d+)\];\s*\};[ \t]*\n")
    for name, element, count in wrapper.findall(src):
        fields = re.findall(rf"\b{name}\s+(\w+)\s*;", src)
        src = re.sub(rf"\b{name}\s+(\w+)\s*;", lambda m: f"{element} {m[1]}[{count}];", src)
        for field in fields:
            src = re.sub(rf"\.{field}\.data\b", f".{field}", src)
    return wrapper.sub("", src)

def convert(glsl, stage, blocks, textures):
    """One SPIRV-Cross stage -> one *_es1 source.
    blocks / textures: resource names in (set, binding) order, over the whole program."""
    src = re.sub(r"(?m)^\s*#(version|extension)\b.*\n", "", glsl.replace("\r\n", "\n"))
    src = re.sub(r"(?ms)^\s*#ifdef GL_FRAGMENT_PRECISION_HIGH.*?#endif\s*\n", "", src)
    src = re.sub(r"(?m)^\s*precision\s+\w+\s+\w+\s*;\n", "", src)
    src = re.sub(r"\b(?:highp|mediump|lowp)\s+", "", src)

    src = unwrap_arrays(src)

    # Uniform block structs -> the plain uniforms of an //@ubo block.
    declared = {}
    for m in list(re.finditer(r"(?m)^uniform\s+(\w+)\s+(\w+)\s*;\n", src)):
        type_name, instance = m.group(1), m.group(2)
        struct = re.search(rf"(?ms)^struct\s+{type_name}\s*\{{(.*?)\}};\n", src)
        if not struct:
            continue  # a sampler or a plain uniform
        name, lines = block_name(type_name), []
        for member in struct.group(1).split(";"):
            if not member.strip():
                continue
            d = re.match(r"\s*(float|vec2|vec3|vec4|mat3|mat4)\s+(\w+)(?:\[(\d+)\])?\s*$", member)
            if not d:
                raise rhi.ShaderError(f"block {name}: unsupported member '{member.strip()}'")
            kind, field, count = d.groups()
            if field.startswith("skip"):
                if kind != "vec4":
                    raise rhi.ShaderError(f"block {name}: padding '{field}' must be vec4")
                lines.append(f"//@skip {16 * int(count or 1)}")
                continue
            lines.append(f"uniform {kind} {name}_{field}{f'[{count}]' if count else ''};")
            src = re.sub(rf"\b{instance}\.{field}\b", f"{name}_{field}", src)
        declared[re.sub(r"(_\d+)+$", "", instance)] = (name, lines)
        src = src.replace(struct.group(0), "").replace(m.group(0), "")
        if re.search(rf"\b{instance}\b", src):
            raise rhi.ShaderError(f"block {name}: used as a whole or through padding")

    # Combined samplers take the texture's name; they are re-declared below in binding order.
    for combined, ident in re.findall(r"(?m)^uniform\s+(sampler\w+)\s+(\w+)\s*;", src):
        hit = [t for t in textures if rhi.norm(ident).startswith(f"SPIRV_Cross_Combined{t}")]
        if combined != "sampler2D" or len(hit) != 1:
            raise rhi.ShaderError(f"cannot match sampler '{ident}' to one texture")
        src = re.sub(rf"(?m)^uniform\s+{combined}\s+{ident}\s*;\n", "", src)
        src = re.sub(rf"\b{ident}\b", hit[0], src)

    src = re.sub(r"(?m)^(attribute\s+\w+\s+)titan_a(\d+)(\s*;)",
                 lambda m: m[0] if int(m[2]) == VERTEX_ID_LOCATION else f"{m[1]}titan_a{m[2]}{m[3]} //@loc {m[2]}", src)
    src = re.sub(rf"\btitan_a{VERTEX_ID_LOCATION}\b", "titan_VertexID", src)

    derivatives = bool(re.search(r"\b(dFdx|dFdy|fwidth)\s*\(", src))
    src = re.sub(r"\b(dFdx|dFdy|fwidth)\s*\(", r"titan_\1(", src)

    for pattern, what in FORBIDDEN:
        if re.search(pattern, src):
            raise rhi.ShaderError(f"{stage} stage uses {what}")

    head = ["#version 100"]
    body = []
    if stage == "vert":  # empty declarations fix the block order GL1Reflect pairs with the layout
        for resource in blocks:
            if resource[1] is not None:
                body += [f"//@ubo {resource[1]}", "//@endubo"]
    for resource, _ in blocks:
        if resource in declared:
            name, lines = declared[resource]
            body += [f"//@ubo {name}", *lines, "//@endubo"]
    if stage == "frag":
        body += [f"uniform sampler2D {t};" for t in textures]
    preamble = (DERIVATIVES if derivatives else "") + (PRECISION if stage == "frag" else "")
    text = "\n".join(head) + "\n// GENERATED by tools/webgl1_shaderc.py from shaders/slang/. Do not edit.\n"
    text += preamble + "".join(line + "\n" for line in body) + src.strip() + "\n"
    return text

def compile_program(name, tools, tmp, stages):
    source = ROOT / "shaders" / "slang" / f"{name}.slang"
    spv = tmp / f"{name}.spv"
    entries = {"vert": "vertMain", "frag": "fragMain"}
    cmd = [tools["slangc"], source, "-target", "spirv", "-profile", "spirv_1_4", "-emit-spirv-directly",
           "-fvk-use-entrypoint-name", "-DTARGET_GL=1", "-DTARGET_WEBGL1=1"]
    for stage in stages:
        cmd += ["-entry", entries[stage]]
    data = rhi.run(cmd + ["-o", spv], spv)
    resources, push, inputs = rhi.reflect(data)
    if push:
        raise rhi.ShaderError("push constants are not supported here")
    written, read = rhi.varyings(data)
    glsl = {}
    for stage in stages:
        out = tmp / f"{name}.{stage}"
        flags = []
        if stage == "vert":
            for location, _, _ in inputs:
                flags += ["--rename-interface-variable", "in", str(location), f"titan_a{location}"]
            for location in written:
                flags += ["--rename-interface-variable", "out", str(location), f"titan_v{location}"]
        else:
            for location in read:
                flags += ["--rename-interface-variable", "in", str(location), f"titan_v{location}"]
        glsl[stage] = rhi.run([tools["spirv-cross"], spv, "--entry", entries[stage], "--stage", stage,
                               "--es", "--version", "100", *flags, "--output", out], out).decode()
    return glsl, resources

def build_family(base, variants, tools, out_dir):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        programs = {base: compile_program(base, tools, tmp, ["vert", "frag"])}
        for v in variants:
            programs[v] = compile_program(v, tools, tmp, ["vert", "frag"])
        merged = {}
        for _, resources in programs.values():
            for r in resources:
                merged[(r["set"], r["binding"])] = r
        ordered = [merged[k] for k in sorted(merged)]
        textures = [r["name"] for r in ordered if r["kind"] in ("texture", "depth")]
        uniforms = [r["name"] for r in ordered if r["kind"] == "uniform"]
        # The GLSL block name (struct type) for each uniform resource, from whichever stage declares it.
        names = {}
        for glsl, _ in programs.values():
            for text in glsl.values():
                for type_name, instance in re.findall(r"(?m)^uniform\s+(?:\w+p\s+)?(\w+)\s+(\w+)\s*;", text):
                    names[re.sub(r"(_\d+)+$", "", instance)] = block_name(type_name)
        blocks = [(u, names.get(u)) for u in uniforms]
        if any(name is None for _, name in blocks):  # a gap would shift every later binding
            raise rhi.ShaderError(f"a uniform block is declared but never emitted: {blocks}")
        files = {}
        for program, (glsl, _) in programs.items():
            for stage, text in glsl.items():
                files[f"{program}_es1.{stage}"] = convert(text, stage, blocks, textures)
        if tools.get("glslang"):
            for filename, text in files.items():
                (tmp / filename).write_text(text)
                rhi.check([tools["glslang"], tmp / filename], filename)
    for filename, text in files.items():  # all converted: only now replace anything
        path = out_dir / filename
        if not path.exists() or path.read_text() != text:
            path.write_text(text, newline="\n")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--slangc")
    ap.add_argument("--spirv-cross")
    ap.add_argument("--strict", action="store_true", help="exit 1 when any family falls back (CI)")
    ap.add_argument("--output", type=Path, default=ROOT / "shaders" / "opengl" / "rhi")
    a = ap.parse_args()
    try:
        tools = {"slangc": rhi.find_tool("slangc", a.slangc), "spirv-cross": rhi.find_tool("spirv-cross", a.spirv_cross)}
    except rhi.ShaderError as e:
        print(f"warning: WebGL1 shaders not rebuilt, keeping the existing files: {e}", file=sys.stderr)
        sys.exit(1 if a.strict else 0)
    tools["glslang"] = rhi.optional_tool("glslangValidator", tools["slangc"])
    if not tools["glslang"]:
        print("warning: glslangValidator not found: output is not validated until the browser compiles it", file=sys.stderr)
    failed = []
    for base, variants in FAMILIES:
        try:
            build_family(base, variants, tools, a.output)
            print(f"webgl1: {base} generated")
        except (rhi.ShaderError, OSError) as e:
            failed.append(base)
            print(f"warning: webgl1: {base} NOT generated, keeping the existing files: {e}", file=sys.stderr)
    sys.exit(1 if failed and a.strict else 0)

if __name__ == "__main__":
    main()
