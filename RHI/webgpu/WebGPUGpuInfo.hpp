// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "WebGPUHandles.hpp"
#include "RHI/GpuInfo.hpp"

namespace rhi::WebGPU {
    GpuInfo BuildGpuInfo(WGPUAdapter adapter, WGPUTextureFormat surfaceFormat, WGPUPresentMode presentMode);
}