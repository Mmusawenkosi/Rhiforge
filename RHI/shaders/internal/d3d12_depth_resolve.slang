// Internal RHI shader (D3D). Registers are D3D registers; built to HLSL with slangc.
Texture2DMS<float> source : register(t0);
[shader("vertex")]
float4 vsMain(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * 2 - 1, 0, 1); }
[shader("fragment")]
float psMain(float4 position : SV_Position) : SV_Depth { return source.Load(int2(position.xy), 0); }
