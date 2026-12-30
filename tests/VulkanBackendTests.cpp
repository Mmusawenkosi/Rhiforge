// Production-Readiness plan Phase 0, task 3 ("validation as errors") + task 5:
// the REAL Vulkan backend exercised headless (no window, no swapchain) under the
// Vulkan validation layers. Every test creates a surfaceless device, so it runs on
// a lab GPU, on lavapipe / SwiftShader in CI, and SKIPS cleanly when no Vulkan
// loader or device is available (SDK-less machines stay green).
//
// The device is wrapped in the RHI ValidationDevice with throwOnValidationError, so
// an RHI-rules violation throws from inside the call; the native debug messenger
// counts severity=error messages (VulkanContext::DebugCallback) and TearDown fails
// the test when the count is non-zero — a validation regression is a red job.
//
// Swapchain / present work is out of scope here (no surface): buffer, texture and
// command-list paths are the ones the golden-image harness (Phase 2) builds on.

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/Device.hpp"
#include "RHI/Env.hpp"

#if defined(TITAN_ENABLE_VULKAN)
    #include "RHI/vulkan/VulkanContext.hpp" // TakeVulkanValidationErrorCount
#endif

namespace {
using namespace rhi;

// Roadmap 2.2: TITAN_EXPECT_DEVICE=llvmpipe says which device this run is about. Then another
// device, or none at all, is a FAILURE: a lavapipe run must not pass on the real GPU or by skipping.
std::string ExpectedDevice() { return rhi::detail::EnvValue("TITAN_EXPECT_DEVICE").value_or(""); }

bool IsExpectedDevice(const IDevice& device) {
    const std::string expected = ExpectedDevice();
    return expected.empty() || device.GetGpuInfo().deviceName.find(expected) != std::string::npos;
}

#define EXPECTED_DEVICE_OR_FAIL(device)                                                                  \
    ASSERT_TRUE(IsExpectedDevice(device)) << "TITAN_EXPECT_DEVICE=" << ExpectedDevice() << " but got '" \
                                          << (device).GetGpuInfo().deviceName << "'"

// Skips on a machine without Vulkan, unless a device was expected.
#define NO_DEVICE(why)                                                                        \
    do {                                                                                      \
        if (!ExpectedDevice().empty()) FAIL() << "expected " << ExpectedDevice() << ": " << why; \
        GTEST_SKIP() << why;                                                                  \
    } while (false)

class VulkanBackend : public ::testing::Test {
    protected:
    void SetUp() override {
#if !defined(TITAN_ENABLE_VULKAN)
        GTEST_SKIP() << "this build does not include the Vulkan backend";
#else
        DeviceConfig config;
        config.enableValidation = true;      // RHI decorator + VK_LAYER_KHRONOS_validation
        config.throwOnValidationError = true; // an RHI-rules violation aborts the test
        try {
            device = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr /* headless */);
        } catch (const std::exception& e) {
            NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
        }
        EXPECTED_DEVICE_OR_FAIL(*device);
#endif
    }

    void TearDown() override {
#if defined(TITAN_ENABLE_VULKAN)
        // Destroy first: late messages from device teardown must also be counted.
        device.reset();
        if (rhi::VK::TakeVulkanValidationErrorCount() != 0) {
            ADD_FAILURE() << "Vulkan validation layers reported ERROR messages during this test "
                             "(see the 'Validation [...]' lines above) — validation as errors";
        }
#endif
    }

    std::unique_ptr<IDevice> device;
};

