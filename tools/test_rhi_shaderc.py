# SPDX-License-Identifier: Apache-2.0
"""python tools/test_rhi_shaderc.py   (no compiler needed)

The HLSL / WGSL / GLSL samples are hand-made imitations of compiler output, not captures."""
import unittest
import rhi_shaderc as s

RES = [dict(set=0, binding=0, kind="uniform", name="frame", stages=""),
       dict(set=1, binding=0, kind="uniform", name="material", stages=""),
       dict(set=1, binding=1, kind="texture", name="material_albedo", stages=""),
       dict(set=1, binding=2, kind="sampler", name="material_samp", stages="")]
PUSH = dict(name="push", size=16)

class Tests(unittest.TestCase):
    def test_hlsl(self):
        src = """cbuffer frame_0 : register(b0) { float4 a; }
cbuffer push_0 : register(b1) { float4 b; }
Texture2D<float4 > material_albedo_0 : register(t0);
struct VSIn_0
{
    float3 position_0 : POSITION;
    float2 uv_0 : TEXCOORD0;
};
struct VSOut_0 { float2 uv_0 : TEXCOORD0; };
VSOut_0 vertMain(VSIn_0 i_0) { }
"""
        out, used = s.fix_hlsl(src, RES, PUSH, [(0, "position", "float3"), (3, "uv", "float2")], "vert", "vertMain")
        self.assertIn("frame_0 : register(b0, space0)", out)
        self.assertIn("push_0 : register(b0, space2)", out)
        self.assertIn("material_albedo_0 : register(t1, space1)", out)
        self.assertIn("position_0 : TEXCOORD0;", out)
        self.assertIn("uv_0 : TEXCOORD3;", out)
        self.assertIn("struct VSOut_0 { float2 uv_0 : TEXCOORD0; };", out)
        self.assertEqual(used, {"frame", "material_albedo"})

    def test_hlsl_inputs_without_semantics(self):
        src = """struct VSInput_0
{
    float3 inPosition_0;
    float2 inUv_0;
};
void vertMain(VSInput_0 input_0) { }
"""
        out, _ = s.fix_hlsl(src, [], None, [(0, "inPosition", "float3"), (1, "inUv", "float2")], "vert", "vertMain")
        self.assertIn("inPosition_0 : TEXCOORD0;", out)
        self.assertIn("inUv_0 : TEXCOORD1;", out)
        out, _ = s.fix_hlsl("void vertMain(float3 p_0, float2 uv_0 : UV) { }", [], None,
                            [(0, "p", "float3"), (1, "uv", "float2")], "vert", "vertMain")
        self.assertIn("(float3 p_0 : TEXCOORD0, float2 uv_0 : TEXCOORD1)", out)

    def test_hlsl_unknown_name_is_an_error(self):
        with self.assertRaises(s.ShaderError):
            s.fix_hlsl("Texture2D x_0 : register(t0);", RES, None, [], "frag", "fragMain")

    def test_wgsl(self):
        res = [dict(r) for r in RES]
        src = ("@binding(1) @group(1) var material_albedo_0 : texture_depth_2d;\n"
               "var<push_constant> push_0 : Push_std140_0;\n")
        out = s.fix_wgsl(src, res, PUSH)
        self.assertIn("@group(2) @binding(0) var<uniform> push_0 : Push_std140_0;", out)
        self.assertEqual(res[2]["kind"], "depth")

    def test_glsl(self):
        vert = ("layout(std140) uniform Material_std140\n{\n vec4 t;\n} material;\n"
                "layout(std140) uniform Frame_std140\n{\n mat4 m;\n} frame;\n"
                "layout(std140) uniform Push_std140\n{\n vec4 o;\n} push;\n")
        frag = "uniform highp sampler2D SPIRV_Cross_Combinedmaterial_albedomaterial_samp;\n"
        out = s.fix_glsl({"vert": vert, "frag": frag}, RES, PUSH, self.fail)
        self.assertIn("uniform TitanPush", out["vert"])
        self.assertIn("blocks=Frame_std140,Material_std140 "
                      "samplers=SPIRV_Cross_Combinedmaterial_albedomaterial_samp", out["frag"])

    def test_reflects_the_committed_blob(self):
        from pathlib import Path
        spv = Path(__file__).resolve().parents[1] / "shaders/vulkan/rhi/lit.spv"
        if not spv.exists():
            self.skipTest("no engine tree")
        res, push, inputs = s.reflect(spv.read_bytes())
        self.assertEqual(len(res), 10)
        self.assertIsNone(push)
        self.assertEqual([i[0] for i in inputs], [0, 1, 2, 7, 8])
        self.assertIn((3, 1, "shadowMap"), [(r["set"], r["binding"], r["name"]) for r in res])

    def test_glsl_link_by_name(self):
        s.check_glsl_link("out vec3 rhi_v0;\nout vec2 rhi_v1;", "in highp vec2 rhi_v1;\nlayout(location = 0) out vec4 c;")
        with self.assertRaises(s.ShaderError):
            s.check_glsl_link("out vec3 entryPointParam_color;", "in vec3 vertIn_color;")

    def test_varyings_of_the_committed_blobs(self):
        from pathlib import Path
        folder = Path(__file__).resolve().parents[1] / "shaders/vulkan/rhi"
        if not folder.exists():
            self.skipTest("no engine tree")
        for name in ("unlit", "lit"):
            written, read = s.varyings((folder / f"{name}.spv").read_bytes())
            self.assertTrue(read, name)
            self.assertLessEqual(set(read), set(written), name)

    def test_fill_semantics(self):
        src = "struct O\n{\n float4 pos_0 : SV_Position;\n float3 color_0;\n};\nO vertMain(float3 p : A) { }"
        out = s.fill_semantics(src, [(2, "color")], "vert", "vertMain")
        self.assertIn("color_0 : TEXCOORD2;", out)
        self.assertIn("pos_0 : SV_Position;", out)
        frag = "struct I { float3 color_0; };\nfloat4 fragMain(I i) : SV_Target { }"
        self.assertIn("color_0 : TEXCOORD2;", s.fill_semantics(frag, [(2, "color")], "frag", "fragMain"))

    def test_varying_names_of_the_committed_blob(self):
        from pathlib import Path
        spv = Path(__file__).resolve().parents[1] / "shaders/vulkan/rhi/unlit.spv"
        if not spv.exists():
            self.skipTest("no engine tree")
        got = s.varying_names(spv.read_bytes())
        self.assertEqual(sorted(got["vert"]), [(0, "fragColor"), (1, "fragTexCoord")])
        self.assertEqual(sorted(got["frag"]), [(0, "fragColor"), (1, "fragTexCoord")])

    def test_wgsl_depth_level_is_an_integer(self):
        src = ("var shadow_0 : texture_depth_2d;\nvar color_0 : texture_2d<f32>;\n"
               "a = textureSampleLevel((shadow_0), (s_0), uv + vec2<f32>(f32(x), 1.0f), (0.0f));\n"
               "b = textureSampleLevel((color_0), (s_0), uv, (0.0f));")
        out = s.fix_wgsl_depth_levels(src)
        self.assertIn("1.0f), i32((0.0f)));", out)
        self.assertIn("textureSampleLevel((color_0), (s_0), uv, (0.0f));", out)

    def test_unmark_depth(self):
        import struct
        head = [0x07230203, 0x10400, 0, 9, 0]
        image = [(9 << 16) | 25, 1, 2, 1, 1, 0, 0, 1, 0]
        pack = lambda w: struct.pack(f"<{len(w)}I", *w)
        self.assertEqual(struct.unpack("<14I", s.unmark_depth(pack(head + image)))[9], 0)
        compare = [(6 << 16) | 89, 3, 4, 5, 6, 7]
        self.assertEqual(struct.unpack("<20I", s.unmark_depth(pack(head + image + compare)))[9], 1)

    def test_wgsl_locations(self):
        src = """struct Out_0 { @builtin(position) pos_0 : vec4<f32>, @location(0) normal_0 : vec3<f32>, };
struct In_0 { @location(3) normal_1 : vec3<f32>, };
@vertex fn vertMain(@location(0) p_0 : vec3<f32>) -> Out_0 { }
@fragment fn fragMain( i_0 : In_0) -> @location(0) vec4<f32> { }
"""
        names = {"vert": [(3, "normal")], "frag": [(3, "normal")]}
        out = s.fix_wgsl_locations(src, names, "vertMain", "fragMain")
        self.assertIn("@location(3) normal_0", out)
        self.assertIn("@location(0) p_0", out)  # a vertex input is left alone
        with self.assertRaises(s.ShaderError):
            s.fix_wgsl_locations(src, {"vert": [], "frag": []}, "vertMain", "fragMain")

    def test_wgsl_vertex_inputs_keep_their_gaps(self):
        src = """struct VSOutput_0
{
    @location(3) normal_0 : vec3<f32>,
};
struct vertexInput_0
{
    @location(0) inPosition_0 : vec3<f32>,
    @location(3) inNormal_0 : vec3<f32>,
};
@vertex
fn vertMain( _S1 : vertexInput_0) -> VSOutput_0 { }
"""
        out = s.fix_wgsl_inputs(src, [(0, "inPosition", "float3"), (7, "inNormal", "float3")], "vertMain")
        self.assertIn("@location(7) inNormal_0", out)
        self.assertIn("@location(3) normal_0", out)  # outputs are not inputs

    def test_unread_vertex_inputs_keep_their_place(self):
        hlsl = ("struct In_0\n{\n float3 inPosition_0 : ATTR0;\n float3 inColor_0 : ATTR1;\n float2 inUv_0;\n};\n"
                "void vertMain(In_0 input_0) { }")
        used = [(0, "inPosition", "float3"), (2, "inUv", "float2")]
        out = s.fix_semantics(hlsl, used, "vertMain")
        self.assertIn("inColor_0 : TEXCOORD1;", out)
        self.assertIn("inUv_0 : TEXCOORD2;", out)
        self.assertIn("(In_0 input_0)", out)
        wgsl = ("struct In_0 { @location(0) inPosition_0 : vec3<f32>, @location(1) inColor_0 : vec3<f32>, };\n"
                "@vertex fn vertMain( i : In_0) { }")
        self.assertIn("@location(1) inColor_0", s.fix_wgsl_inputs(wgsl, used, "vertMain"))

    def test_defines_per_target(self):
        calls = []
        def fake(cmd, output):
            calls.append([str(c) for c in cmd])
            if len(calls) == 1:
                raise s.ShaderError("stop")
        original, s.run = s.run, fake
        try:
            with self.assertRaises(s.ShaderError):
                s.compile_pack("a.slang", {"slangc": "slangc", "spirv-cross": "x"}, "v", "f")
        finally:
            s.run = original
        self.assertNotIn("-DRHI_FLIP_V=1", calls[0])  # SPIR-V: no flip
        self.assertTrue(any(c.endswith("shaders") for c in calls[0]))

if __name__ == "__main__":
    unittest.main()
