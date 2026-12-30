// SPDX-License-Identifier: Apache-2.0
// Software backend - texel fetch and filtered sampling. This is the hottest code in the backend (a trilinear lookup is eight
// texel fetches), so the common 8-bit formats are specialised: no per-texel format switch, no per-texel address wrapping
// (the four taps of a bilinear lookup are wrapped once, and only when the footprint touches an edge), table-driven
// sRGB / unorm decode.
#include "RHI/software/SwTexSample.hpp"

#include <bit>
#include <cmath>

#include "RHI/software/SwFormat.hpp"

namespace rhi::Software {
    namespace {
        inline int32_t Wrap(int32_t v, int32_t n, AddressMode mode) {
            switch (mode) {
                case AddressMode::Repeat:
                    if ((n & (n - 1)) == 0) return v & (n - 1); // power of two: a mask (also right for negatives)
                    { const int32_t m = v % n; return m < 0 ? m + n : m; }
                case AddressMode::MirrorRepeat: {
                    int32_t m = v % (2 * n);
                    if (m < 0) m += 2 * n;
                    return m < n ? m : 2 * n - 1 - m;
                }
                case AddressMode::ClampToEdge: break;
            }
            return v < 0 ? 0 : (v >= n ? n - 1 : v);
        }

        // log2 to within 0.001 absolute error (cubic fit on the mantissa, measured 0.00073): mip selection only needs the integer part and a
        // blend fraction, and libm's log2f is the most expensive instruction in the per-pixel path.
        inline float FastLog2(float x) {
            const uint32_t bits = std::bit_cast<uint32_t>(x);
            const float e = static_cast<float>(static_cast<int32_t>(bits >> 23) - 127);
            const float m = std::bit_cast<float>((bits & 0x007FFFFFu) | 0x3F800000u); // mantissa in [1, 2)
            return e + (((0.15544586f * m - 1.03925816f) * m + 3.02947821f) * m - 2.14494063f);
        }

        inline uint32_t ClampSlice(const SwTexture& t, float layer) {
            if (t.slices <= 1) return 0;
            const float l = std::floor(layer + 0.5f);
            return l <= 0.0f ? 0u : std::min(static_cast<uint32_t>(l), t.slices - 1);
        }

        inline int32_t FloorToInt(float v) {
            const int32_t i = static_cast<int32_t>(v);
            return (v < 0.0f && static_cast<float>(i) != v) ? i - 1 : i;
        }

        // ---- texel readers: (x, y) already inside the image -> linear colour ----
        template <bool Srgb, bool Bgra>
        struct Rgba8Reader {
            const uint8_t* data;
            uint32_t width;
            inline Vec4 operator()(int32_t x, int32_t y) const {
                const uint8_t* p = data + (static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 4;
                const float* lut = Srgb ? g_srgb8ToLinear.data() : g_unorm8ToFloat.data();
                const float r = lut[p[Bgra ? 2 : 0]], g = lut[p[1]], b = lut[p[Bgra ? 0 : 2]];
                return {r, g, b, g_unorm8ToFloat[p[3]]};
            }
        };
        struct GenericReader {
            Format format;
            const std::byte* data;
            uint32_t width, bpp;
            inline Vec4 operator()(int32_t x, int32_t y) const {
                return DecodeTexel(format, data + (static_cast<size_t>(y) * width + static_cast<size_t>(x)) * bpp);
            }
        };
        struct DepthReader {
            const float* data;
            uint32_t width;
            inline Vec4 operator()(int32_t x, int32_t y) const { return {data[static_cast<size_t>(y) * width + static_cast<size_t>(x)], 0, 0, 1}; }
        };

        template <class Reader>
        inline Vec4 Nearest(const Reader& read, uint32_t w, uint32_t h, const SamplerDesc& s, Vec2 uv) {
            int32_t x = FloorToInt(uv.x * static_cast<float>(w)), y = FloorToInt(uv.y * static_cast<float>(h));
            if (static_cast<uint32_t>(x) >= w) x = Wrap(x, static_cast<int32_t>(w), s.addressU);
            if (static_cast<uint32_t>(y) >= h) y = Wrap(y, static_cast<int32_t>(h), s.addressV);
            return read(x, y);
        }

