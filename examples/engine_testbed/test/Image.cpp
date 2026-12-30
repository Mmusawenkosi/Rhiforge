#include "test/Image.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>

namespace testbed {
    namespace {
        using File = std::unique_ptr<std::FILE, int (*)(std::FILE*)>;
        File Open(const std::string& path, const char* mode) { return {std::fopen(path.c_str(), mode), &std::fclose}; }
    }

    Image ReadImage(rhi::IDevice& device, rhi::TextureHandle texture, rhi::Extent2D size) {
        const uint64_t bytes = uint64_t{size.width} * size.height * 4;
        const auto buffer = device.CreateBuffer({.size = bytes, .usage = rhi::BufferUsage::CopyDst,
                                                 .memory = rhi::MemoryType::Readback, .name = "testbed.readback"}, {});
        auto commands = device.CreateCommandList();
        rhi::TextureCopy region;
        region.width = size.width;
        region.height = size.height;
        commands->CopyTextureToBuffer(texture, buffer, region);
        device.Submit(*commands);
        device.WaitIdle();
        const auto data = device.ReadBufferSync(buffer);
        device.Destroy(buffer);
        if (data.size() != bytes) throw std::runtime_error("image readback failed");

        Image image{size.width, size.height, {}};
        image.rgb.reserve(bytes / 4 * 3);
        for (size_t i = 0; i < data.size(); i += 4) // BGRA -> RGB
            for (int c = 2; c >= 0; --c) image.rgb.push_back(std::to_integer<uint8_t>(data[i + c]));
        return image;
    }

    void WritePpm(const std::string& path, const Image& image) {
        const File f = Open(path, "wb");
        if (!f) throw std::runtime_error("cannot write " + path);
        std::fprintf(f.get(), "P6\n%u %u\n255\n", image.width, image.height);
        if (std::fwrite(image.rgb.data(), 1, image.rgb.size(), f.get()) != image.rgb.size())
            throw std::runtime_error("short write to " + path);
    }

    bool ReadPpm(const std::string& path, Image& out) {
        const File f = Open(path, "rb");
        unsigned w = 0, h = 0, max = 0;
        if (!f || std::fscanf(f.get(), "P6 %u %u %u", &w, &h, &max) != 3) return false;
        if (!w || !h || w > 8192 || h > 8192 || max != 255 || std::fgetc(f.get()) == EOF) return false;
        out = {w, h, std::vector<uint8_t>(size_t{w} * h * 3)};
        return std::fread(out.rgb.data(), 1, out.rgb.size(), f.get()) == out.rgb.size();
    }

    Difference Compare(const Image& expected, const Image& actual, int tolerance, Image* diff) {
        Difference result;
        if (expected.width != actual.width || expected.height != actual.height) {
            result.sizeMatches = false;
            return result;
        }
        if (diff) *diff = actual;
        for (size_t i = 0; i < actual.rgb.size(); i += 3) {
            int worst = 0;
            for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int{expected.rgb[i + c]} - int{actual.rgb[i + c]}));
            result.worst = std::max(result.worst, worst);
            if (worst > tolerance) ++result.pixels;
            if (diff)
                for (size_t c = 0; c < 3; ++c)
                    diff->rgb[i + c] = worst > tolerance ? (c == 0 ? 255 : 0) : static_cast<uint8_t>(actual.rgb[i + c] / 4);
        }
        return result;
    }
}
