// Internal RHI shader (D3D). Registers are D3D registers; built to HLSL with slangc.
cbuffer TitanBlitParams : register(b0) { float4 uvRect; }; // xy = uv offset, zw = uv scale (the source rect)
Texture2D srcTex : register(t0);
SamplerState srcSampler : register(s0);
Texture2DMS<float> msDepth : register(t1); // the depth resolve binds its source here

struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut vsMain(uint id : SV_VertexID) {
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0); // one oversized triangle
    VSOut o;
    o.pos = float4(p, 0.0, 1.0);
    o.uv = p * float2(0.5, -0.5) + 0.5;
    return o;
}
[shader("fragment")]
float4 psBlit(VSOut i) : SV_Target { return srcTex.SampleLevel(srcSampler, uvRect.xy + i.uv * uvRect.zw, 0); }
[shader("fragment")]
float psBlitDepth(VSOut i) : SV_Depth { return srcTex.SampleLevel(srcSampler, uvRect.xy + i.uv * uvRect.zw, 0).x; }
[shader("fragment")]
float psResolveDepth(VSOut i) : SV_Depth { return msDepth.Load(int2(i.pos.xy), 0); }
