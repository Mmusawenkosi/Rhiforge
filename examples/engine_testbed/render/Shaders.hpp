#pragma once
#include "RHI/Device.hpp"

namespace testbed {
    // Position (float3, location 0) + colour (float3, location 1), no bindings.
    struct DepthOptions {
        rhi::Format format = rhi::Format::Undefined; // Undefined: no depth attachment
        rhi::CompareOp compare = rhi::CompareOp::Always;
        bool write = false;
        uint32_t samples = 1;
    };
    rhi::PipelineHandle CreateColorPipeline(rhi::IDevice& device, rhi::GraphicsAPI api, rhi::Format target,
                                            const DepthOptions& depth = {});
}
