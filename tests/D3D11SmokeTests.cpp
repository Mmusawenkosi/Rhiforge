// Real D3D11 device without a window (the WARP software adapter on hosted runners). Exercises the
// whole replay path against the debug layer: uploads and their ordering, render passes, HLSL
// compile + register flattening, dynamic-offset constant buffers (BOTH the direct 11.1 path and the
// copy fallback), compute, mip generation, timestamps and device loss.

#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#define NOMINMAX
#include <gtest/gtest.h>

#include "RHI/d3d11/D3D11Device.hpp"

namespace {
    using namespace rhi;

    const char* kFullscreenVs =
        "float4 vsMain(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * 2 - 1, 0, 1); }\n";
    // The D3D12 shaders' shape: a space-qualified register the backend must flatten for SM5.0.
    const char* kColorPs =
        "cbuffer u_color : register(b0, space0) { float4 color; };\n"
        "float4 psMain() : SV_Target { return color; }\n";
    const char* kComputeCs =
        "RWStructuredBuffer<uint> outBuf : register(u0, space0);\n"
        "[numthreads(4, 1, 1)] void csMain(uint3 id : SV_DispatchThreadID) { outBuf[id.x] = id.x * 3 + 1; }\n";

    // true = the 11.1 direct constant-buffer offset path, false = the scratch-copy fallback.
    class D3D11Smoke : public ::testing::TestWithParam<bool> {
        protected:
        std::unique_ptr<Dx11::D3D11Device> device;

        void SetUp() override {
            _putenv_s("TITAN_D3D11_DEBUG", "1");       // the debug layer when the Graphics Tools feature is installed
            _putenv_s("TITAN_D3D11_ALLOW_WARP", "1");  // hosted runners have no GPU
            _putenv_s("TITAN_D3D11_CB_COPY", GetParam() ? "0" : "1");
            device = std::make_unique<Dx11::D3D11Device>(DeviceConfig{}, nullptr);
        }

        void TearDown() override {
            if (device && device->HasDebugLayer()) EXPECT_EQ(device->DebugErrorCount(), 0u) << "the D3D11 debug layer reported errors";
        }

        BufferHandle MakeBuffer(uint64_t size, MemoryType memory, BufferUsage usage = BufferUsage::CopySrc | BufferUsage::CopyDst) {
            BufferDesc bd;
            bd.size = size;
            bd.usage = usage;
            bd.memory = memory;
            bd.name = "smoke.buffer";
            return device->CreateBuffer(bd, {});
        }

        TextureHandle MakeTarget(uint32_t size, TextureUsage extra = TextureUsage::None, uint32_t mips = 1) {
            TextureDesc td;
            td.width = td.height = size;
            td.mipLevels = mips;
            td.format = Format::RGBA8Unorm;
            td.usage = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst | extra;
            td.name = "smoke.texture";
            return device->CreateTexture(td, {});
        }

        ShaderHandle MakeShader(ShaderStage stage, const char* source, const char* entry) {
            ShaderDesc sd;
            sd.stage = stage;
            sd.language = ShaderLanguage::HLSL;
            sd.code = std::as_bytes(std::span(source, std::strlen(source)));
            sd.entryPoint = entry;
            sd.name = entry;
            return device->CreateShader(sd);
        }

        std::vector<std::byte> ReadTexture(TextureHandle texture, uint32_t size, uint32_t mip = 0) {
            const BufferHandle readback = MakeBuffer(size * size * 4, MemoryType::Readback);
            auto list = device->CreateCommandList();
            TextureCopy copy;
            copy.mipLevel = mip;
            copy.width = copy.height = size;
            list->CopyTextureToBuffer(texture, readback, copy);
            device->Submit(*list);
            auto bytes = device->ReadBufferSync(readback);
            device->Destroy(readback);
            return bytes;
        }

        static std::array<uint8_t, 4> Pixel(const std::vector<std::byte>& bytes, uint32_t index) {
            std::array<uint8_t, 4> p{};
            std::memcpy(p.data(), bytes.data() + index * 4, 4);
            return p;
        }
    };

    TEST_P(D3D11Smoke, ReportsAD3D11DeviceWithSaneCaps) {
        EXPECT_EQ(device->GetAPI(), rhi::GraphicsAPI::D3D11);
        const DeviceCaps& caps = device->GetCaps();
        EXPECT_TRUE(caps.clipDepthZeroToOne);
        EXPECT_FALSE(caps.clipYDown);
        EXPECT_EQ(caps.minUniformOffsetAlignment, 256u);
        EXPECT_FALSE(device->GetGpuInfo().deviceName.empty());
    }

