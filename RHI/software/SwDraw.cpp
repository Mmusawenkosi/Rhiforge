// SPDX-License-Identifier: Apache-2.0
// Software backend - the draw pipeline: vertex fetch + shading, primitive assembly, clipping, viewport transform, culling,
// edge-function rasterization with the top-left fill rule, perspective-correct interpolation (+ exact analytic
// derivatives), depth / stencil test, programmable fragment shading, blending and the colour write.
//
// Conventions match the portable RHI contract (WebGPU's): clip Y up, depth 0..w, framebuffer origin top-left, front face =
// the winding as it appears ON SCREEN. Lines and points are drawn as 1-pixel-wide screen-space quads (not the GPU's diamond
// exit rule: a documented difference). One sample per pixel (caps.msaaMask == 1).
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>

#include "RHI/software/SwExecutor.hpp"
#include "RHI/software/SwFormat.hpp"

namespace rhi::Software {
    namespace {
        constexpr float kGuard = 16.0f;   // xy guard band (in w) before a primitive is clipped; the pixel rect bounds the work
        constexpr size_t kBatchTriangles = 1024;

        struct ShadedVertex {
            Vec4 clip;
            Vec4 var[kMaxVaryings];
        };

        // A vertex after the viewport transform. var[] is already multiplied by 1/w (perspective-correct interpolation).
        struct ProjVertex {
            float x = 0, y = 0, z = 0, invW = 0;
            Vec4 vw[kMaxVaryings];
        };

        // A triangle ready to rasterize. Coverage uses the 24.8 fixed-point edges; attributes use PLANE EQUATIONS (value at pixel
        // (x, y) = v0 + (x - minX) * vx + (y - minY) * vy, origin = the pixel centre of the bbox corner), so a pixel costs a few
        // fused multiply-adds instead of a barycentric recombination of three vertices. The gradients double as the exact
        // analytic derivatives (d(N/D) = (dN - value * dD) / D).
        struct SetupTri {
            int32_t fx[3], fy[3];
            int32_t minX = 0, minY = 0, maxX = -1, maxY = -1; // pixel bounds (inclusive) of the sample centres the bbox can cover
            bool front = true;
            uint32_t primId = 0;
            float z0 = 0, zx = 0, zy = 0;
            float d0 = 0, dx = 0, dy = 0;                      // D = 1 / w
            Vec4 n0[kMaxVaryings], nx[kMaxVaryings], ny[kMaxVaryings]; // N = varying / w
        };

        struct TargetJob {
            bool active = false;
            std::byte* base = nullptr;
            size_t rowBytes = 0;
            uint32_t bytesPerPixel = 0;
            Format format = Format::Undefined;
            bool floatFormat = false;
            ColorTargetState state;
        };

        // ---- raster state helpers ---------------------------------------------------------------------------
        inline bool Compare(CompareOp op, float a, float b) {
            switch (op) {
                case CompareOp::Never: return false;
                case CompareOp::Less: return a < b;
                case CompareOp::Equal: return a == b;
                case CompareOp::LessEqual: return a <= b;
                case CompareOp::Greater: return a > b;
                case CompareOp::NotEqual: return a != b;
                case CompareOp::GreaterEqual: return a >= b;
                case CompareOp::Always: return true;
            }
            return true;
        }
        inline uint8_t ApplyStencilOp(StencilOp op, uint8_t cur, uint8_t ref) {
            switch (op) {
                case StencilOp::Keep: return cur;
                case StencilOp::Zero: return 0;
                case StencilOp::Replace: return ref;
                case StencilOp::IncrementClamp: return cur == 255 ? cur : static_cast<uint8_t>(cur + 1);
                case StencilOp::DecrementClamp: return cur == 0 ? cur : static_cast<uint8_t>(cur - 1);
                case StencilOp::Invert: return static_cast<uint8_t>(~cur);
                case StencilOp::IncrementWrap: return static_cast<uint8_t>(cur + 1);
                case StencilOp::DecrementWrap: return static_cast<uint8_t>(cur - 1);
            }
            return cur;
        }

