// SPDX-License-Identifier: Apache-2.0
// RhiForge - the error policy.
//
// Creating things that depend on the machine (a device, a swapchain, a surface, a context) can fail for reasons the
// application has to react to - fall back to another API, ask the user to update a driver, show a message. Those
// failures are reported by throwing rhi::Error, which carries a machine-readable code next to the human message.
//
// Hot-path calls (recording commands, creating a buffer / texture / pipeline, submitting) do NOT throw for ordinary
// bad input: they return an invalid handle and the validation layer reports why. Exceptions mean "this device or
// window cannot be set up", never "this draw call was wrong".
//
// rhi::Error derives from std::runtime_error, so `catch (const std::runtime_error&)` keeps working.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace rhi {
    enum class ErrorCode : uint8_t {
        Unknown = 0,
        BackendNotBuilt,     // the requested graphics API was not compiled into this build
        NoCompatibleDevice,  // no adapter / driver / runtime meets the requirements (missing runtime, too old, a required feature absent)
        WindowRequired,      // the backend needs a window or surface and none (or one without a native handle) was given
        DeviceCreationFailed,// the API reported a failure creating the device, context, queue, allocator, ...
        SwapchainFailed,     // creating or recreating the swapchain / surface failed
        OutOfMemory,         // a required allocation could not be satisfied
        ShaderCompileFailed, // a shader the backend had to compile failed (the message carries the compiler log)
        ValidationFailed,    // DeviceConfig::throwOnValidationError turned a validation message into an exception
    };

    [[nodiscard]] inline const char* ErrorCodeName(ErrorCode code) {
        switch (code) {
            case ErrorCode::Unknown:              return "Unknown";
            case ErrorCode::BackendNotBuilt:      return "BackendNotBuilt";
            case ErrorCode::NoCompatibleDevice:   return "NoCompatibleDevice";
            case ErrorCode::WindowRequired:       return "WindowRequired";
            case ErrorCode::DeviceCreationFailed: return "DeviceCreationFailed";
            case ErrorCode::SwapchainFailed:      return "SwapchainFailed";
            case ErrorCode::OutOfMemory:          return "OutOfMemory";
            case ErrorCode::ShaderCompileFailed:  return "ShaderCompileFailed";
            case ErrorCode::ValidationFailed:     return "ValidationFailed";
        }
        return "Unknown";
    }

    class Error : public std::runtime_error {
        public:
        Error(ErrorCode code, const std::string& message) : std::runtime_error(message), m_code(code) {}
        Error(ErrorCode code, const char* message) : std::runtime_error(message), m_code(code) {}
        [[nodiscard]] ErrorCode Code() const noexcept { return m_code; }

        private:
        ErrorCode m_code;
    };
}
