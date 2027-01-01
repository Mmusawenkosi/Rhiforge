struct Object { float4 row0, row1, row2; float4 sphere; uint indexCount; uint firstIndex; int baseVertex; uint material; };
struct Material { float4 color; uint texture; uint pad0; uint pad1; uint pad2; };
struct Camera { float4 viewProj[4]; float4 planes[6]; uint objectCount; uint pad0; uint pad1; uint pad2; };

[[vk::binding(0, 0)]] ConstantBuffer<Camera> camera;
[[vk::binding(1, 0)]] StructuredBuffer<Object> objects;
[[vk::binding(3, 0)]] StructuredBuffer<Material> materials;
[[vk::binding(4, 0)]] SamplerState linearSampler;
[[vk::binding(0, 1)]] Texture2D<float4> textures[]; // bindless: alone in its set

struct VSIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    [[vk::location(3)]] uint object : TEXCOORD1; // per instance
};
struct VSOut {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 normal : NORMAL;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] nointerpolation uint material : TEXCOORD1;
};

[shader("vertex")]
VSOut vertMain(VSIn v)
{
    Object o = objects[v.object];
    float4 p = float4(v.position, 1);
    float4 world = float4(dot(o.row0, p), dot(o.row1, p), dot(o.row2, p), 1);
    VSOut r;
    r.position = float4(dot(camera.viewProj[0], world), dot(camera.viewProj[1], world),
                        dot(camera.viewProj[2], world), dot(camera.viewProj[3], world));
    // Correct for rotation and uniform scale, which is enough for a demo.
    r.normal = float3(dot(o.row0.xyz, v.normal), dot(o.row1.xyz, v.normal), dot(o.row2.xyz, v.normal));
    r.uv = v.uv;
    r.material = o.material;
    return r;
}

[shader("fragment")]
float4 fragMain(VSOut i) : SV_Target0
{
    Material m = materials[i.material];
    float4 base = textures[NonUniformResourceIndex(m.texture)].Sample(linearSampler, i.uv) * m.color;
    float light = 0.25 + 0.75 * saturate(dot(normalize(i.normal), normalize(float3(0.4, 0.8, 0.5))));
    return float4(base.rgb * light, 1);
}
