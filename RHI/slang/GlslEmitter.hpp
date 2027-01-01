// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "RHI/ShaderPack.hpp"

namespace rhi::slangc {
    // Adds GLSL blobs for `spirv` (compiled with TARGET_GL) with SPIRV-Cross, in the form the OpenGL
    // backend binds: 330 / 300 es, or 430 / 310 es when there is compute or a storage buffer.
    // Fills storageFormat of every StorageTexture resource from the SPIR-V image types.
    void ReadStorageFormats(const std::string& spirv, ShaderPack& pack);

    void EmitGlsl(const std::string& spirv, const std::vector<std::pair<const char*, std::string>>& stages, ShaderPack& pack);
}