    TEST_P(D3D11Smoke, BufferWriteAfterRecordingIsSeenByThatList) {
        const BufferHandle src = MakeBuffer(256, MemoryType::GpuOnly);
        const BufferHandle readback = MakeBuffer(256, MemoryType::Readback);
        ASSERT_TRUE(src);
        ASSERT_TRUE(readback);
        auto list = device->CreateCommandList();
        list->CopyBuffer(src, readback, 256, 0, 0); // recorded BEFORE the write below
        std::vector<std::byte> data(256, std::byte{0x5A});
        device->WriteBuffer(src, 0, data);          // ... but the RHI promises the list sees it
        device->Submit(*list);
        const auto back = device->ReadBufferSync(readback);
        ASSERT_EQ(back.size(), 256u);
        EXPECT_EQ(back[0], std::byte{0x5A});
        EXPECT_EQ(back[255], std::byte{0x5A});
    }

    TEST_P(D3D11Smoke, TextureUploadRoundTripsThroughACopy) {
        const TextureHandle texture = MakeTarget(4);
        ASSERT_TRUE(texture);
        std::vector<std::byte> pixels(4 * 4 * 4);
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<std::byte>(i * 7 + 3);
        device->WriteTexture(texture, pixels);
        const auto back = ReadTexture(texture, 4);
        ASSERT_EQ(back.size(), pixels.size());
        EXPECT_EQ(std::memcmp(back.data(), pixels.data(), pixels.size()), 0);
    }

    TEST_P(D3D11Smoke, ClearPassWritesTheTarget) {
        const TextureHandle target = MakeTarget(4);
        ASSERT_TRUE(target);
        auto list = device->CreateCommandList();
        RenderPassDesc pass;
        pass.colorCount = 1;
        pass.colors[0].target = target;
        pass.colors[0].load = LoadOp::Clear;
        pass.colors[0].clear = {1.0f, 0.0f, 0.0f, 1.0f};
        list->BeginRenderPass(pass);
        list->EndRenderPass();
        device->Submit(*list);
        const auto back = ReadTexture(target, 4);
        ASSERT_EQ(back.size(), 64u);
        EXPECT_EQ(Pixel(back, 5), (std::array<uint8_t, 4>{255, 0, 0, 255}));
    }

    // HLSL with `register(b0, space0)`, a dynamic-offset uniform buffer and two draws: proves the register
    // flattening, the bind-group -> slot mapping and the dynamic offset on the selected constant-buffer path.
    TEST_P(D3D11Smoke, DynamicOffsetUniformsSelectTheColorPerDraw) {
        BindLayoutDesc bl;
        BindingDesc binding;
        binding.binding = 0;
        binding.type = BindingType::UniformBuffer;
        binding.visibility = ShaderStage::Fragment;
        binding.dynamicOffset = true;
        bl.bindings = {binding};
        const BindLayoutHandle layout = device->CreateBindLayout(bl);
        PipelineLayoutDesc pl;
        pl.sets = {layout};
        const PipelineLayoutHandle pipelineLayout = device->CreatePipelineLayout(pl);

        RenderPipelineDesc pd;
        pd.vertex = MakeShader(ShaderStage::Vertex, kFullscreenVs, "vsMain");
        pd.fragment = MakeShader(ShaderStage::Fragment, kColorPs, "psMain");
        pd.layout = pipelineLayout;
        pd.primitive.cull = CullMode::None;
        ColorTargetState color;
        color.format = Format::RGBA8Unorm;
        pd.colorTargets = {color};
        const PipelineHandle pipeline = device->CreateRenderPipeline(pd);
        ASSERT_TRUE(pipeline) << "the HLSL did not compile / flatten";

        // two colors, 256 bytes apart (the dynamic-offset alignment)
        std::vector<std::byte> ring(512, std::byte{0});
        const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
        std::memcpy(ring.data(), red, sizeof(red));
        std::memcpy(ring.data() + 256, green, sizeof(green));
        BufferDesc bd;
        bd.size = 512;
        bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
        bd.memory = MemoryType::Upload;
        bd.name = "smoke.ring";
        const BufferHandle uniforms = device->CreateBuffer(bd, {});
        ASSERT_TRUE(uniforms);
        device->WriteBuffer(uniforms, 0, std::span<const std::byte>(ring.data(), 16));
        device->WriteBuffer(uniforms, 256, std::span<const std::byte>(ring.data() + 256, 16)); // a partial write at an offset

        BindGroupDesc gd;
        gd.layout = layout;
        gd.entries = {BindGroupEntry{.binding = 0, .buffer = uniforms, .offset = 0, .size = 16}};
        const BindGroupHandle group = device->CreateBindGroup(gd);

        const TextureHandle left = MakeTarget(4), right = MakeTarget(4);
        ASSERT_TRUE(left);
        ASSERT_TRUE(right);
        auto list = device->CreateCommandList();
        const TextureHandle targets[2] = {left, right};
        const uint32_t offsets[2] = {0, 256};
        for (int i = 0; i < 2; ++i) {
            RenderPassDesc pass;
            pass.colorCount = 1;
            pass.colors[0].target = targets[i];
            pass.colors[0].load = LoadOp::Clear;
            list->BeginRenderPass(pass);
            list->SetPipeline(pipeline);
            list->SetBindGroup(0, group, std::span<const uint32_t>(&offsets[i], 1));
            list->Draw(3);
            list->EndRenderPass();
        }
        device->Submit(*list);
        EXPECT_EQ(Pixel(ReadTexture(left, 4), 5), (std::array<uint8_t, 4>{255, 0, 0, 255}));
        EXPECT_EQ(Pixel(ReadTexture(right, 4), 5), (std::array<uint8_t, 4>{0, 255, 0, 255}));
    }