TEST_F(VulkanBackend, HeadlessDevice) {
    ASSERT_TRUE(device);
    EXPECT_EQ(device->GetAPI(), rhi::GraphicsAPI::Vulkan);

    const DeviceCaps& caps = device->GetCaps();
    EXPECT_TRUE(caps.compute);
    EXPECT_TRUE(caps.storageBuffers);
    EXPECT_TRUE(caps.instancing);
    EXPECT_GT(caps.maxTexture2D, 0u);
    EXPECT_GT(caps.minUniformOffsetAlignment, 0u);
    // RHI-V1..V4: the version matrix surfaces in the caps. The default request achieves at
    // least 1.3 (lavapipe and every CI/driver here is 1.3+), and the pass pipeline is the
    // primary dynamic-rendering one with Synchronization2 barriers.
    EXPECT_GE(caps.apiVersion, rhi::MakeApiVersion(1, 3));
    EXPECT_TRUE(caps.dynamicRendering);
    EXPECT_TRUE(caps.synchronization2);
    EXPECT_FALSE(caps.hostImageCopy && caps.apiVersion < rhi::MakeApiVersion(1, 4)); // 1.4 spelling only at 1.4

    const rhi::GpuInfo info = device->GetGpuInfo();
    EXPECT_FALSE(info.IsEmpty());
    EXPECT_FALSE(info.deviceName.empty());

    const NativeDeviceHandles handles = device->GetNativeHandles();
    EXPECT_EQ(handles.api, rhi::GraphicsAPI::Vulkan);
    EXPECT_NE(handles.instance, nullptr);
    EXPECT_NE(handles.device, nullptr);
    EXPECT_NE(handles.queue, nullptr);
    if (caps.timelineSemaphore) {
        // RHI-V2: the exposed device timeline (the raw semaphore bits ride the handles).
        EXPECT_NE(handles.timelineSemaphore, 0u);
        EXPECT_EQ(device->TimelineValue(), 0u);
        EXPECT_NO_FATAL_FAILURE(device->WaitTimeline(0)); // 0 is always in the past: returns immediately
    } else {
        EXPECT_EQ(handles.timelineSemaphore, 0u);
        EXPECT_EQ(device->TimelineValue(), 0u);
    }

    EXPECT_EQ(device->FramesInFlight(), 2u);
    EXPECT_EQ(device->FrameIndex(), 0u);
}

// RHI-V1: the explicit version request is honoured and REPORTED (the achieved level rides
// Caps::apiVersion; a request above the device degrades to the device and says so).
TEST_F(VulkanBackend, ExplicitVersionRequestIsHonoured) {
    ASSERT_TRUE(device);
    const uint32_t deviceLevel = device->GetCaps().apiVersion;

    DeviceConfig config;
    config.enableValidation = true;
    config.throwOnValidationError = true;
    std::unique_ptr<IDevice> requested;
    try {
        config.requestedApiVersion = rhi::MakeApiVersion(1, 3);
        requested = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
    } catch (const std::exception& e) {
        NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
    }
    EXPECTED_DEVICE_OR_FAIL(*requested);
    EXPECT_EQ(requested->GetCaps().apiVersion,
        rhi::MakeApiVersion(1, 3) < deviceLevel ? rhi::MakeApiVersion(1, 3) : deviceLevel);
    EXPECT_TRUE(requested->GetCaps().dynamicRendering); // 1.3 is the primary path everywhere we test

    // A 1.0 request on a modern device plans at 1.0: the core-1.3 struct must NOT ride the
    // chain — the achieved version (and the pass pipeline) reflect the request.
    try {
        config.requestedApiVersion = rhi::MakeApiVersion(1, 0);
        requested = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
    } catch (const std::exception& e) {
        NO_DEVICE("the 1.0 request could not create a device here (" << e.what() << ")");
    }
    EXPECTED_DEVICE_OR_FAIL(*requested);
    EXPECT_EQ(requested->GetCaps().apiVersion, rhi::MakeApiVersion(1, 0) < deviceLevel ? rhi::MakeApiVersion(1, 0) : deviceLevel);
    // Whether the 1.0-planned device still reports dynamicRendering depends on the KHR
    // spellings its driver lists (promoted extensions usually stay listed): the caps and
    // the pass tier always agree with each other, which is what the renderer keys off.
    EXPECT_EQ(requested->GetCaps().dynamicRendering, requested->GetCaps().synchronization2);
}

// RHI-V2: buffer device address — the optional path, gated by Caps::bufferDeviceAddress.
TEST_F(VulkanBackend, BufferDeviceAddressFollowsTheCaps) {
    ASSERT_TRUE(device);
    const DeviceCaps& caps = device->GetCaps();

    BufferDesc bd;
    bd.size = 64;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::ShaderDeviceAddress;
    bd.memory = MemoryType::GpuOnly;
    bd.name = "test-bda";
    const BufferHandle buffer = device->CreateBuffer(bd);
    ASSERT_TRUE(buffer);
    if (caps.bufferDeviceAddress) {
        EXPECT_NE(device->BufferDeviceAddress(buffer), 0u);
    } else {
        EXPECT_EQ(device->BufferDeviceAddress(buffer), 0u); // no caps: the call says no
    }
    // A buffer WITHOUT the usage reports 0 even when the feature is on.
    BufferDesc plain;
    plain.size = 64;
    plain.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    plain.memory = MemoryType::GpuOnly;
    plain.name = "test-bda-plain";
    const BufferHandle plainBuffer = device->CreateBuffer(plain);
    ASSERT_TRUE(plainBuffer);
    EXPECT_EQ(device->BufferDeviceAddress(plainBuffer), 0u);
}

