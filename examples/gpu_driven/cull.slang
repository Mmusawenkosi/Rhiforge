// Frustum culling: one indirect draw per object, with instanceCount 0 when it is not visible.
struct Object { float4 row0, row1, row2; float4 sphere; uint indexCount; uint firstIndex; int baseVertex; uint material; };
struct DrawArgs { uint indexCount; uint instanceCount; uint firstIndex; int baseVertex; uint firstInstance; };
struct Camera { float4 viewProj[4]; float4 planes[6]; uint objectCount; uint pad0; uint pad1; uint pad2; };

[[vk::binding(0, 0)]] ConstantBuffer<Camera> camera;
[[vk::binding(1, 0)]] StructuredBuffer<Object> objects;
[[vk::binding(2, 0)]] RWStructuredBuffer<DrawArgs> draws;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= camera.objectCount) return;
    Object o = objects[id.x];
    bool visible = true;
    for (int i = 0; i < 6; ++i)
        visible = visible && dot(camera.planes[i].xyz, o.sphere.xyz) + camera.planes[i].w > -o.sphere.w;

    DrawArgs d;
    d.indexCount = o.indexCount;
    d.instanceCount = visible ? 1 : 0;
    d.firstIndex = o.firstIndex;
    d.baseVertex = o.baseVertex;
    d.firstInstance = id.x; // selects the object through the per-instance vertex stream
    draws[id.x] = d;
}
