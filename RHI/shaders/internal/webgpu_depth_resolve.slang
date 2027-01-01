// Internal RHI shader (WebGPU): writes sample 0 of a multisampled depth buffer as fragment depth.
// DepthTexture2DMS becomes WGSL texture_depth_multisampled_2d, matching the Depth sample type in
// EnsureDepthResolvePipeline.
[[vk::binding(0, 0)]] DepthTexture2DMS src;

[shader("vertex")]
float4 vs(uint i : SV_VertexID) : SV_Position
{
    float2 p[3] = { float2(-1.0, -3.0), float2(3.0, 1.0), float2(-1.0, 1.0) };
    return float4(p[i], 0.0, 1.0);
}

// SV_Depth must be a struct member: on the return value itself, slangc's WGSL output
// wrote @location(0) instead of @builtin(frag_depth), so the resolved depth stayed 0.
struct DepthOut { float depth : SV_Depth; };

[shader("fragment")]
DepthOut fs(float4 pos : SV_Position)
{
    DepthOut o;
    o.depth = src.Load(int2(pos.xy), 0);
    return o;
}
