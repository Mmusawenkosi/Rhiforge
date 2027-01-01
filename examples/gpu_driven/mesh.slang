struct Object { float4 row0, row1, row2; float4 sphere; uint indexCount; uint firstIndex; int baseVertex; uint material; };
struct Material { float4 color; uint texture; uint pad0; uint pad1; uint pad2; };
struct Camera { float4 viewProj[4]; float4 planes[6]; uint objectCount; uint useFirstInstance; uint pad1; uint pad2; };

[[vk::binding(0, 0)]] ConstantBuffer<Camera> camera;
[[vk::binding(1, 0)]] StructuredBuffer<uint> sceneData;
[[vk::binding(0, 1)]] SamplerState linearSampler;
[[vk::binding(1, 1)]] Texture2D<float4> textures[]; // variable texture binding is last in its set

Object LoadObject(uint index)
{
    uint b = index * 20;
    Object o;
    o.row0 = asfloat(uint4(sceneData[b], sceneData[b + 1], sceneData[b + 2], sceneData[b + 3]));
    o.row1 = asfloat(uint4(sceneData[b + 4], sceneData[b + 5], sceneData[b + 6], sceneData[b + 7]));
    o.row2 = asfloat(uint4(sceneData[b + 8], sceneData[b + 9], sceneData[b + 10], sceneData[b + 11]));
    o.sphere = asfloat(uint4(sceneData[b + 12], sceneData[b + 13], sceneData[b + 14], sceneData[b + 15]));
    o.indexCount = sceneData[b + 16];
    o.firstIndex = sceneData[b + 17];
    o.baseVertex = asint(sceneData[b + 18]);
    o.material = sceneData[b + 19];
    return o;
}

Material LoadMaterial(uint index)
{
    uint b = camera.objectCount * 20 + index * 8;
    Material m;
    m.color = asfloat(uint4(sceneData[b], sceneData[b + 1], sceneData[b + 2], sceneData[b + 3]));
    m.texture = sceneData[b + 4];
    m.pad0 = sceneData[b + 5];
    m.pad1 = sceneData[b + 6];
    m.pad2 = sceneData[b + 7];
    return m;
}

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
    Object o = LoadObject(v.object);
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
    Material m = LoadMaterial(i.material);
    float4 base = textures[NonUniformResourceIndex(m.texture)].Sample(linearSampler, i.uv) * m.color;
    float light = 0.25 + 0.75 * saturate(dot(normalize(i.normal), normalize(float3(0.4, 0.8, 0.5))));
    return float4(base.rgb * light, 1);
}
