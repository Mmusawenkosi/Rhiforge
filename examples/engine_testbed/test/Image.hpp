#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "RHI/Device.hpp"

namespace testbed {
    struct Image {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> rgb;
    };
    struct Difference {
        bool sizeMatches = true;
        uint64_t pixels = 0;   // pixels with any channel beyond the tolerance
        int worst = 0;         // largest channel difference seen
        bool Passed() const { return sizeMatches && pixels == 0; }
    };
    // Reads a BGRA8 texture back. Throws if the backend returns no data.
    Image ReadImage(rhi::IDevice& device, rhi::TextureHandle texture, rhi::Extent2D size);
    void WritePpm(const std::string& path, const Image& image);
    // False if the file is missing or is not a binary PPM of at most 8192x8192.
    bool ReadPpm(const std::string& path, Image& out);
    // `diff` (optional): differing pixels in red over a dimmed copy of `actual`.
    Difference Compare(const Image& expected, const Image& actual, int tolerance, Image* diff = nullptr);
}
