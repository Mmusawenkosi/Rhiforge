// Frustum culling: one indirect draw per object, with instanceCount 0 when it is not visible.
struct Object { float4 row0, row1, row2; float4 sphere; uint indexCount; uint firstIndex; int baseVertex; uint material; };
struct DrawArgs { uint indexCount; uint instanceCount; uint firstIndex; int baseVertex; uint firstInstance; };
struct Camera { float4 viewProj[4]; float4 planes[6]; uint objectCount; uint useFirstInstance; uint pad1; uint pad2; };
struct ObjectWord { uint value; };

[[vk::binding(0, 0)]] ConstantBuffer<Camera> camera : register(b0, space0);
// The D3D12 backend binds compute-visible storage buffers through UAV root parameters.
[[vk::binding(1, 0)]] RWStructuredBuffer<ObjectWord> objects : register(u1, space0);
[[vk::binding(2, 0)]] RWByteAddressBuffer draws : register(u2, space0);

Object LoadObject(uint index)
{
    uint b = index * 20;
    Object o;
    o.row0 = asfloat(uint4(objects[b].value, objects[b + 1].value, objects[b + 2].value, objects[b + 3].value));
    o.row1 = asfloat(uint4(objects[b + 4].value, objects[b + 5].value, objects[b + 6].value, objects[b + 7].value));
    o.row2 = asfloat(uint4(objects[b + 8].value, objects[b + 9].value, objects[b + 10].value, objects[b + 11].value));
    o.sphere = asfloat(uint4(objects[b + 12].value, objects[b + 13].value, objects[b + 14].value, objects[b + 15].value));
    o.indexCount = objects[b + 16].value;
    o.firstIndex = objects[b + 17].value;
    o.baseVertex = asint(objects[b + 18].value);
    o.material = objects[b + 19].value;
    return o;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= camera.objectCount) return;
    Object o = LoadObject(id.x);
    bool visible = true;
    for (int i = 0; i < 6; ++i)
        visible = visible && dot(camera.planes[i].xyz, o.sphere.xyz) + camera.planes[i].w > -o.sphere.w;

    DrawArgs d;
    d.indexCount = o.indexCount;
    d.instanceCount = visible ? 1 : 0;
    d.firstIndex = o.firstIndex;
    d.baseVertex = o.baseVertex;
    d.firstInstance = camera.useFirstInstance != 0 ? id.x : 0;
    const uint offset = id.x * 20;
    draws.Store4(offset, uint4(d.indexCount, d.instanceCount, d.firstIndex, asuint(d.baseVertex)));
    draws.Store(offset + 16, d.firstInstance);
}
