// Real D3D12 device without a window (the WARP software adapter on hosted runners). No shaders:
// copies only, which is enough to check upload ordering against the debug layer.
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#define NOMINMAX
#include <d3d12.h>
#include <wrl/client.h>

#include <gtest/gtest.h>

#include "RHI/d3d12/D3D12Device.hpp"

namespace {
    using namespace rhi;

    class D3D12Smoke : public ::testing::Test {
        protected:
        std::unique_ptr<Dx12::D3D12Device> device;

        // The debug layer must be requested before the first device of the process exists.
        static void SetUpTestSuite() { _putenv_s("TITAN_D3D12_DEBUG", "1"); }

        void SetUp() override {
            device = std::make_unique<Dx12::D3D12Device>(DeviceConfig{}, nullptr);
            if (const char* expected = std::getenv("TITAN_EXPECT_DEVICE"); expected && *expected) {
                const std::string name = device->GetGpuInfo().deviceName;
                ASSERT_NE(name.find(expected), std::string::npos) << "TITAN_EXPECT_DEVICE=" << expected << " but got " << name;
            }
            if (!device->HasDebugLayer()) {
                if (std::getenv("TITAN_D3D12_REQUIRE_DEBUG")) FAIL() << "install the Windows Graphics Tools feature";
                GTEST_SKIP() << "no D3D12 debug layer (Windows optional feature 'Graphics Tools'): nothing to validate with";
            }
        }

        TextureHandle MakeTexture() {
            TextureDesc td;
            td.width = 64; // 64 * 4 bytes = 256, the D3D12 row pitch alignment
            td.height = 4;
            td.format = Format::RGBA8Unorm;
            td.usage = TextureUsage::Sampled | TextureUsage::RenderTarget | TextureUsage::CopySrc | TextureUsage::CopyDst;
            td.name = "smoke.texture";
            return device->CreateTexture(td, {});
        }

        BufferHandle MakeBuffer(uint64_t size, MemoryType memory) {
            BufferDesc bd;
            bd.size = size;
            bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
            bd.memory = memory;
            bd.name = "smoke.buffer";
            return device->CreateBuffer(bd, {});
        }
    };

