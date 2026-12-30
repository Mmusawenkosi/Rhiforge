// SPDX-License-Identifier: Apache-2.0
// Software backend - C++ twins of the engine's 2D / UI / post-processing / depth shaders (shaders/slang/*.slang is the
// source of truth: same set / binding addressing, same maths). The lit / deferred family lives in SwShadersLit.cpp.
#include <cmath>
#include <mutex>

#include "RHI/software/SwShaderUtil.hpp"

namespace rhi::Software {
    void RegisterLitPrograms(); // SwShadersLit.cpp

    namespace {
        using namespace detail;

        // Vertex layout shared by unlit / sprite2d / depth: location 0 pos, 1 colour, 2 uv. set 0 b0 viewProj, set 1 b0 model.
        void MeshVertex(const ResourceAccess& r, const VertexInput& in, VertexOutput& out) {
            const std::byte* frame = r.Buffer(0, 0);
            const std::byte* object = r.Buffer(1, 0);
            if (!frame || !object) return;
            out.position = LoadMat4(frame) * (LoadMat4(object) * Vec4{in.attribute[0].x, in.attribute[0].y, in.attribute[0].z, 1.0f});
            out.varying[0] = in.attribute[1]; // colour (rgb)
            out.varying[1] = in.attribute[2]; // uv
        }

        void RegisterUnlit() {
            RegisterProgram("unlit", VertexProgram{MeshVertex, 2});
            RegisterProgram("unlit", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                Vec4 tex = SampleUv(r, 2, 0, 0, 1, in, 1);
                Vec4 tint{1, 1, 1, 1};
                uint64_t size = 0;
                if (const std::byte* object = r.Buffer(1, 0, &size); object && size >= 80) tint = LoadVec4(object + 64);
                out.color[0] = tex * Vec4{in.varying[0].x, in.varying[0].y, in.varying[0].z, 1.0f} * tint;
            }, 2, false, false, true, 0x2u});

