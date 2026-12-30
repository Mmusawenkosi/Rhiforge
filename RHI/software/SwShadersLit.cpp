// SPDX-License-Identifier: Apache-2.0
// Software backend - C++ twins of lit.slang and lit_instanced.slang (the forward PBR-lite material). Same set / binding
// addressing and the same maths; the one deliberate difference is the shadow-map V coordinate, which is flipped exactly like
// the WebGPU twin does (this backend's clip-space Y points up, so row 0 of the shadow map is ndc.y = +1).
//
// NOT ported yet (their pipelines fail to build and the renderer falls back / reports it): lit_clustered (Forward+ cluster
// lists), gbuffer and deferred_light (the deferred path). The device therefore reports caps.storageBuffers = false so the
// clustered path is never selected.
#include <cmath>

#include "RHI/software/SwShaderUtil.hpp"

namespace rhi::Software {
    namespace {
        using namespace detail;

        // std140 layouts of the blocks the shaders read.
        struct Object { Vec4 tint, params, cameraPos, emissive; Mat4 model; };
        struct Material { Vec4 tint, params, emissive, flags; };

        Object ReadObject(const ResourceAccess& r) {
            Object o;
            if (const std::byte* b = r.Buffer(1, 0)) {
                o.model = LoadMat4(b);
                o.tint = LoadVec4(b + 64); o.params = LoadVec4(b + 80); o.cameraPos = LoadVec4(b + 96); o.emissive = LoadVec4(b + 112);
            }
            return o;
        }
        Vec3 Mat3Mul(const Mat4& m, Vec3 v) { // the upper 3x3 of a column-major matrix times a vector
            return {m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z, m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z, m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z};
        }
        Vec3 V3(const Vec4& v) { return {v.x, v.y, v.z}; }

        struct LightsView {
            const std::byte* b = nullptr;
            Vec4 At(size_t offset) const { return b ? LoadVec4(b + offset) : Vec4{}; }
            Vec4 dirDir() const { return At(0); }
            Vec4 dirColor() const { return At(16); }
            Vec4 pointPosRad() const { return At(32); }
            Vec4 pointColor() const { return At(48); }
            Vec4 ambient() const { return At(64); }
            Mat4 lightViewProj() const { return b ? LoadMat4(b + 80) : Mat4{}; }
            Vec4 shadowParams() const { return At(144); }
            Vec4 lightCount() const { return At(160); }
            Vec4 light(int index) const { return At(176 + 16 * static_cast<size_t>(index)); }
        };

        struct Cascade { Mat4 viewProj2; Vec4 params; };
        Cascade ReadCascade(const ResourceAccess& r) {
            Cascade c;
            if (const std::byte* b = r.Buffer(3, 3)) { c.viewProj2 = LoadMat4(b); c.params = LoadVec4(b + 64); }
            return c;
        }

        // Where the shadow lookup lands: tile selection of the (up to) two cascades + the Y flip. Returns false when off-map.
        bool ShadowCoords(const LightsView& lights, const Cascade& cascade, Vec3 cameraPos, Vec3 worldPos, Vec2* uv, float* depth) {
            const bool twoTiles = cascade.params.x > 1.5f;
            const Vec3 d = cameraPos - worldPos;
            const bool nearTile = !twoTiles || std::sqrt(Dot(d, d)) <= cascade.params.y;
            const Vec4 lc = (nearTile ? lights.lightViewProj() : cascade.viewProj2) * MakeVec4(worldPos, 1.0f);
            const Vec3 ndc = V3(lc) * (1.0f / lc.w);
            const float scale = twoTiles ? 0.5f : 1.0f;
            const float offX = (twoTiles && !nearTile) ? 0.5f : 0.0f;
            *uv = {(ndc.x * 0.5f + 0.5f) * scale + offX, (1.0f - (ndc.y * 0.5f + 0.5f)) * scale};
            *depth = ndc.z;
            return uv->x > 0.0f && uv->x < 1.0f && uv->y > 0.0f && uv->y < 1.0f && lc.w > 0.0f;
        }

