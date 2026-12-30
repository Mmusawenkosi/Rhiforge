// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RHI/GpuInfo.hpp"
#include "VulkanContext.hpp"

namespace rhi::VK {
    // Queries the physical device and describes it: properties, limits, memory, queues,
    // present modes, MSAA counts, EVERY Vulkan 1.0-1.3 feature flag (supported or not) and
    // the device extensions. "enabled" marks what the engine switched on at device creation.
    GpuInfo BuildGpuInfo(const VulkanContext& context);
}