        inline Vec3 FactorRgb(BlendFactor f, const Vec4& s, const Vec4& d) {
            switch (f) {
                case BlendFactor::Zero: return {0, 0, 0};
                case BlendFactor::One: return {1, 1, 1};
                case BlendFactor::SrcColor: return s.xyz();
                case BlendFactor::OneMinusSrcColor: return Vec3{1, 1, 1} - s.xyz();
                case BlendFactor::SrcAlpha: return {s.w, s.w, s.w};
                case BlendFactor::OneMinusSrcAlpha: return {1 - s.w, 1 - s.w, 1 - s.w};
                case BlendFactor::DstColor: return d.xyz();
                case BlendFactor::OneMinusDstColor: return Vec3{1, 1, 1} - d.xyz();
                case BlendFactor::DstAlpha: return {d.w, d.w, d.w};
                case BlendFactor::OneMinusDstAlpha: return {1 - d.w, 1 - d.w, 1 - d.w};
            }
            return {1, 1, 1};
        }
        inline float FactorA(BlendFactor f, const Vec4& s, const Vec4& d) {
            switch (f) { // for the alpha channel the "colour" factors read the alpha channel
                case BlendFactor::Zero: return 0;
                case BlendFactor::One: return 1;
                case BlendFactor::SrcColor: case BlendFactor::SrcAlpha: return s.w;
                case BlendFactor::OneMinusSrcColor: case BlendFactor::OneMinusSrcAlpha: return 1 - s.w;
                case BlendFactor::DstColor: case BlendFactor::DstAlpha: return d.w;
                case BlendFactor::OneMinusDstColor: case BlendFactor::OneMinusDstAlpha: return 1 - d.w;
            }
            return 1;
        }
        inline float BlendChannel(BlendOp op, float s, float sf, float d, float df) {
            switch (op) {
                case BlendOp::Add: return s * sf + d * df;
                case BlendOp::Subtract: return s * sf - d * df;
                case BlendOp::ReverseSubtract: return d * df - s * sf;
                case BlendOp::Min: return std::min(s, d);
                case BlendOp::Max: return std::max(s, d);
            }
            return s;
        }
        inline Vec4 Blend(const ColorTargetState& st, const Vec4& s, const Vec4& d) {
            const Vec3 sf = FactorRgb(st.srcColor, s, d), df = FactorRgb(st.dstColor, s, d);
            return {BlendChannel(st.colorOp, s.x, sf.x, d.x, df.x), BlendChannel(st.colorOp, s.y, sf.y, d.y, df.y),
                    BlendChannel(st.colorOp, s.z, sf.z, d.z, df.z),
                    BlendChannel(st.alphaOp, s.w, FactorA(st.srcAlpha, s, d), d.w, FactorA(st.dstAlpha, s, d))};
        }

        inline Vec4 FetchAttribute(VertexFormat f, const std::byte* p) {
            switch (f) {
                case VertexFormat::Float32: return {LoadFloat(p), 0, 0, 1};
                case VertexFormat::Float32x2: return {LoadFloat(p), LoadFloat(p + 4), 0, 1};
                case VertexFormat::Float32x3: return {LoadFloat(p), LoadFloat(p + 4), LoadFloat(p + 8), 1};
                case VertexFormat::Float32x4: return LoadVec4(p);
                case VertexFormat::UInt32: return {std::bit_cast<float>(LoadUInt(p)), 0, 0, 1};
                case VertexFormat::Unorm8x4: {
                    const auto* b = reinterpret_cast<const uint8_t*>(p);
                    return {b[0] / 255.0f, b[1] / 255.0f, b[2] / 255.0f, b[3] / 255.0f};
                }
            }
            return {0, 0, 0, 1};
        }
    }

    // Everything one draw's rasterization needs, immutable while the bands run.
    struct DrawJob {
        const BoundResources* resources = nullptr;
        FragmentProgram fs;
        bool hasFragment = false;
        uint32_t varyings = 0;
        TargetJob targets[kMaxColorAttachments];
        uint32_t targetCount = 0;
        SwSubresource* depth = nullptr;
        bool depthEnabled = false, stencilEnabled = false;
        DepthStencilState ds;
        uint32_t stencilRef = 0;
        bool earlyTest = true;
        int32_t clipX0 = 0, clipY0 = 0, clipX1 = 0, clipY1 = 0; // [x0, x1) x [y0, y1)
    };

    namespace {
        // Depth + stencil test and update for one pixel. Returns true when the fragment survives; on success the depth
        // value has already been written (when the pipeline writes depth).
        inline bool DepthStencilPixel(const DrawJob& job, size_t index, float z, bool front) {
            bool depthPass = true;
            if (job.depthEnabled) depthPass = Compare(job.ds.depthCompare, z, job.depth->depth[index]);
            if (job.stencilEnabled) {
                const StencilFaceState& face = front ? job.ds.stencilFront : job.ds.stencilBack;
                uint8_t& stored = job.depth->stencil[index];
                const uint32_t refMasked = job.stencilRef & job.ds.stencilReadMask;
                const bool stencilPass = Compare(face.compare, static_cast<float>(refMasked), static_cast<float>(stored & job.ds.stencilReadMask));
                const StencilOp op = !stencilPass ? face.failOp : (!depthPass ? face.depthFailOp : face.passOp);
                const uint8_t updated = ApplyStencilOp(op, stored, static_cast<uint8_t>(job.stencilRef));
                const uint8_t wm = static_cast<uint8_t>(job.ds.stencilWriteMask);
                stored = static_cast<uint8_t>((stored & ~wm) | (updated & wm));
                if (!stencilPass) return false;
            }
            if (!depthPass) return false;
            if (job.depthEnabled && job.ds.depthWrite) job.depth->depth[index] = z;
            return true;
        }

