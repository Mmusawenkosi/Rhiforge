// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "RHI/Export.hpp"
#include "RHI/GraphicsAPI.hpp"

namespace rhi {
    struct GpuFeature {
        std::string name;
        bool supported = false;
        bool enabled = false; // turned on / used by the engine
    };

    struct GpuFeatureGroup {
        std::string title;
        std::vector<GpuFeature> features;
    };

    struct GpuPropertyGroup {
        std::string title;
        std::vector<std::pair<std::string, std::string>> items; // key -> value
    };

    // Backend-neutral description of the GPU and what it can do. Built by each renderer
    // (rhi::VK::BuildGpuInfo, rhi::GL::BuildGpuInfo, ...), formatted by FormatGpuInfo().
    struct GpuInfo {
        GraphicsAPI api = GraphicsAPI::None;
        std::string deviceName, vendor, apiVersion, driver, deviceType;

        std::vector<GpuPropertyGroup> propertyGroups;   // limits, memory, queues, surface...
        std::vector<GpuFeatureGroup> featureGroups;     // every feature flag, supported or not
        std::vector<GpuFeature> notableExtensions;      // curated list: supported vs unsupported
        std::vector<std::string> otherExtensions;       // everything else the driver exposes

        bool IsEmpty() const { return api == GraphicsAPI::None; }
        RHI_API size_t TotalFeatures() const;
        size_t SupportedFeatures() const;
        size_t EnabledFeatures() const;
    };

    // brief = a few lines for the log at startup; full = every feature with [+]/[-] markers.
    // Legend in full mode:  [+] supported   [-] NOT supported   * enabled/used by the engine.
    RHI_API std::string FormatGpuInfo(const GpuInfo& info, bool full);
}
