#include "render/Overlay.hpp"
#include <span>
#include "render/Shaders.hpp"

namespace testbed {
    namespace {
        // Five rows of three bits, top row first.
        const char* Glyph(char c) {
            switch (c) {
                case '0': return "111101101101111"; case '1': return "010110010010111";
                case '2': return "111001111100111"; case '3': return "111001111001111";
                case '4': return "101101111001001"; case '5': return "111100111001111";
                case '6': return "111100111101111"; case '7': return "111001001001001";
                case '8': return "111101111101111"; case '9': return "111101111001111";
                case 'F': return "111100110100100"; case 'P': return "111101111100100";
                case 'S': return "111100111001111"; case 'M': return "101111111101101";
                case '.': return "000000000000010"; default:  return "000000000000000";
            }
        }
    }
    void Overlay::Setup(rhi::IDevice& device, rhi::GraphicsAPI api, rhi::Format target) {
        m_pipeline = CreateColorPipeline(device, api, target);
        for (auto& buffer : m_vertices) buffer = device.CreateBuffer({.size = kMaxFloats * sizeof(float), .usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst,
                                          .memory = rhi::MemoryType::Upload, .name = "testbed.overlay"}, {});
    }
    void Overlay::Draw(rhi::IDevice& device, rhi::ICommandList& commands, rhi::TextureHandle target,
                       rhi::Extent2D size, std::string_view text) {
        m_data.clear();
        const float ySign = device.GetCaps().clipYDown ? -1.0f : 1.0f; // Vulkan: clip Y points down
        constexpr float kCell = 4, kMargin = 8;
        float left = kMargin;
        for (char c : text.substr(0, 32)) {
            const char* bits = Glyph(c);
            for (int i = 0; i < 15; ++i) {
                if (bits[i] != '1') continue;
                const float x = left + (i % 3) * kCell, y = kMargin + (i / 3) * kCell;
                const float x0 = x / size.width * 2 - 1, x1 = (x + kCell) / size.width * 2 - 1;
                const float y0 = ySign * (1 - y / size.height * 2), y1 = ySign * (1 - (y + kCell) / size.height * 2);
                for (auto [px, py] : {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}})
                    m_data.insert(m_data.end(), {px, py, 0.0f, 1.0f, 1.0f, 0.2f});
            }
            left += 4 * kCell;
        }
        if (m_data.empty()) return;
        const rhi::BufferHandle vertices = m_vertices[m_next++ % 3];
        device.WriteBuffer(vertices, 0, std::as_bytes(std::span(m_data)));
        rhi::RenderPassDesc pass;
        pass.colorCount = 1;
        pass.colors[0].target = target;
        pass.colors[0].load = rhi::LoadOp::Load;
        commands.BeginRenderPass(pass);
        commands.SetPipeline(m_pipeline);
        commands.SetVertexBuffer(0, vertices);
        commands.Draw(static_cast<uint32_t>(m_data.size() / 6));
        commands.EndRenderPass();
    }
    void Overlay::Teardown(rhi::IDevice& device) {
        for (auto buffer : m_vertices) device.Destroy(buffer);
        device.Destroy(m_pipeline);
    }
}