        inline void WriteColor(const DrawJob& job, const FragmentOutput& out, uint32_t x, uint32_t y) {
            for (uint32_t i = 0; i < job.targetCount; ++i) {
                const TargetJob& t = job.targets[i];
                if (!t.active) continue;
                std::byte* p = t.base + static_cast<size_t>(y) * t.rowBytes + static_cast<size_t>(x) * t.bytesPerPixel;
                Vec4 src = out.color[i];
                if (!t.state.blendEnable && t.state.writeMask == ColorWriteMask::All) {
                    EncodeTexel(t.format, p, src);
                    continue;
                }
                const Vec4 dst = DecodeTexel(t.format, p);
                Vec4 result = src;
                if (t.state.blendEnable) {
                    if (!t.floatFormat) src = Saturate(src);
                    result = Blend(t.state, src, dst);
                }
                if (t.state.writeMask != ColorWriteMask::All) {
                    if (!Any(t.state.writeMask & ColorWriteMask::R)) result.x = dst.x;
                    if (!Any(t.state.writeMask & ColorWriteMask::G)) result.y = dst.y;
                    if (!Any(t.state.writeMask & ColorWriteMask::B)) result.z = dst.z;
                    if (!Any(t.state.writeMask & ColorWriteMask::A)) result.w = dst.w;
                }
                EncodeTexel(t.format, p, result);
            }
        }

        inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && (a < 0)) --q; return q; } // b > 0
        inline int64_t CeilDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && (a > 0)) ++q; return q; }   // b > 0

        // Rasterizes the batch's triangles into the pixel rows [bandY0, bandY1). Returns the fragment-shader invocations.
        uint64_t RasterBand(const DrawJob& job, const SetupTri* tris, size_t count, int32_t bandY0, int32_t bandY1) {
            uint64_t shaded = 0;
            FragmentInput in;
            FragmentOutput out;
            const uint32_t nv = job.varyings;
            const uint32_t derivMask = (job.hasFragment && job.fs.usesDerivatives) ? job.fs.derivativeMask : 0u;
            Vec4 rowN[kMaxVaryings];
            for (size_t t = 0; t < count; ++t) {
                const SetupTri& tri = tris[t];
                const int32_t x0 = std::max(tri.minX, job.clipX0), x1 = std::min(tri.maxX, job.clipX1 - 1);
                const int32_t y0 = std::max(tri.minY, bandY0), y1 = std::min(tri.maxY, bandY1 - 1);
                if (x0 > x1 || y0 > y1) continue;

                int64_t dxe[3], step[3], bias[3], rowE[3];
                const int64_t px = static_cast<int64_t>(x0) * 256 + 128, py = static_cast<int64_t>(y0) * 256 + 128;
                for (int i = 0; i < 3; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3; // the edge opposite vertex i
                    dxe[i] = static_cast<int64_t>(tri.fx[b]) - tri.fx[a];
                    const int64_t dye = static_cast<int64_t>(tri.fy[b]) - tri.fy[a];
                    step[i] = dye * 256;                                   // E changes by -step per pixel in x
                    const bool topLeft = (dye == 0 && dxe[i] > 0) || dye < 0;
                    bias[i] = topLeft ? 0 : 1;                             // inside when E > 0, or E == 0 on a top / left edge
                    rowE[i] = dxe[i] * (py - tri.fy[a]) - dye * (px - tri.fx[a]);
                }

                for (int32_t y = y0; y <= y1; ++y) {
                    // The span of covered pixel offsets k = x - x0 on this row, solved from the three edge inequalities
                    // E_i(k) = rowE_i - step_i * k >= bias_i (no per-pixel coverage test).
                    int64_t kMin = 0, kMax = x1 - x0;
                    for (int i = 0; i < 3 && kMin <= kMax; ++i) {
                        if (step[i] == 0) { if (rowE[i] < bias[i]) kMax = -1; }
                        else if (step[i] > 0) kMax = std::min(kMax, FloorDiv(rowE[i] - bias[i], step[i]));
                        else kMin = std::max(kMin, CeilDiv(bias[i] - rowE[i], -step[i]));
                    }
                    if (kMin <= kMax) {
                        const float fy = static_cast<float>(y - tri.minY);
                        const float rowZ = tri.z0 + fy * tri.zy, rowD = tri.d0 + fy * tri.dy;
                        for (uint32_t k = 0; k < nv; ++k) rowN[k] = tri.n0[k] + tri.ny[k] * fy;
                        for (int64_t kx = kMin; kx <= kMax; ++kx) {
                            const int32_t x = x0 + static_cast<int32_t>(kx);
                            const float fx = static_cast<float>(x - tri.minX);
                            const float z = rowZ + fx * tri.zx;
                            const size_t pixel = job.depth ? static_cast<size_t>(y) * job.depth->width + static_cast<size_t>(x) : 0;

                            if (!job.hasFragment) { // depth-only pipeline (shadow maps, depth prepass)
                                DepthStencilPixel(job, pixel, z, tri.front);
                                continue;
                            }
                            if (job.earlyTest && !DepthStencilPixel(job, pixel, z, tri.front)) continue;

                            const float d = rowD + fx * tri.dx; // = 1 / w at the pixel
                            const float invD = 1.0f / d;
                            in.fragCoord = {static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, z, d};
                            in.frontFacing = tri.front;
                            in.primitiveId = tri.primId;
                            for (uint32_t k = 0; k < nv; ++k) {
                                const Vec4 value = (rowN[k] + tri.nx[k] * fx) * invD;
                                in.varying[k] = value;
                                if (derivMask & (1u << k)) {
                                    in.ddx[k] = (tri.nx[k] - value * tri.dx) * invD;
                                    in.ddy[k] = (tri.ny[k] - value * tri.dy) * invD;
                                }
                            }
                            for (uint32_t i = 0; i < job.targetCount; ++i) out.color[i] = {};
                            out.discard = false;
                            out.depth = z;
                            job.fs.fn(*job.resources, in, out);
                            ++shaded;
                            if (out.discard) continue;
                            if (!job.earlyTest) {
                                const float finalZ = job.fs.writesDepth ? out.depth : z;
                                if (!DepthStencilPixel(job, pixel, finalZ, tri.front)) continue;
                            }
                            WriteColor(job, out, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                        }
                    }
                    for (int i = 0; i < 3; ++i) rowE[i] += dxe[i] * 256;
                }
            }
            return shaded;
        }

        // Clip-plane distances: >= 0 is inside. 0/1: depth 0..w, 2..5: the xy guard band, 6: w > 0.
        inline float PlaneDistance(int plane, const Vec4& p) {
            switch (plane) {
                case 0: return p.z;
                case 1: return p.w - p.z;
                case 2: return p.x + kGuard * p.w;
                case 3: return kGuard * p.w - p.x;
                case 4: return p.y + kGuard * p.w;
                case 5: return kGuard * p.w - p.y;
                default: return p.w - 1e-6f;
            }
        }
        inline unsigned OutCode(const Vec4& p) {
            unsigned code = 0;
            for (int i = 0; i < 7; ++i) code |= (PlaneDistance(i, p) < 0.0f ? 1u : 0u) << i;
            return code;
        }
        ShadedVertex Lerp(const ShadedVertex& a, const ShadedVertex& b, float t, uint32_t nv) {
            ShadedVertex r;
            r.clip = Mix(a.clip, b.clip, t);
            for (uint32_t k = 0; k < nv; ++k) r.var[k] = Mix(a.var[k], b.var[k], t);
            return r;
        }

        // The per-draw triangle factory: clips, projects, culls, sets up and batches.
        class TriangleSink {
            public:
            TriangleSink(DrawJob& job, const Viewport& vp, const PrimitiveState& prim, uint32_t nv, WorkerPool& workers)
                : m_job(job), m_vp(vp), m_prim(prim), m_nv(nv), m_workers(workers) { m_batch.reserve(kBatchTriangles); }

            uint64_t fragments = 0;

            void Triangle(const ShadedVertex& a, const ShadedVertex& b, const ShadedVertex& c, uint32_t primId) {
                const ShadedVertex* v[3] = {&a, &b, &c};
                unsigned reject = ~0u, any = 0;
                for (const ShadedVertex* sv : v) {
                    const unsigned code = OutCode(sv->clip);
                    reject &= code;
                    any |= code;
                }
                if (reject) return;
                if (!any) { Project3(a, b, c, primId, true); return; }

                ShadedVertex bufA[16], bufB[16];
                ShadedVertex* in = bufA;
                ShadedVertex* outp = bufB;
                in[0] = a; in[1] = b; in[2] = c;
                size_t n = 3;
                for (int plane = 0; plane < 7 && n >= 3; ++plane) {
                    size_t m = 0;
                    for (size_t i = 0; i < n; ++i) {
                        const ShadedVertex& cur = in[i];
                        const ShadedVertex& prev = in[(i + n - 1) % n];
                        const float dc = PlaneDistance(plane, cur.clip), dp = PlaneDistance(plane, prev.clip);
                        if (dc >= 0.0f) {
                            if (dp < 0.0f && m < 15) outp[m++] = Lerp(prev, cur, dp / (dp - dc), m_nv);
                            if (m < 16) outp[m++] = cur;
                        } else if (dp >= 0.0f && m < 16) {
                            outp[m++] = Lerp(prev, cur, dp / (dp - dc), m_nv);
                        }
                    }
                    std::swap(in, outp);
                    n = m;
                }
                for (size_t i = 1; i + 1 < n; ++i) Project3(in[0], in[i], in[i + 1], primId, true);
            }

            void Line(const ShadedVertex& a, const ShadedVertex& b, uint32_t primId) {
                ShadedVertex p = a, q = b;
                for (int plane = 0; plane < 7; ++plane) {
                    const float dp = PlaneDistance(plane, p.clip), dq = PlaneDistance(plane, q.clip);
                    if (dp < 0.0f && dq < 0.0f) return;
                    if (dp < 0.0f) p = Lerp(p, q, dp / (dp - dq), m_nv);
                    else if (dq < 0.0f) q = Lerp(p, q, dp / (dp - dq), m_nv);
                }
                ProjVertex pa, pb;
                ProjectVertex(p, pa);
                ProjectVertex(q, pb);
                float ex = pb.x - pa.x, ey = pb.y - pa.y;
                const float len = std::sqrt(ex * ex + ey * ey);
                if (len < 1e-5f) { ex = 1.0f; ey = 0.0f; } else { ex /= len; ey /= len; }
                const float nx = -ey * 0.5f, ny = ex * 0.5f; // half a pixel to each side
                ProjVertex q0 = pa, q1 = pa, q2 = pb, q3 = pb;
                q0.x += nx; q0.y += ny; q1.x -= nx; q1.y -= ny; q2.x -= nx; q2.y -= ny; q3.x += nx; q3.y += ny;
                Setup(q0, q1, q2, primId, false);
                Setup(q0, q2, q3, primId, false);
            }

            void Point(const ShadedVertex& a, uint32_t primId) {
                if (OutCode(a.clip)) return;
                ProjVertex c;
                ProjectVertex(a, c);
                ProjVertex q0 = c, q1 = c, q2 = c, q3 = c;
                q0.x -= 0.5f; q0.y -= 0.5f; q1.x += 0.5f; q1.y -= 0.5f; q2.x += 0.5f; q2.y += 0.5f; q3.x -= 0.5f; q3.y += 0.5f;
                Setup(q0, q1, q2, primId, false);
                Setup(q0, q2, q3, primId, false);
            }

            void Flush() {
                if (m_batch.empty()) return;
                const int32_t rows = m_job.clipY1 - m_job.clipY0;
                uint64_t work = 0;
                for (const SetupTri& t : m_batch) {
                    const int64_t w = std::max<int64_t>(0, std::min(t.maxX, m_job.clipX1 - 1) - std::max(t.minX, m_job.clipX0) + 1);
                    const int64_t h = std::max<int64_t>(0, std::min(t.maxY, m_job.clipY1 - 1) - std::max(t.minY, m_job.clipY0) + 1);
                    work += static_cast<uint64_t>(w * h);
                }
                const unsigned threads = m_workers.Concurrency();
                if (threads == 1 || work < 20000 || rows < 32) {
                    fragments += RasterBand(m_job, m_batch.data(), m_batch.size(), m_job.clipY0, m_job.clipY1);
                } else {
                    const int32_t bandHeight = std::max<int32_t>(8, rows / static_cast<int32_t>(threads * 4));
                    const uint32_t bands = static_cast<uint32_t>((rows + bandHeight - 1) / bandHeight);
                    std::atomic<uint64_t> total{0};
                    const SetupTri* tris = m_batch.data();
                    const size_t count = m_batch.size();
                    m_workers.ParallelFor(bands, [&](uint32_t band) {
                        const int32_t y0 = m_job.clipY0 + static_cast<int32_t>(band) * bandHeight;
                        const int32_t y1 = std::min(y0 + bandHeight, m_job.clipY1);
                        total.fetch_add(RasterBand(m_job, tris, count, y0, y1), std::memory_order_relaxed);
                    });
                    fragments += total.load();
                }
                m_batch.clear();
            }

            private:
            void ProjectVertex(const ShadedVertex& v, ProjVertex& out) const {
                const float invW = 1.0f / v.clip.w;
                out.invW = invW;
                out.x = m_vp.x + (v.clip.x * invW * 0.5f + 0.5f) * m_vp.width;
                out.y = m_vp.y + (0.5f - v.clip.y * invW * 0.5f) * m_vp.height; // NDC Y is up, framebuffer Y is down
                out.z = m_vp.minDepth + v.clip.z * invW * (m_vp.maxDepth - m_vp.minDepth);
                for (uint32_t k = 0; k < m_nv; ++k) out.vw[k] = v.var[k] * invW;
            }

            void Project3(const ShadedVertex& a, const ShadedVertex& b, const ShadedVertex& c, uint32_t primId, bool cullable) {
                ProjVertex p0, p1, p2;
                ProjectVertex(a, p0);
                ProjectVertex(b, p1);
                ProjectVertex(c, p2);
                Setup(p0, p1, p2, primId, cullable);
            }

            static int32_t ToFixed(float v) { return static_cast<int32_t>(std::lround(std::clamp(v, -2.0e6f, 2.0e6f) * 256.0f)); }

            void Setup(const ProjVertex& p0, const ProjVertex& p1, const ProjVertex& p2, uint32_t primId, bool cullable) {
                const ProjVertex* pv[3] = {&p0, &p1, &p2};
                int32_t fx[3], fy[3];
                for (int i = 0; i < 3; ++i) { fx[i] = ToFixed(pv[i]->x); fy[i] = ToFixed(pv[i]->y); }
                int64_t area = (static_cast<int64_t>(fx[1]) - fx[0]) * (static_cast<int64_t>(fy[2]) - fy[0]) -
                               (static_cast<int64_t>(fx[2]) - fx[0]) * (static_cast<int64_t>(fy[1]) - fy[0]);
                if (area == 0) return;
                // Framebuffer Y is down, so a triangle that winds counter-clockwise ON SCREEN has a negative area here.
                const bool front = m_prim.frontFace == FrontFace::CCW ? area < 0 : area > 0;
                if (cullable) {
                    if (m_prim.cull == CullMode::Back && !front) return;
                    if (m_prim.cull == CullMode::Front && front) return;
                }
                int order[3] = {0, 1, 2};
                if (area < 0) { std::swap(order[1], order[2]); area = -area; }

                m_batch.emplace_back();
                SetupTri& t = m_batch.back();
                const ProjVertex* ov[3];
                for (int i = 0; i < 3; ++i) {
                    ov[i] = pv[order[i]];
                    t.fx[i] = ToFixed(ov[i]->x); t.fy[i] = ToFixed(ov[i]->y);
                }
                t.front = front;
                t.primId = primId;
                const int32_t minFx = std::min({t.fx[0], t.fx[1], t.fx[2]}), maxFx = std::max({t.fx[0], t.fx[1], t.fx[2]});
                const int32_t minFy = std::min({t.fy[0], t.fy[1], t.fy[2]}), maxFy = std::max({t.fy[0], t.fy[1], t.fy[2]});
                // Pixels whose centre (x + 0.5) lies in [minFx, maxFx] / 256.
                t.minX = (minFx - 128 + 255) >> 8; t.maxX = (maxFx - 128) >> 8;
                t.minY = (minFy - 128 + 255) >> 8; t.maxY = (maxFy - 128) >> 8;
                if (t.minX > m_job.clipX1 - 1 || t.maxX < m_job.clipX0 || t.minY > m_job.clipY1 - 1 || t.maxY < m_job.clipY0 || t.minX > t.maxX || t.minY > t.maxY) {
                    m_batch.pop_back();
                    return;
                }
                // Barycentrics at the plane origin (exact, from the integer edge functions) and their per-pixel gradients.
                const float areaF = static_cast<float>(area);
                float l0[3], lx[3], ly[3];
                const int64_t ox = static_cast<int64_t>(t.minX) * 256 + 128, oy = static_cast<int64_t>(t.minY) * 256 + 128;
                for (int i = 0; i < 3; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3;
                    const int64_t ddx = static_cast<int64_t>(t.fx[b]) - t.fx[a], ddy = static_cast<int64_t>(t.fy[b]) - t.fy[a];
                    l0[i] = static_cast<float>(ddx * (oy - t.fy[a]) - ddy * (ox - t.fx[a])) / areaF;
                    lx[i] = -static_cast<float>(ddy) * 256.0f / areaF; // E_i moves by -dy * 256 per pixel in x, +dx * 256 in y
                    ly[i] = static_cast<float>(ddx) * 256.0f / areaF;
                }
                t.z0 = l0[0] * ov[0]->z + l0[1] * ov[1]->z + l0[2] * ov[2]->z;
                t.zx = lx[0] * ov[0]->z + lx[1] * ov[1]->z + lx[2] * ov[2]->z;
                t.zy = ly[0] * ov[0]->z + ly[1] * ov[1]->z + ly[2] * ov[2]->z;
                t.d0 = l0[0] * ov[0]->invW + l0[1] * ov[1]->invW + l0[2] * ov[2]->invW;
                t.dx = lx[0] * ov[0]->invW + lx[1] * ov[1]->invW + lx[2] * ov[2]->invW;
                t.dy = ly[0] * ov[0]->invW + ly[1] * ov[1]->invW + ly[2] * ov[2]->invW;
                for (uint32_t k = 0; k < m_nv; ++k) {
                    t.n0[k] = ov[0]->vw[k] * l0[0] + ov[1]->vw[k] * l0[1] + ov[2]->vw[k] * l0[2];
                    t.nx[k] = ov[0]->vw[k] * lx[0] + ov[1]->vw[k] * lx[1] + ov[2]->vw[k] * lx[2];
                    t.ny[k] = ov[0]->vw[k] * ly[0] + ov[1]->vw[k] * ly[1] + ov[2]->vw[k] * ly[2];
                }
                if (m_batch.size() >= kBatchTriangles) Flush();
            }

            DrawJob& m_job;
            Viewport m_vp;
            PrimitiveState m_prim;
            uint32_t m_nv;
            WorkerPool& m_workers;
            std::vector<SetupTri> m_batch;
        };
    }

    void Executor::DoDraw(const DrawParams& dp) {
        if (!m_pass.active || dp.count == 0 || dp.instanceCount == 0) return;
        const SwPipeline* pipe = m_pools.pipelines.Get(m_pipeline);
        if (!pipe || !pipe->vs.fn) return;
        SwBuffer* indexBuffer = nullptr;
        if (dp.indexed) {
            indexBuffer = m_pools.buffers.Get(m_indexBuffer.buffer);
            if (!indexBuffer) return;
        }
        ++counters.draws;
        RefreshResources();

        struct VertexStream { const std::byte* data = nullptr; uint64_t size = 0; };
        VertexStream streams[kMaxVertexBuffers];
        for (uint32_t i = 0; i < kMaxVertexBuffers && i < pipe->desc.vertexBuffers.size(); ++i) {
            if (SwBuffer* b = m_pools.buffers.Get(m_vertexBuffers[i].buffer)) {
                const uint64_t offset = std::min<uint64_t>(m_vertexBuffers[i].offset, b->data.size());
                streams[i] = {b->data.data() + offset, b->data.size() - offset};
            }
        }

        // ---- job: targets, depth, scissor ----
        DrawJob job;
        job.resources = &m_resources;
        // Without a colour target the shader still decides depth / stencil if it can discard or write depth.
        job.hasFragment = pipe->hasFragment && pipe->fs.fn
                          && (!pipe->desc.colorTargets.empty() || pipe->fs.mayDiscard || pipe->fs.writesDepth);
        job.fs = pipe->fs;
        const uint32_t nv = std::min({pipe->vs.varyings, job.hasFragment ? pipe->fs.varyings : 0u, kMaxVaryings});
        job.varyings = nv;
        job.targetCount = static_cast<uint32_t>(std::min<size_t>(pipe->desc.colorTargets.size(), kMaxColorAttachments));
        for (uint32_t i = 0; i < job.targetCount; ++i) {
            const ColorAttachmentState& a = m_pass.colors[i];
            if (!a.sub || i >= m_pass.colorCount) continue;
            TargetJob& t = job.targets[i];
            t.active = true;
            t.base = a.sub->color.data();
            t.rowBytes = static_cast<size_t>(a.sub->width) * a.bytesPerPixel;
            t.bytesPerPixel = a.bytesPerPixel;
            t.format = a.format;
            t.floatFormat = IsFloatColorFormat(a.format);
            t.state = pipe->desc.colorTargets[i];
        }
        job.ds = pipe->desc.depthStencil;
        job.depth = m_pass.depth;
        job.depthEnabled = m_pass.depth && job.ds.format != Format::Undefined;
        job.stencilEnabled = job.depthEnabled && job.ds.stencilTest && !m_pass.depth->stencil.empty();
        job.stencilRef = m_stencilRef;
        job.earlyTest = !job.hasFragment || (!pipe->fs.mayDiscard && !pipe->fs.writesDepth);
        if (!job.depthEnabled) job.depth = nullptr;
        if (!job.hasFragment && !job.depthEnabled) return; // nothing it could write

        const Viewport& vp = m_pass.viewport;
        const Rect2D& sc = m_pass.scissor;
        job.clipX0 = std::max({0, static_cast<int32_t>(std::floor(vp.x)), sc.x});
        job.clipY0 = std::max({0, static_cast<int32_t>(std::floor(vp.y)), sc.y});
        job.clipX1 = std::min({static_cast<int32_t>(m_pass.width), static_cast<int32_t>(std::ceil(vp.x + vp.width)), sc.x + static_cast<int32_t>(sc.width)});
        job.clipY1 = std::min({static_cast<int32_t>(m_pass.height), static_cast<int32_t>(std::ceil(vp.y + vp.height)), sc.y + static_cast<int32_t>(sc.height)});
        if (job.clipX0 >= job.clipX1 || job.clipY0 >= job.clipY1) return;

        TriangleSink sink(job, vp, pipe->desc.primitive, nv, m_workers);
        const PrimitiveTopology topology = pipe->desc.primitive.topology;

        // Vertex fetch + shading with a small post-transform cache (indexed meshes share vertices between triangles).
        struct CacheEntry { uint32_t key = 0; bool valid = false; ShadedVertex vertex; };
        std::vector<CacheEntry> cache(256);
        const uint32_t indexBytes = IndexBytes(m_indexBuffer.type);
        uint64_t shadedVertices = 0, primitives = 0;
        uint32_t instance = 0;

        const auto fetchIndex = [&](uint32_t i) -> uint32_t {
            if (!dp.indexed) return dp.first + i;
            const uint64_t offset = m_indexBuffer.offset + static_cast<uint64_t>(dp.first + i) * indexBytes;
            if (offset + indexBytes > indexBuffer->data.size()) return 0;
            uint32_t value = 0;
            if (indexBytes == 2) { uint16_t v; std::memcpy(&v, indexBuffer->data.data() + offset, 2); value = v; }
            else std::memcpy(&value, indexBuffer->data.data() + offset, 4);
            return static_cast<uint32_t>(static_cast<int64_t>(value) + dp.baseVertex);
        };
        const auto shade = [&](uint32_t fetch, ShadedVertex& out) {
            CacheEntry& entry = cache[fetch & 255u];
            if (entry.valid && entry.key == fetch) { out = entry.vertex; return; }
            VertexInput in;
            in.vertexIndex = fetch;
            in.instanceIndex = dp.firstInstance + instance;
            for (uint32_t slot = 0; slot < pipe->desc.vertexBuffers.size() && slot < kMaxVertexBuffers; ++slot) {
                const VertexLayout& layout = pipe->desc.vertexBuffers[slot];
                const uint64_t element = layout.step == VertexStep::PerVertex ? fetch : in.instanceIndex;
                const uint64_t base = element * layout.stride;
                for (const VertexAttribute& attr : layout.attributes) {
                    if (attr.location >= kMaxAttributeLocations) continue;
                    const uint64_t at = base + attr.offset;
                    in.attribute[attr.location] = at + VertexFormatBytes(attr.format) <= streams[slot].size
                        ? FetchAttribute(attr.format, streams[slot].data + at) : Vec4{0, 0, 0, 1};
                }
            }
            VertexOutput vo;
            vo.position = {0, 0, 0, 1};
            pipe->vs.fn(m_resources, in, vo);
            out.clip = vo.position;
            for (uint32_t k = 0; k < nv; ++k) out.var[k] = vo.varying[k];
            entry.key = fetch;
            entry.valid = true;
            entry.vertex = out;
            ++shadedVertices;
        };

        uint32_t primId = 0;
        ShadedVertex v[3];
        for (instance = 0; instance < dp.instanceCount; ++instance) {
            for (CacheEntry& e : cache) e.valid = false;
            switch (topology) {
                case PrimitiveTopology::TriangleList:
                    for (uint32_t i = 0; i + 2 < dp.count; i += 3) {
                        shade(fetchIndex(i), v[0]); shade(fetchIndex(i + 1), v[1]); shade(fetchIndex(i + 2), v[2]);
                        sink.Triangle(v[0], v[1], v[2], primId++);
                        ++primitives;
                    }
                    break;
                case PrimitiveTopology::TriangleStrip:
                    for (uint32_t i = 0; i + 2 < dp.count; ++i) {
                        const uint32_t odd = i & 1u; // odd triangles swap the first two vertices to keep the winding
                        shade(fetchIndex(i + odd), v[0]); shade(fetchIndex(i + 1 - odd), v[1]); shade(fetchIndex(i + 2), v[2]);
                        sink.Triangle(v[0], v[1], v[2], primId++);
                        ++primitives;
                    }
                    break;
                case PrimitiveTopology::LineList:
                    for (uint32_t i = 0; i + 1 < dp.count; i += 2) {
                        shade(fetchIndex(i), v[0]); shade(fetchIndex(i + 1), v[1]);
                        sink.Line(v[0], v[1], primId++);
                        ++primitives;
                    }
                    break;
                case PrimitiveTopology::PointList:
                    for (uint32_t i = 0; i < dp.count; ++i) {
                        shade(fetchIndex(i), v[0]);
                        sink.Point(v[0], primId++);
                        ++primitives;
                    }
                    break;
            }
        }
        sink.Flush(); // once per draw, so small instances add up to a batch worth threading

        PipelineStats add;
        add.inputVertices = static_cast<uint64_t>(dp.count) * dp.instanceCount;
        add.inputPrimitives = primitives;
        add.vertexInvocations = shadedVertices;
        add.fragmentInvocations = sink.fragments;
        AddQueryStats(add);
    }
}
