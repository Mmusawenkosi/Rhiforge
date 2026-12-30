#pragma once
#include <string_view>
#include <vector>
#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"

namespace testbed {
    // Draws a line of text in the top-left corner from a 3x5 pixel font (digits, "FPSM", '.', ' ').
    class Overlay {
    public:
        void Setup(rhi::IDevice& device, rhi::GraphicsAPI api, rhi::Format target);
        void Draw(rhi::IDevice& device, rhi::ICommandList& commands, rhi::TextureHandle target,
                  rhi::Extent2D size, std::string_view text);
        void Teardown(rhi::IDevice& device);
    private:
        static constexpr size_t kMaxFloats = 32 * 15 * 6 * 6; // chars * cells * vertices * floats
        rhi::PipelineHandle m_pipeline;
        rhi::BufferHandle m_vertices[3]; // one per frame in flight
        unsigned m_next = 0;
        std::vector<float> m_data;
    };
}