    TEST_F(D3D12Smoke, BufferWriteAfterRecordingIsSeenByThatList) {
        const BufferHandle src = MakeBuffer(256, MemoryType::GpuOnly);
        const BufferHandle readback = MakeBuffer(256, MemoryType::Readback);
        ASSERT_TRUE(src);
        ASSERT_TRUE(readback);

        auto list = device->CreateCommandList();
        list->CopyBuffer(src, readback, 256); // recorded BEFORE the write
        const std::vector<std::byte> payload(256, std::byte{0x5A});
        device->WriteBuffer(src, 0, payload);
        device->Submit(*list);
        device->WaitIdle();

        EXPECT_EQ(device->ReadBufferSync(readback), payload);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, TextureUploadIsReadBack) {
        TextureDesc td;
        td.width = 64; // 64 * 4 bytes = 256, the D3D12 row pitch alignment
        td.height = 4;
        td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst;
        td.name = "smoke.texture";
        const TextureHandle texture = device->CreateTexture(td, {});
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        ASSERT_TRUE(texture);
        ASSERT_TRUE(readback);

        const std::vector<std::byte> payload(1024, std::byte{0xC3});
        device->WriteTexture(texture, payload);
        auto list = device->CreateCommandList();
        TextureCopy copy{};
        list->CopyTextureToBuffer(texture, readback, copy);
        device->Submit(*list);
        device->WaitIdle();

        EXPECT_EQ(device->ReadBufferSync(readback), payload);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, TextureWrittenAfterRecordingACopyKeepsStatesValid) {
        const TextureHandle texture = MakeTexture();
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        device->WriteTexture(texture, std::vector<std::byte>(1024, std::byte{0x11}));
        auto list = device->CreateCommandList();
        list->CopyTextureToBuffer(texture, readback, TextureCopy{}); // recorded BEFORE the write
        const std::vector<std::byte> payload(1024, std::byte{0x77});
        device->WriteTexture(texture, payload);
        device->Submit(*list);
        device->WaitIdle();
        EXPECT_EQ(device->ReadBufferSync(readback), payload);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, ListsSubmittedOutOfRecordingOrderKeepStatesValid) {
        const TextureHandle texture = MakeTexture();
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        auto draw = device->CreateCommandList();
        RenderPassDesc pass{};
        pass.colorCount = 1;
        pass.colors[0].target = texture;
        pass.colors[0].load = LoadOp::Clear;
        draw->BeginRenderPass(pass);
        draw->EndRenderPass();
        auto copy = device->CreateCommandList();
        copy->CopyTextureToBuffer(texture, readback, TextureCopy{});
        device->WriteTexture(texture, std::vector<std::byte>(1024, std::byte{0x22}));
        std::vector<ICommandList*> batch{copy.get(), draw.get()};
        EXPECT_TRUE(device->SubmitBatch(batch));
        device->WaitIdle();
        EXPECT_EQ(device->ReadBufferSync(readback), std::vector<std::byte>(1024, std::byte{0x22}));
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, RecoversAfterRealDeviceRemoval) {
        {
            Microsoft::WRL::ComPtr<ID3D12Device5> native;
            auto* raw = static_cast<ID3D12Device*>(device->GetNativeHandles().device);
            if (FAILED(raw->QueryInterface(IID_PPV_ARGS(&native)))) GTEST_SKIP() << "no ID3D12Device5 on this Windows";
            (void)MakeTexture(); // left alive on purpose: the device destructor must release it
            native->RemoveDevice(); // the driver treats this like a TDR
        }
        device->BeginFrame();
        device->EndFrame();
        EXPECT_TRUE(device->IsDeviceLost());
        device.reset();

        device = std::make_unique<Dx12::D3D12Device>(DeviceConfig{}, nullptr);
        EXPECT_FALSE(device->IsDeviceLost());
        const BufferHandle src = MakeBuffer(256, MemoryType::GpuOnly);
        const BufferHandle readback = MakeBuffer(256, MemoryType::Readback);
        const std::vector<std::byte> payload(256, std::byte{0x3C});
        device->WriteBuffer(src, 0, payload);
        auto list = device->CreateCommandList();
        list->CopyBuffer(src, readback, 256);
        device->Submit(*list);
        device->WaitIdle();
        EXPECT_EQ(device->ReadBufferSync(readback), payload);
    }

    TEST_F(D3D12Smoke, TimestampsAreResolved) {
        QueryPoolDesc qd{};
        qd.capacity = 2;
        const QueryPoolHandle pool = device->CreateQueryPool(qd);
        ASSERT_TRUE(pool);
        auto list = device->CreateCommandList();
        list->WriteTimestamp(pool, 0);
        list->WriteTimestamp(pool, 1);
        device->Submit(*list);
        device->WaitIdle();
        const std::vector<uint64_t> ticks = device->ResolveQueryPool(pool, 0, 2);
        ASSERT_EQ(ticks.size(), 2u);
        EXPECT_GT(ticks[0], 0u);
        EXPECT_GE(ticks[1], ticks[0]);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, MultisampledColourAndDepthResolve) {
        TextureDesc td;
        td.width = 64;
        td.height = 4;
        td.samples = 4;
        td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::RenderTarget;
        const TextureHandle msaa = device->CreateTexture(td, {});
        td.format = Format::Depth32Float;
        td.usage = TextureUsage::DepthStencil;
        const TextureHandle msaaDepth = device->CreateTexture(td, {});
        td.samples = 1;
        const TextureHandle depth = device->CreateTexture(td, {});
        const TextureHandle colour = MakeTexture();
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);

