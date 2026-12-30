// Internal RHI shader (WebGPU): one mip level from the one above, with a fullscreen triangle.
[[vk::binding(0, 0)]] Texture2D<float4> src;
[[vk::binding(1, 0)]] SamplerState lin;

[shader("vertex")]
float4 vs(uint i : SV_VertexID) : SV_Position
{
    float2 p[3] = { float2(-1.0, -3.0), float2(3.0, 1.0), float2(-1.0, 1.0) };
    return float4(p[i], 0.0, 1.0);
}

[shader("fragment")]
float4 fs(float4 pos : SV_Position) : SV_Target0
{
    uint2 size;
    src.GetDimensions(size.x, size.y);
    float2 dst = float2(max(size / 2, uint2(1, 1))); // divide by the DESTINATION size
    // The position is already the pixel centre.
    return src.Sample(lin, pos.xy / dst);
}
