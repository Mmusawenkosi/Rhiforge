// Proves: device start-up, clear, vertex buffer, one draw, resize.
// Needs: any backend. Parameters: none.
// Expected: a red/green/blue triangle on dark blue, its background pulsing slowly.
#include "scenes/ClearTriangle.hpp"
#include <cmath>
#include <span>
#include "render/Shaders.hpp"

namespace testbed {
    namespace {
        class ClearTriangle final : public Scene {
        public:
            const char* Name() const override { return "clear_triangle"; }
            bool Supported(const rhi::DeviceCaps&, std::string&) const override { return true; }
            void Setup(Context& c) override {
                float v[] = { 0.0f,  0.7f, 0, 1, 0, 0,
                                   -0.7f, -0.6f, 0, 0, 1, 0,
                                    0.7f, -0.6f, 0, 0, 0, 1};
                // No projection matrix here, so flip the data where clip-space Y points down (Vulkan).
                if (c.device.GetCaps().clipYDown)
                    for (int i = 1; i < 18; i += 6) v[i] = -v[i];
                m_vertices = c.device.CreateBuffer({.size = sizeof(v), .usage = rhi::BufferUsage::Vertex, .name = "testbed.triangle"},
                                                   std::as_bytes(std::span(v)));
                m_pipeline = CreateColorPipeline(c.device, c.api, c.format);
            }
            void Update(double dt) override { m_time += dt; }
            void Render(Context&, rhi::ICommandList& cmd, rhi::TextureHandle target) override {
                rhi::RenderPassDesc pass;
                pass.colorCount = 1;
                pass.colors[0].target = target;
                pass.colors[0].clear = {0.02f, 0.03f, 0.10f + 0.05f * static_cast<float>(std::sin(m_time)), 1.0f};
                cmd.BeginRenderPass(pass);
                cmd.SetPipeline(m_pipeline);
                cmd.SetVertexBuffer(0, m_vertices);
                cmd.Draw(3);
                cmd.EndRenderPass();
            }
            void Teardown(Context& c) override {
                c.device.Destroy(m_vertices);
                c.device.Destroy(m_pipeline);
            }
        private:
            rhi::BufferHandle m_vertices;
            rhi::PipelineHandle m_pipeline;
            double m_time = 0;
        };
    }
    std::unique_ptr<Scene> MakeClearTriangle() { return std::make_unique<ClearTriangle>(); }
}