        // lit.slang: vertex stage. varyings: 0 uv, 1 world position, 2 vertex colour, 3 world normal, 4 world tangent.
        void LitVertex(const ResourceAccess& r, const VertexInput& in, VertexOutput& out) {
            const std::byte* frame = r.Buffer(0, 0);
            if (!frame) return;
            const Object o = ReadObject(r);
            const Vec4 world = o.model * Vec4{in.attribute[0].x, in.attribute[0].y, in.attribute[0].z, 1.0f};
            out.position = LoadMat4(frame) * world;
            out.varying[0] = {in.attribute[2].x, in.attribute[2].y, 0, 0};
            out.varying[1] = {world.x, world.y, world.z, 0};
            out.varying[2] = in.attribute[1];
            out.varying[3] = MakeVec4(Mat3Mul(o.model, V3(in.attribute[7])), 0);
            out.varying[4] = MakeVec4(Mat3Mul(o.model, V3(in.attribute[8])), 0);
        }

        void LitFragment(const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
            const Object o = ReadObject(r);
            const LightsView lights{r.Buffer(3, 0)};
            const std::byte* matBuf = r.Buffer(2, 4);
            const bool useMaterial = o.emissive.w > 0.5f && matBuf;
            const Material mat = matBuf ? Material{LoadVec4(matBuf), LoadVec4(matBuf + 16), LoadVec4(matBuf + 32), LoadVec4(matBuf + 48)} : Material{};
            const Vec4 mTint = useMaterial ? mat.tint : o.tint;
            const Vec4 mParams = useMaterial ? mat.params : o.params;
            const Vec4 mEmissive = useMaterial ? mat.emissive : o.emissive;
            const bool hasNormalMap = useMaterial && mat.flags.y > 0.5f;
            const bool smooth = useMaterial && mat.flags.z > 0.5f;

            const Vec4 baseSample = SampleUv(r, 2, 0, 0, 1, in, 0);
            const Vec3 base = baseSample.xyz() * V3(in.varying[2]) * mTint.xyz();
            const float alpha = baseSample.w * mTint.w;
            if (mParams.w > 0.0f && alpha < mParams.w) { out.discard = true; return; }
            const Vec4 orm = SampleUv(r, 2, 2, 0, 1, in, 0);
            const float ao = orm.x;
            const float metallic = Clamp(std::max(mParams.x, orm.z), 0.0f, 1.0f);
            const float rough = Clamp(mParams.y * orm.y, 0.05f, 1.0f);
            const float shininess = std::max(2.0f / (rough * rough) - 2.0f, 0.0f);
            const Vec3 F0 = Mix(Vec3{0.04f, 0.04f, 0.04f}, base, metallic);
            const Vec3 worldPos = V3(in.varying[1]);
            const Vec3 v = o.cameraPos.w > 0.5f ? Normalize(V3(o.cameraPos) - worldPos) : Vec3{0, 0, 1};
            const Vec3 dirDir = V3(lights.dirDir());
            Vec3 lighting = V3(lights.ambient()) * ao, lightingSpec{}, dirDiffuse{}, dirSpecular{};

            Vec3 Nv = Normalize(V3(in.varying[3]));
            if (smooth && Dot(Nv, v) < 0.0f) Nv = -Nv;
            const Vec3 dpx = V3(in.ddx[1]), dpy = V3(in.ddy[1]);
            Vec3 nRaw = Cross(dpx, dpy);
            if (smooth) nRaw = Nv;
            if (hasNormalMap) {
                const Vec4 t = SampleUv(r, 2, 3, 0, 1, in, 0);
                const Vec3 nm{t.x * 2 - 1, t.y * 2 - 1, t.z * 2 - 1};
                if (smooth) {
                    const Vec2 duvx{in.ddx[0].x, in.ddx[0].y}, duvy{in.ddy[0].x, in.ddy[0].y};
                    const float uvDet = duvx.x * duvy.y - duvx.y * duvy.x;
                    Vec3 Tt = dpx * duvy.y - dpy * duvx.y, Bt = dpy * duvx.x - dpx * duvy.x;
                    if (uvDet < 0.0f) { Tt = -Tt; Bt = -Bt; }
                    Tt = Tt - Nv * Dot(Nv, Tt);
                    Bt = Bt - Nv * Dot(Nv, Bt);
                    if (std::fabs(uvDet) > 1e-20f && Dot(Tt, Tt) > 1e-20f && Dot(Bt, Bt) > 1e-20f)
                        nRaw = Normalize(Tt) * nm.x - Normalize(Bt) * nm.y + Nv * nm.z;
                } else {
                    const Vec3 N = Normalize(V3(in.varying[3])), T = Normalize(V3(in.varying[4])), B = Cross(N, T);
                    nRaw = T * nm.x + B * nm.y + N * nm.z;
                }
            }
            if (Length(nRaw) > 1e-8f) {
                Vec3 n = Normalize(nRaw);
                if (!smooth && Dot(n, dirDir) > 0.0f) n = -n;
                const float intensity = lights.dirDir().w;
                const float ndl = std::max(Dot(n, -dirDir), 0.0f);
                dirDiffuse = V3(lights.dirColor()) * (intensity * ndl * (1.0f - metallic));
                const Vec3 hDir = Normalize(v - dirDir);
                dirSpecular = V3(lights.dirColor()) * (intensity * (1.0f - rough)) * F0 * std::pow(std::max(Dot(n, hDir), 0.0f), shininess);
                const int count = std::min(static_cast<int>(lights.lightCount().x + 0.5f), 64);
                for (int i = 0; i < count; ++i) {
                    const Vec4 posRad = lights.light(2 * i), color = lights.light(2 * i + 1);
                    const Vec3 toPoint = V3(posRad) - worldPos;
                    const float dist = Length(toPoint);
                    const float att = posRad.w > 0.0f ? std::max(1.0f - dist / posRad.w, 0.0f) : 0.0f;
                    const Vec3 pointDir = dist > 1e-8f ? toPoint * (1.0f / dist) : Vec3{0, 1, 0};
                    const float facing = std::max(Dot(n, pointDir), 0.0f) * 0.5f + 0.5f;
                    lighting += V3(color) * (att * facing * (1.0f - metallic));
                    const Vec3 hPoint = Normalize(v + pointDir);
                    lightingSpec += V3(color) * (att * (1.0f - rough)) * F0 * std::pow(std::max(Dot(n, hPoint), 0.0f), shininess);
                }
            }

            float shadow = 1.0f;
            const Vec4 sp = lights.shadowParams();
            if (sp.x > 0.5f) {
                Vec2 suv;
                float shadowDepth;
                if (ShadowCoords(lights, ReadCascade(r), V3(o.cameraPos), worldPos, &suv, &shadowDepth)) {
                    const float cosL = Saturate(Dot(Nv, -dirDir));
                    const float bias = sp.z * (smooth ? (0.5f + 1.5f * (1.0f - cosL)) : 1.0f);
                    // PCF with four bilinear comparison taps (16 depth reads over about the same 3x3 texel footprint) instead of
                    // the GPU shader's nine filtered samples: the shadow lookup was the most expensive part of this program.
                    float litSum = 0.0f;
                    for (const Vec2 o : {Vec2{-0.75f, -0.75f}, Vec2{0.75f, -0.75f}, Vec2{-0.75f, 0.75f}, Vec2{0.75f, 0.75f}})
                        litSum += r.SampleDepthCompare(3, 1, 0, 1, {suv.x + o.x * sp.y, suv.y + o.y * sp.y}, 0.0f, shadowDepth - bias);
                    shadow = litSum * 0.25f;
                }
            }
            Vec3 color = base * (lighting + dirDiffuse * shadow) + (lightingSpec + dirSpecular * shadow);
            color += (base * mParams.z + V3(mEmissive) * mParams.z) * orm.w;
            out.color[0] = MakeVec4(color, alpha);
        }