    TEST_P(D3D11Smoke, ComputeWritesAStorageBuffer) {
        if (!device->GetCaps().compute) GTEST_SKIP() << "no compute on this feature level";
        BindLayoutDesc bl;
        BindingDesc binding;
        binding.binding = 0;
        binding.type = BindingType::StorageBuffer;
        binding.visibility = ShaderStage::Compute;
        bl.bindings = {binding};
        const BindLayoutHandle layout = device->CreateBindLayout(bl);
        PipelineLayoutDesc pl;
        pl.sets = {layout};
        ComputePipelineDesc cd;
        cd.shader = MakeShader(ShaderStage::Compute, kComputeCs, "csMain");
        cd.layout = device->CreatePipelineLayout(pl);
        const ComputePipelineHandle pipeline = device->CreateComputePipeline(cd);
        ASSERT_TRUE(pipeline);

        const BufferHandle storage = MakeBuffer(16, MemoryType::GpuOnly, BufferUsage::Storage | BufferUsage::CopySrc);
        const BufferHandle readback = MakeBuffer(16, MemoryType::Readback);
        ASSERT_TRUE(storage);
        BindGroupDesc gd;
        gd.layout = layout;
        gd.entries = {BindGroupEntry{.binding = 0, .buffer = storage}};
        const BindGroupHandle group = device->CreateBindGroup(gd);

        auto list = device->CreateCommandList();
        list->BeginComputePass("smoke.compute");
        list->SetComputePipeline(pipeline);
        list->SetBindGroup(0, group);
        list->Dispatch(1);
        list->EndComputePass();
        list->CopyBuffer(storage, readback, 16);
        device->Submit(*list);
        const auto back = device->ReadBufferSync(readback);
        ASSERT_EQ(back.size(), 16u);
        uint32_t values[4];
        std::memcpy(values, back.data(), 16);
        EXPECT_EQ(values[0], 1u);
        EXPECT_EQ(values[1], 4u);
        EXPECT_EQ(values[2], 7u);
        EXPECT_EQ(values[3], 10u);
    }

    TEST_P(D3D11Smoke, GenerateMipmapsFillsTheChain) {
        const TextureHandle texture = MakeTarget(8, TextureUsage::None, 4);
        ASSERT_TRUE(texture);
        std::vector<std::byte> solid(8 * 8 * 4, std::byte{0x80});
        device->WriteTexture(texture, solid);
        auto list = device->CreateCommandList();
        list->GenerateMipmaps(texture);
        device->Submit(*list);
        const auto mip2 = ReadTexture(texture, 2, 2); // 8 -> 4 -> 2
        ASSERT_EQ(mip2.size(), 16u);
        for (size_t i = 0; i < mip2.size(); ++i) EXPECT_EQ(mip2[i], std::byte{0x80}) << "texel byte " << i;
    }

    TEST_P(D3D11Smoke, TimestampsAreMonotonic) {
        if (!device->GetCaps().timestampQueries) GTEST_SKIP() << "no timestamp queries";
        QueryPoolDesc qd;
        qd.capacity = 2;
        const QueryPoolHandle pool = device->CreateQueryPool(qd);
        ASSERT_TRUE(pool);
        device->BeginFrame();
        auto list = device->CreateCommandList();
        list->WriteTimestamp(pool, 0);
        list->WriteTimestamp(pool, 1);
        device->Submit(*list);
        device->EndFrame();
        device->WaitIdle();
        const auto times = device->ResolveQueryPool(pool);
        ASSERT_EQ(times.size(), 2u);
        EXPECT_LE(times[0], times[1]);
    }

    TEST_P(D3D11Smoke, DeviceLossIsReportedAndSubmitsAreDropped) {
        EXPECT_FALSE(device->IsDeviceLost());
        device->InjectDeviceLossForTesting();
        EXPECT_TRUE(device->IsDeviceLost());
        auto list = device->CreateCommandList();
        device->Submit(*list); // must not crash
    }

    INSTANTIATE_TEST_SUITE_P(ConstantBufferPaths, D3D11Smoke, ::testing::Values(true, false),
                             [](const ::testing::TestParamInfo<bool>& info) { return info.param ? "direct11_1" : "copyFallback"; });
}
