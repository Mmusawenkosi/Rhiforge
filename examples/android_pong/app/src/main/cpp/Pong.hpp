// SPDX-License-Identifier: Apache-2.0
// The whole game: rules, AI, touch input, menus and drawing into a triangle list. No SDL, no RHI.
// World units: the screen is 9 high and 9 * aspect wide, origin in the middle, +Y up.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "Synth.hpp"

namespace pong {
    struct Vertex { float x, y, z, r, g, b; };

    class Game {
        public:
        enum class State { Menu, Serve, Play, Paused, Over };

        std::function<void(Sfx, float)> sound = [](Sfx, float) {};
        bool sfxOn = true, musicOn = true;
        bool switchRendererRequested = false, quitRequested = false;
        std::string rendererName = "VULKAN";

        State state = State::Menu;
        int score[2] = {0, 0};

        void SetAspect(float aspect) { m_w = 9.0f * aspect; }
        void SetPlayers(int n) { m_players = n; }

        void Pause() {
            if (state == State::Play || state == State::Serve) { m_resume = state; state = State::Paused; }
            m_finger[0] = m_finger[1] = -1;
        }

        void Back() {
            sound(Sfx::Click, 1);
            if (state == State::Play || state == State::Serve) Pause();
            else if (state == State::Paused || state == State::Over) state = State::Menu;
            else quitRequested = true;
        }

        // x, y are 0..1 from the top-left corner (SDL finger coordinates).
        void TouchDown(int64_t id, float x, float y) {
            const float wx = (x - 0.5f) * m_w, wy = (0.5f - y) * 9.0f;
            for (const Button& b : Buttons())
                if (std::fabs(wx - b.x) <= b.w / 2 && std::fabs(wy - b.y) <= b.h / 2) { sound(Sfx::Click, 1); Press(b.id); return; }
            if (state != State::Play && state != State::Serve) return;
            const int side = (m_players == 2 && wx > 0) ? 1 : 0;
            m_finger[side] = id;
            m_target[side] = wy;
            if (state == State::Serve && m_timer < 0.6f) m_timer = 0;   // tap to serve
        }
        void TouchMove(int64_t id, float, float y) {
            for (int i = 0; i < 2; ++i) if (m_finger[i] == id) m_target[i] = (0.5f - y) * 9.0f;
        }
        void TouchUp(int64_t id) {
            for (int i = 0; i < 2; ++i) if (m_finger[i] == id) m_finger[i] = -1;
        }

        void Update(float dt) {
            m_clock += dt;
            if (state != State::Play && state != State::Serve) return;
            for (; dt > 0 && (state == State::Play || state == State::Serve); dt -= kStep) Step(std::min(dt, kStep));
        }

        // Text is enough to survive the process being killed in the background.
        std::string Save() const {
            char text[256];
            const State s = state == State::Play || state == State::Serve ? State::Paused : state;
            const State r = state == State::Paused ? m_resume : state;
            std::snprintf(text, sizeof(text), "%d %d %d %d %d %d %d %d %g %g %g %g %g %g %d", int(s), int(r), score[0], score[1],
                          m_players, m_level, int(sfxOn), int(musicOn), m_bx, m_by, m_vx, m_vy, m_y[0], m_y[1], m_server);
            return text;
        }
        bool Load(const std::string& text) {
            int s, r, a, b, players, level, sfx, music, server;
            float bx, by, vx, vy, y0, y1;
            if (std::sscanf(text.c_str(), "%d %d %d %d %d %d %d %d %g %g %g %g %g %g %d", &s, &r, &a, &b, &players, &level,
                            &sfx, &music, &bx, &by, &vx, &vy, &y0, &y1, &server) != 15) return false;
            if (s < 0 || s > 4 || r < 0 || r > 4 || level < 0 || level > 2 || (players != 1 && players != 2)) return false;
            state = State(s); m_resume = State(r); score[0] = a; score[1] = b; m_players = players; m_level = level;
            sfxOn = sfx != 0; musicOn = music != 0; m_bx = bx; m_by = by; m_vx = vx; m_vy = vy;
            m_y[0] = y0; m_y[1] = y1; m_target[0] = y0; m_target[1] = y1; m_server = server;
            return true;
        }

