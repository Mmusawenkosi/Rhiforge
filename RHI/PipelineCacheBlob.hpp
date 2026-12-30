// SPDX-License-Identifier: Apache-2.0
#pragma once

// Persistent pipeline-cache file format (Vulkan-free so it is unit-testable without a GPU).
//
//   offset  size  field
//   0       4     magic    'T','F','P','C'
//   4       4     version  (kPipelineCacheFileVersion)
//   8       8     payload size in bytes
//   16      8     FNV-1a 64 checksum of the payload
//   24      ...   payload: the driver's own vkGetPipelineCacheData blob
//
// The wrapper exists because a driver is allowed to crash on a corrupt blob: we verify size and
// checksum ourselves, then check the blob's standard header (vendor id, device id, cache UUID)
// against the device we are about to hand it to. Anything that does not match is ignored and the
// cache starts empty - a bad file can cost a slow first launch, never a crash.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "RHI/Export.hpp"

namespace rhi {
    inline constexpr uint32_t kPipelineCacheFileVersion = 1;
    inline constexpr uint64_t kPipelineCacheMaxBytes = 256ull * 1024 * 1024; // sanity cap on what we load

    struct PipelineCacheIdentity {
        uint32_t vendorId = 0;
        uint32_t deviceId = 0;
        std::array<uint8_t, 16> uuid{}; // VkPhysicalDeviceProperties::pipelineCacheUUID
    };

    enum class PipelineCacheLoad {
        Ok,
        Missing,          // no file (first launch)
        TooSmall,
        BadMagic,
        BadVersion,
        SizeMismatch,     // truncated or oversized
        BadChecksum,      // bit rot / partial write
        IdentityMismatch, // different GPU, driver version or vendor
    };
    RHI_API const char* ToString(PipelineCacheLoad result);

    // Wraps a driver blob into the file format above.
    RHI_API std::vector<std::byte> WrapPipelineCache(std::span<const std::byte> driverBlob);

    // Validates `file`. On Ok, `payload` is a view INTO `file` holding the driver blob.
    RHI_API PipelineCacheLoad UnwrapPipelineCache(std::span<const std::byte> file, const PipelineCacheIdentity& expected,
                                          std::span<const std::byte>& payload);

    // false when the file does not exist or cannot be read.
    RHI_API bool ReadWholeFile(const std::string& path, std::vector<std::byte>& out);
    // Writes `path`.tmp and renames it over `path`: a crash mid-write leaves the old file intact.
    RHI_API bool WriteFileAtomic(const std::string& path, std::span<const std::byte> data);
}