        auto list = device->CreateCommandList();
        RenderPassDesc pass{};
        pass.colorCount = 1;
        pass.colors[0].target = msaa;
        pass.colors[0].resolveTarget = colour;
        pass.colors[0].clear = {1.0f, 0.0f, 1.0f, 1.0f};
        pass.depth.target = msaaDepth;
        pass.depth.resolveTarget = depth;
        pass.depth.clearDepth = 0.5f;
        list->BeginRenderPass(pass);
        list->EndRenderPass();
        list->CopyTextureToBuffer(colour, readback, TextureCopy{});
        device->Submit(*list);
        device->WaitIdle();
        const std::vector<std::byte> pixels = device->ReadBufferSync(readback);
        ASSERT_EQ(pixels.size(), 1024u);
        EXPECT_EQ(pixels[0], std::byte{255});
        EXPECT_EQ(pixels[1], std::byte{0});
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, ShaderAndPipelineCacheSurvivesADeviceRestart) {
        DeviceConfig config;
        config.pipelineCachePath = (std::filesystem::temp_directory_path() / "titan_smoke_cache").string();
        std::filesystem::remove(config.pipelineCachePath + ".d3d12");
        static const char* hlsl = "[numthreads(1,1,1)] void main() {}";
        for (int run = 0; run < 2; ++run) {
            device.reset();
            device = std::make_unique<Dx12::D3D12Device>(config, nullptr);
            ShaderDesc sd;
            sd.stage = ShaderStage::Compute;
            sd.language = ShaderLanguage::HLSL;
            sd.entryPoint = "main";
            sd.code = std::as_bytes(std::span(hlsl, std::strlen(hlsl)));
            ComputePipelineDesc pd{};
            pd.shader = device->CreateShader(sd);
            pd.layout = device->CreatePipelineLayout({});
            ASSERT_TRUE(device->CreateComputePipeline(pd));
            if (run == 0) EXPECT_EQ(device->PipelineCacheHits(), 0u);
            else EXPECT_GE(device->PipelineCacheHits(), 2u); // the shader and the PSO
        }
    }

    TEST_F(D3D12Smoke, AsyncComputeWritesAStorageBufferThatGraphicsThenCopies) {
        ASSERT_TRUE(device->GetCaps().asyncCompute) << "this adapter has no compute queue";

        BufferDesc bd;
        bd.size = 256;
        bd.usage = BufferUsage::Storage | BufferUsage::CopySrc;
        bd.memory = MemoryType::GpuOnly;
        bd.name = "smoke.storage";
        const BufferHandle storage = device->CreateBuffer(bd, {});
        const BufferHandle readback = MakeBuffer(256, MemoryType::Readback);
        ASSERT_TRUE(storage);

        BindLayoutDesc layoutDesc;
        layoutDesc.bindings = {{0, BindingType::StorageBuffer, ShaderStage::Compute, false, {}}};
        const BindLayoutHandle setLayout = device->CreateBindLayout(layoutDesc);
        PipelineLayoutDesc pipelineLayoutDesc;
        pipelineLayoutDesc.sets = {setLayout};
        BindGroupDesc groupDesc;
        groupDesc.layout = setLayout;
        groupDesc.entries = {{0, storage, 0, 256, {}, {}}};
        const BindGroupHandle group = device->CreateBindGroup(groupDesc);

        static const char* hlsl =
            "RWByteAddressBuffer result : register(u0, space0);\n"
            "[numthreads(1, 1, 1)] void main() { result.Store(0, 0xC0FFEEu); result.Store(4, 7u); }\n";
        ShaderDesc sd;
        sd.stage = ShaderStage::Compute;
        sd.language = ShaderLanguage::HLSL;
        sd.entryPoint = "main";
        sd.code = std::as_bytes(std::span(hlsl, std::strlen(hlsl)));
        ComputePipelineDesc pd{};
        pd.shader = device->CreateShader(sd);
        pd.layout = device->CreatePipelineLayout(pipelineLayoutDesc);
        const ComputePipelineHandle pipeline = device->CreateComputePipeline(pd);
        ASSERT_TRUE(pipeline);

        auto compute = device->CreateCommandList(QueueType::AsyncCompute);
        compute->BeginComputePass("smoke.compute");
        compute->SetComputePipeline(pipeline);
        compute->SetBindGroup(0, group);
        compute->Dispatch(1, 1, 1);
        compute->EndComputePass();
        device->SubmitToQueue(*compute, QueueType::AsyncCompute);

        // No explicit wait: the next graphics submit waits for the compute queue on the GPU, and its
        // first use of the buffer moves it from UAV to COPY_SOURCE on the direct queue.
        auto copy = device->CreateCommandList();
        copy->CopyBuffer(storage, readback, 256);
        device->Submit(*copy);
        device->WaitIdle();

        const std::vector<std::byte> bytes = device->ReadBufferSync(readback);
        ASSERT_EQ(bytes.size(), 256u);
        uint32_t words[2] = {};
        std::memcpy(words, bytes.data(), sizeof(words));
        EXPECT_EQ(words[0], 0xC0FFEEu);
        EXPECT_EQ(words[1], 7u);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, ComputeWritesAStorageTextureThatGraphicsThenCopies) {
        ASSERT_TRUE(device->GetCaps().storageTextures);
        TextureDesc td;
        td.width = 64; // 64 * 4 bytes = 256: the row pitch alignment
        td.height = 4;
        td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::Storage | TextureUsage::CopySrc;
        td.name = "smoke.storageTexture";
        const TextureHandle texture = device->CreateTexture(td, {});
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        ASSERT_TRUE(texture);

        BindLayoutDesc layoutDesc;
        layoutDesc.bindings = {{0, BindingType::StorageTexture, ShaderStage::Compute, false, {}}};
        const BindLayoutHandle setLayout = device->CreateBindLayout(layoutDesc);
        PipelineLayoutDesc pipelineLayoutDesc;
        pipelineLayoutDesc.sets = {setLayout};
        BindGroupDesc groupDesc;
        groupDesc.layout = setLayout;
        groupDesc.entries = {{0, {}, 0, 0, texture, {}}};
        const BindGroupHandle group = device->CreateBindGroup(groupDesc);

        static const char* hlsl =
            "RWTexture2D<float4> output : register(u0, space0);\n"
            "[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { output[id.xy] = float4(1, 0, 1, 1); }\n";
        ShaderDesc sd;
        sd.stage = ShaderStage::Compute;
        sd.language = ShaderLanguage::HLSL;
        sd.entryPoint = "main";
        sd.code = std::as_bytes(std::span(hlsl, std::strlen(hlsl)));
        ComputePipelineDesc pd{};
        pd.shader = device->CreateShader(sd);
        pd.layout = device->CreatePipelineLayout(pipelineLayoutDesc);
        const ComputePipelineHandle pipeline = device->CreateComputePipeline(pd);
        ASSERT_TRUE(pipeline);

        auto compute = device->CreateCommandList(QueueType::AsyncCompute);
        compute->BeginComputePass("smoke.storageTexture");
        compute->SetComputePipeline(pipeline);
        compute->SetBindGroup(0, group);
        compute->Dispatch(8, 4, 1); // 8 groups of 8 across, 4 rows: every texel
        compute->EndComputePass();
        device->SubmitToQueue(*compute, QueueType::AsyncCompute);

        auto copy = device->CreateCommandList();
        TextureCopy region{};
        region.width = 64;
        region.height = 4;
        copy->CopyTextureToBuffer(texture, readback, region); // UAV -> COPY_SOURCE on the direct queue
        device->Submit(*copy);
        device->WaitIdle();

        const std::vector<std::byte> pixels = device->ReadBufferSync(readback);
        ASSERT_EQ(pixels.size(), 1024u);
        size_t wrong = 0;
        for (size_t i = 0; i < pixels.size(); i += 4)
            wrong += pixels[i] != std::byte{255} || pixels[i + 1] != std::byte{0} || pixels[i + 2] != std::byte{255} || pixels[i + 3] != std::byte{255};
        EXPECT_EQ(wrong, 0u);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, IndirectDispatchReadsCountsAnEarlierDispatchWrote) {
        ASSERT_TRUE(device->GetCaps().dispatchIndirect);
        BufferDesc ab;
        ab.size = 64;
        ab.usage = BufferUsage::Storage | BufferUsage::Indirect;
        ab.memory = MemoryType::GpuOnly;
        ab.name = "smoke.indirectArgs";
        const BufferHandle args = device->CreateBuffer(ab, {});
        TextureDesc td;
        td.width = 64;
        td.height = 4;
        td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::Storage | TextureUsage::CopySrc;
        td.name = "smoke.indirectTarget";
        const TextureHandle texture = device->CreateTexture(td, {});
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        ASSERT_TRUE(args);
        ASSERT_TRUE(texture);

        const auto makePipeline = [&](const char* hlsl, BindingType type, BindLayoutHandle& layoutOut) {
            BindLayoutDesc layoutDesc;
            layoutDesc.bindings = {{0, type, ShaderStage::Compute, false, {}}};
            layoutOut = device->CreateBindLayout(layoutDesc);
            PipelineLayoutDesc pipelineLayoutDesc;
            pipelineLayoutDesc.sets = {layoutOut};
            ShaderDesc sd;
            sd.stage = ShaderStage::Compute;
            sd.language = ShaderLanguage::HLSL;
            sd.entryPoint = "main";
            sd.code = std::as_bytes(std::span(hlsl, std::strlen(hlsl)));
            ComputePipelineDesc pd{};
            pd.shader = device->CreateShader(sd);
            pd.layout = device->CreatePipelineLayout(pipelineLayoutDesc);
            return device->CreateComputePipeline(pd);
        };
        BindLayoutHandle argsLayout, textureLayout;
        // Dispatch A writes the group counts; dispatch B (indirect) writes every texel.
        const ComputePipelineHandle writeArgs = makePipeline(
            "RWByteAddressBuffer args : register(u0, space0);\n"
            "[numthreads(1, 1, 1)] void main() { args.Store3(0, uint3(8, 4, 1)); }\n", BindingType::StorageBuffer, argsLayout);
        const ComputePipelineHandle paint = makePipeline(
            "RWTexture2D<float4> output : register(u0, space0);\n"
            "[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) { output[id.xy] = float4(0, 1, 0, 1); }\n", BindingType::StorageTexture, textureLayout);
        ASSERT_TRUE(writeArgs);
        ASSERT_TRUE(paint);

        BindGroupDesc argsGroupDesc;
        argsGroupDesc.layout = argsLayout;
        argsGroupDesc.entries = {{0, args, 0, 64, {}, {}}};
        BindGroupDesc textureGroupDesc;
        textureGroupDesc.layout = textureLayout;
        textureGroupDesc.entries = {{0, {}, 0, 0, texture, {}}};
        const BindGroupHandle argsGroup = device->CreateBindGroup(argsGroupDesc);
        const BindGroupHandle textureGroup = device->CreateBindGroup(textureGroupDesc);

        auto compute = device->CreateCommandList(QueueType::AsyncCompute);
        compute->BeginComputePass("smoke.indirect");
        compute->SetComputePipeline(writeArgs);
        compute->SetBindGroup(0, argsGroup);
        compute->Dispatch(1, 1, 1);
        compute->SetComputePipeline(paint);
        compute->SetBindGroup(0, textureGroup);
        compute->DispatchIndirect(args, 0); // UAV -> INDIRECT_ARGUMENT inside the list
        compute->EndComputePass();
        device->SubmitToQueue(*compute, QueueType::AsyncCompute);

        auto copy = device->CreateCommandList();
        TextureCopy region{};
        region.width = 64;
        region.height = 4;
        copy->CopyTextureToBuffer(texture, readback, region);
        device->Submit(*copy);
        device->WaitIdle();

        const std::vector<std::byte> pixels = device->ReadBufferSync(readback);
        ASSERT_EQ(pixels.size(), 1024u);
        size_t wrong = 0;
        for (size_t i = 0; i < pixels.size(); i += 4)
            wrong += pixels[i] != std::byte{0} || pixels[i + 1] != std::byte{255} || pixels[i + 2] != std::byte{0};
        EXPECT_EQ(wrong, 0u);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, TenBitHdrFormatSurvivesAnUploadAndReadback) {
        TextureDesc td;
        td.width = 64; // 64 * 4 bytes = 256
        td.height = 4;
        td.format = Format::RGB10A2Unorm;
        td.usage = TextureUsage::Sampled | TextureUsage::RenderTarget | TextureUsage::CopySrc | TextureUsage::CopyDst;
        td.name = "smoke.rgb10a2";
        const TextureHandle texture = device->CreateTexture(td, {});
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        ASSERT_TRUE(texture);
        const std::vector<std::byte> payload(1024, std::byte{0x6B});
        device->WriteTexture(texture, payload);
        auto list = device->CreateCommandList();
        TextureCopy region{};
        region.width = 64;
        region.height = 4;
        list->CopyTextureToBuffer(texture, readback, region);
        device->Submit(*list);
        device->WaitIdle();
        EXPECT_EQ(device->ReadBufferSync(readback), payload);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, InjectedDeviceLossSkipsWorkWithoutHanging) {
        device->InjectDeviceLossForTesting();
        EXPECT_TRUE(device->IsDeviceLost());
        EXPECT_NO_THROW(device->BeginFrame());
        auto list = device->CreateCommandList();
        std::vector<ICommandList*> batch{list.get()};
        EXPECT_FALSE(device->SubmitBatch(batch));
        EXPECT_NO_THROW(device->EndFrame());
        EXPECT_NO_THROW(device->WaitIdle());
        EXPECT_TRUE(device->IsDeviceLost());
    }

    // ---- roadmap 1A: descriptor slots and deferred release --------------------------------------
    TextureDesc SmallTexture(Format format, TextureUsage usage) {
        TextureDesc td;
        td.width = 4;
        td.height = 4;
        td.format = format;
        td.usage = usage;
        td.name = "smoke.churn";
        return td;
    }

    TEST_F(D3D12Smoke, DestroyWhileInFlightKeepsTheDebugLayerClean) {
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        auto list = device->CreateCommandList();
        for (int i = 0; i < 100; ++i) {
            device->BeginFrame();
            const TextureHandle texture = MakeTexture();
            ASSERT_TRUE(texture);
            list->CopyTextureToBuffer(texture, readback, {});
            device->Submit(*list);
            device->Destroy(texture);
            device->EndFrame();
        }
        device->WaitIdle();
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, DepthViewSlotsAreReused) {
        const TextureDesc td = SmallTexture(Format::Depth32Float, TextureUsage::DepthStencil);
        for (int i = 0; i < 1000; ++i) {
            const TextureHandle depth = device->CreateTexture(td, {});
            ASSERT_TRUE(depth) << i;
            device->Destroy(depth);
            if (i % 100 == 99) device->WaitIdle(); // release the memory
        }
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, ShaderResourceSlotsAreReclaimed) {
        const TextureDesc td = SmallTexture(Format::RGBA8Unorm, TextureUsage::Sampled);
        for (int i = 0; i < 10000; ++i) {
            const TextureHandle texture = device->CreateTexture(td, {});
            ASSERT_TRUE(texture) << i;
            device->Destroy(texture);
            if (i % 500 == 499) device->WaitIdle();
        }
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, FullRenderTargetHeapFailsInsteadOfWrapping) {
        const TextureDesc td = SmallTexture(Format::RGBA8Unorm, TextureUsage::RenderTarget);
        std::vector<TextureHandle> live;
        for (int i = 0; i < 300; ++i) {
            const TextureHandle texture = device->CreateTexture(td, {});
            if (!texture) break;
            live.push_back(texture);
        }
        EXPECT_EQ(live.size(), 254u); // 256 slots less the null slot and the blit's
        for (TextureHandle texture : live) device->Destroy(texture);
        EXPECT_TRUE(device->CreateTexture(td, {}));
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }

    TEST_F(D3D12Smoke, OneFrameCanUseMoreThan4096Descriptors) {
        const TextureHandle source = MakeTexture();
        const TextureHandle target = MakeTexture();
        const BufferHandle readback = MakeBuffer(1024, MemoryType::Readback);
        const std::vector<std::byte> payload(1024, std::byte{0xC3});
        device->WriteTexture(source, payload);

        device->BeginFrame();
        auto list = device->CreateCommandList();
        BlitRegion blit;
        blit.src = source;
        blit.dst = target;
        blit.srcRect = blit.dstRect = {0, 0, 64, 4};
        blit.filter = FilterMode::Nearest;
        for (int i = 0; i < 5000; ++i) list->BlitTexture(blit); // one descriptor each
        list->CopyTextureToBuffer(target, readback, TextureCopy{});
        device->Submit(*list);
        device->EndFrame();
        device->WaitIdle();

        EXPECT_EQ(device->ReadBufferSync(readback), payload);
        EXPECT_EQ(device->DebugErrorCount(), 0u);
    }
}