        template <class Reader>
        inline Vec4 Bilinear(const Reader& read, uint32_t w, uint32_t h, const SamplerDesc& s, Vec2 uv) {
            const float px = uv.x * static_cast<float>(w) - 0.5f, py = uv.y * static_cast<float>(h) - 0.5f;
            const int32_t x0 = FloorToInt(px), y0 = FloorToInt(py);
            const float tx = px - static_cast<float>(x0), ty = py - static_cast<float>(y0);
            int32_t xa = x0, xb = x0 + 1, ya = y0, yb = y0 + 1;
            // One unsigned compare catches both "negative" and "past the last texel pair": wrap only on those (rare) taps.
            if (static_cast<uint32_t>(x0) >= w - 1) { xa = Wrap(x0, static_cast<int32_t>(w), s.addressU); xb = Wrap(x0 + 1, static_cast<int32_t>(w), s.addressU); }
            if (static_cast<uint32_t>(y0) >= h - 1) { ya = Wrap(y0, static_cast<int32_t>(h), s.addressV); yb = Wrap(y0 + 1, static_cast<int32_t>(h), s.addressV); }
            const Vec4 a = read(xa, ya), b = read(xb, ya), c = read(xa, yb), d = read(xb, yb);
            return Mix(Mix(a, b, tx), Mix(c, d, tx), ty);
        }

        template <class Reader>
        inline Vec4 Filtered(const Reader& read, uint32_t w, uint32_t h, FilterMode filter, const SamplerDesc& s, Vec2 uv) {
            return filter == FilterMode::Nearest ? Nearest(read, w, h, s, uv) : Bilinear(read, w, h, s, uv);
        }

        Vec4 SampleLevel(const SwTexture& t, uint32_t mip, uint32_t slice, FilterMode filter, const SamplerDesc& s, Vec2 uv) {
            const SwSubresource& sub = t.Sub(mip, slice);
            const uint32_t w = sub.width, h = sub.height;
            if (t.IsDepth()) return Filtered(DepthReader{sub.depth.data(), w}, w, h, filter, s, uv);
            const auto* bytes = reinterpret_cast<const uint8_t*>(sub.color.data());
            switch (t.desc.format) {
                case Format::RGBA8Unorm: return Filtered(Rgba8Reader<false, false>{bytes, w}, w, h, filter, s, uv);
                case Format::RGBA8Srgb:  return Filtered(Rgba8Reader<true, false>{bytes, w}, w, h, filter, s, uv);
                case Format::BGRA8Unorm: return Filtered(Rgba8Reader<false, true>{bytes, w}, w, h, filter, s, uv);
                case Format::BGRA8Srgb:  return Filtered(Rgba8Reader<true, true>{bytes, w}, w, h, filter, s, uv);
                default: return Filtered(GenericReader{t.desc.format, sub.color.data(), w, FormatBytes(t.desc.format)}, w, h, filter, s, uv);
            }
        }
    }

    Vec4 FetchTexel(const SwTexture& t, uint32_t mip, uint32_t slice, int32_t x, int32_t y) {
        if (mip >= t.desc.mipLevels) mip = t.desc.mipLevels - 1;
        if (slice >= t.slices) slice = t.slices - 1;
        const SwSubresource& sub = t.Sub(mip, slice);
        if (sub.width == 0 || sub.height == 0) return {};
        x = std::clamp(x, 0, static_cast<int32_t>(sub.width) - 1);
        y = std::clamp(y, 0, static_cast<int32_t>(sub.height) - 1);
        const size_t index = static_cast<size_t>(y) * sub.width + static_cast<size_t>(x);
        if (t.IsDepth()) return {sub.depth[index], 0, 0, 1};
        return DecodeTexel(t.desc.format, sub.color.data() + index * FormatBytes(t.desc.format));
    }