TEST_F(VulkanBackend, UploadBufferRoundtrip) {
    ASSERT_TRUE(device);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "test-upload";
    const BufferHandle buffer = device->CreateBuffer(bd);
    ASSERT_TRUE(buffer);

    std::array<std::byte, 256> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<std::byte>(i % 251);
    }
    device->WriteBuffer(buffer, 0, pattern);

    const std::vector<std::byte> got = device->ReadBufferSync(buffer, 0);
    ASSERT_EQ(got.size(), pattern.size());
    EXPECT_EQ(std::memcmp(got.data(), pattern.data(), pattern.size()), 0);

    // A partial read in the middle of the buffer.
    const std::vector<std::byte> window = device->ReadBufferSync(buffer, 4, 8);
    ASSERT_EQ(window.size(), 8u);
    EXPECT_EQ(std::memcmp(window.data(), pattern.data() + 4, 8), 0);

    EXPECT_EQ(device->GetStats().buffers, 1u);
    EXPECT_EQ(device->GetStats().bufferBytes, 256u);
}

TEST_F(VulkanBackend, CopyBufferThroughCommandList) {
    ASSERT_TRUE(device);

    BufferDesc srcDesc;
    srcDesc.size = 64;
    srcDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst; // WriteBuffer needs CopyDst
    srcDesc.memory = MemoryType::Upload;
    srcDesc.name = "copy-src";
    const BufferHandle src = device->CreateBuffer(srcDesc);

    BufferDesc dstDesc;
    dstDesc.size = 64;
    dstDesc.usage = BufferUsage::CopyDst;
    dstDesc.memory = MemoryType::Readback;
    dstDesc.name = "copy-dst";
    const BufferHandle dst = device->CreateBuffer(dstDesc);
    ASSERT_TRUE(src && dst);

    std::array<std::byte, 64> pattern{};
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<std::byte>(255 - i);
    }
    device->WriteBuffer(src, 0, pattern);

    // One-off submit outside a frame (Uploads / mip generation): the backend blocks until done.
    auto list = device->CreateCommandList();
    list->CopyBuffer(src, dst, 64);
    device->Submit(*list);

    const std::vector<std::byte> got = device->ReadBufferSync(dst, 0);
    ASSERT_EQ(got.size(), pattern.size());
    EXPECT_EQ(std::memcmp(got.data(), pattern.data(), pattern.size()), 0);
}

TEST_F(VulkanBackend, TextureUploadAndMipmapGeneration) {
    ASSERT_TRUE(device);

    TextureDesc td;
    td.width = 8;
    td.height = 8;
    td.mipLevels = MipLevelCount(8, 8); // 4 levels: real blit-chain work
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst;
    td.name = "test-texture";

    std::vector<std::byte> texels(8u * 8u * 4u);
    for (size_t i = 0; i < texels.size(); ++i) {
        texels[i] = static_cast<std::byte>((i * 7) & 0xFF);
    }
    const TextureHandle texture = device->CreateTexture(td, texels);
    ASSERT_TRUE(texture);

    auto list = device->CreateCommandList();
    list->GenerateMipmaps(texture);
    device->Submit(*list);
    device->WaitIdle();

    EXPECT_EQ(device->GetStats().textures, 1u);
    EXPECT_GT(device->GetStats().textureBytes, 0u);
}

TEST_F(VulkanBackend, CreateSwapchainHeadlessThrows) {
    ASSERT_TRUE(device);
    // No surface (the device was created without a window): presenting must be refused loudly,
    // not crash the driver. Both the RHI validation layer and the backend enforce this.
    SwapchainDesc desc;
    EXPECT_ANY_THROW(device->CreateSwapchain(nullptr, desc));
}

// ---- Phase 1: device loss, descriptor pools, pipeline cache ------------------------------------

TEST_F(VulkanBackend, InjectedDeviceLossIsReportedAndFramesAreSkipped) {
    ASSERT_TRUE(device);
    EXPECT_FALSE(device->IsDeviceLost());
    device->InjectDeviceLossForTesting();
    // This is what Application::RecoverFromDeviceLoss polls: it never fired on Vulkan before the
    // backend actually set the flag.
    EXPECT_TRUE(device->IsDeviceLost());

    // A dead device must neither hang (fence wait) nor throw: the frame loop just goes quiet.
    EXPECT_NO_THROW(device->BeginFrame());
    EXPECT_NO_THROW(device->EndFrame());
    EXPECT_NO_THROW(device->WaitIdle());
    BufferDesc bd;
    bd.size = 64;
    bd.usage = BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "lost-device-buffer";
    const BufferHandle b = device->CreateBuffer(bd);
    EXPECT_NO_THROW(device->Destroy(b)); // teardown still frees everything
    EXPECT_TRUE(device->IsDeviceLost()); // sticky
}