        void Draw(std::vector<Vertex>& out) const {
            out.clear();
            for (float y = -4.2f; y <= 4.2f && state != State::Menu; y += 0.6f) Rect(out, 0, y, 0.08f, 0.3f, 0.22f, 0.26f, 0.36f);
            if (state != State::Menu) {
                Text(out, std::to_string(score[0]), -1.8f, 3.4f, 0.22f, 0.35f, 0.8f, 1.0f);
                Text(out, std::to_string(score[1]), 1.8f, 3.4f, 0.22f, 1.0f, 0.55f, 0.4f);
                Rect(out, -PaddleX(), m_y[0], kPaddleW, kPaddleH, 0.35f, 0.8f, 1.0f);
                Rect(out, PaddleX(), m_y[1], kPaddleW, kPaddleH, 1.0f, 0.55f, 0.4f);
                if (state == State::Play)
                    for (int i = 1; i <= 6; ++i) {
                        const float k = 1.0f - i / 7.0f;
                        Disc(out, m_bx - m_vx * 0.012f * i, m_by - m_vy * 0.012f * i, kBall * k, 0.35f * k, 0.32f * k, 0.2f * k);
                    }
                Disc(out, m_bx, m_by, kBall, 1.0f, 0.95f, 0.75f);
            }
            if (state == State::Menu) Text(out, "PONG", 0, 3.0f, 0.3f, 1.0f, 0.95f, 0.75f);
            if (state == State::Paused) Text(out, "PAUSED", 0, 2.4f, 0.16f, 1, 1, 1);
            if (state == State::Over) {
                const char* who = m_players == 1 ? (score[0] > score[1] ? "YOU WIN" : "YOU LOSE")
                                                 : (score[0] > score[1] ? "BLUE WINS" : "RED WINS");
                Text(out, who, 0, 1.8f, 0.18f, 1.0f, 0.95f, 0.75f);
            }
            if (state == State::Serve) Text(out, "TAP TO SERVE", 0, -3.6f, 0.07f, 0.6f, 0.65f, 0.75f);
            for (const Button& b : Buttons()) {
                Rect(out, b.x, b.y, b.w, b.h, 0.14f, 0.18f, 0.28f);
                Text(out, b.label, b.x, b.y, std::min(0.085f, b.w / (6.0f * b.label.size() + 2)), 0.9f, 0.93f, 1.0f);
            }
        }

        private:
        enum class Id { One, Two, Level, Sound, Music, Renderer, Pause, Resume, Menu, Again };
        struct Button { Id id; float x, y, w, h; std::string label; };

        static constexpr float kStep = 1.0f / 240.0f, kPaddleW = 0.3f, kPaddleH = 1.7f, kBall = 0.18f;
        float PaddleX() const { return m_w / 2 - 0.8f; }

        std::vector<Button> Buttons() const {
            static const char* levels[] = {"AI: EASY", "AI: NORMAL", "AI: HARD"};
            std::vector<Button> b;
            if (state == State::Menu) {
                b = {{Id::One, 0, 1.3f, 5.5f, 0.95f, "1 PLAYER"}, {Id::Two, 0, 0.2f, 5.5f, 0.95f, "2 PLAYERS"},
                     {Id::Level, 0, -0.9f, 5.5f, 0.95f, levels[m_level]},
                     {Id::Sound, -2.9f, -2.2f, 5.0f, 0.9f, sfxOn ? "SOUND: ON" : "SOUND: OFF"},
                     {Id::Music, 2.9f, -2.2f, 5.0f, 0.9f, musicOn ? "MUSIC: ON" : "MUSIC: OFF"},
                     {Id::Renderer, 0, -3.5f, 7.5f, 0.9f, "RENDERER: " + rendererName}};
            } else if (state == State::Paused) {
                b = {{Id::Resume, 0, 0.6f, 5.0f, 1.0f, "RESUME"}, {Id::Menu, 0, -0.7f, 5.0f, 1.0f, "MENU"}};
            } else if (state == State::Over) {
                b = {{Id::Again, 0, -0.2f, 5.5f, 1.0f, "PLAY AGAIN"}, {Id::Menu, 0, -1.5f, 5.5f, 1.0f, "MENU"}};
            } else {
                b = {{Id::Pause, 0, 3.9f, 1.1f, 0.8f, "II"}};
            }
            return b;
        }