    Vec4 SampleTexture(const SwTexture& t, const SamplerDesc& s, const SampleParams& p) {
        const uint32_t slice = ClampSlice(t, p.layer);
        const uint32_t levels = t.desc.mipLevels;
        float lod = 0.0f;
        if (levels > 1 || s.minFilter != s.magFilter) {
            if (p.explicitLod) lod = p.lod;
            else {
                const SwSubresource& base = t.Sub(0, slice);
                const float w = static_cast<float>(base.width), h = static_cast<float>(base.height);
                const float dx2 = p.ddx.x * p.ddx.x * w * w + p.ddx.y * p.ddx.y * h * h;
                const float dy2 = p.ddy.x * p.ddy.x * w * w + p.ddy.y * p.ddy.y * h * h;
                const float rho2 = std::max(dx2, dy2);
                #ifdef RHI_SW_EXACT_SAMPLING // verification builds: libm log2 and no level skipping, to diff against a reference
                lod = rho2 > 0.0f ? 0.5f * std::log2(rho2) : -32.0f;
#else
                lod = rho2 > 1e-30f ? 0.5f * FastLog2(rho2) : -32.0f; // log2(sqrt(x)) without the sqrt
#endif
            }
            lod += p.lodBias;
        }
        if (lod <= 0.0f || levels <= 1) return SampleLevel(t, 0, slice, lod <= 0.0f ? s.magFilter : s.minFilter, s, p.uv);
        lod = std::min(lod, static_cast<float>(levels - 1));
        if (s.mipFilter == FilterMode::Nearest)
            return SampleLevel(t, static_cast<uint32_t>(std::floor(lod + 0.5f)), slice, s.minFilter, s, p.uv);
        const uint32_t l0 = static_cast<uint32_t>(lod);
        const uint32_t l1 = std::min(l0 + 1, levels - 1);
        const float frac = lod - static_cast<float>(l0);
        // Within 1/16 of a level the second level contributes < 6%: skip its four fetches (a visible-quality no-op that
        // halves the cost of most pixels in a typical scene).
#ifdef RHI_SW_EXACT_SAMPLING
        if (l1 == l0) return SampleLevel(t, l0, slice, s.minFilter, s, p.uv);
        return Mix(SampleLevel(t, l0, slice, s.minFilter, s, p.uv), SampleLevel(t, l1, slice, s.minFilter, s, p.uv), frac);
#endif
        if (frac < 0.0625f || l1 == l0) return SampleLevel(t, l0, slice, s.minFilter, s, p.uv);
        if (frac > 0.9375f) return SampleLevel(t, l1, slice, s.minFilter, s, p.uv);
        return Mix(SampleLevel(t, l0, slice, s.minFilter, s, p.uv), SampleLevel(t, l1, slice, s.minFilter, s, p.uv), frac);
    }

    float SampleDepthCompare(const SwTexture& t, const SamplerDesc& s, Vec2 uv, float layer, float reference) {
        const uint32_t slice = ClampSlice(t, layer);
        const SwSubresource& sub = t.Sub(0, slice);
        const uint32_t w = sub.width, h = sub.height;
        if (!t.IsDepth() || w == 0 || h == 0) return 1.0f;
        const float px = uv.x * static_cast<float>(w) - 0.5f, py = uv.y * static_cast<float>(h) - 0.5f;
        const int32_t x0 = FloorToInt(px), y0 = FloorToInt(py);
        const float tx = px - static_cast<float>(x0), ty = py - static_cast<float>(y0);
        int32_t xa = x0, xb = x0 + 1, ya = y0, yb = y0 + 1;
        if (static_cast<uint32_t>(x0) >= w - 1) { xa = Wrap(x0, static_cast<int32_t>(w), s.addressU); xb = Wrap(x0 + 1, static_cast<int32_t>(w), s.addressU); }
        if (static_cast<uint32_t>(y0) >= h - 1) { ya = Wrap(y0, static_cast<int32_t>(h), s.addressV); yb = Wrap(y0 + 1, static_cast<int32_t>(h), s.addressV); }
        const float* d = sub.depth.data();
        const auto lit = [&](int32_t x, int32_t y) { return reference <= d[static_cast<size_t>(y) * w + static_cast<size_t>(x)] ? 1.0f : 0.0f; };
        return Mix(Mix(lit(xa, ya), lit(xb, ya), tx), Mix(lit(xa, yb), lit(xb, yb), tx), ty);
    }

    void GenerateMipChain(SwTexture& t) {
        if (t.IsDepth() || !IsColorTexelFormat(t.desc.format)) return;
        const uint32_t bpp = FormatBytes(t.desc.format);
        for (uint32_t slice = 0; slice < t.slices; ++slice) {
            for (uint32_t mip = 1; mip < t.desc.mipLevels; ++mip) {
                SwSubresource& dst = t.Sub(mip, slice);
                for (uint32_t y = 0; y < dst.height; ++y) {
                    for (uint32_t x = 0; x < dst.width; ++x) {
                        const int32_t sx = static_cast<int32_t>(x * 2), sy = static_cast<int32_t>(y * 2);
                        const Vec4 sum = FetchTexel(t, mip - 1, slice, sx, sy) + FetchTexel(t, mip - 1, slice, sx + 1, sy) +
                                         FetchTexel(t, mip - 1, slice, sx, sy + 1) + FetchTexel(t, mip - 1, slice, sx + 1, sy + 1);
                        EncodeTexel(t.desc.format, dst.color.data() + (static_cast<size_t>(y) * dst.width + x) * bpp, sum * 0.25f);
                    }
                }
            }
        }
    }
}
