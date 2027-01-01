// SPDX-License-Identifier: Apache-2.0
// Direct3D 11 tests. The conversion and binding-plan tests are pure C++ and run on every OS.
// The device smoke tests need the D3D11 backend (WARP when there is no GPU).

#include <gtest/gtest.h>
#include "RHI/d3d11/D3D11Convert.hpp"
#include <string>
#include <vector>
#include "RHI/d3d11/D3D11BindingPlan.hpp"

#if RHI_HAS_D3D11
#define NOMINMAX
#include <cstdlib>
#include <cstring>
#include <memory>
#include "RHI/d3d11/D3D11Device.hpp"
#endif

// ---- Conversion tables ----
namespace convert {

using namespace rhi;
namespace A = rhi::D3D11Abi;

TEST(D3D11Convert, ColorFormatsAreTheAsIsRegime) {
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA8Unorm), A::kFormatR8G8B8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA8Srgb), A::kFormatR8G8B8A8Unorm); // sRGB samples as-is (like D3D12 / GL / WebGPU)
    EXPECT_EQ(ToDxgiFormat11(Format::BGRA8Srgb), A::kFormatB8G8R8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::BGRA8Unorm), A::kFormatB8G8R8A8Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::RG16Float), A::kFormatR16G16Float);
    EXPECT_EQ(ToDxgiFormat11(Format::RGBA16Float), A::kFormatR16G16B16A16Float);
    EXPECT_EQ(ToDxgiFormat11(Format::BC7RGBAUnorm), A::kFormatBC7Unorm);
    EXPECT_EQ(ToDxgiFormat11(Format::ASTC4x4Unorm), A::kFormatUnknown); // no D3D11 equivalent
    EXPECT_EQ(ToDxgiFormat11(Format::Undefined), A::kFormatUnknown);
}

TEST(D3D11Convert, SampledDepthIsTypelessWithAColourSrv) {
    EXPECT_EQ(ToDxgiFormat11(Format::Depth32Float), A::kFormatD32Float); // the DSV view
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth32Float, true), A::kFormatR32Typeless);
    EXPECT_EQ(ToDxgiSrvFormat11(Format::Depth32Float), A::kFormatR32Float);
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth24Stencil8, true), A::kFormatR24G8Typeless);
    EXPECT_EQ(ToDxgiSrvFormat11(Format::Depth24Stencil8), A::kFormatR24UnormX8Typeless);
    // a colour format is never typeless, and a non-depth-stencil usage keeps the typed depth format
    EXPECT_EQ(ToDxgiResourceFormat11(Format::RGBA8Unorm, true), A::kFormatR8G8B8A8Unorm);
    EXPECT_EQ(ToDxgiResourceFormat11(Format::Depth32Float, false), A::kFormatD32Float);
}

TEST(D3D11Convert, VertexFormatsAreDistinctAndRight) {
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x3), A::kFormatR32G32B32Float); // NOT R8G8B8A8_TYPELESS (27)
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x2), A::kFormatR32G32Float);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Float32x4), A::kFormatR32G32B32A32Float);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::UInt32), A::kFormatR32Uint);
    EXPECT_EQ(ToDxgiVertexFormat11(VertexFormat::Unorm8x4), A::kFormatR8G8B8A8Unorm);
}

TEST(D3D11Convert, PipelineStateTables) {
    EXPECT_EQ(ToD3D11Compare(CompareOp::Less), A::kCmpLess);
    EXPECT_EQ(ToD3D11Compare(CompareOp::Always), A::kCmpAlways);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::IncrementClamp), A::kStencilIncrSat);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::IncrementWrap), A::kStencilIncr);
    EXPECT_EQ(ToD3D11StencilOp(StencilOp::DecrementWrap), A::kStencilDecr);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::SrcAlpha), A::kBlendSrcAlpha);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::OneMinusSrcAlpha), A::kBlendInvSrcAlpha);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::DstAlpha), 7u);
    EXPECT_EQ(ToD3D11Blend(BlendFactor::DstColor), 9u);
    EXPECT_EQ(ToD3D11BlendOp(BlendOp::ReverseSubtract), A::kBlendOpRevSubtract);
    EXPECT_EQ(ToD3D11Address(AddressMode::Repeat), A::kAddressWrap);
    EXPECT_EQ(ToD3D11Address(AddressMode::ClampToEdge), A::kAddressClamp);
    EXPECT_EQ(ToD3D11Cull(CullMode::None), A::kCullNone);
    EXPECT_EQ(ToD3D11Cull(CullMode::Front), A::kCullFront);
    EXPECT_EQ(ToD3D11Cull(CullMode::Back), A::kCullBack);
    EXPECT_EQ(ToD3D11Topology(PrimitiveTopology::TriangleStrip), A::kTopoTriangleStrip);
    EXPECT_EQ(ToD3D11InputStep(VertexStep::PerInstance), A::kInputPerInstance);
}

