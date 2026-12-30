// rhi_slangc examples/double.slang --comp computeMain -o double.rshader
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> values : register(u0, space0);

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    uint count, stride;
    values.GetDimensions(count, stride);
    if (id.x < count) values[id.x] = values[id.x] * 2;
}
