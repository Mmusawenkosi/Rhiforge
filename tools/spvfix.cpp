// titan_spvfix: offline SPIR-V interface repair. The CMake "Shaders" target runs it over every
// blob slangc produces, using the SAME repair (RHI/vulkan/VkSpirvSanitize.cpp) the engine applies
// at load - so the blobs on disk are already valid and spirv-val / strict drivers accept them.
//
//   titan_spvfix <in.spv> <out.spv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include "RHI/vulkan/VkSpirvSanitize.hpp"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: titan_spvfix <in.spv> <out.spv>\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "titan_spvfix: cannot read '%s'\n", argv[1]);
        return 1;
    }
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 20 || bytes.size() % 4 != 0) {
        std::fprintf(stderr, "titan_spvfix: '%s' is not a SPIR-V binary\n", argv[1]);
        return 1;
    }
    std::vector<uint32_t> words(bytes.size() / 4);
    for (size_t i = 0; i < words.size(); ++i) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(bytes.data()) + i * 4;
        words[i] = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    const bool changed = rhi::Vk::CompleteSpirvEntryInterfaces(words);
    std::ofstream out(argv[2], std::ios::binary | std::ios::trunc);
    for (uint32_t w : words) {
        const char b[4] = {char(w & 0xFF), char((w >> 8) & 0xFF), char((w >> 16) & 0xFF), char((w >> 24) & 0xFF)};
        out.write(b, 4);
    }
    if (!out) {
        std::fprintf(stderr, "titan_spvfix: cannot write '%s'\n", argv[2]);
        return 1;
    }
    std::printf("titan_spvfix: %s%s\n", argv[2], changed ? " (interface repaired)" : "");
    return 0;
}