TEST(D3D11Convert, SamplerFilters) {
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, false), 0x15u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Nearest, FilterMode::Nearest, FilterMode::Nearest, false), 0u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Nearest, false), 0x14u);
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Linear, FilterMode::Linear, true), A::kFilterAnisotropic);
    // the scene sampler: nearest magnification, linear minification + mips (pixel art stays crisp)
    EXPECT_EQ(ToD3D11Filter(FilterMode::Linear, FilterMode::Nearest, FilterMode::Linear, false), 0x11u);
}

TEST(D3D11Convert, SubresourceMathAndAlignment) {
    EXPECT_EQ(CalcSubresource11(0, 0, 5), 0u);
    EXPECT_EQ(CalcSubresource11(2, 0, 5), 2u);
    EXPECT_EQ(CalcSubresource11(2, 3, 5), 17u); // mip + slice * mips
    EXPECT_EQ(AlignUp11(1, 256), 256u);
    EXPECT_EQ(AlignUp11(256, 256), 256u);
    EXPECT_EQ(AlignUp11(257, 256), 512u);
}

TEST(D3D11Convert, ShaderProfilesFollowTheFeatureLevel) {
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Vertex, A::kFeatureLevel11_1), "vs_5_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Fragment, A::kFeatureLevel11_0), "ps_5_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Vertex, A::kFeatureLevel10_1), "vs_4_1");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Fragment, A::kFeatureLevel10_0), "ps_4_0");
    EXPECT_STREQ(ShaderProfile11(ShaderStage::Compute, A::kFeatureLevel11_0), "cs_5_0");
}

} // namespace convert

// ---- Binding plan and HLSL register remap ----
namespace binding_plan {

using namespace rhi;
using namespace rhi::Dx11;

namespace {
    constexpr ShaderStage V = ShaderStage::Vertex, F = ShaderStage::Fragment;

    BindingDesc B(uint32_t binding, BindingType type, ShaderStage vis, bool dyn = false, SamplerHandle sampler = {}) {
        BindingDesc d;
        d.binding = binding; d.type = type; d.visibility = vis; d.dynamicOffset = dyn; d.staticSampler = sampler;
        return d;
    }

