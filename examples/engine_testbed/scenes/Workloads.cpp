// Three workloads on the colour pipeline. Needs: any backend. Parameter: --count.
//   draws  CPU cost per draw: a grid of triangles, one draw call each (default 1000).
//   fill   pixel throughput: full-screen layers, the last one visible (default 8).
//   churn  create and destroy a buffer and a texture per item per frame (default 4).
//          No depth textures: D3D12 has a known depth-view slot overflow (plan task 1.2).
#include "scenes/Workloads.hpp"
#include <span>
#include <vector>
#include "render/Shaders.hpp"

namespace testbed {
    namespace {
        class Workload : public Scene {
        public:
            explicit Workload(int count) : m_count(count) {}
            bool Supported(const rhi::DeviceCaps&, std::string&) const override { return true; }
            void SetCount(int count) override { if (count > 0) m_count = count; }
            void Update(double) override {}
            void Setup(Context& c) override {
                std::vector<float> v = Vertices();
                if (c.device.GetCaps().clipYDown) // Vulkan: clip Y points down, and there is no projection
                    for (size_t i = 1; i < v.size(); i += 6) v[i] = -v[i];
                m_vertexCount = static_cast<uint32_t>(v.size() / 6);
                m_vertices = c.device.CreateBuffer({.size = v.size() * sizeof(float), .usage = rhi::BufferUsage::Vertex,
                                                    .name = "testbed.workload"}, std::as_bytes(std::span(v)));
                m_pipeline = CreateColorPipeline(c.device, c.api, c.format);
            }
            void Teardown(Context& c) override {
                c.device.Destroy(m_vertices);
                c.device.Destroy(m_pipeline);
            }
        protected:
            virtual std::vector<float> Vertices() const = 0;
            void Draw(rhi::ICommandList& cmd, rhi::TextureHandle target, bool separate) {
                rhi::RenderPassDesc pass;
                pass.colorCount = 1;
                pass.colors[0].target = target;
                pass.colors[0].clear = {0, 0, 0, 1};
                cmd.BeginRenderPass(pass);
                cmd.SetPipeline(m_pipeline);
                cmd.SetVertexBuffer(0, m_vertices);
                if (separate)
                    for (uint32_t i = 0; i < m_vertexCount; i += 3) cmd.Draw(3, 1, i);
                else
                    cmd.Draw(m_vertexCount);
                cmd.EndRenderPass();
            }
            int m_count;
        private:
            rhi::BufferHandle m_vertices;
            rhi::PipelineHandle m_pipeline;
            uint32_t m_vertexCount = 0;
        };

        class Draws final : public Workload {
        public:
            Draws() : Workload(1000) {}
            const char* Name() const override { return "draws"; }
            void Render(Context&, rhi::ICommandList& cmd, rhi::TextureHandle target) override { Draw(cmd, target, true); }
        private:
            std::vector<float> Vertices() const override {
                int side = 1;
                while (side * side < m_count) ++side;
                const float cell = 2.0f / side;
                std::vector<float> v;
                for (int i = 0; i < m_count; ++i) {
                    const float x = -1 + (i % side) * cell, y = -1 + (i / side) * cell;
                    const float r = (i % side) / float(side), g = (i / side) / float(side);
                    v.insert(v.end(), {x, y, 0, r, g, 1,  x + cell, y, 0, r, g, 1,  x, y + cell, 0, r, g, 1});
                }
                return v;
            }
        };

        class Fill final : public Workload {
        public:
            Fill() : Workload(8) {}
            const char* Name() const override { return "fill"; }
            void Render(Context&, rhi::ICommandList& cmd, rhi::TextureHandle target) override { Draw(cmd, target, false); }
        private:
            std::vector<float> Vertices() const override {
                std::vector<float> v;
                for (int i = 0; i < m_count; ++i) {
                    const float s = (i + 1.0f) / m_count;
                    v.insert(v.end(), {-1, -1, 0, s, 0.5f, 0.2f,  3, -1, 0, s, 0.5f, 0.2f,  -1, 3, 0, s, 0.5f, 0.2f});
                }
                return v;
            }
        };

        class Churn final : public Workload {
        public:
            Churn() : Workload(4) {}
            const char* Name() const override { return "churn"; }
            void Render(Context& c, rhi::ICommandList& cmd, rhi::TextureHandle target) override {
                static constexpr std::byte kData[1024]{};
                for (int i = 0; i < m_count; ++i) {
                    const auto buffer = c.device.CreateBuffer({.size = sizeof(kData), .usage = rhi::BufferUsage::Vertex,
                                                               .name = "testbed.churn"}, kData);
                    const auto texture = c.device.CreateTexture({.width = 64, .height = 64, .format = rhi::Format::RGBA8Unorm,
                        .usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::Sampled, .name = "testbed.churn"}, {});
                    c.device.Destroy(buffer);
                    c.device.Destroy(texture);
                }
                Draw(cmd, target, false);
            }
        private:
            std::vector<float> Vertices() const override {
                return {0, 0.5f, 0, 1, 1, 1,  -0.5f, -0.5f, 0, 1, 0, 1,  0.5f, -0.5f, 0, 0, 1, 1};
            }
        };
    }
    std::unique_ptr<Scene> MakeDraws() { return std::make_unique<Draws>(); }
    std::unique_ptr<Scene> MakeFill() { return std::make_unique<Fill>(); }
    std::unique_ptr<Scene> MakeChurn() { return std::make_unique<Churn>(); }
}
