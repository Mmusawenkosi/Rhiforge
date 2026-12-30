// SPDX-License-Identifier: Apache-2.0
#include "RHI/software/SwFormat.hpp"

#include <array>
#include <bit>
#include <cmath>

namespace rhi::Software {
    // Built before main() (plain data, no function-local-static guard on the hot path).
    const std::array<float, 256> g_srgb8ToLinear = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<size_t>(i)] = SrgbToLinear(static_cast<float>(i) / 255.0f);
        return t;
    }();
    const std::array<float, 256> g_unorm8ToFloat = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<size_t>(i)] = static_cast<float>(i) * (1.0f / 255.0f);
        return t;
    }();

    namespace {
        inline const std::array<float, 256>& SrgbTable() { return g_srgb8ToLinear; }
        inline uint8_t PackUnorm8(float v) { // NaN and negatives -> 0; >= 1 -> 255; else round (v > 0 here, so +0.5 and truncate == round)
            return !(v > 0.0f) ? uint8_t{0} : (v >= 1.0f ? uint8_t{255} : static_cast<uint8_t>(v * 255.0f + 0.5f));
        }
        inline float UnpackUnorm8(uint8_t v) { return g_unorm8ToFloat[v]; }
        inline uint8_t PackSrgb8(float linear) { return PackUnorm8(LinearToSrgb(Saturate(linear))); }

        // Unsigned small floats: R11G11B10F carries 5 exponent bits and 6 / 5 mantissa bits, no sign.
        float UnpackSmallFloat(uint32_t bits, uint32_t mantissaBits) {
            const uint32_t exponent = bits >> mantissaBits;
            const uint32_t mantissa = bits & ((1u << mantissaBits) - 1u);
            if (exponent == 0) return std::ldexp(static_cast<float>(mantissa), -14 - static_cast<int>(mantissaBits));
            if (exponent == 31) return mantissa ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
            return std::ldexp(1.0f + static_cast<float>(mantissa) / static_cast<float>(1u << mantissaBits), static_cast<int>(exponent) - 15);
        }
        uint32_t PackSmallFloat(float v, uint32_t mantissaBits) {
            if (!(v > 0.0f)) return 0; // negatives and NaN clamp to 0 (the format is unsigned)
            const uint32_t maxBits = (30u << mantissaBits) | ((1u << mantissaBits) - 1u);
            if (std::isinf(v) || v >= 65024.0f) return maxBits;
            int exponent;
            const float frac = std::frexp(v, &exponent); // v = frac * 2^exponent, frac in [0.5, 1)
            int e = exponent - 1 + 15;                    // biased exponent of 1.m * 2^(exponent-1)
            if (e <= 0) {                                  // denormal
                const uint32_t m = static_cast<uint32_t>(std::lround(std::ldexp(v, 14 + static_cast<int>(mantissaBits))));
                return std::min(m, (1u << mantissaBits));  // rounding up into the smallest normal is exactly 1 << mantissaBits
            }
            uint32_t m = static_cast<uint32_t>(std::lround((frac * 2.0f - 1.0f) * static_cast<float>(1u << mantissaBits)));
            if (m == (1u << mantissaBits)) { m = 0; ++e; }
            if (e >= 31) return maxBits;
            return (static_cast<uint32_t>(e) << mantissaBits) | m;
        }
    }

    float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
    float LinearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

    // Branch-light half <-> float (after F. Giesen's public-domain routines); exact for every half, round-to-nearest-even back.
    float HalfToFloat(uint16_t h) {
        uint32_t o = static_cast<uint32_t>(h & 0x7FFFu) << 13;      // exponent + mantissa
        const uint32_t exp = o & 0x0F800000u;
        o += (127u - 15u) << 23;                                     // re-bias the exponent
        if (exp == 0x0F800000u) o += (128u - 16u) << 23;             // inf / NaN
        else if (exp == 0) {                                          // zero / denormal
            o += 1u << 23;
            o = std::bit_cast<uint32_t>(std::bit_cast<float>(o) - std::bit_cast<float>(113u << 23));
        }
        return std::bit_cast<float>(o | (static_cast<uint32_t>(h & 0x8000u) << 16));
    }

    uint16_t FloatToHalf(float value) {
        uint32_t f = std::bit_cast<uint32_t>(value);
        const uint32_t sign = f & 0x80000000u;
        f ^= sign;
        uint16_t o;
        if (f >= (143u << 23)) {                                     // >= 2^16 (overflow, inf, NaN)
            o = f > (255u << 23) ? 0x7E00u : 0x7C00u;
        } else if (f < (113u << 23)) {                               // result is a half denormal (or zero)
            const uint32_t magicBits = ((127u - 15u) + (23u - 10u) + 1u) << 23;
            o = static_cast<uint16_t>(std::bit_cast<uint32_t>(std::bit_cast<float>(f) + std::bit_cast<float>(magicBits)) - magicBits);
        } else {
            const uint32_t odd = (f >> 13) & 1u;                      // round to nearest even
            f += (static_cast<uint32_t>(15 - 127) << 23) + 0xFFFu;
            f += odd;
            o = static_cast<uint16_t>(f >> 13);
        }
        return static_cast<uint16_t>(o | (sign >> 16));
    }

    bool IsColorTexelFormat(Format f) { return f != Format::Undefined && !IsDepthFormat(f) && !IsCompressedFormat(f); }
    bool IsFloatColorFormat(Format f) {
        return f == Format::RG16Float || f == Format::R11G11B10Float || f == Format::RGBA16Float || f == Format::RGBA32Float;
    }

    Vec4 DecodeTexel(Format f, const std::byte* p) {
        const auto* b = reinterpret_cast<const uint8_t*>(p);
        switch (f) {
            case Format::R8Unorm:    return {UnpackUnorm8(b[0]), 0, 0, 1};
            case Format::RG8Unorm:   return {UnpackUnorm8(b[0]), UnpackUnorm8(b[1]), 0, 1};
            case Format::RGBA8Unorm: return {UnpackUnorm8(b[0]), UnpackUnorm8(b[1]), UnpackUnorm8(b[2]), UnpackUnorm8(b[3])};
            case Format::BGRA8Unorm: return {UnpackUnorm8(b[2]), UnpackUnorm8(b[1]), UnpackUnorm8(b[0]), UnpackUnorm8(b[3])};
            case Format::RGBA8Srgb: {
                const auto& t = SrgbTable();
                return {t[b[0]], t[b[1]], t[b[2]], UnpackUnorm8(b[3])};
            }
            case Format::BGRA8Srgb: {
                const auto& t = SrgbTable();
                return {t[b[2]], t[b[1]], t[b[0]], UnpackUnorm8(b[3])};
            }
            case Format::RG16Float: {
                uint16_t h[2];
                std::memcpy(h, p, sizeof(h));
                return {HalfToFloat(h[0]), HalfToFloat(h[1]), 0, 1};
            }
            case Format::RGBA16Float: {
                uint16_t h[4];
                std::memcpy(h, p, sizeof(h));
                return {HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]), HalfToFloat(h[3])};
            }
            case Format::RGBA32Float: {
                Vec4 v;
                std::memcpy(&v, p, sizeof(v));
                return v;
            }
            case Format::R11G11B10Float: {
                uint32_t bits;
                std::memcpy(&bits, p, sizeof(bits));
                return {UnpackSmallFloat(bits & 0x7FFu, 6), UnpackSmallFloat((bits >> 11) & 0x7FFu, 6), UnpackSmallFloat((bits >> 22) & 0x3FFu, 5), 1};
            }
            case Format::RGB10A2Unorm: {
                uint32_t bits;
                std::memcpy(&bits, p, sizeof(bits));
                return {static_cast<float>(bits & 0x3FFu) / 1023.0f, static_cast<float>((bits >> 10) & 0x3FFu) / 1023.0f,
                        static_cast<float>((bits >> 20) & 0x3FFu) / 1023.0f, static_cast<float>(bits >> 30) / 3.0f};
            }
            default: return {};
        }
    }

    void EncodeTexel(Format f, std::byte* p, Vec4 v) {
        auto* b = reinterpret_cast<uint8_t*>(p);
        switch (f) {
            case Format::R8Unorm:    b[0] = PackUnorm8(v.x); break;
            case Format::RG8Unorm:   b[0] = PackUnorm8(v.x); b[1] = PackUnorm8(v.y); break;
            case Format::RGBA8Unorm: b[0] = PackUnorm8(v.x); b[1] = PackUnorm8(v.y); b[2] = PackUnorm8(v.z); b[3] = PackUnorm8(v.w); break;
            case Format::BGRA8Unorm: b[2] = PackUnorm8(v.x); b[1] = PackUnorm8(v.y); b[0] = PackUnorm8(v.z); b[3] = PackUnorm8(v.w); break;
            case Format::RGBA8Srgb:  b[0] = PackSrgb8(v.x); b[1] = PackSrgb8(v.y); b[2] = PackSrgb8(v.z); b[3] = PackUnorm8(v.w); break;
            case Format::BGRA8Srgb:  b[2] = PackSrgb8(v.x); b[1] = PackSrgb8(v.y); b[0] = PackSrgb8(v.z); b[3] = PackUnorm8(v.w); break;
            case Format::RG16Float: {
                const uint16_t h[2] = {FloatToHalf(v.x), FloatToHalf(v.y)};
                std::memcpy(p, h, sizeof(h));
                break;
            }
            case Format::RGBA16Float: {
                const uint16_t h[4] = {FloatToHalf(v.x), FloatToHalf(v.y), FloatToHalf(v.z), FloatToHalf(v.w)};
                std::memcpy(p, h, sizeof(h));
                break;
            }
            case Format::RGBA32Float: std::memcpy(p, &v, sizeof(v)); break;
            case Format::R11G11B10Float: {
                const uint32_t bits = PackSmallFloat(v.x, 6) | (PackSmallFloat(v.y, 6) << 11) | (PackSmallFloat(v.z, 5) << 22);
                std::memcpy(p, &bits, sizeof(bits));
                break;
            }
            case Format::RGB10A2Unorm: {
                const auto q = [](float c, float maxv) { return static_cast<uint32_t>(std::lround(Saturate(c) * maxv)); };
                const uint32_t bits = q(v.x, 1023.0f) | (q(v.y, 1023.0f) << 10) | (q(v.z, 1023.0f) << 20) | (q(v.w, 3.0f) << 30);
                std::memcpy(p, &bits, sizeof(bits));
                break;
            }
            default: break;
        }
    }
}