    struct SceneSets {
        std::vector<BindingDesc> frame, object, material, lights;
        SceneSets() {
            const SamplerHandle sampler = SamplerHandle::Make(1, 1);
            frame = {B(0, BindingType::UniformBuffer, V), B(1, BindingType::Sampler, F, false, sampler)};
            object = {B(0, BindingType::UniformBuffer, V | F, true)};
            material = {B(0, BindingType::SampledTexture, F), B(1, BindingType::Sampler, F), B(2, BindingType::SampledTexture, F),
                        B(3, BindingType::SampledTexture, F), B(4, BindingType::UniformBuffer, F, true)};
            lights = {B(0, BindingType::UniformBuffer, F), B(1, BindingType::SampledTexture, F), B(2, BindingType::StorageBuffer, F),
                      B(3, BindingType::UniformBuffer, F)};
        }
        std::vector<std::span<const BindingDesc>> Spans(bool withLights) const {
            std::vector<std::span<const BindingDesc>> s = {frame, object, material};
            if (withLights) s.push_back(lights);
            return s;
        }
    };
}

TEST(D3D11BindingPlan, SceneLayoutGetsFlatSlotsInLayoutOrder) {
    const SceneSets scene;
    const auto sets = scene.Spans(true);
    const BindingPlan plan = PlanBindings(sets, {});
    ASSERT_TRUE(plan.error.empty()) << plan.error;
    // constant buffers: frame b0, object b0, material b4, lights b0, lights b3
    EXPECT_EQ(plan.cbCount, 5u);
    EXPECT_EQ(plan.Find(0, 0)->slot, 0u);
    EXPECT_EQ(plan.Find(1, 0)->slot, 1u);
    EXPECT_EQ(plan.Find(2, 4)->slot, 2u);
    EXPECT_EQ(plan.Find(3, 0)->slot, 3u);
    EXPECT_EQ(plan.Find(3, 3)->slot, 4u);
    // shader resources: material t0 t2 t3, lights t1 (shadow map), lights t2 (storage buffer, read-only = SRV)
    EXPECT_EQ(plan.srvCount, 5u);
    EXPECT_EQ(plan.Find(2, 0)->slot, 0u);
    EXPECT_EQ(plan.Find(2, 2)->slot, 1u);
    EXPECT_EQ(plan.Find(2, 3)->slot, 2u);
    EXPECT_EQ(plan.Find(3, 1)->slot, 3u);
    EXPECT_EQ(plan.Find(3, 2)->cls, SlotClass::Srv);
    EXPECT_EQ(plan.Find(3, 2)->slot, 4u);
    // samplers: the frame's static one, then the material's per-group one
    EXPECT_EQ(plan.samplerCount, 2u);
    EXPECT_EQ(plan.Find(0, 1)->slot, 0u);
    EXPECT_TRUE(plan.Find(0, 1)->staticSampler.IsValid());
    EXPECT_EQ(plan.Find(2, 1)->slot, 1u);
    EXPECT_FALSE(plan.Find(2, 1)->staticSampler.IsValid());
    EXPECT_TRUE(plan.Find(1, 0)->dynamicOffset);
    EXPECT_EQ(plan.Find(9, 9), nullptr);
}

TEST(D3D11BindingPlan, ComputeVisibleStorageIsAWritableUav) {
    std::vector<BindingDesc> set = {B(0, BindingType::StorageBuffer, ShaderStage::Compute), B(1, BindingType::StorageTexture, ShaderStage::Compute),
                                    B(2, BindingType::StorageBuffer, F)};
    std::vector<std::span<const BindingDesc>> sets = {set};
    const BindingPlan plan = PlanBindings(sets, {});
    EXPECT_EQ(plan.Find(0, 0)->cls, SlotClass::Uav);
    EXPECT_EQ(plan.Find(0, 1)->cls, SlotClass::Uav);
    EXPECT_EQ(plan.Find(0, 1)->slot, 1u);
    EXPECT_EQ(plan.Find(0, 2)->cls, SlotClass::Srv);
    EXPECT_EQ(plan.uavCount, 2u);
    EXPECT_EQ(plan.srvCount, 1u);
}

TEST(D3D11BindingPlan, SampledTextureArraysTakeConsecutiveSlots) {
    BindingDesc arr = B(0, BindingType::SampledTexture, F);
    arr.count = 4;
    std::vector<BindingDesc> set = {arr, B(1, BindingType::SampledTexture, F)};
    std::vector<std::span<const BindingDesc>> sets = {set};
    const BindingPlan plan = PlanBindings(sets, {});
    EXPECT_EQ(plan.srvCount, 5u);
    EXPECT_EQ(plan.Find(0, 1)->slot, 4u);
    uint32_t slot = 99;
    EXPECT_TRUE(plan.Lookup(SlotClass::Srv, 0, 2, slot)); // register t2 is element 2 of the array
    EXPECT_EQ(slot, 2u);
}

TEST(D3D11BindingPlan, PushConstantsGetReservedCbufferSlotsInTheNextSpace) {
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    PipelineLayoutDesc::PushConstantRange a{V, 0, 64}, b{F, 64, 16};
    const PipelineLayoutDesc::PushConstantRange ranges[] = {a, b};
    const BindingPlan plan = PlanBindings(sets, ranges);
    ASSERT_EQ(plan.push.size(), 2u);
    EXPECT_EQ(plan.pushSpace, 3u);          // space == sets.size(), the D3D12 convention
    EXPECT_EQ(plan.push[0].slot, 3u);       // after the 3 layout cbuffers (frame, object, material b4)
    EXPECT_EQ(plan.push[1].slot, 4u);
    uint32_t slot = 0;
    EXPECT_TRUE(plan.Lookup(SlotClass::Cbv, 3, 1, slot));
    EXPECT_EQ(slot, 4u);
    EXPECT_FALSE(plan.Lookup(SlotClass::Cbv, 3, 2, slot)); // only two ranges
}

TEST(D3D11BindingPlan, ExceedingTheTablesIsReported) {
    std::vector<BindingDesc> set;
    for (uint32_t i = 0; i < 15; ++i) set.push_back(B(i, BindingType::UniformBuffer, V));
    std::vector<std::span<const BindingDesc>> sets = {set};
    EXPECT_FALSE(PlanBindings(sets, {}).error.empty()); // 15 > 14 cbuffer slots

    std::vector<BindingDesc> samplers;
    for (uint32_t i = 0; i < 17; ++i) samplers.push_back(B(i, BindingType::Sampler, F));
    std::vector<std::span<const BindingDesc>> sets2 = {samplers};
    EXPECT_FALSE(PlanBindings(sets2, {}).error.empty()); // 17 > 16 sampler slots
}

TEST(D3D11HlslRemap, UnlitFragmentFlattensItsRegisters) {
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    const BindingPlan plan = PlanBindings(sets, {});
    const std::string hlsl =
        "cbuffer u_object : register(b0, space1) {\n    column_major float4x4 model;\n};\n"
        "Texture2D u_baseColor : register(t0, space2);\n"
        "SamplerState u_sampler : register(s1, space0); // the layout's static sampler\n";
    const HlslRemapResult r = RemapHlslRegisters(hlsl, plan);
    EXPECT_EQ(r.rewritten, 3u);
    EXPECT_TRUE(r.unmapped.empty());
    EXPECT_NE(r.text.find("cbuffer u_object : register(b1)"), std::string::npos) << r.text;
    EXPECT_NE(r.text.find("Texture2D u_baseColor : register(t0)"), std::string::npos) << r.text;
    EXPECT_NE(r.text.find("SamplerState u_sampler : register(s0)"), std::string::npos) << r.text;
    EXPECT_EQ(r.text.find("space"), std::string::npos) << r.text; // no register space survives
    EXPECT_EQ(r.text.find("register(b0, space"), std::string::npos);
}

TEST(D3D11HlslRemap, ClusteredLitFragmentMapsEveryDeclaration) {
    const SceneSets scene;
    const auto sets = scene.Spans(true);
    const BindingPlan plan = PlanBindings(sets, {});
    const std::string hlsl =
        "cbuffer u_object : register(b0, space1) { float4 a; };\n"
        "cbuffer u_material : register(b4, space2) { float4 b; };\n"
        "cbuffer u_lights : register(b0, space3) { float4 c; };\n"
        "Texture2D u_baseColor : register(t0, space2);\n"
        "Texture2D u_orm : register(t2, space2);\n"
        "Texture2D u_normal : register(t3, space2);\n"
        "Texture2D u_shadowMap : register(t1, space3);\n"
        "SamplerState u_sampler : register(s1, space0);\n"
        "cbuffer u_cascade : register(b3, space3) { float4 d; };\n"
        "StructuredBuffer<uint> u_clusters : register(t2, space3);\n";
    const HlslRemapResult r = RemapHlslRegisters(hlsl, plan);
    EXPECT_EQ(r.rewritten, 10u);
    EXPECT_TRUE(r.unmapped.empty());
    for (const char* expect : {"u_object : register(b1)", "u_material : register(b2)", "u_lights : register(b3)",
                               "u_baseColor : register(t0)", "u_orm : register(t1)", "u_normal : register(t2)",
                               "u_shadowMap : register(t3)", "u_sampler : register(s0)", "u_cascade : register(b4)",
                               "u_clusters : register(t4)"})
        EXPECT_NE(r.text.find(expect), std::string::npos) << expect << "\n" << r.text;
    EXPECT_EQ(r.text.find("space"), std::string::npos);
}

TEST(D3D11HlslRemap, FlatSlotsNeverCollide) {
    // Two cbuffers share register b0 in different spaces: the flat slots must differ.
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    const BindingPlan plan = PlanBindings(sets, {});
    const HlslRemapResult r = RemapHlslRegisters("cbuffer A : register(b0, space0) {};\ncbuffer B : register(b0, space1) {};", plan);
    EXPECT_NE(r.text.find("A : register(b0)"), std::string::npos) << r.text;
    EXPECT_NE(r.text.find("B : register(b1)"), std::string::npos) << r.text;
}

TEST(D3D11HlslRemap, UnknownRegistersGetUniqueSpillSlots) {
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    const BindingPlan plan = PlanBindings(sets, {});
    // t7/space3 and t8/space3 are not in the layout; they must not alias a planned slot or each other,
    // and a repeated declaration of the same register shares its spill slot.
    const HlslRemapResult r = RemapHlslRegisters(
        "Texture2D a : register(t7, space3); Texture2D b : register(t8, space3); Texture2D c : register(t7, space3);", plan);
    EXPECT_EQ(r.unmapped.size(), 2u);
    ASSERT_EQ(plan.srvCount, 3u);
    EXPECT_NE(r.text.find("a : register(t3)"), std::string::npos) << r.text;
    EXPECT_NE(r.text.find("b : register(t4)"), std::string::npos) << r.text;
    EXPECT_NE(r.text.find("c : register(t3)"), std::string::npos) << r.text;
}

TEST(D3D11HlslRemap, CommentsStringsAndSpacelessRegistersAreLeftAlone) {
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    const BindingPlan plan = PlanBindings(sets, {});
    const std::string hlsl =
        "// Texture2D old : register(t0, space2);\n"
        "/* SamplerState gone : register(s1, space0); */\n"
        "#include \"register(t0, space2).hlsli\"\n"
        "cbuffer Blit : register(b0) { uint mip; };\n"      // already flat
        "float register_value = 1; int myregister = 2;\n"    // identifiers that merely contain the word
        "Texture2D live : register( t0 , space2 );\n";       // whitespace tolerated
    const HlslRemapResult r = RemapHlslRegisters(hlsl, plan);
    EXPECT_EQ(r.rewritten, 1u);
    ASSERT_EQ(r.unmapped.size(), 1u);
    EXPECT_NE(r.unmapped[0].find("b0"), std::string::npos);
    EXPECT_NE(r.text.find("// Texture2D old : register(t0, space2);"), std::string::npos);
    EXPECT_NE(r.text.find("/* SamplerState gone : register(s1, space0); */"), std::string::npos);
    EXPECT_NE(r.text.find("\"register(t0, space2).hlsli\""), std::string::npos);
    EXPECT_NE(r.text.find("cbuffer Blit : register(b0)"), std::string::npos);
    EXPECT_NE(r.text.find("float register_value = 1; int myregister = 2;"), std::string::npos);
    EXPECT_NE(r.text.find("Texture2D live : register(t0);"), std::string::npos) << r.text;
}

TEST(D3D11HlslRemap, UnqualifiedSlangRegistersFlattenWhenUnambiguous) {
    std::vector<BindingDesc> compute = {
        B(0, BindingType::UniformBuffer, ShaderStage::Compute),
        B(1, BindingType::StorageBuffer, ShaderStage::Compute),
        B(2, BindingType::StorageBuffer, ShaderStage::Compute)};
    std::vector<std::span<const BindingDesc>> computeSets = {compute};
    const BindingPlan computePlan = PlanBindings(computeSets, {});
    const HlslRemapResult cull = RemapHlslRegisters(
        "cbuffer camera : register(b0); RWStructuredBuffer<uint> objects : register(u1); "
        "RWByteAddressBuffer draws : register(u2);", computePlan);
    EXPECT_EQ(cull.rewritten, 2u);
    EXPECT_TRUE(cull.unmapped.empty());
    EXPECT_NE(cull.text.find("objects : register(u0)"), std::string::npos) << cull.text;
    EXPECT_NE(cull.text.find("draws : register(u1)"), std::string::npos) << cull.text;

    std::vector<BindingDesc> mesh = {
        B(0, BindingType::UniformBuffer, V), B(1, BindingType::StorageBuffer, V),
        B(4, BindingType::Sampler, F)};
    std::vector<BindingDesc> textures = {B(0, BindingType::SampledTexture, F)};
    std::vector<std::span<const BindingDesc>> meshSets = {mesh, textures};
    const BindingPlan meshPlan = PlanBindings(meshSets, {});
    const HlslRemapResult draw = RemapHlslRegisters(
        "StructuredBuffer<uint> sceneData : register(t1); "
        "SamplerState linearSampler : register(s4); Texture2D baseColorTexture : register(t0);", meshPlan);
    EXPECT_EQ(draw.rewritten, 3u);
    EXPECT_TRUE(draw.unmapped.empty());
    EXPECT_NE(draw.text.find("sceneData : register(t0)"), std::string::npos) << draw.text;
    EXPECT_NE(draw.text.find("linearSampler : register(s0)"), std::string::npos) << draw.text;
    EXPECT_NE(draw.text.find("baseColorTexture : register(t1)"), std::string::npos) << draw.text;
}

TEST(D3D11HlslRemap, GPUDrivenSingleTextureRegistersFlattenWithoutCollisions) {
    std::vector<BindingDesc> mesh = {
        B(0, BindingType::UniformBuffer, V), B(1, BindingType::StorageBuffer, V | F)};
    std::vector<BindingDesc> textures = {
        B(0, BindingType::SampledTexture, F), B(1, BindingType::Sampler, F)};
    std::vector<std::span<const BindingDesc>> sets = {mesh, textures};
    const BindingPlan plan = PlanBindings(sets, {});
    const HlslRemapResult result = RemapHlslRegisters(
        "StructuredBuffer<uint> sceneData : register(t1); "
        "Texture2D<float4> baseColorTexture : register(t0, space1); "
        "SamplerState linearSampler : register(s1, space1);", plan);

    EXPECT_EQ(result.rewritten, 3u);
    EXPECT_TRUE(result.unmapped.empty());
    EXPECT_NE(result.text.find("sceneData : register(t0)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("baseColorTexture : register(t1)"), std::string::npos) << result.text;
    EXPECT_NE(result.text.find("linearSampler : register(s0)"), std::string::npos) << result.text;
}

TEST(D3D11HlslRemap, PushConstantBlockMapsThroughTheNextSpace) {
    const SceneSets scene;
    const auto sets = scene.Spans(false);
    const PipelineLayoutDesc::PushConstantRange range{V | F, 0, 32};
    const BindingPlan plan = PlanBindings(sets, std::span(&range, 1));
    const HlslRemapResult r = RemapHlslRegisters("cbuffer TitanPush : register(b0, space3) { float4 v[2]; };", plan);
    EXPECT_TRUE(r.unmapped.empty());
    EXPECT_NE(r.text.find("TitanPush : register(b3)"), std::string::npos) << r.text;
}

} // namespace binding_plan

#if RHI_HAS_D3D11

// ---- Device smoke tests ----
namespace smoke {

namespace {
    using namespace rhi;

    const char* kFullscreenVs =
        "float4 vsMain(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * 2 - 1, 0, 1); }\n";
    // The D3D12 shaders' shape: a space-qualified register the backend must flatten for SM5.0.
    const char* kColorPs =
        "cbuffer u_color : register(b0, space0) { float4 color; };\n"
        "float4 psMain() : SV_Target { return color; }\n";
    const char* kComputeCs =
        "RWStructuredBuffer<uint> outBuf : register(u0, space0);\n"
        "[numthreads(4, 1, 1)] void csMain(uint3 id : SV_DispatchThreadID) { outBuf[id.x] = id.x * 3 + 1; }\n";

    // true = the 11.1 direct constant-buffer offset path, false = the scratch-copy fallback.
    class D3D11Smoke : public ::testing::TestWithParam<bool> {
        protected:
        std::unique_ptr<Dx11::D3D11Device> device;

        void SetUp() override {
            _putenv_s("TITAN_D3D11_DEBUG", "1");       // the debug layer when the Graphics Tools feature is installed
            _putenv_s("TITAN_D3D11_ALLOW_WARP", "1");  // hosted runners have no GPU
            _putenv_s("TITAN_D3D11_CB_COPY", GetParam() ? "0" : "1");
            device = std::make_unique<Dx11::D3D11Device>(DeviceConfig{}, nullptr);
        }

        void TearDown() override {
            if (device && device->HasDebugLayer()) EXPECT_EQ(device->DebugErrorCount(), 0u) << "the D3D11 debug layer reported errors";
        }

        BufferHandle MakeBuffer(uint64_t size, MemoryType memory, BufferUsage usage = BufferUsage::CopySrc | BufferUsage::CopyDst) {
            BufferDesc bd;
            bd.size = size;
            bd.usage = usage;
            bd.memory = memory;
            bd.name = "smoke.buffer";
            return device->CreateBuffer(bd, {});
        }

        TextureHandle MakeTarget(uint32_t size, TextureUsage extra = TextureUsage::None, uint32_t mips = 1) {
            TextureDesc td;
            td.width = td.height = size;
            td.mipLevels = mips;
            td.format = Format::RGBA8Unorm;
            td.usage = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst | extra;
            td.name = "smoke.texture";
            return device->CreateTexture(td, {});
        }

        ShaderHandle MakeShader(ShaderStage stage, const char* source, const char* entry) {
            ShaderDesc sd;
            sd.stage = stage;
            sd.language = ShaderLanguage::HLSL;
            sd.code = std::as_bytes(std::span(source, std::strlen(source)));
            sd.entryPoint = entry;
            sd.name = entry;
            return device->CreateShader(sd);
        }

        std::vector<std::byte> ReadTexture(TextureHandle texture, uint32_t size, uint32_t mip = 0) {
            const BufferHandle readback = MakeBuffer(size * size * 4, MemoryType::Readback);
            auto list = device->CreateCommandList();
            TextureCopy copy;
            copy.mipLevel = mip;
            copy.width = copy.height = size;
            list->CopyTextureToBuffer(texture, readback, copy);
            device->Submit(*list);
            auto bytes = device->ReadBufferSync(readback);
            device->Destroy(readback);
            return bytes;
        }

        static std::array<uint8_t, 4> Pixel(const std::vector<std::byte>& bytes, uint32_t index) {
            std::array<uint8_t, 4> p{};
            std::memcpy(p.data(), bytes.data() + index * 4, 4);
            return p;
        }
    };

    TEST_P(D3D11Smoke, ReportsAD3D11DeviceWithSaneCaps) {
        EXPECT_EQ(device->GetAPI(), rhi::GraphicsAPI::D3D11);
        const DeviceCaps& caps = device->GetCaps();
        EXPECT_TRUE(caps.clipDepthZeroToOne);
        EXPECT_FALSE(caps.clipYDown);
        EXPECT_EQ(caps.minUniformOffsetAlignment, 256u);
        EXPECT_FALSE(device->GetGpuInfo().deviceName.empty());
    }

    TEST_P(D3D11Smoke, BufferWriteAfterRecordingIsSeenByThatList) {
        const BufferHandle src = MakeBuffer(256, MemoryType::GpuOnly);
        const BufferHandle readback = MakeBuffer(256, MemoryType::Readback);
        ASSERT_TRUE(src);
        ASSERT_TRUE(readback);
        auto list = device->CreateCommandList();
        list->CopyBuffer(src, readback, 256, 0, 0); // recorded BEFORE the write below
        std::vector<std::byte> data(256, std::byte{0x5A});
        device->WriteBuffer(src, 0, data);          // ... but the RHI promises the list sees it
        device->Submit(*list);
        const auto back = device->ReadBufferSync(readback);
        ASSERT_EQ(back.size(), 256u);
        EXPECT_EQ(back[0], std::byte{0x5A});
        EXPECT_EQ(back[255], std::byte{0x5A});
    }

    TEST_P(D3D11Smoke, TextureUploadRoundTripsThroughACopy) {
        const TextureHandle texture = MakeTarget(4);
        ASSERT_TRUE(texture);
        std::vector<std::byte> pixels(4 * 4 * 4);
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<std::byte>(i * 7 + 3);
        device->WriteTexture(texture, pixels);
        const auto back = ReadTexture(texture, 4);
        ASSERT_EQ(back.size(), pixels.size());
        EXPECT_EQ(std::memcmp(back.data(), pixels.data(), pixels.size()), 0);
    }

    TEST_P(D3D11Smoke, ClearPassWritesTheTarget) {
        const TextureHandle target = MakeTarget(4);
        ASSERT_TRUE(target);
        auto list = device->CreateCommandList();
        RenderPassDesc pass;
        pass.colorCount = 1;
        pass.colors[0].target = target;
        pass.colors[0].load = LoadOp::Clear;
        pass.colors[0].clear = {1.0f, 0.0f, 0.0f, 1.0f};
        list->BeginRenderPass(pass);
        list->EndRenderPass();
        device->Submit(*list);
        const auto back = ReadTexture(target, 4);
        ASSERT_EQ(back.size(), 64u);
        EXPECT_EQ(Pixel(back, 5), (std::array<uint8_t, 4>{255, 0, 0, 255}));
    }

    // HLSL with `register(b0, space0)`, a dynamic-offset uniform buffer and two draws: proves the register
    // flattening, the bind-group -> slot mapping and the dynamic offset on the selected constant-buffer path.
    TEST_P(D3D11Smoke, DynamicOffsetUniformsSelectTheColorPerDraw) {
        BindLayoutDesc bl;
        BindingDesc binding;
        binding.binding = 0;
        binding.type = BindingType::UniformBuffer;
        binding.visibility = ShaderStage::Fragment;
        binding.dynamicOffset = true;
        bl.bindings = {binding};
        const BindLayoutHandle layout = device->CreateBindLayout(bl);
        PipelineLayoutDesc pl;
        pl.sets = {layout};
        const PipelineLayoutHandle pipelineLayout = device->CreatePipelineLayout(pl);

        RenderPipelineDesc pd;
        pd.vertex = MakeShader(ShaderStage::Vertex, kFullscreenVs, "vsMain");
        pd.fragment = MakeShader(ShaderStage::Fragment, kColorPs, "psMain");
        pd.layout = pipelineLayout;
        pd.primitive.cull = CullMode::None;
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;
        pd.colorTargets = {color};
        const PipelineHandle pipeline = device->CreateRenderPipeline(pd);
        ASSERT_TRUE(pipeline) << "the HLSL did not compile / flatten";

        // two colors, 256 bytes apart (the dynamic-offset alignment)
        std::vector<std::byte> ring(512, std::byte{0});
        const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
        std::memcpy(ring.data(), red, sizeof(red));
        std::memcpy(ring.data() + 256, green, sizeof(green));
        BufferDesc bd;
        bd.size = 512;
        bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
        bd.memory = MemoryType::Upload;
        bd.name = "smoke.ring";
        const BufferHandle uniforms = device->CreateBuffer(bd, {});
        ASSERT_TRUE(uniforms);
        device->WriteBuffer(uniforms, 0, std::span<const std::byte>(ring.data(), 16));
        device->WriteBuffer(uniforms, 256, std::span<const std::byte>(ring.data() + 256, 16)); // a partial write at an offset

        BindGroupDesc gd;
        gd.layout = layout;
        gd.entries = {BindGroupEntry{.binding = 0, .buffer = uniforms, .offset = 0, .size = 16}};
        const BindGroupHandle group = device->CreateBindGroup(gd);

        const TextureHandle left = MakeTarget(4), right = MakeTarget(4);
        ASSERT_TRUE(left);
        ASSERT_TRUE(right);
        auto list = device->CreateCommandList();
        const TextureHandle targets[2] = {left, right};
        const uint32_t offsets[2] = {0, 256};
        for (int i = 0; i < 2; ++i) {
            RenderPassDesc pass;
            pass.colorCount = 1;
            pass.colors[0].target = targets[i];
            pass.colors[0].load = LoadOp::Clear;
            list->BeginRenderPass(pass);
            list->SetPipeline(pipeline);
            list->SetBindGroup(0, group, std::span<const uint32_t>(&offsets[i], 1));
            list->Draw(3);
            list->EndRenderPass();
        }
        device->Submit(*list);
        EXPECT_EQ(Pixel(ReadTexture(left, 4), 5), (std::array<uint8_t, 4>{255, 0, 0, 255}));
        EXPECT_EQ(Pixel(ReadTexture(right, 4), 5), (std::array<uint8_t, 4>{0, 255, 0, 255}));
    }

    TEST_P(D3D11Smoke, ComputeWritesAStorageBuffer) {
        if (!device->GetCaps().compute) GTEST_SKIP() << "no compute on this feature level";
        BindLayoutDesc bl;
        BindingDesc binding;
        binding.binding = 0;
        binding.type = BindingType::StorageBuffer;
        binding.visibility = ShaderStage::Compute;
        bl.bindings = {binding};
        const BindLayoutHandle layout = device->CreateBindLayout(bl);
        PipelineLayoutDesc pl;
        pl.sets = {layout};
        ComputePipelineDesc cd;
        cd.shader = MakeShader(ShaderStage::Compute, kComputeCs, "csMain");
        cd.layout = device->CreatePipelineLayout(pl);
        const ComputePipelineHandle pipeline = device->CreateComputePipeline(cd);
        ASSERT_TRUE(pipeline);

        const BufferHandle storage = MakeBuffer(16, MemoryType::GpuOnly, BufferUsage::Storage | BufferUsage::CopySrc);
        const BufferHandle readback = MakeBuffer(16, MemoryType::Readback);
        ASSERT_TRUE(storage);
        BindGroupDesc gd;
        gd.layout = layout;
        gd.entries = {BindGroupEntry{.binding = 0, .buffer = storage}};
        const BindGroupHandle group = device->CreateBindGroup(gd);

        auto list = device->CreateCommandList();
        list->BeginComputePass("smoke.compute");
        list->SetComputePipeline(pipeline);
        list->SetBindGroup(0, group);
        list->Dispatch(1);
        list->EndComputePass();
        list->CopyBuffer(storage, readback, 16);
        device->Submit(*list);
        const auto back = device->ReadBufferSync(readback);
        ASSERT_EQ(back.size(), 16u);
        uint32_t values[4];
        std::memcpy(values, back.data(), 16);
        EXPECT_EQ(values[0], 1u);
        EXPECT_EQ(values[1], 4u);
        EXPECT_EQ(values[2], 7u);
        EXPECT_EQ(values[3], 10u);
    }

    TEST_P(D3D11Smoke, GenerateMipmapsFillsTheChain) {
        const TextureHandle texture = MakeTarget(8, TextureUsage::None, 4);
        ASSERT_TRUE(texture);
        std::vector<std::byte> solid(8 * 8 * 4, std::byte{0x80});
        device->WriteTexture(texture, solid);
        auto list = device->CreateCommandList();
        list->GenerateMipmaps(texture);
        device->Submit(*list);
        const auto mip2 = ReadTexture(texture, 2, 2); // 8 -> 4 -> 2
        ASSERT_EQ(mip2.size(), 16u);
        for (size_t i = 0; i < mip2.size(); ++i) EXPECT_EQ(mip2[i], std::byte{0x80}) << "texel byte " << i;
    }

    TEST_P(D3D11Smoke, TimestampsAreMonotonic) {
        if (!device->GetCaps().timestampQueries) GTEST_SKIP() << "no timestamp queries";
        QueryPoolDesc qd;
        qd.capacity = 2;
        const QueryPoolHandle pool = device->CreateQueryPool(qd);
        ASSERT_TRUE(pool);
        device->BeginFrame();
        auto list = device->CreateCommandList();
        list->WriteTimestamp(pool, 0);
        list->WriteTimestamp(pool, 1);
        device->Submit(*list);
        device->EndFrame();
        device->WaitIdle();
        const auto times = device->ResolveQueryPool(pool);
        ASSERT_EQ(times.size(), 2u);
        EXPECT_LE(times[0], times[1]);
    }

    TEST_P(D3D11Smoke, DeviceLossIsReportedAndSubmitsAreDropped) {
        EXPECT_FALSE(device->IsDeviceLost());
        device->InjectDeviceLossForTesting();
        EXPECT_TRUE(device->IsDeviceLost());
        auto list = device->CreateCommandList();
        device->Submit(*list); // must not crash
    }

    INSTANTIATE_TEST_SUITE_P(ConstantBufferPaths, D3D11Smoke, ::testing::Values(true, false),
                             [](const ::testing::TestParamInfo<bool>& info) { return info.param ? "direct11_1" : "copyFallback"; });
}

} // namespace smoke

#endif // RHI_HAS_D3D11
