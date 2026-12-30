// Position and colour passed through. Positions are already clip space; where caps.clipYDown is set
// (Vulkan) the application flips its vertex data.
struct VSIn
{
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float3 color : TEXCOORD1;
};
struct VSOut
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 color : COLOR;
};

[shader("vertex")]
VSOut vertexMain(VSIn input)
{
    VSOut o;
    o.position = float4(input.position, 1.0);
    o.color = input.color;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VSOut input) : SV_Target0
{
    return float4(input.color, 1.0);
}
