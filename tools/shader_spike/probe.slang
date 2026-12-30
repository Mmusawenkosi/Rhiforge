// Spike probe: the user-facing style with NO binding numbers or locations.
// Shows where each target puts ParameterBlocks, push constants and vertex inputs.
struct Frame    { float4x4 viewProj; };
struct Material { float4 tint; Texture2D albedo; SamplerState samp; };
ParameterBlock<Frame> frame;       // expected set 0
ParameterBlock<Material> material; // expected set 1
struct Push { float4 offset; };
[[vk::push_constant]] ConstantBuffer<Push> push;

struct VSIn  { float3 position : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut vertMain(VSIn i) {
    VSOut o;
    o.pos = mul(frame.viewProj, float4(i.position + push.offset.xyz, 1.0));
    o.uv = i.uv;
    return o;
}
[shader("fragment")]
float4 fragMain(VSOut i) : SV_Target {
    return material.albedo.Sample(material.samp, i.uv) * material.tint;
}