        void Press(Id id) {
            switch (id) {
                case Id::One: m_players = 1; NewMatch(); break;
                case Id::Two: m_players = 2; NewMatch(); break;
                case Id::Again: NewMatch(); break;
                case Id::Level: m_level = (m_level + 1) % 3; break;
                case Id::Sound: sfxOn = !sfxOn; break;
                case Id::Music: musicOn = !musicOn; break;
                case Id::Renderer: switchRendererRequested = true; break;
                case Id::Pause: Pause(); break;
                case Id::Resume: state = m_resume; break;
                case Id::Menu: state = State::Menu; break;
            }
        }

        void NewMatch() {
            score[0] = score[1] = 0;
            m_y[0] = m_y[1] = m_target[0] = m_target[1] = 0;
            PrepareServe(0);
        }

        void PrepareServe(int server) {
            m_server = server;
            m_bx = m_by = m_vx = m_vy = 0;
            m_timer = 1.2f;
            state = State::Serve;
        }

        float Random() {   // -1..1
            m_seed = m_seed * 1664525u + 1013904223u;
            return float(m_seed >> 16) / 32768.0f - 1.0f;
        }

        void Step(float dt) {
            const float limit = 4.5f - kPaddleH / 2;
            if (m_players == 1) {   // the AI aims where the ball will arrive, with a level-dependent error
                const float speed[] = {3.6f, 5.6f, 8.5f}, error[] = {1.2f, 0.65f, 0.2f};
                float aim = 0;
                if (state == State::Play && m_vx > 0) {
                    const float t = (PaddleX() - m_bx) / m_vx, span = 9.0f - 2 * kBall;
                    float u = std::fmod(m_by + m_vy * t + span / 2, 2 * span);
                    if (u < 0) u += 2 * span;
                    aim = (u > span ? 2 * span - u : u) - span / 2 + m_miss * error[m_level];
                }
                m_target[1] = aim;
                m_y[1] += std::clamp(aim - m_y[1], -speed[m_level] * dt, speed[m_level] * dt);
            }
            for (int i = 0; i < (m_players == 1 ? 1 : 2); ++i)
                m_y[i] += std::clamp(m_target[i] - m_y[i], -22.0f * dt, 22.0f * dt);
            for (float& y : m_y) y = std::clamp(y, -limit, limit);

            if (state == State::Serve) {
                if ((m_timer -= dt) <= 0) {
                    const float angle = Random() * 0.6f;
                    m_vx = (m_server == 0 ? 1.0f : -1.0f) * 7.5f * std::cos(angle);
                    m_vy = 7.5f * std::sin(angle);
                    m_miss = Random();
                    state = State::Play;
                    sound(Sfx::Serve, 1);
                }
                return;
            }

            const float oldX = m_bx;
            m_bx += m_vx * dt;
            m_by += m_vy * dt;
            if (std::fabs(m_by) > 4.5f - kBall && m_by * m_vy > 0) {
                m_by = std::copysign(4.5f - kBall, m_by);
                m_vy = -m_vy;
                sound(Sfx::Wall, 1);
            }
            for (int i = 0; i < 2; ++i) {
                const float dir = i == 0 ? -1.0f : 1.0f, face = dir * (PaddleX() - kPaddleW / 2 - kBall);
                if (m_vx * dir <= 0 || (oldX - face) * dir > 0 || (m_bx - face) * dir < 0) continue;   // did not cross
                const float hit = (m_by - m_y[i]) / (kPaddleH / 2 + kBall);
                if (std::fabs(hit) > 1) continue;
                const float speed = std::min(std::hypot(m_vx, m_vy) * 1.06f, 17.0f), angle = hit * 1.0f;
                m_vx = -dir * speed * std::cos(angle);
                m_vy = speed * std::sin(angle);
                m_bx = face;
                m_miss = Random();
                sound(Sfx::Paddle, 0.8f + speed / 20.0f);
            }
            if (std::fabs(m_bx) > m_w / 2 + 0.5f) {
                const int winner = m_bx > 0 ? 0 : 1;
                ++score[winner];
                if (score[winner] >= 11 && score[winner] - score[1 - winner] >= 2) {
                    state = State::Over;
                    sound(m_players == 1 && winner == 1 ? Sfx::Lose : Sfx::Win, 1);
                } else {
                    sound(Sfx::Score, 1);
                    PrepareServe(1 - winner);   // whoever lost the point receives the next ball
                }
            }
        }

