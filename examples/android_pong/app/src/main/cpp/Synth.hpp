// SPDX-License-Identifier: Apache-2.0
// Every sound is computed here at run time: no audio files. Mono float, any sample rate.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace pong {
    enum class Sfx { Paddle, Wall, Score, Serve, Click, Win, Lose };

    class Synth {
        public:
        bool sfxOn = true, musicOn = true;

        explicit Synth(int rate = 48000) : m_rate(float(rate)) {}

        void Play(Sfx s, float pitch = 1.0f) {
            if (!sfxOn) return;
            switch (s) {
                case Sfx::Paddle: Add(Square, 440 * pitch, 660 * pitch, 0.09f, 0.28f); break;
                case Sfx::Wall:   Add(Triangle, 260, 200, 0.07f, 0.40f); break;
                case Sfx::Serve:  Add(Triangle, 300, 900, 0.16f, 0.30f); break;
                case Sfx::Click:  Add(Square, 900, 900, 0.04f, 0.18f); break;
                case Sfx::Score:  Add(Square, 520, 90, 0.45f, 0.25f); Add(Noise, 0, 0, 0.18f, 0.18f); break;
                case Sfx::Win:  { const float n[] = {523, 659, 784, 1047};
                                  for (int i = 0; i < 4; ++i) Add(Square, n[i], n[i], 0.22f, 0.22f, 0.13f * i);
                                  break; }
                case Sfx::Lose: { const float n[] = {392, 330, 262, 196};
                                  for (int i = 0; i < 4; ++i) Add(Triangle, n[i], n[i] * 0.97f, 0.28f, 0.34f, 0.18f * i);
                                  break; }
            }
        }

        void Render(float* out, int frames) {
            for (int f = 0; f < frames; ++f) {
                if (musicOn && m_step-- <= 0) NextNote();
                float mix = 0;
                for (Voice& v : m_voices) {
                    if (v.length <= 0) continue;
                    if (v.delay > 0) { --v.delay; continue; }
                    const float t = float(v.age) / float(v.length);
                    v.phase += (v.from + (v.to - v.from) * t) / m_rate;
                    v.phase -= std::floor(v.phase);
                    float w = 0;
                    if (v.wave == Square) w = v.phase < 0.5f ? 1.0f : -1.0f;
                    else if (v.wave == Triangle) w = 4.0f * std::fabs(v.phase - 0.5f) - 1.0f;
                    else { m_noise ^= m_noise << 13; m_noise ^= m_noise >> 17; m_noise ^= m_noise << 5;
                           w = float(m_noise & 0xFFFF) / 32768.0f - 1.0f; }
                    const float attack = std::min(1.0f, float(v.age) / (0.003f * m_rate));
                    mix += w * v.volume * attack * (1.0f - t) * (1.0f - t);
                    if (++v.age >= v.length) v.length = 0;
                }
                out[f] = std::clamp(mix, -1.0f, 1.0f);
            }
        }

        private:
        enum Wave { Square, Triangle, Noise };
        struct Voice { Wave wave; float from, to, volume, phase; int delay, age, length; };

        void Add(Wave wave, float from, float to, float seconds, float volume, float delay = 0) {
            Voice* slot = &m_voices[0];
            for (Voice& v : m_voices) {
                if (v.length <= 0) { slot = &v; break; }
                if (v.age > slot->age) slot = &v;          // all busy: steal the oldest
            }
            *slot = {wave, from, to, volume, 0, int(delay * m_rate), 0, int(seconds * m_rate)};
        }

        // Generative backing track: a four-chord bass line with a random walk over a pentatonic scale.
        void NextNote() {
            m_step = int(0.19f * m_rate);
            const float roots[] = {110.0f, 87.31f, 130.81f, 98.0f};
            const float scale[] = {1.0f, 1.189207f, 1.33484f, 1.498307f, 1.781797f, 2.0f, 2.378414f};
            const float root = roots[(m_beat / 16) % 4];
            if (m_beat % 4 == 0) Add(Triangle, root, root, 0.55f, 0.16f);
            m_noise ^= m_noise << 13; m_noise ^= m_noise >> 17; m_noise ^= m_noise << 5;
            m_note = std::clamp(m_note + int(m_noise % 5) - 2, 0, 6);
            if (m_noise % 3 != 0) Add(Square, root * 4 * scale[m_note], root * 4 * scale[m_note], 0.16f, 0.035f);
            ++m_beat;
        }

        float m_rate;
        std::array<Voice, 24> m_voices{};
        uint32_t m_noise = 0x1234567u;
        int m_step = 0, m_beat = 0, m_note = 2;
    };
}
