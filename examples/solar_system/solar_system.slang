struct VertexInput
{
    [[vk::location(0)]] float2 corner : TEXCOORD0;
    [[vk::location(1)]] float4 rect : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
    [[vk::location(3)]] float4 light : TEXCOORD3;
    [[vk::location(4)]] float4 params : TEXCOORD4;
};

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float4 color : TEXCOORD1;
    [[vk::location(2)]] float4 light : TEXCOORD2;
    [[vk::location(3)]] float4 params : TEXCOORD3;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    output.position = float4(input.rect.xy + input.corner * input.rect.zw, 0.0, 1.0);
    output.uv = input.corner;
    output.color = input.color;
    output.light = input.light;
    output.params = input.params;
    return output;
}

float noise(float3 p)
{
    return sin(p.x * 3.1 + sin(p.y * 4.3))
         * sin(p.y * 3.7 + sin(p.z * 5.1))
         * sin(p.z * 2.9 + sin(p.x * 4.7));
}

[shader("fragment")]
float4 fragmentMain(VertexOutput v) : SV_Target0
{
    const float r = length(v.uv);
    const float edge = fwidth(r);
    const int kind = int(v.light.w + 0.5);

    if (kind == 0)
    {
        const float a = v.color.a * clamp(1.0 - r * r, 0.0, 1.0);
        return float4(v.color.rgb * a, a);
    }
    if (kind == 3)
    {
        const float t = v.params.z;
        const float3 p = float3(v.uv * 14.0, t * 0.4);
        const float disc = 1.0 - smoothstep(0.31 - edge, 0.31 + edge, r);
        const float3 surface = float3(1.0, 0.78, 0.32)
                             + float3(0.14, 0.10, 0.02) * (noise(p) + noise(p * 2.3));
        const float3 glow = v.color.rgb * pow(clamp(1.0 - r, 0.0, 1.0), 2.6)
                          * (1.25 + 0.06 * sin(t * 1.7));
        return float4(surface * disc + glow * (1.0 - disc), disc);
    }

    const float coverage = 1.0 - smoothstep(1.0 - edge, 1.0 + edge, r);
    const float3 n = float3(v.uv, sqrt(max(1.0 - r * r, 0.0)));
    const float spin = v.params.z;
    const float3 p = float3(n.x * cos(spin) + n.z * sin(spin), n.y,
                            n.z * cos(spin) - n.x * sin(spin));
    const float day = max(dot(n, v.light.xyz), 0.0);
    const float rim = pow(1.0 - n.z, 2.5);
    float3 color;

    if (kind == 2)
    {
        const float height = noise(p * 1.3 + 2.0) + 0.5 * noise(p * 2.9) + 0.25 * noise(p * 6.1);
        const float land = smoothstep(0.05, 0.12, height);
        float3 ground = lerp(v.color.rgb,
                             lerp(float3(0.18, 0.50, 0.20), float3(0.62, 0.52, 0.30),
                                  clamp(height, 0.0, 1.0)), land);
        ground = lerp(ground, float3(0.95, 0.95, 0.95), smoothstep(0.82, 0.9, abs(p.y)));
        const float clouds = smoothstep(0.2, 0.75, noise(p * 2.2 + 5.0) + 0.5 * noise(p * 4.7));
        ground = lerp(ground, float3(1.0, 1.0, 1.0), clouds * 0.75);
        const float cities = land * step(0.55, noise(p * 14.0)) * (1.0 - smoothstep(0.0, 0.15, day));
        color = ground * (0.05 + day) + float3(1.0, 0.75, 0.35) * cities * 0.8
              + float3(0.25, 0.55, 1.0) * rim * (0.15 + day);
    }
    else
    {
        const float warp = noise(p * 2.0 + v.params.w);
        const float stripes = sin(p.y * v.params.y + warp * 2.0);
        const float speckle = noise(p * 4.0 + v.params.w * 3.0);
        const float3 surface = v.color.rgb * (1.0 + v.params.x * (stripes + speckle));
        color = surface * (0.05 + day) + v.color.rgb * rim * day * 0.4;
    }
    return float4(color * coverage, coverage);
}
