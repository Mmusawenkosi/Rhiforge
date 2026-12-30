// SPDX-License-Identifier: Apache-2.0
// The runtime half of compute packs, on the Software backend: no Slang needed.
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>

#include "RHI/slang/PackWriter.hpp"
#include "RHI/software/SoftwareShader.hpp"

using namespace rhi;

namespace {
    ShaderPack ComputePack() {
        ShaderPack pack;
        pack.resources.push_back({0, 0, ShaderPack::Kind::Storage, ShaderStage::Compute, "values"});
        pack.threads[0] = 4;
        pack.threads[1] = pack.threads[2] = 1;
        pack.blobs.push_back({"spirv", "comp", "computeMain", "stub"});
        return pack;
    }
    std::span<const std::byte> Bytes(const std::string& s) { return std::as_bytes(std::span(s.data(), s.size())); }
}

TEST(SlangPack, ComputePackRoundTrips) {
    const std::string image = slangc::WritePack(ComputePack());
    const ShaderPack read = ShaderPack::Parse(Bytes(image));
    EXPECT_TRUE(read.IsCompute());
    EXPECT_EQ(read.threads[0], 4u);
    EXPECT_EQ(read.resources[0].stages, ShaderStage::Compute);
    EXPECT_NE(read.Find("spirv", "comp"), nullptr);
}

TEST(SlangPack, ComputePackDispatchesOnSoftware) {
#if defined(_WIN32)
    _putenv_s("TITAN_SW_COMPUTE", "1");
#else
    setenv("TITAN_SW_COMPUTE", "1", 1);
#endif
    Software::RegisterProgram("test_double", Software::ComputeProgram{[](const Software::ResourceAccess& r, const Software::ComputeInput& in) {
        uint64_t size = 0;
        auto* values = reinterpret_cast<uint32_t*>(r.Buffer(0, 0, &size));
        for (uint32_t i = in.groupId[0] * 4; i < in.groupId[0] * 4 + 4 && i < size / 4; ++i) values[i] *= 2;
    }});
    auto device = CreateDevice(GraphicsAPI::Software, {}, nullptr);
    ShaderLoadOptions options;
    options.name = "test_double"; // Software finds its program by this name
    ShaderProgram program = ShaderProgram::Load(*device, Bytes(slangc::WritePack(ComputePack())), options);
    const uint32_t input[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const auto buffer = device->CreateBuffer({.size = sizeof(input), .usage = BufferUsage::Storage | BufferUsage::CopySrc},
                                             std::as_bytes(std::span(input)));
    const auto group = program.CreateBindGroup("values", {{"values", buffer}});
    const auto pipeline = program.CreateComputePipeline();
    auto commands = device->CreateCommandList();
    commands->BeginComputePass();
    commands->SetComputePipeline(pipeline);
    commands->SetBindGroup(0, group);
    commands->Dispatch(2);
    commands->EndComputePass();
    device->Submit(*commands);
    device->WaitIdle();
    const auto result = device->ReadBufferSync(buffer);
    ASSERT_EQ(result.size(), sizeof(input));
    uint32_t out[8];
    std::memcpy(out, result.data(), sizeof(out));
    for (int i = 0; i < 8; ++i) EXPECT_EQ(out[i], input[i] * 2);
    device->Destroy(pipeline);
    device->Destroy(group);
    device->Destroy(buffer);
}
