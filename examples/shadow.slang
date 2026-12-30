// Draws a mesh and darkens whatever a previously rendered shadow map covers.
#include "rhi.slang"

struct Scene { float4x4 viewProj; float4x4 lightViewProj; };
struct Shadow { DepthTexture2D map; SamplerState samp; };
ParameterBlock<Scene> scene;
ParameterBlock<Shadow> shadow;

struct VSOut { float4 pos : SV_Position; float4 lightPos : TEXCOORD0; };

[shader("vertex")]
VSOut vertMain(float3 position : POSITION)
{
    VSOut o;
    o.pos = mul(scene.viewProj, float4(position, 1.0));
    o.lightPos = mul(scene.lightViewProj, float4(position, 1.0));
    return o;
}

[shader("fragment")]
float4 fragMain(VSOut i) : SV_Target
{
    float3 ndc = i.lightPos.xyz / i.lightPos.w;
    float stored = shadow.map.SampleLevel(shadow.samp, rhiUvFromNdc(ndc.xy), 0.0).r;
    float lit = rhiDepthFromNdc(ndc.z) - 0.002 <= stored ? 1.0 : 0.35;
    return float4(lit, lit, lit, 1.0);
}
