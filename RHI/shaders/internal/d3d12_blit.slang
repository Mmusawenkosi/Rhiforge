// Internal RHI shader (D3D). Registers are D3D registers; built to HLSL with slangc.
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
[shader("vertex")]
VSOut vsMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0, 1);
    o.uv = p * float2(0.5, -0.5) + 0.5;
    return o;
}
// The root constant (b0) carries the source mip: mip generation chains level N-1 into level N,
// so the shader MUST sample the exact mip (a fixed 0 would re-derive every level from mip 0).
cbuffer BlitParams : register(b0, space0) { float4 uvRect; uint srcMip; }; // uvRect: scale.xy, offset.zw
Texture2D srcTex : register(t0, space0);
SamplerState blitSampler : register(s0, space0);
[shader("fragment")]
float4 psMain(VSOut i) : SV_Target { return srcTex.SampleLevel(blitSampler, i.uv * uvRect.xy + uvRect.zw, srcMip); }
