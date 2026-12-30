// SPDX-License-Identifier: Apache-2.0
// RhiForge - version. Semantic versioning: the major number changes when the public API breaks.
#pragma once

#define RHI_VERSION_MAJOR 0
#define RHI_VERSION_MINOR 1
#define RHI_VERSION_PATCH 0
#define RHI_VERSION_STRING "0.1.0"

// One comparable number: `#if RHI_VERSION >= RHI_MAKE_VERSION(0, 2, 0)`.
#define RHI_MAKE_VERSION(major, minor, patch) ((major) * 10000 + (minor) * 100 + (patch))
#define RHI_VERSION RHI_MAKE_VERSION(RHI_VERSION_MAJOR, RHI_VERSION_MINOR, RHI_VERSION_PATCH)

namespace rhi {
    inline constexpr int kVersionMajor = RHI_VERSION_MAJOR;
    inline constexpr int kVersionMinor = RHI_VERSION_MINOR;
    inline constexpr int kVersionPatch = RHI_VERSION_PATCH;
    inline constexpr const char* kVersionString = RHI_VERSION_STRING;
}
