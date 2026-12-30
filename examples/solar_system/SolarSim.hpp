// SPDX-License-Identifier: Apache-2.0
// The solar system as a list of screen-space sprites. No SDL, no RHI: camera and projection live here,
// so the renderer needs a single instanced draw with no uniforms and no depth buffer.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace solar {

    constexpr double kPi = 3.14159265358979323846;
    constexpr double kDeg = kPi / 180.0;

    struct Vec3 { float x = 0, y = 0, z = 0; };
    inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
    inline float Length(Vec3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

    enum Kind { kDot = 0, kPlanet = 1, kEarth = 2, kSun = 3 };

    // One instance as the shader reads it (four float4 attributes).
    struct Sprite {
        float x, y, halfW, halfH;              // NDC
        float r, g, b, a;
        float lightX, lightY, lightZ, kind;    // light direction in view space
        float bands, frequency, spin, seed;    // surface pattern
    };

    // J2000 orbital elements (JPL approximate positions). Angles in degrees, period in days.
    struct Planet {
        const char* name;
        double a, e, inc, meanLongitude, perihelion, node, period;
        float radius, r, g, b, bands, frequency;
    };
    inline constexpr std::array<Planet, 8> kPlanets{{
        {"Mercury", 0.38710, 0.20563, 7.005, 252.251, 77.456, 48.331, 87.969, 0.22f, 0.66f, 0.61f, 0.56f, 0.12f, 9.0f},
        {"Venus", 0.72333, 0.00677, 3.395, 181.980, 131.564, 76.680, 224.701, 0.38f, 0.93f, 0.78f, 0.50f, 0.10f, 7.0f},
        {"Earth", 1.00000, 0.01671, 0.000, 100.465, 102.937, 0.000, 365.256, 0.42f, 0.20f, 0.42f, 0.85f, 0.0f, 0.0f},
        {"Mars", 1.52368, 0.09341, 1.850, 355.447, 336.060, 49.560, 686.980, 0.30f, 0.86f, 0.40f, 0.22f, 0.18f, 6.0f},
        {"Jupiter", 5.2029, 0.04839, 1.304, 34.396, 14.728, 100.474, 4332.59, 1.15f, 0.85f, 0.70f, 0.53f, 0.28f, 17.0f},
        {"Saturn", 9.5367, 0.05386, 2.486, 49.954, 92.599, 113.662, 10759.22, 0.95f, 0.91f, 0.80f, 0.56f, 0.14f, 14.0f},
        {"Uranus", 19.1892, 0.04726, 0.773, 313.238, 170.954, 74.017, 30688.5, 0.66f, 0.60f, 0.86f, 0.88f, 0.04f, 8.0f},
        {"Neptune", 30.0699, 0.00859, 1.770, 304.880, 44.965, 131.784, 60182.0, 0.64f, 0.30f, 0.46f, 0.93f, 0.12f, 9.0f},
    }};

    struct Moon { int planet; float distance, radius; double period; float r, g, b; };
    inline constexpr std::array<Moon, 6> kMoons{{
        {2, 0.95f, 0.11f, 27.322, 0.75f, 0.75f, 0.78f},    // Moon
        {4, 1.60f, 0.11f, 1.769, 0.95f, 0.85f, 0.40f},     // Io
        {4, 2.00f, 0.10f, 3.551, 0.85f, 0.82f, 0.75f},     // Europa
        {4, 2.50f, 0.14f, 7.155, 0.66f, 0.60f, 0.52f},     // Ganymede
        {4, 3.10f, 0.13f, 16.689, 0.45f, 0.40f, 0.36f},    // Callisto
        {5, 3.00f, 0.14f, 15.945, 0.90f, 0.66f, 0.28f},    // Titan
    }};

    // Distances are square-root compressed, so Mercury and Neptune fit on one screen.
    inline Vec3 Compress(double x, double y, double z) {
        const double r = std::sqrt(x * x + y * y + z * z);
        const double s = r > 0 ? 10.0 * std::sqrt(r) / r : 0.0;
        return {float(x * s), float(z * s), float(-y * s)};   // ecliptic north -> +Y
    }

    // Position on the ellipse for an eccentric anomaly E.
    inline Vec3 OnOrbit(const Planet& p, double E) {
        const double xo = p.a * (std::cos(E) - p.e), yo = p.a * std::sqrt(1 - p.e * p.e) * std::sin(E);
        const double w = (p.perihelion - p.node) * kDeg, node = p.node * kDeg, inc = p.inc * kDeg;
        const double cw = std::cos(w), sw = std::sin(w), cn = std::cos(node), sn = std::sin(node),
                     ci = std::cos(inc), si = std::sin(inc);
        return Compress((cw * cn - sw * sn * ci) * xo + (-sw * cn - cw * sn * ci) * yo,
                        (cw * sn + sw * cn * ci) * xo + (-sw * sn + cw * cn * ci) * yo,
                        (sw * si) * xo + (cw * si) * yo);
    }

    // Kepler's equation, solved by Newton iteration. `days` counts from J2000.
    inline double EccentricAnomaly(const Planet& p, double days) {
        double M = std::fmod((p.meanLongitude - p.perihelion) * kDeg + 2 * kPi * days / p.period, 2 * kPi);
        if (M < 0) M += 2 * kPi;
        double E = M;
        for (int i = 0; i < 6; ++i) E -= (E - p.e * std::sin(E) - M) / (1 - p.e * std::cos(E));
        return E;
    }

    // Days since 2000-01-01 12:00 -> "YYYY-MM-DD".
    inline void DateText(double days, char* out, size_t size) {
        long long z = static_cast<long long>(std::floor(days + 0.5)) + 10957 + 719468;
        const long long era = (z >= 0 ? z : z - 146096) / 146097;
        const long long doe = z - era * 146097;
        const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const long long mp = (5 * doy + 2) / 153;
        const int day = int(doy - (153 * mp + 2) / 5 + 1), month = int(mp < 10 ? mp + 3 : mp - 9);
        std::snprintf(out, size, "%04lld-%02d-%02d", yoe + era * 400 + (month <= 2), month, day);
    }

    struct Camera {
        float yaw = 0.3f, pitch = 0.6f, distance = 72.0f;
        int focus = 0;                 // 0 = Sun, 1..8 = planets
        bool orbits = true;
    };

    class Scene {
        public:
        static constexpr size_t kMaxSprites = 16000;

        Scene() {
            std::mt19937 rng(7);
            std::uniform_real_distribution<float> u(0.0f, 1.0f);
            for (int i = 0; i < 1800; ++i) {
                const float y = 2 * u(rng) - 1, t = float(2 * kPi) * u(rng), s = std::sqrt(1 - y * y);
                m_stars.push_back({{s * std::cos(t), y, s * std::sin(t)}, 0.25f + 0.75f * u(rng) * u(rng), u(rng)});
            }
            const auto belt = [&](int count, double inner, double outer, float height, float r, float g, float b) {
                for (int i = 0; i < count; ++i) {
                    const double a = inner + (outer - inner) * u(rng);
                    m_rocks.push_back({float(10 * std::sqrt(a)), 2 * kPi * u(rng), 2 * kPi / (365.25 * std::pow(a, 1.5)),
                                       (u(rng) - 0.5f) * height, 0.5f + 0.5f * u(rng), r, g, b});
                }
            };
            belt(2600, 2.15, 3.3, 0.9f, 0.62f, 0.55f, 0.46f);   // asteroid belt
            belt(1800, 33.0, 47.0, 2.4f, 0.45f, 0.55f, 0.70f);  // Kuiper belt
            for (int i = 0; i < 3200; ++i) {                    // Saturn's rings, with the Cassini division
                float r = 1.3f + 1.0f * u(rng);
                if (r > 1.93f && r < 2.03f) r += 0.12f;
                m_ring.push_back({r, float(2 * kPi) * u(rng), 0.45f + 0.55f * u(rng)});
            }
            for (size_t p = 0; p < kPlanets.size(); ++p)
                for (int i = 0; i < kOrbitSteps; ++i)
                    m_orbits[p][i] = OnOrbit(kPlanets[p], 2 * kPi * i / kOrbitSteps);
        }

        // Fills Sprites() back to front.
        void Build(double days, double seconds, const Camera& cam, int width, int height) {
            m_items.clear();
            const float aspect = float(width) / float(height);
            m_focal = 2.2f * std::min(1.0f, aspect * 1.1f);   // zoom out on portrait screens
            m_aspect = aspect;
            m_pixel = 2.0f / float(height);
            m_cy = std::cos(cam.yaw); m_sy = std::sin(cam.yaw);
            m_cp = std::cos(cam.pitch); m_sp = std::sin(cam.pitch);
            m_distance = cam.distance;

            std::array<Vec3, 8> pos{};
            std::array<double, 8> anomaly{};
            for (size_t i = 0; i < pos.size(); ++i) {
                anomaly[i] = EccentricAnomaly(kPlanets[i], days);
                pos[i] = OnOrbit(kPlanets[i], anomaly[i]);
            }
            m_target = cam.focus > 0 ? pos[size_t(cam.focus - 1)] : Vec3{};

            for (const Star& s : m_stars) {                    // at infinity: rotation only
                const Vec3 v = Rotate(s.direction);
                if (v.z > -0.05f) continue;
                const float x = v.x * m_focal / (-v.z * aspect), y = v.y * m_focal / -v.z;
                if (std::fabs(x) > 1 || std::fabs(y) > 1) continue;
                const float size = m_pixel * (0.8f + 1.6f * s.brightness);
                const float twinkle = 0.85f + 0.15f * std::sin(float(seconds) * (1 + 3 * s.tint) + 40 * s.tint);
                Push(1e9f, {x, y, size / aspect, size, 0.75f + 0.25f * s.tint, 0.85f, 1.0f - 0.2f * s.tint,
                            s.brightness * twinkle, 0, 0, 1, kDot, 0, 0, 0, 0});
            }

            const Vec3 sun = View({});
            World({}, 1.6f * 3.2f, 1.0f, 0.72f, 0.28f, 1.0f, kSun, sun, 0, 0, float(seconds), 1.0f);

            for (size_t i = 0; i < kPlanets.size(); ++i) {
                const Planet& p = kPlanets[i];
                if (cam.orbits) {
                    for (int k = 0; k < kOrbitSteps; ++k) {   // brightest just behind the planet
                        double behind = std::fmod(anomaly[i] - 2 * kPi * k / kOrbitSteps + 4 * kPi, 2 * kPi) / (2 * kPi);
                        const float alpha = 0.07f + 0.75f * float(std::pow(1.0 - behind, 4.0));
                        Point(m_orbits[i][size_t(k)], 1.3f, p.r, p.g, p.b, alpha);
                    }
                }
                World(pos[i], p.radius, p.r, p.g, p.b, 1.0f, i == 2 ? kEarth : kPlanet, sun, p.bands, p.frequency,
                      float(std::fmod(seconds * 0.35, 2 * kPi)), float(i) * 1.7f);
            }

            for (const Moon& m : kMoons) {
                const double angle = std::fmod(2 * kPi * days / m.period, 2 * kPi);
                const Vec3 at = pos[size_t(m.planet)] +
                                Vec3{float(std::cos(angle)) * m.distance, 0, float(-std::sin(angle)) * m.distance};
                World(at, m.radius, m.r, m.g, m.b, 1.0f, kPlanet, sun, 0.1f, 11.0f, 0, m.distance * 5);
            }

            for (const Ring& s : m_ring) {                     // tilted 26.7 degrees
                const float a = s.angle + float(seconds) * 0.5f / (s.radius * std::sqrt(s.radius));
                const float x = std::cos(a) * s.radius * 0.95f, z = std::sin(a) * s.radius * 0.95f;
                Point(pos[5] + Vec3{x * 0.893f, x * 0.449f, z}, 1.4f, 0.86f * s.shade, 0.76f * s.shade, 0.58f * s.shade, 0.75f);
            }

            for (const Rock& r : m_rocks) {
                const double a = std::fmod(r.phase + r.speed * days, 2 * kPi);
                Point({float(std::cos(a)) * r.radius, r.height, float(-std::sin(a)) * r.radius}, 1.2f,
                      r.r * r.shade, r.g * r.shade, r.b * r.shade, 0.7f);
            }

            std::sort(m_items.begin(), m_items.end(), [](const Item& a, const Item& b) { return a.depth > b.depth; });
            m_sprites.clear();
            for (const Item& item : m_items) m_sprites.push_back(item.sprite);
        }

        const std::vector<Sprite>& Sprites() const { return m_sprites; }

        private:
        static constexpr int kOrbitSteps = 420;
        struct Star { Vec3 direction; float brightness, tint; };
        struct Rock { float radius; double phase, speed; float height, shade, r, g, b; };
        struct Ring { float radius, angle, shade; };
        struct Item { float depth; Sprite sprite; };

        Vec3 Rotate(Vec3 v) const {
            const float x = m_cy * v.x - m_sy * v.z, z = m_sy * v.x + m_cy * v.z;
            return {x, m_cp * v.y - m_sp * z, m_sp * v.y + m_cp * z};
        }
        Vec3 View(Vec3 world) const { return Rotate(world - m_target); }   // camera looks down -Z

        void Push(float depth, const Sprite& s) {
            if (m_items.size() < kMaxSprites) m_items.push_back({depth, s});
        }

        // A sphere of a world-space radius (the Sun's quad includes its glow).
        void World(Vec3 world, float radius, float r, float g, float b, float a, Kind kind, Vec3 sun,
                   float bands, float frequency, float spin, float seed) {
            const Vec3 v = View(world);
            const float depth = m_distance - v.z;
            if (depth < 0.5f) return;
            const float size = std::max(radius * m_focal / depth, m_pixel * 2.0f);
            Vec3 light = sun - v;
            const float length = Length(light);
            light = length > 0 ? light * (1.0f / length) : Vec3{0, 0, 1};
            Push(depth, {v.x * m_focal / (depth * m_aspect), v.y * m_focal / depth, size / m_aspect, size, r, g, b, a,
                         light.x, light.y, light.z, float(kind), bands, frequency, spin, seed});
        }

        void Point(Vec3 world, float pixels, float r, float g, float b, float a) {
            const Vec3 v = View(world);
            const float depth = m_distance - v.z;
            if (depth < 0.5f) return;
            const float size = m_pixel * pixels * std::clamp(30.0f / depth, 0.8f, 2.5f);
            Push(depth, {v.x * m_focal / (depth * m_aspect), v.y * m_focal / depth, size / m_aspect, size, r, g, b, a,
                         0, 0, 1, kDot, 0, 0, 0, 0});
        }

        std::vector<Star> m_stars;
        std::vector<Rock> m_rocks;
        std::vector<Ring> m_ring;
        std::array<std::array<Vec3, kOrbitSteps>, 8> m_orbits{};
        std::vector<Item> m_items;
        std::vector<Sprite> m_sprites;
        Vec3 m_target{};
        float m_cy = 1, m_sy = 0, m_cp = 1, m_sp = 0, m_distance = 80, m_focal = 2, m_aspect = 1, m_pixel = 0.002f;
    };
}
