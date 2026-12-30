// SPDX-License-Identifier: Apache-2.0
// Environment-variable lookups for the runtime knobs (TITAN_*). The MSVC CRT deprecates
// std::getenv (_CRT_INSECURE_DEPRECATE -> -Wdeprecated-declarations under the clang-on-MSVC
// toolchain), so the Windows path goes through getenv_s; everything else keeps std::getenv.
// Internal support header for the backend sources and the tests - no platform headers.
#pragma once

#include <cstdlib>
#include <optional>
#include <string>

namespace rhi::detail {

    // The raw value of an environment variable. std::nullopt ONLY when the variable is unset;
    // set-but-empty yields an empty string (some knobs treat merely setting it as "on").
    inline std::optional<std::string> EnvValue(const char* name) {
#if defined(_MSC_VER)
        size_t required = 0;
        if (::getenv_s(&required, nullptr, 0, name) != 0 || required == 0) return std::nullopt;
        std::string value(required, '\0');
        size_t fetched = required;
        if (::getenv_s(&fetched, value.data(), value.size(), name) != 0 || fetched == 0) return std::nullopt;
        value.resize(fetched - 1);   // fetched counts the terminating '\0'
        return value;
#else
        if (const char* value = std::getenv(name)) return std::string(value);
        return std::nullopt;
#endif
    }

    // The common knob pattern: set, non-empty and not '0' means on (e.g. TITAN_D3D12_DEBUG=1).
    inline bool EnvOn(const char* name) {
        const auto value = EnvValue(name);
        return value && !value->empty() && (*value)[0] != '0';
    }

} // namespace rhi::detail
