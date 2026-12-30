"""Converter tests on SPIRV-Cross-style input: no slangc needed.  python tools/test_webgl1_shaderc.py"""
import unittest
import webgl1_shaderc as w

VERT = """#version 100

struct FrameData_std140
{
    mat4 viewProj;
};

uniform FrameData_std140 frame;

attribute highp vec3 titan_a0;
attribute float titan_a15;
varying mediump vec2 titan_v0;

void main()
{
    gl_Position = frame.viewProj * vec4(titan_a0, titan_a15);
    titan_v0 = titan_a0.xy;
}
"""
FRAG = """#version 100
#extension GL_OES_standard_derivatives : require
precision mediump float;
precision highp int;

struct Lights_std140
{
    highp vec4 ambient;
    highp vec4 skipLights[56];
    highp vec4 lights[16];
};

uniform Lights_std140 lights;

uniform highp sampler2D SPIRV_Cross_CombinedbaseColorbaseSampler;

varying highp vec2 titan_v0;

void main()
{
    gl_FragData[0] = texture2D(SPIRV_Cross_CombinedbaseColorbaseSampler, titan_v0)
        * lights.lights[2] * lights.ambient * fwidth(titan_v0.x);
}
"""
BLOCKS = [("frame", "FrameData"), ("lights", "Lights")]
TEXTURES = ["baseColor", "shadowMap"]

class Convert(unittest.TestCase):
    def test_vertex(self):
        out = w.convert(VERT, "vert", BLOCKS, TEXTURES)
        self.assertTrue(out.startswith("#version 100\n"))
        self.assertIn("attribute vec3 titan_a0; //@loc 0", out)
        self.assertIn("attribute float titan_VertexID;", out)
        self.assertIn("FrameData_viewProj * vec4(titan_a0, titan_VertexID)", out)
        self.assertLess(out.index("//@ubo FrameData"), out.index("//@ubo Lights"))
        self.assertNotIn("highp vec", out)

    def test_fragment(self):
        out = w.convert(FRAG, "frag", BLOCKS, TEXTURES)
        self.assertIn("//@skip 896\nuniform vec4 Lights_lights[16];", out)
        self.assertIn("uniform sampler2D baseColor;\nuniform sampler2D shadowMap;", out)
        self.assertIn("titan_fwidth(titan_v0.x)", out)
        self.assertIn("GL_OES_standard_derivatives : enable", out)
        self.assertNotIn(": require", out)

    def test_wrapped_uniform_arrays(self):
        src = """#version 100
struct _Array_std140_vector_float_4_8
{
    highp vec4 data[8];
};
struct _Array_std140_vector_float_4_56
{
    highp vec4 data[56];
};

struct Lights_std140
{
    _Array_std140_vector_float_4_8 lightsA;
    _Array_std140_vector_float_4_56 skipLights;
    _Array_std140_vector_float_4_8 lightsB;
};

uniform Lights_std140 lights;

void main()
{
    gl_FragData[0] = lights.lightsA.data[1] + lights.lightsB.data[2];
}
"""
        out = w.convert(src, "frag", [("lights", "Lights")], [])
        self.assertIn("uniform vec4 Lights_lightsA[8];\n//@skip 896\nuniform vec4 Lights_lightsB[8];", out)
        self.assertIn("Lights_lightsA[1] + Lights_lightsB[2]", out)
        self.assertNotIn("_Array_", out)

    def test_rejects_what_es100_cannot_run(self):
        for bad in ("for (;;) {}", "int i = 0; while (i < 1) {}", "vec4 c = texture(t, uv);", "uint a;"):
            with self.assertRaises(w.rhi.ShaderError, msg=bad):
                w.convert(f"#version 100\nvoid main() {{ {bad} }}\n", "frag", [], [])

if __name__ == "__main__":
    unittest.main()
