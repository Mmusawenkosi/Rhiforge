// SPDX-License-Identifier: Apache-2.0
// Portability helpers for shaders compiled with rhi-shaderc:  #include "rhi.slang"
//
// Both helpers are for sampling something that was RENDERED earlier (shadow maps, reflections,
// screen-space effects), starting from a position projected in the shader. They assume the matrix
// that rendered it was built for the running backend (caps.clipYDown, caps.clipDepthZeroToOne).

// The vertex number in a draw without vertex buffers:  uint id : RHI_VERTEX_ID
#if defined(TARGET_GL)
#define RHI_VERTEX_ID SV_VulkanVertexID  // SV_VertexID would need gl_BaseVertex, which GL 3.3 lacks
#else
#define RHI_VERTEX_ID SV_VertexID
#endif

// NDC xy (after the divide by w) -> texture coordinates in the rendered image.
float2 rhiUvFromNdc(float2 ndc)
{
    float2 uv = ndc * 0.5 + 0.5;
#if defined(RHI_FLIP_V)
    uv.y = 1.0 - uv.y;   // D3D and WebGPU: row 0 is the top, NDC y points up
#endif
    return uv;
}

// NDC z (after the divide by w) -> the value the depth buffer holds.
float rhiDepthFromNdc(float z)
{
#if defined(TARGET_GL)
    return z * 0.5 + 0.5; // OpenGL clip depth is -1..1
#else
    return z;
#endif
}

// WebGL 1.0 (GLSL ES 1.00, tools/webgl1_shaderc.py defines TARGET_WEBGL1) has no explicit-LOD
// sampling in fragment shaders, no depth texture type and only constant-bound loops.
#if defined(TARGET_WEBGL1)
#define RHI_DEPTH_TEXTURE2D Texture2D
#define RHI_SAMPLE_LEVEL0(tex, smp, uv) tex.Sample(smp, uv)
#define RHI_UNROLL [ForceUnroll]
#else
#define RHI_DEPTH_TEXTURE2D DepthTexture2D
#define RHI_SAMPLE_LEVEL0(tex, smp, uv) tex.SampleLevel(smp, uv, 0.0)
#define RHI_UNROLL
#endif