        // lit_instanced.slang: the per-instance matrix arrives as attributes 3..6; flat derivative normal only.
        void LitInstancedVertex(const ResourceAccess& r, const VertexInput& in, VertexOutput& out) {
            const std::byte* frame = r.Buffer(0, 0);
            if (!frame) return;
            Mat4 model;
            for (int c = 0; c < 4; ++c) for (int k = 0; k < 4; ++k) model.m[c * 4 + k] = in.attribute[3 + c][k];
            const Vec4 world = model * Vec4{in.attribute[0].x, in.attribute[0].y, in.attribute[0].z, 1.0f};
            out.position = LoadMat4(frame) * world;
            out.varying[0] = {in.attribute[2].x, in.attribute[2].y, 0, 0};
            out.varying[1] = {world.x, world.y, world.z, 0};
        }

        void LitInstancedFragment(const ResourceAccess& r, const FragmentInput& in, FragmentOutput& out) {
            const Object o = ReadObject(r);
            const LightsView lights{r.Buffer(3, 0)};
            const std::byte* matBuf = r.Buffer(2, 4);
            const bool useMaterial = o.emissive.w > 0.5f && matBuf;
            const Material mat = matBuf ? Material{LoadVec4(matBuf), LoadVec4(matBuf + 16), LoadVec4(matBuf + 32), LoadVec4(matBuf + 48)} : Material{};
            const Vec4 mTint = useMaterial ? mat.tint : o.tint;
            const Vec4 mParams = useMaterial ? mat.params : o.params;
            const Vec4 mEmissive = useMaterial ? mat.emissive : o.emissive;

            const Vec4 baseSample = SampleUv(r, 2, 0, 0, 1, in, 0);
            const Vec3 base = baseSample.xyz() * mTint.xyz();
            const float alpha = baseSample.w * mTint.w;
            if (mParams.w > 0.0f && alpha < mParams.w) { out.discard = true; return; }
            const Vec4 orm = SampleUv(r, 2, 2, 0, 1, in, 0);
            Vec3 lighting = V3(lights.ambient()) * orm.x;
            const Vec3 worldPos = V3(in.varying[1]);
            const Vec3 nRaw = Cross(V3(in.ddx[1]), V3(in.ddy[1]));
            if (Length(nRaw) > 1e-8f) {
                Vec3 n = Normalize(nRaw);
                const Vec3 dirDir = V3(lights.dirDir());
                if (Dot(n, dirDir) > 0.0f) n = -n;
                lighting += V3(lights.dirColor()) * (lights.dirDir().w * std::max(Dot(n, -dirDir), 0.0f));
                const Vec4 pr = lights.pointPosRad();
                const Vec3 toPoint = V3(pr) - worldPos;
                const float dist = Length(toPoint);
                const float att = pr.w > 0.0f ? std::max(1.0f - dist / pr.w, 0.0f) : 0.0f;
                const Vec3 pointDir = dist > 1e-8f ? toPoint * (1.0f / dist) : Vec3{0, 1, 0};
                lighting += V3(lights.pointColor()) * (att * (std::max(Dot(n, pointDir), 0.0f) * 0.5f + 0.5f));
            }
            float shadow = 1.0f;
            const Vec4 sp = lights.shadowParams();
            if (sp.x > 0.5f) {
                Vec2 suv;
                float shadowDepth;
                if (ShadowCoords(lights, ReadCascade(r), V3(o.cameraPos), worldPos, &suv, &shadowDepth)) {
                    const float stored = SampleLod0(r, 3, 1, 0, 1, suv).x;
                    shadow = shadowDepth - sp.z <= stored ? 1.0f : 0.35f;
                }
            }
            Vec3 color = base * lighting * shadow;
            color += (base * mParams.z + V3(mEmissive) * mParams.z) * orm.w;
            out.color[0] = MakeVec4(color, alpha);
        }
    }

    void RegisterLitPrograms() {
        RegisterProgram("lit", VertexProgram{LitVertex, 5});
        RegisterProgram("lit", FragmentProgram{LitFragment, 5, true, false, true, 0x3u});
        RegisterProgram("lit_instanced", VertexProgram{LitInstancedVertex, 2});
        RegisterProgram("lit_instanced", FragmentProgram{LitInstancedFragment, 2, true, false, true, 0x3u});
    }
}