        static void Tri(std::vector<Vertex>& out, const Vertex& a, const Vertex& b, const Vertex& c) {
            out.push_back(a); out.push_back(b); out.push_back(c);
        }
        void Rect(std::vector<Vertex>& out, float x, float y, float w, float h, float r, float g, float b) const {
            const float sx = 2 / m_w, sy = 2 / 9.0f;
            const float l = (x - w / 2) * sx, rr = (x + w / 2) * sx, bo = (y - h / 2) * sy, t = (y + h / 2) * sy;
            Tri(out, {l, bo, 0, r, g, b}, {rr, bo, 0, r, g, b}, {rr, t, 0, r, g, b});
            Tri(out, {l, bo, 0, r, g, b}, {rr, t, 0, r, g, b}, {l, t, 0, r, g, b});
        }
        void Disc(std::vector<Vertex>& out, float x, float y, float radius, float r, float g, float b) const {
            const auto at = [&](float px, float py) { return Vertex{px * 2 / m_w, py * 2 / 9.0f, 0, r, g, b}; };
            for (int i = 0; i < 20; ++i) {
                const float a = i * 0.314159265f, c = (i + 1) * 0.314159265f;
                Tri(out, at(x, y), at(x + radius * std::cos(a), y + radius * std::sin(a)),
                    at(x + radius * std::cos(c), y + radius * std::sin(c)));
            }
        }
        // 5x7 bitmap font: one byte per row, bit 4 is the left column.
        void Text(std::vector<Vertex>& out, const std::string& text, float cx, float cy, float px, float r, float g, float b) const {
            static const char* chars = "0123456789ABCDEFGIKLMNOPRSTUVWXYH:";
            static const uint8_t font[][7] = {
                {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},{30,1,1,14,1,1,30},{2,6,10,18,31,2,2},
                {31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},{14,17,17,15,1,2,12},
                {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},{30,17,17,17,17,17,30},
                {31,16,16,30,16,16,31},{31,16,16,30,16,16,16},{14,17,16,23,17,17,15},{14,4,4,4,4,4,14},
                {17,18,20,24,20,18,17},{16,16,16,16,16,16,31},{17,27,21,21,17,17,17},{17,25,21,19,17,17,17},
                {14,17,17,17,17,17,14},{30,17,17,30,16,16,16},{30,17,17,30,20,18,17},{15,16,16,14,1,1,30},
                {31,4,4,4,4,4,4},{17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,21,10},
                {17,17,10,4,10,17,17},{17,17,10,4,4,4,4},{17,17,17,31,17,17,17},{0,4,4,0,4,4,0}};
            float x = cx - (6.0f * text.size() - 1) * px / 2;
            for (char ch : text) {
                for (size_t k = 0; chars[k]; ++k) {
                    if (chars[k] != ch) continue;
                    for (int row = 0; row < 7; ++row)
                        for (int col = 0; col < 5; ++col)
                            if (font[k][row] & (16 >> col))
                                Rect(out, x + (col + 0.5f) * px, cy + (3 - row) * px, px * 1.04f, px * 1.04f, r, g, b);
                    break;
                }
                x += 6 * px;
            }
        }

        State m_resume = State::Serve;
        int m_players = 1, m_level = 1, m_server = 0;
        int64_t m_finger[2] = {-1, -1};
        float m_w = 16, m_bx = 0, m_by = 0, m_vx = 0, m_vy = 0, m_timer = 0, m_miss = 0, m_clock = 0;
        float m_y[2] = {0, 0}, m_target[2] = {0, 0};
        uint32_t m_seed = 2026;
    };
}
