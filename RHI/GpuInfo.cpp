// SPDX-License-Identifier: Apache-2.0
#include "RHI/GpuInfo.hpp"

#include <sstream>

namespace rhi {
    size_t GpuInfo::TotalFeatures() const {
        size_t n = 0;
        for (const auto& g : featureGroups) n += g.features.size();
        return n;
    }

    size_t GpuInfo::SupportedFeatures() const {
        size_t n = 0;
        for (const auto& g : featureGroups) for (const auto& f : g.features) n += f.supported ? 1 : 0;
        return n;
    }

    size_t GpuInfo::EnabledFeatures() const {
        size_t n = 0;
        for (const auto& g : featureGroups) for (const auto& f : g.features) n += f.enabled ? 1 : 0;
        return n;
    }

    namespace {
        void WriteFeature(std::ostringstream& os, const GpuFeature& f) {
            os << "    [" << (f.supported ? '+' : '-') << "]" << (f.enabled ? '*' : ' ') << ' ' << f.name << '\n';
        }

        size_t CountSupported(const std::vector<GpuFeature>& v) {
            size_t n = 0;
            for (const auto& f : v) n += f.supported ? 1 : 0;
            return n;
        }
    }

    std::string FormatGpuInfo(const GpuInfo& info, bool full) {
        if (info.IsEmpty()) return "GPU info is not available for this renderer";

        std::ostringstream os;
        os << "===== GPU (" << ToString(info.api) << ") =====\n";
        os << "  Device : " << info.deviceName << '\n';
        os << "  Vendor : " << info.vendor << '\n';
        os << "  Type   : " << info.deviceType << '\n';
        os << "  API    : " << info.apiVersion << '\n';
        os << "  Driver : " << info.driver << '\n';
        os << "  Features   : " << info.SupportedFeatures() << '/' << info.TotalFeatures() << " supported, "
           << info.EnabledFeatures() << " enabled by the engine\n";
        if (!info.notableExtensions.empty() || !info.otherExtensions.empty()) {
            os << "  Extensions : " << (CountSupported(info.notableExtensions) + info.otherExtensions.size()) << " supported\n";
        }
        if (!full) {
            os << "  (press F1 or run with --gpu-info for the full supported / unsupported list)";
            return os.str();
        }

        os << "\n  Legend: [+] supported   [-] NOT supported   * enabled/used by the engine\n";

        for (const auto& group : info.propertyGroups) {
            os << "\n  -- " << group.title << " --\n";
            for (const auto& [key, value] : group.items) os << "    " << key << " : " << value << '\n';
        }

        for (const auto& group : info.featureGroups) {
            size_t supported = 0;
            for (const auto& f : group.features) supported += f.supported ? 1 : 0;
            os << "\n  -- " << group.title << " (" << supported << '/' << group.features.size() << " supported) --\n";
            for (const auto& f : group.features) WriteFeature(os, f);
        }

        if (!info.notableExtensions.empty()) {
            os << "\n  -- Notable extensions (" << CountSupported(info.notableExtensions) << '/' << info.notableExtensions.size() << " supported) --\n";
            for (const auto& f : info.notableExtensions) WriteFeature(os, f);
        }

        if (!info.otherExtensions.empty()) {
            os << "\n  -- Other supported extensions (" << info.otherExtensions.size() << ") --\n";
            for (const auto& e : info.otherExtensions) os << "    " << e << '\n';
        }

        std::string out = os.str();
        while (!out.empty() && out.back() == '\n') out.pop_back();
        return out;
    }
}