            RegisterProgram("sprite2d", VertexProgram{MeshVertex, 2});
            RegisterProgram("sprite2d", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                out.color[0] = SampleUv(r, 2, 0, 2, 1, in, 1) * Vec4{in.varying[0].x, in.varying[0].y, in.varying[0].z, 1.0f};
            }, 2, false, false, true, 0x2u});

            // Instanced: the model matrix arrives as four per-instance vertex attributes (locations 3..6, the columns).
            RegisterProgram("unlit_instanced", VertexProgram{[](const ResourceAccess& r, const VertexInput& in, VertexOutput& out) {
                const std::byte* frame = r.Buffer(0, 0);
                if (!frame) return;
                Mat4 model;
                for (int c = 0; c < 4; ++c) for (int k = 0; k < 4; ++k) model.m[c * 4 + k] = in.attribute[3 + c][k];
                out.position = LoadMat4(frame) * (model * Vec4{in.attribute[0].x, in.attribute[0].y, in.attribute[0].z, 1.0f});
                out.varying[1] = in.attribute[2]; // uv at location 1, like unlit
            }, 2});
            RegisterProgram("unlit_instanced", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                out.color[0] = SampleUv(r, 2, 0, 0, 1, in, 1);
            }, 2, false, false, true, 0x2u});
        }

        // MSDF text: median of three channels, then the screen-space threshold. fwidth() of the distance has no analytic
        // form (it depends on the texture), so it is taken by finite differences, exactly how a GPU's quad derivatives work.
        void RegisterMsdf() {
            RegisterProgram("sprite2d_msdf", VertexProgram{MeshVertex, 2});
            RegisterProgram("sprite2d_msdf", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                constexpr float kMsdfRange = 4.0f;
                const auto distanceAt = [&](Vec2 uv) {
                    SampleParams p;
                    p.uv = uv;
                    p.ddx = {in.ddx[1].x, in.ddx[1].y};
                    p.ddy = {in.ddy[1].x, in.ddy[1].y};
                    const Vec4 t = r.Sample(2, 0, 2, 1, p);
                    const float median = std::max(std::min(t.x, t.y), std::min(std::max(t.x, t.y), t.z));
                    return (median - 0.5f) * 2.0f * kMsdfRange;
                };
                const Vec2 uv{in.varying[1].x, in.varying[1].y};
                const float d = distanceAt(uv);
                const float dx = distanceAt({uv.x + in.ddx[1].x, uv.y + in.ddx[1].y});
                const float dy = distanceAt({uv.x + in.ddy[1].x, uv.y + in.ddy[1].y});
                const float fwidth = std::fabs(dx - d) + std::fabs(dy - d);
                const float alpha = Saturate(d / std::max(fwidth, 1e-8f) + 0.5f);
                out.color[0] = {in.varying[0].x, in.varying[0].y, in.varying[0].z, alpha};
            }, 2, false, false, true, 0x2u});
        }

        // Dear ImGui: pixel-space vertices scaled to clip space by FrameData { vec2 scale; vec2 translate } (set 0 b0).
        void RegisterImgui() {
            RegisterProgram("imgui", VertexProgram{[](const ResourceAccess& r, const VertexInput& in, VertexOutput& out) {
                const std::byte* frame = r.Buffer(0, 0);
                if (!frame) return;
                const Vec4 st = LoadVec4(frame); // scale.xy, translate.xy
                out.position = {in.attribute[0].x * st.x + st.z, in.attribute[0].y * st.y + st.w, 0.0f, 1.0f};
                out.varying[0] = in.attribute[1]; // uv
                out.varying[1] = in.attribute[2]; // unorm8x4 colour
            }, 2});
            RegisterProgram("imgui", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                out.color[0] = in.varying[1] * SampleUv(r, 1, 0, 0, 1, in, 0);
            }, 2, false, false, true, 0x1u});
        }

        // Depth-only (shadow map + depth prepass): set 0 viewProj, set 1 model.
        void RegisterDepth() {
            RegisterProgram("depth", VertexProgram{MeshVertex, 0});
            RegisterProgram("depth", FragmentProgram{[](const ResourceAccess&, const FragmentInput&, FragmentOutput&) {}, 0, false, false, false});
        }

        void RegisterPost() {
            // PostParams (set 0 b0): x exposure, y tonemap on, z vignette, w light map on. b1 scene colour, b2 sampler, b3 light map.
            RegisterProgram("post", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) { FullscreenTriangle(in, out); }, 1});
            RegisterProgram("post", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                const std::byte* pb = r.Buffer(0, 0);
                const Vec4 params = pb ? LoadVec4(pb) : Vec4{1, 0, 0, 0};
                const Vec2 uv{in.varying[0].x, in.varying[0].y};
                Vec3 c = SampleLod0(r, 0, 1, 0, 2, uv).xyz() * params.x;
                if (params.y > 0.5f) c = {c.x / (1 + c.x), c.y / (1 + c.y), c.z / (1 + c.z)}; // Reinhard, per channel
                const float dx = uv.x - 0.5f, dy = uv.y - 0.5f;
                const float vig = 1.0f - params.z * (dx * dx + dy * dy) * 1.6f;
                if (params.w > 0.5f) c = c * SampleLod0(r, 0, 3, 0, 2, uv).xyz();
                out.color[0] = MakeVec4(c * Clamp(vig, 0.0f, 1.0f), 1.0f);
            }, 1, false, false, false});
        }

        void RegisterBloom() {
            RegisterProgram("bloom_extract", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) { FullscreenTriangle(in, out, 0.5f); }, 1});
            RegisterProgram("bloom_extract", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                const std::byte* pb = r.Buffer(0, 0);
                const Vec4 params = pb ? LoadVec4(pb) : Vec4{1, 0.5f, 0, 0};
                const Vec3 c = SampleLod0(r, 0, 1, 0, 2, {in.varying[0].x, in.varying[0].y}).xyz();
                const float l = std::max(std::max(c.x, c.y), c.z);
                const float knee = std::max(params.y, 1e-4f);
                const float soft = Saturate((l - params.x + knee) / (2.0f * knee));
                float w = std::max(l - params.x, 0.0f) / std::max(l, 1e-4f);
                w = std::min(w, soft * soft * (3.0f - 2.0f * soft));
                out.color[0] = MakeVec4(c * w, 1.0f);
            }, 1, false, false, false});

            RegisterProgram("bloom_blur", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) { FullscreenTriangle(in, out, 0.5f); }, 1});
            RegisterProgram("bloom_blur", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                static constexpr float kWeights[5] = {0.227027f, 0.1945946f, 0.1216216f, 0.054054f, 0.016216f};
                const std::byte* pb = r.Buffer(0, 0);
                const Vec4 params = pb ? LoadVec4(pb) : Vec4{0, 0, 1, 0};
                const Vec2 step{params.z * params.x, params.w * params.y};
                const Vec2 uv{in.varying[0].x, in.varying[0].y};
                Vec3 acc = SampleLod0(r, 0, 1, 0, 2, uv).xyz() * kWeights[0];
                for (int i = 1; i < 5; ++i) {
                    const float f = static_cast<float>(i);
                    acc += SampleLod0(r, 0, 1, 0, 2, {uv.x + step.x * f, uv.y + step.y * f}).xyz() * kWeights[i];
                    acc += SampleLod0(r, 0, 1, 0, 2, {uv.x - step.x * f, uv.y - step.y * f}).xyz() * kWeights[i];
                }
                out.color[0] = MakeVec4(acc, 1.0f);
            }, 1, false, false, false});
        }

        // 2D light map: Lights2DData { ambient; counts; viewRect; lightsA[64]; lightsB[64] } at set 0 b0.
        void RegisterLight2D() {
            RegisterProgram("light2d", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) { FullscreenTriangle(in, out); }, 1});
            RegisterProgram("light2d", FragmentProgram{[](const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
                const std::byte* b = r.Buffer(0, 0);
                if (!b) { out.color[0] = {1, 1, 1, 1}; return; }
                const Vec4 ambient = LoadVec4(b), counts = LoadVec4(b + 16), rect = LoadVec4(b + 32);
                const Vec2 world{rect.x + in.varying[0].x * rect.z, rect.y - in.varying[0].y * rect.w};
                Vec3 sum = ambient.xyz() * ambient.w;
                const int n = std::min(static_cast<int>(counts.x), 64);
                for (int i = 0; i < n; ++i) {
                    const Vec4 a = LoadVec4(b + 48 + 16 * i), c = LoadVec4(b + 48 + 16 * 64 + 16 * i);
                    const float dx = world.x - a.x, dy = world.y - a.y;
                    const float t = Clamp(1.0f - std::sqrt(dx * dx + dy * dy) / std::max(a.z, 1e-4f), 0.0f, 1.0f);
                    sum += c.xyz() * (c.w * t * t);
                }
                out.color[0] = MakeVec4(sum, 1.0f);
            }, 1, false, false, false});
        }
    }

    void RegisterBuiltinPrograms() {
        static std::once_flag once;
        std::call_once(once, [] {
            RegisterUnlit();
            RegisterMsdf();
            RegisterImgui();
            RegisterDepth();
            RegisterPost();
            RegisterBloom();
            RegisterLight2D();
            RegisterLitPrograms();
        });
    }
}
