// Internal RHI shader (WebGL 1.0): the fullscreen blit, and the empty fragment stage of depth-only pipelines.
struct BlitParams { float4 uv; }; // xy = scale, zw = offset (destination triangle space -> source uv)
[[vk::binding(0, 0)]] ConstantBuffer<BlitParams> params;
[[vk::binding(1, 0)]] Sampler2D<float4> srcTex;

struct VSOut { float4 pos : SV_Position; [[vk::location(0)]] float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut vs([[vk::location(0)]] float2 pos : TEXCOORD0)
{
    VSOut o;
    o.pos = float4(pos, 0.0, 1.0);
    o.uv = (pos * 0.5 + 0.5) * params.uv.xy + params.uv.zw;
    return o;
}

[shader("fragment")]
float4 fs([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target0
{
    return srcTex.Sample(uv);
}

[shader("fragment")]
void fsEmpty()
{
}
