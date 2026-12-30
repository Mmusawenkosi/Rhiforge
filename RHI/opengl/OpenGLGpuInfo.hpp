// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RHI/GpuInfo.hpp"

#if !defined(RHI_GL_FAKE)
    #include "RHI/opengl/GLLoader.hpp" // pulls in glad / GLES headers for the .cpp
#endif

namespace rhi::GL {
    // Describes the driver behind the CURRENT OpenGL context: identity, limits, which core
    // versions (3.3 ... 4.6) and notable extensions are supported or not. OpenGL has no
    // per-feature bool list like Vulkan, so versions + extensions are the capability matrix.
    GpuInfo BuildGpuInfo();
}