TEST_F(VulkanBackend, BindGroupChurnKeepsDescriptorPoolsBounded) {
    ASSERT_TRUE(device);
    BindLayoutDesc ld;
    BindingDesc binding;
    binding.binding = 0;
    binding.type = BindingType::UniformBuffer;
    ld.bindings.push_back(binding);
    ld.name = "churn-layout";
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "churn-ubo";
    const BufferHandle ubo = device->CreateBuffer(bd);
    ASSERT_TRUE(ubo);

    BindGroupDesc gd;
    gd.layout = layout;
    BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = ubo;
    gd.entries.push_back(entry);
    gd.name = "churn-group";

    // Far more groups over time than one pool holds, but never many alive at once: the pool chain
    // must reuse freed sets instead of growing without bound.
    for (int frame = 0; frame < 300; ++frame) {
        device->BeginFrame();
        std::vector<BindGroupHandle> live;
        for (int i = 0; i < 20; ++i) {
            const BindGroupHandle g = device->CreateBindGroup(gd);
            ASSERT_TRUE(g);
            live.push_back(g);
        }
        for (const BindGroupHandle g : live) device->Destroy(g);
        device->EndFrame();
    }
    device->WaitIdle();
    EXPECT_EQ(device->GetStats().bindGroups, 0u);

    device->Destroy(ubo);
    device->Destroy(layout);
}

TEST_F(VulkanBackend, TransientBindGroupsAreReclaimedWithTheirFrameSlot) {
    ASSERT_TRUE(device);
    BindLayoutDesc ld;
    BindingDesc binding;
    binding.binding = 0;
    binding.type = BindingType::UniformBuffer;
    ld.bindings.push_back(binding);
    ld.name = "transient-layout";
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);

    BufferDesc bd;
    bd.size = 256;
    bd.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    bd.memory = MemoryType::Upload;
    bd.name = "transient-ubo";
    const BufferHandle ubo = device->CreateBuffer(bd);
    ASSERT_TRUE(ubo);

    BindGroupDesc gd;
    gd.layout = layout;
    BindGroupEntry entry;
    entry.binding = 0;
    entry.buffer = ubo;
    gd.entries.push_back(entry);
    gd.transient = true;
    gd.name = "transient-group";

    // 500 transient groups per frame is several pools' worth; nobody calls Destroy().
    const uint32_t slots = device->FramesInFlight();
    for (uint32_t frame = 0; frame < 20; ++frame) {
        device->BeginFrame();
        for (int i = 0; i < 500; ++i) {
            const BindGroupHandle g = device->CreateBindGroup(gd);
            ASSERT_TRUE(g);
        }
        device->EndFrame();
    }
    // Only the last `slots` frames can still be alive; older ones were reclaimed in bulk.
    EXPECT_LE(device->GetStats().bindGroups, 500u * slots);
    for (uint32_t i = 0; i < slots; ++i) { device->BeginFrame(); device->EndFrame(); } // let the last frames' slots recycle too
    EXPECT_EQ(device->GetStats().bindGroups, 0u);
    device->WaitIdle();

    device->Destroy(ubo);
    device->Destroy(layout);
}

TEST(VulkanPipelineCacheFile, DeviceCreatesAndReloadsItsCacheFile) {
#if !defined(TITAN_ENABLE_VULKAN)
    GTEST_SKIP() << "this build does not include the Vulkan backend";
#else
    const std::string path = (std::filesystem::temp_directory_path() / "titanforge_vk_cache_test" / "cache.bin").string();
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());

    DeviceConfig config;
    config.pipelineCachePath = path;
    {
        std::unique_ptr<IDevice> first;
        try {
            first = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
        } catch (const std::exception& e) {
            NO_DEVICE("no usable Vulkan device on this machine (" << e.what() << ")");
        }
        EXPECTED_DEVICE_OR_FAIL(*first);
    } // destruction saves the cache
    // Some drivers legitimately return an empty cache when no pipeline was built: then no file is written.
    const bool wrote = std::filesystem::exists(path);

    // A second device must start fine either way, and must survive a corrupted file.
    if (wrote) {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(-1, std::ios::end);
        f.put('\x7F'); // damage the last byte: the checksum no longer matches
    }
    EXPECT_NO_THROW({
        std::unique_ptr<IDevice> second = CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
        EXPECT_TRUE(second != nullptr);
        if (second) EXPECT_TRUE(IsExpectedDevice(*second));
    });
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
#endif
}
} // namespace
