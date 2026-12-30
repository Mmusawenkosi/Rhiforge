// D3D11: the (set, binding) -> flat-slot plan and the SM5.1 -> SM5.0 register remap. Pure logic,
// so it runs on every OS. The layouts below are the REAL scene layouts (SceneLayouts.cpp) and the
// HLSL lines are the REAL declarations of shaders/d3d12/rhi/*.hlsl.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "RHI/d3d11/D3D11BindingPlan.hpp"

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
    EXPECT_TRUE(r.unmapped.empty());
    EXPECT_NE(r.text.find("// Texture2D old : register(t0, space2);"), std::string::npos);
    EXPECT_NE(r.text.find("/* SamplerState gone : register(s1, space0); */"), std::string::npos);
    EXPECT_NE(r.text.find("\"register(t0, space2).hlsli\""), std::string::npos);
    EXPECT_NE(r.text.find("cbuffer Blit : register(b0)"), std::string::npos);
    EXPECT_NE(r.text.find("float register_value = 1; int myregister = 2;"), std::string::npos);
    EXPECT_NE(r.text.find("Texture2D live : register(t0);"), std::string::npos) << r.text;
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
