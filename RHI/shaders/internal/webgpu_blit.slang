// Internal RHI shader (WebGPU): a source rectangle onto a destination rectangle.
struct BlitParams { float4 dst; float4 src; }; // (x scale, x offset, y scale, y offset), as WriteBlitParams fills it
[[vk::binding(0, 0)]] ConstantBuffer<BlitParams> params;
[[vk::binding(1, 0)]] Texture2D<float4> srcTex;
[[vk::binding(2, 0)]] SamplerState filt;

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut vs(uint i : SV_VertexID)
{
    float2 p[3] = { float2(-1.0, -3.0), float2(3.0, 1.0), float2(-1.0, 1.0) };
    VSOut o;
    o.pos = float4(p[i].x * params.dst.x + params.dst.y, p[i].y * params.dst.z + params.dst.w, 0.0, 1.0);
    float2 t = float2((p[i].x + 1.0) * 0.5, (1.0 - p[i].y) * 0.5);
    o.uv = float2(t.x * params.src.x + params.src.y, t.y * params.src.z + params.src.w);
    return o;
}

[shader("fragment")]
float4 fs(VSOut input) : SV_Target0
{
    return srcTex.Sample(filt, input.uv);
}
