// RHI core + Null backend + validation layer. No GPU, no window, no driver.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/Config.hpp"
#include "RHI/GraphicsAPI.hpp"
#include "RHI/DeferredDeletion.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/Validation.hpp"
#include "RHI/null/NullDevice.hpp"


namespace {
    using rhi::BufferHandle;
    using rhi::Format;

    template <typename T>
    std::span<const std::byte> Bytes(const std::vector<T>& v) { return std::as_bytes(std::span<const T>(v)); }

    bool HasError(const rhi::ValidationDevice& d, const std::string& needle) {
        for (const auto& e : d.Errors()) if (e.find(needle) != std::string::npos) return true;
        return false;
    }

    // A validated Null device plus a tiny "unlit textured" setup: the same bind-group shape the
    // scene renderer will use (set 0 frame, set 1 material, set 2 per-object dynamic UBO).
    struct Rig {
        Rig() {
            auto nul = std::make_unique<rhi::Null::NullDevice>();
            null = nul.get();
            val = new rhi::ValidationDevice(std::move(nul));
            dev.reset(val);
            Build();
        }

        void Build() {
            using namespace rhi;
            const std::vector<uint8_t> code(16, 0);
            ShaderDesc sd;
            sd.code = std::as_bytes(std::span<const uint8_t>(code));
            sd.stage = ShaderStage::Vertex; sd.name = "unlit.vs"; vs = dev->CreateShader(sd);
            sd.stage = ShaderStage::Fragment; sd.name = "unlit.fs"; fs = dev->CreateShader(sd);

            SamplerDesc sampd; sampd.name = "static"; sampler = dev->CreateSampler(sampd);

            BindLayoutDesc frame; frame.name = "frame";
            frame.bindings = {{0, BindingType::UniformBuffer, ShaderStage::Vertex, false, {}}, {1, BindingType::Sampler, ShaderStage::Fragment, false, sampler}};
            frameLayout = dev->CreateBindLayout(frame);
            BindLayoutDesc material; material.name = "material";
            material.bindings = {{0, BindingType::SampledTexture, ShaderStage::Fragment, false, {}}};
            materialLayout = dev->CreateBindLayout(material);
            BindLayoutDesc object; object.name = "object";
            object.bindings = {{0, BindingType::UniformBuffer, ShaderStage::Vertex, true, {}}};
            objectLayout = dev->CreateBindLayout(object);

            PipelineLayoutDesc pl; pl.name = "unlit";
            pl.sets = {frameLayout, materialLayout, objectLayout};
            layout = dev->CreatePipelineLayout(pl);

            RenderPipelineDesc pd;
            pd.name = "unlit";
            pd.vertex = vs; pd.fragment = fs; pd.layout = layout;
            pd.vertexBuffers = {{32, VertexStep::PerVertex, {{0, VertexFormat::Float32x3, 0}, {1, VertexFormat::Float32x3, 12}, {2, VertexFormat::Float32x2, 24}}}};
            pd.colorTargets = {ColorTargetState{Format::BGRA8Unorm}};
            pd.depthStencil = {Format::Depth32Float, true, CompareOp::Less};
            pipeline = dev->CreateRenderPipeline(pd);

            BufferDesc ub; ub.size = 256; ub.usage = BufferUsage::Uniform | BufferUsage::CopyDst; ub.name = "frame.ubo";
            frameUbo = dev->CreateBuffer(ub);
            BufferDesc ring; ring.size = 256 * 8; ring.usage = BufferUsage::Uniform | BufferUsage::CopyDst; ring.name = "object.ring";
            objectRing = dev->CreateBuffer(ring);
            BufferDesc vb; vb.size = 32 * 24; vb.usage = BufferUsage::Vertex | BufferUsage::CopyDst; vb.name = "vb"; vertexBuffer = dev->CreateBuffer(vb);
            BufferDesc ib; ib.size = 36 * 4; ib.usage = BufferUsage::Index | BufferUsage::CopyDst; ib.name = "ib"; indexBuffer = dev->CreateBuffer(ib);

            TextureDesc td; td.width = 4; td.height = 4; td.format = Format::RGBA8Unorm; td.usage = TextureUsage::Sampled | TextureUsage::CopyDst; td.name = "albedo";
            albedo = dev->CreateTexture(td, std::vector<std::byte>(4 * 4 * 4));

            BindGroupDesc fg; fg.layout = frameLayout; fg.entries = {{0, frameUbo, 0, 64, {}, {}}};
            frameGroup = dev->CreateBindGroup(fg);
            BindGroupDesc mg; mg.layout = materialLayout; mg.entries = {{0, {}, 0, 0, albedo, {}}};
            materialGroup = dev->CreateBindGroup(mg);
            BindGroupDesc og; og.layout = objectLayout; og.entries = {{0, objectRing, 0, 64, {}, {}}};
            objectGroup = dev->CreateBindGroup(og);

            swapchain = dev->CreateSwapchain(nullptr, {800, 600, Format::BGRA8Unorm, true});
            TextureDesc dd; dd.width = 800; dd.height = 600; dd.format = Format::Depth32Float; dd.usage = TextureUsage::DepthStencil; dd.name = "depth";
            depth = dev->CreateTexture(dd);
        }

        rhi::RenderPassDesc Pass(const rhi::BackBuffer& bb) const {
            rhi::RenderPassDesc p;
            p.name = "main";
            p.colors[0].target = bb.texture;
            p.colorCount = 1;
            p.depth.target = depth;
            return p;
        }

        // The draw sequence the forward pass will record.
        void RecordValidFrame(rhi::ICommandList& cmd, const rhi::BackBuffer& bb, int draws) {
            cmd.BeginRenderPass(Pass(bb));
            cmd.SetPipeline(pipeline);
            cmd.SetBindGroup(0, frameGroup);
            cmd.SetBindGroup(1, materialGroup);
            cmd.SetVertexBuffer(0, vertexBuffer);
            cmd.SetIndexBuffer(indexBuffer, rhi::IndexType::UInt32);
            for (int i = 0; i < draws; ++i) {
                const uint32_t off = uint32_t(i) * 256;
                cmd.SetBindGroup(2, objectGroup, std::span<const uint32_t>(&off, 1));
                cmd.DrawIndexed(36);
            }
            cmd.EndRenderPass();
        }

        std::unique_ptr<rhi::IDevice> dev;
        rhi::Null::NullDevice* null = nullptr;
        rhi::ValidationDevice* val = nullptr;
        rhi::ShaderHandle vs, fs;
        rhi::SamplerHandle sampler;
        rhi::BindLayoutHandle frameLayout, materialLayout, objectLayout;
        rhi::PipelineLayoutHandle layout;
        rhi::PipelineHandle pipeline;
        rhi::BufferHandle frameUbo, objectRing, vertexBuffer, indexBuffer;
        rhi::TextureHandle albedo, depth;
        rhi::BindGroupHandle frameGroup, materialGroup, objectGroup;
        std::unique_ptr<rhi::ISwapchain> swapchain;
    };
}

// ---- Handle / HandlePool ----------------------------------------------------------------------
TEST(RHIHandle, NullAndEncoding) {
    rhi::BufferHandle h;
    EXPECT_FALSE(h.IsValid());
    EXPECT_FALSE(static_cast<bool>(h));
    auto m = rhi::BufferHandle::Make(5, 7);
    EXPECT_TRUE(m.IsValid());
    EXPECT_EQ(m.Index(), 5u);
    EXPECT_EQ(m.Generation(), 7u);
    EXPECT_TRUE(m == rhi::BufferHandle::Make(5, 7));
    EXPECT_FALSE(m == rhi::BufferHandle::Make(5, 8));
}

TEST(RHIHandlePool, AllocateGetFree) {
    rhi::HandlePool<rhi::BufferTag, std::string> pool;
    auto a = pool.Allocate("a");
    auto b = pool.Allocate("b");
    ASSERT_TRUE(a.IsValid());
    ASSERT_TRUE(b.IsValid());
    EXPECT_TRUE(a != b);
    EXPECT_EQ(pool.Size(), 2u);
    EXPECT_EQ(*pool.Get(a), "a");
    EXPECT_EQ(*pool.Get(b), "b");
    EXPECT_TRUE(pool.Free(a));
    EXPECT_EQ(pool.Size(), 1u);
    EXPECT_TRUE(pool.Get(a) == nullptr);
    EXPECT_FALSE(pool.Free(a)); // double free is detected, not fatal
    EXPECT_FALSE(pool.Contains(rhi::BufferHandle{}));
}

TEST(RHIHandlePool, StaleHandleNeverAliasesNewObject) {
    rhi::HandlePool<rhi::BufferTag, int> pool(0); // 0 = immediate slot reuse: the worst case for aliasing
    auto first = pool.Allocate(1);
    pool.Free(first);
    auto second = pool.Allocate(2); // reuses the slot
    EXPECT_EQ(first.Index(), second.Index());
    EXPECT_NE(first.Generation(), second.Generation());
    EXPECT_TRUE(pool.Get(first) == nullptr);
    ASSERT_TRUE(pool.Get(second) != nullptr);
    EXPECT_EQ(*pool.Get(second), 2);
}

// Phase 1: worker-thread resource creation — Allocate/Get/Free race safety. The Phase 0
// mutex makes the pool usable from the job system's worker threads concurrently.
TEST(RHIHandlePool, ConcurrentAllocateFromManyThreads) {
    rhi::HandlePool<rhi::BufferTag, int> pool(0);
    constexpr int kThreads = 8;
    constexpr int kPerThread = 500;
    std::atomic<int> allocated{0};
    std::vector<std::thread> threads;
    std::mutex handlesMutex;
    std::vector<rhi::BufferHandle> handles;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                auto h = pool.Allocate(1);
                EXPECT_TRUE(pool.Contains(h));
                ASSERT_TRUE(pool.Get(h) != nullptr); // resolves immediately, even under contention
                EXPECT_EQ(*pool.Get(h), 1);
                {
                    std::lock_guard<std::mutex> lock(handlesMutex);
                    handles.push_back(h);
                }
                ++allocated;
            }
        });
    }
    for (auto& t : threads) t.join();
    EXPECT_EQ(allocated.load(), kThreads * kPerThread);
    EXPECT_EQ(pool.Size(), static_cast<size_t>(kThreads) * kPerThread);
    // every handle is unique and resolves to the object
    std::sort(handles.begin(), handles.end(), [](const rhi::BufferHandle& a, const rhi::BufferHandle& b) {
        return a.Index() < b.Index();
    });
    EXPECT_TRUE(std::adjacent_find(handles.begin(), handles.end()) == handles.end());
    for (const rhi::BufferHandle& h : handles) ASSERT_TRUE(pool.Get(h) != nullptr);
}

TEST(RHIHandlePool, GenerationWrapsAndSkipsZero) {
    rhi::HandlePool<rhi::BufferTag, int> pool(0);
    rhi::BufferHandle h;
    EXPECT_EQ(pool.GenerationWraps(), 0u);
    for (uint32_t i = 0; i < rhi::BufferHandle::kMaxGeneration + 5; ++i) {
        h = pool.Allocate(int(i));
        ASSERT_TRUE(h.IsValid());
        EXPECT_NE(h.Generation(), 0u);
        pool.Free(h);
    }
    EXPECT_GE(pool.GenerationWraps(), 1u); // the debug counter saw the wrap
}

TEST(RHIHandlePool, QuarantineDelaysSlotReuse) {
    rhi::HandlePool<rhi::BufferTag, int> pool(8);
    auto first = pool.Allocate(1);
    pool.Free(first);
    // Fewer than 8 other freed slots are waiting: the freed slot must NOT come back yet.
    auto second = pool.Allocate(2);
    EXPECT_NE(first.Index(), second.Index());
    EXPECT_TRUE(pool.Get(first) == nullptr);
    // After enough churn the oldest slot rotates back in (the pool does not grow forever).
    for (int i = 0; i < 100; ++i) pool.Free(pool.Allocate(i));
    EXPECT_LE(pool.SlotCapacity(), 8u + 4u);
}

TEST(RHIHandlePool, StaleHandleSurvives100kRecycles) {
    rhi::HandlePool<rhi::BufferTag, int> pool; // default quarantine
    const auto stale = pool.Allocate(-1);
    pool.Free(stale);
    for (int i = 0; i < 100000; ++i) {
        const auto h = pool.Allocate(i);
        ASSERT_TRUE(h.IsValid());
        ASSERT_TRUE(pool.Get(stale) == nullptr); // never resolves to a newer object
        pool.Free(h);
    }
    EXPECT_EQ(pool.GenerationWraps(), 0u); // quarantine spread the reuse: no slot came close to wrapping
}

TEST(RHIHandlePool, TakeForEachClear) {
    rhi::HandlePool<rhi::BufferTag, int> pool;
    auto a = pool.Allocate(10), b = pool.Allocate(20), c = pool.Allocate(30);
    auto taken = pool.Take(b);
    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(*taken, 20);
    int sum = 0;
    pool.ForEach([&](rhi::BufferHandle, int& v) { sum += v; });
    EXPECT_EQ(sum, 40);
    pool.Clear();
    EXPECT_EQ(pool.Size(), 0u);
    EXPECT_TRUE(pool.Get(a) == nullptr);
    EXPECT_TRUE(pool.Get(c) == nullptr);
}

// Roadmap 1.7: a handle from before Clear() must not reach whatever takes its slot.
TEST(RHIHandlePool, ClearInvalidatesOldHandles) {
    rhi::HandlePool<rhi::BufferTag, int> pool(0); // reuse slots at once
    const auto old = pool.Allocate(10);
    pool.Clear();
    const auto fresh = pool.Allocate(20);
    ASSERT_EQ(fresh.Index(), old.Index());
    EXPECT_TRUE(fresh.value != old.value);
    EXPECT_TRUE(pool.Get(old) == nullptr);
    EXPECT_FALSE(pool.Free(old));
    EXPECT_EQ(pool.Size(), 1u);
}

TEST(RHIHandlePool, PointersStayValidWhileGrowing) {
    rhi::HandlePool<rhi::BufferTag, int> pool;
    auto first = pool.Allocate(42);
    int* p = pool.Get(first);
    for (int i = 0; i < 5000; ++i) pool.Allocate(i);
    EXPECT_TRUE(p == pool.Get(first));
    EXPECT_EQ(*p, 42);
}

// ---- DeferredDeletion --------------------------------------------------------------------------
TEST(RHIDeferredDeletion, RunsAfterFramesInFlight) {
    rhi::DeferredDeletion d(2);
    int ran = 0;
    d.BeginFrame(); d.BeginFrame(); d.BeginFrame(); // now in frame 3
    d.Defer([&] { ++ran; });
    EXPECT_EQ(d.Pending(), 1u);
    d.BeginFrame(); // frame 4
    EXPECT_EQ(ran, 0);
    d.BeginFrame(); // frame 5 = 3 + 2
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(d.Pending(), 0u);
}

TEST(RHIDeferredDeletion, ZeroDelayRunsImmediately) {
    rhi::DeferredDeletion d(0);
    int ran = 0;
    d.Defer([&] { ++ran; });
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(d.Pending(), 0u);
}

TEST(RHIDeferredDeletion, FlushAndDestructorRunEverythingInOrder) {
    std::vector<int> order;
    {
        rhi::DeferredDeletion d(3);
        d.Defer([&] { order.push_back(1); });
        d.Defer([&] { order.push_back(2); });
        d.Flush();
        EXPECT_EQ(order.size(), 2u);
        d.Defer([&] { order.push_back(3); });
    } // destructor flushes
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
    EXPECT_EQ(order[2], 3);
}

TEST(RHIDeferredDeletion, CallbackMayDeferAgain) {
    rhi::DeferredDeletion d(1);
    int inner = 0;
    d.Defer([&] { d.Defer([&] { ++inner; }); });
    d.BeginFrame(); // outer runs, schedules inner for the next frame
    EXPECT_EQ(inner, 0);
    d.BeginFrame();
    EXPECT_EQ(inner, 1);
}

TEST(RHIDeferredDeletion, FenceModeFreesOnlyWhatTheGpuHasFinished) {
    rhi::DeferredDeletion d(2);
    std::vector<int> freed;
    d.AdvanceFrame();                       // frame 1
    d.Defer([&] { freed.push_back(1); });   // destroyed during frame 1
    d.AdvanceFrame();                       // frame 2
    d.Defer([&] { freed.push_back(2); });   // destroyed during frame 2
    d.AdvanceFrame();                       // frame 3
    d.CollectCompleted(0);                  // nothing is known to be finished
    EXPECT_TRUE(freed.empty());
    d.CollectCompleted(1);                  // the GPU finished frame 1
    ASSERT_EQ(freed.size(), 1u);
    EXPECT_EQ(freed[0], 1);
    d.CollectCompleted(1);                  // idempotent
    EXPECT_EQ(freed.size(), 1u);
    d.CollectCompleted(5);                  // everything up to frame 5 is done
    ASSERT_EQ(freed.size(), 2u);
    EXPECT_EQ(freed[1], 2);
    EXPECT_EQ(d.Pending(), 0u);
}

TEST(RHIDeferredDeletion, FenceModeDoesNotFreeByFrameCount) {
    rhi::DeferredDeletion d(2);
    int ran = 0;
    d.AdvanceFrame();
    d.Defer([&] { ++ran; });
    for (int i = 0; i < 10; ++i) d.AdvanceFrame(); // many frames pass, but no fence said "done"
    EXPECT_EQ(ran, 0);
    d.CollectCompleted(1);
    EXPECT_EQ(ran, 1);
}

TEST(RHIDeferredDeletion, FenceModeCallbackMayDeferAgain) {
    rhi::DeferredDeletion d(2);
    int ran = 0;
    d.AdvanceFrame();
    d.Defer([&] { ++ran; d.Defer([&] { ++ran; }); }); // the second item belongs to the current frame (1)
    d.CollectCompleted(1);
    EXPECT_EQ(ran, 2); // the new item is also due and runs in the same sweep, without invalidating the queue
}

// ---- formats -------------------------------------------------------------------------------------
TEST(RHIFormat, Helpers) {
    EXPECT_TRUE(rhi::IsDepthFormat(Format::Depth32Float));
    EXPECT_FALSE(rhi::IsDepthFormat(Format::RGBA8Unorm));
    EXPECT_TRUE(rhi::HasStencil(Format::Depth24Stencil8));
    EXPECT_TRUE(rhi::IsSrgbFormat(Format::BGRA8Srgb));
    EXPECT_EQ(rhi::FormatBytes(Format::RGBA8Unorm), 4u);
    EXPECT_EQ(rhi::FormatBytes(Format::RGBA16Float), 8u);
    EXPECT_EQ(rhi::FormatBytes(Format::RG16Float), 4u);
    EXPECT_EQ(rhi::FormatBytes(Format::R11G11B10Float), 4u);
    EXPECT_EQ(rhi::FormatBytes(Format::RGB10A2Unorm), 4u); // the HDR10 swapchain format
    EXPECT_STREQ(rhi::ToString(Format::RGB10A2Unorm), "RGB10A2Unorm");
    EXPECT_EQ(rhi::VertexFormatBytes(rhi::VertexFormat::Float32x3), 12u);
    EXPECT_EQ(rhi::IndexBytes(rhi::IndexType::UInt16), 2u);
    EXPECT_TRUE(rhi::HasFlag(rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst, rhi::BufferUsage::Vertex));
    EXPECT_FALSE(rhi::HasFlag(rhi::BufferUsage::Vertex, rhi::BufferUsage::Index));
}

// ---- Null device ----------------------------------------------------------------------------------
TEST(RHINullDevice, ResourcesAndDeferredDestroy) {
    rhi::Null::NullDevice dev({}, 2);
    rhi::BufferDesc bd; bd.size = 64; bd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
    auto b = dev.CreateBuffer(bd);
    ASSERT_TRUE(b.IsValid());
    EXPECT_EQ(dev.BufferCount(), 1u);
    EXPECT_EQ(dev.LiveGpuObjects(), 1u);

    dev.Destroy(b);
    EXPECT_EQ(dev.BufferCount(), 0u);          // the handle is dead at once...
    EXPECT_EQ(dev.LiveGpuObjects(), 1u);       // ...the GPU object lives on while frames may still use it
    EXPECT_EQ(dev.PendingDestroys(), 1u);
    dev.BeginFrame(); dev.EndFrame();
    EXPECT_EQ(dev.LiveGpuObjects(), 1u);
    dev.BeginFrame(); dev.EndFrame();
    EXPECT_EQ(dev.LiveGpuObjects(), 0u);
    EXPECT_EQ(dev.PendingDestroys(), 0u);
}

TEST(RHINullDevice, WaitIdleFlushesDeferred) {
    rhi::Null::NullDevice dev({}, 3);
    rhi::BufferDesc bd; bd.size = 16; bd.usage = rhi::BufferUsage::Vertex;
    dev.Destroy(dev.CreateBuffer(bd));
    EXPECT_EQ(dev.LiveGpuObjects(), 1u);
    dev.WaitIdle();
    EXPECT_EQ(dev.LiveGpuObjects(), 0u);
}

TEST(RHINullDevice, BufferAndTextureContents) {
    rhi::Null::NullDevice dev;
    rhi::BufferDesc bd; bd.size = 8; bd.usage = rhi::BufferUsage::CopyDst;
    auto b = dev.CreateBuffer(bd);
    const std::array<uint8_t, 3> payload{1, 2, 3};
    dev.WriteBuffer(b, 2, std::as_bytes(std::span<const uint8_t>(payload)));
    const auto* contents = dev.BufferContents(b);
    ASSERT_TRUE(contents != nullptr);
    ASSERT_EQ(contents->size(), 8u);
    EXPECT_EQ(std::to_integer<int>((*contents)[2]), 1);
    EXPECT_EQ(std::to_integer<int>((*contents)[4]), 3);
    EXPECT_EQ(std::to_integer<int>((*contents)[0]), 0);

    rhi::TextureDesc td; td.width = 2; td.height = 2; td.format = Format::RGBA8Unorm; td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    auto t = dev.CreateTexture(td, std::vector<std::byte>(16));
    EXPECT_EQ(dev.TextureBytesWritten(t), 16u);
}

TEST(RHINullDevice, FactoryBuildsNullAndRejectsMissingBackends) {
    EXPECT_TRUE(rhi::IsApiAvailable(rhi::GraphicsAPI::None));
    EXPECT_EQ(rhi::IsApiAvailable(rhi::GraphicsAPI::Vulkan), RHI_HAS_VULKAN != 0); // follows how the library was built
    auto dev = rhi::CreateDevice(rhi::GraphicsAPI::None, {}, nullptr);
    ASSERT_TRUE(dev != nullptr);
    EXPECT_EQ(dev->GetAPI(), rhi::GraphicsAPI::None);
    EXPECT_EQ(dev->FramesInFlight(), 2u);
    // A backend that is not built throws rhi::Error(BackendNotBuilt): asserted for every API, in every build
    // configuration, by FactoryTests.cpp.
    rhi::DeviceConfig cfg; cfg.enableValidation = true;
    auto validated = rhi::CreateDevice(rhi::GraphicsAPI::None, cfg, nullptr);
    EXPECT_TRUE(dynamic_cast<rhi::ValidationDevice*>(validated.get()) != nullptr);
    EXPECT_TRUE(dynamic_cast<rhi::Null::NullDevice*>(&validated->Unwrap()) != nullptr);
}

// ---- Null swapchain -------------------------------------------------------------------------------
TEST(RHINullSwapchain, AcquirePresentResizeSurfaceLoss) {
    rhi::Null::NullDevice dev;
    auto sc = dev.CreateSwapchain(nullptr, {640, 480, Format::BGRA8Srgb, true});
    EXPECT_TRUE(sc->IsSrgbEncoded());
    EXPECT_TRUE(sc->HasSurface());

    auto bb = sc->Acquire();
    ASSERT_TRUE(bb.has_value());
    EXPECT_EQ(bb->width, 640u);
    EXPECT_EQ(bb->height, 480u);
    EXPECT_EQ(bb->format, Format::BGRA8Srgb);
    sc->Present();
    EXPECT_EQ(static_cast<rhi::Null::NullSwapchain*>(sc.get())->PresentCount(), 1u);

    sc->Resize(320, 200);
    auto bb2 = sc->Acquire();
    ASSERT_TRUE(bb2.has_value());
    EXPECT_EQ(bb2->width, 320u);
    EXPECT_TRUE(bb2->texture != bb->texture);

    sc->OnSurfaceLost();
    EXPECT_FALSE(sc->HasSurface());
    EXPECT_FALSE(sc->Acquire().has_value()); // skipping a frame is not an error
    sc->OnSurfaceCreated();
    EXPECT_TRUE(sc->Acquire().has_value());

    sc->Resize(0, 0); // minimized
    EXPECT_FALSE(sc->Acquire().has_value());
    sc->Resize(640, 480);
    EXPECT_TRUE(sc->Acquire().has_value());
}

TEST(RHINullSwapchain, DestroyingSwapchainReleasesBackBuffer) {
    rhi::Null::NullDevice dev;
    {
        auto sc = dev.CreateSwapchain(nullptr, {64, 64, Format::BGRA8Unorm, true});
        EXPECT_EQ(dev.TextureCount(), 1u);
    }
    EXPECT_EQ(dev.TextureCount(), 0u);
}

// ---- Validation: descriptors ----------------------------------------------------------------------
TEST(RHIValidation, RejectsBadBuffersAndTextures) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    rhi::BufferDesc bd;
    EXPECT_FALSE(dev.CreateBuffer(bd).IsValid());
    EXPECT_TRUE(HasError(dev, "size is 0"));
    bd.size = 16;
    EXPECT_FALSE(dev.CreateBuffer(bd).IsValid());
    EXPECT_TRUE(HasError(dev, "no usage flags"));
    bd.usage = rhi::BufferUsage::Vertex;
    EXPECT_TRUE(dev.CreateBuffer(bd).IsValid());
    EXPECT_FALSE(dev.CreateBuffer(bd, std::vector<std::byte>(32)).IsValid());
    EXPECT_TRUE(HasError(dev, "larger than the buffer"));

    rhi::TextureDesc td;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    td.width = td.height = 8;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    td.format = Format::RGBA8Unorm;
    td.usage = rhi::TextureUsage::DepthStencil;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    EXPECT_TRUE(HasError(dev, "needs a depth format"));
    td.format = Format::Depth32Float;
    td.usage = rhi::TextureUsage::RenderTarget;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    EXPECT_TRUE(HasError(dev, "must use DepthStencil"));
    td.format = Format::RGBA8Unorm; td.usage = rhi::TextureUsage::Sampled; td.samples = 3;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    EXPECT_TRUE(HasError(dev, "unsupported sample count"));
    td.samples = 1; td.width = 100000;
    EXPECT_FALSE(dev.CreateTexture(td).IsValid());
    EXPECT_TRUE(HasError(dev, "maxTexture2D"));
    td.width = 8;
    EXPECT_FALSE(dev.CreateTexture(td, std::vector<std::byte>(10)).IsValid());
    EXPECT_TRUE(HasError(dev, "expected 256"));
}

TEST(RHIValidation, ThrowModeTurnsFirstErrorIntoException) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>(), true);
    EXPECT_THROW(dev.CreateBuffer({}), std::runtime_error);
}

TEST(RHIValidation, MessageHandlerReceivesErrors) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    std::vector<std::string> seen;
    dev.SetMessageHandler([&](const std::string& m) { seen.push_back(m); });
    dev.CreateBuffer({});
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0], dev.Errors()[0]);
}

TEST(RHIValidation, BindLayoutRules) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    rhi::BindLayoutDesc l;
    l.bindings = {{0, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, false, {}}, {0, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, false, {}}};
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "declared twice"));
    l.bindings = {{0, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, true, {}}};
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "dynamic offset"));
    l.bindings = {{0, rhi::BindingType::UniformBuffer, rhi::ShaderStage::None, false, {}}};
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "not visible"));
}

// ---- Phase 2 (bindless): the descriptor-indexing rules -----------------------------------------
// The Null device reports caps.bindless = false, so every bindless flag is refused loudly.
TEST(RHIValidation, BindlessFlagsRefusedWithoutCaps) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    rhi::BindLayoutDesc l;
    rhi::BindingDesc b;
    b.binding = 0;
    b.type = rhi::BindingType::SampledTexture;
    b.visibility = rhi::ShaderStage::Fragment;
    b.count = 16;              // a table-sized array...
    b.updateAfterBind = true;  // ...but the device has no descriptor indexing
    l.bindings = {b};
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "caps.bindless"));
}

TEST(RHIValidation, VariableCountMustBeAnArrayAndTheLastBinding) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    rhi::BindingDesc single;
    single.binding = 0;
    single.type = rhi::BindingType::SampledTexture;
    single.visibility = rhi::ShaderStage::Fragment;
    single.variableCount = true; // count == 1: not an array
    rhi::BindLayoutDesc l;
    l.bindings = {single};
    // the caps refusal dominates on a device without descriptor indexing (Null here): the
    // array/last-binding shape rules are validated on top of it on devices WITH bindless
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "caps.bindless"));

    rhi::BindingDesc early = single;
    early.count = 8;
    rhi::BindingDesc after = single;
    after.binding = 1;
    after.count = 8;
    l.bindings = {early, after}; // two variable bindings
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "caps.bindless"));

    rhi::BindingDesc filler;
    filler.binding = 0;
    filler.type = rhi::BindingType::UniformBuffer;
    filler.visibility = rhi::ShaderStage::Fragment;
    l.bindings = {after, filler}; // variableCount not last
    EXPECT_FALSE(dev.CreateBindLayout(l).IsValid());
    EXPECT_TRUE(HasError(dev, "caps.bindless"));
}

TEST(RHIValidation, BindGroupArrayElementRules) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    // a plain (non-array) layout with an array element given -> refused
    rhi::BindLayoutDesc l;
    rhi::BindingDesc b;
    b.binding = 0;
    b.type = rhi::BindingType::SampledTexture;
    b.visibility = rhi::ShaderStage::Fragment;
    l.bindings = {b};
    auto layout = dev.CreateBindLayout(l);
    ASSERT_TRUE(layout.IsValid());
    rhi::BindGroupDesc g;
    g.layout = layout;
    rhi::BindGroupEntry e;
    e.binding = 0;
    e.arrayElement = 3; // the binding declares count = 1: not an array
    g.entries = {e};
    EXPECT_FALSE(dev.CreateBindGroup(g).IsValid());
    EXPECT_TRUE(HasError(dev, "array element"));
}

TEST(RHIValidation, BindGroupMustMatchItsLayout) {
    Rig r;
    rhi::BindGroupDesc g;
    g.layout = r.materialLayout;
    EXPECT_FALSE(r.dev->CreateBindGroup(g).IsValid());
    EXPECT_TRUE(HasError(*r.val, "missing entry for binding 0"));

    g.entries = {{0, r.frameUbo, 0, 0, {}, {}}}; // buffer where a texture is expected
    EXPECT_FALSE(r.dev->CreateBindGroup(g).IsValid());
    EXPECT_TRUE(HasError(*r.val, "texture is not live"));

    g.entries = {{0, {}, 0, 0, r.albedo, {}}, {7, {}, 0, 0, r.albedo, {}}};
    EXPECT_FALSE(r.dev->CreateBindGroup(g).IsValid());
    EXPECT_TRUE(HasError(*r.val, "not part of the layout"));

    rhi::BindGroupDesc f;
    f.layout = r.frameLayout; // binding 1 is a static sampler: it must NOT get an entry
    f.entries = {{0, r.frameUbo, 0, 64, {}, {}}, {1, {}, 0, 0, {}, r.sampler}};
    EXPECT_FALSE(r.dev->CreateBindGroup(f).IsValid());
    EXPECT_TRUE(HasError(*r.val, "static sampler binding"));

    rhi::BufferDesc nouse; nouse.size = 256; nouse.usage = rhi::BufferUsage::Vertex; // no Uniform usage
    f.entries = {{0, r.dev->CreateBuffer(nouse), 0, 64, {}, {}}};
    EXPECT_FALSE(r.dev->CreateBindGroup(f).IsValid());
    EXPECT_TRUE(HasError(*r.val, "lacks the Uniform usage"));
}

TEST(RHIValidation, PipelineChecks) {
    Rig r;
    EXPECT_TRUE(r.pipeline.IsValid());
    EXPECT_TRUE(r.val->Errors().empty());

    rhi::RenderPipelineDesc pd;
    pd.vertex = r.fs; // wrong stage
    pd.fragment = r.fs; pd.layout = r.layout;
    pd.colorTargets = {rhi::ColorTargetState{Format::BGRA8Unorm}};
    EXPECT_FALSE(r.dev->CreateRenderPipeline(pd).IsValid());
    EXPECT_TRUE(HasError(*r.val, "vertex shader"));

    pd.vertex = r.vs;
    pd.vertexBuffers = {{16, rhi::VertexStep::PerVertex, {{0, rhi::VertexFormat::Float32x4, 8}}}}; // 8 + 16 > stride 16
    EXPECT_FALSE(r.dev->CreateRenderPipeline(pd).IsValid());
    EXPECT_TRUE(HasError(*r.val, "extends past the stride"));

    pd.vertexBuffers = {{32, rhi::VertexStep::PerVertex, {{0, rhi::VertexFormat::Float32x3, 0}, {0, rhi::VertexFormat::Float32x2, 12}}}};
    EXPECT_FALSE(r.dev->CreateRenderPipeline(pd).IsValid());
    EXPECT_TRUE(HasError(*r.val, "used twice"));

    pd.vertexBuffers.clear();
    pd.colorTargets = {rhi::ColorTargetState{Format::Depth32Float}};
    EXPECT_FALSE(r.dev->CreateRenderPipeline(pd).IsValid());
    EXPECT_TRUE(HasError(*r.val, "needs a colour format"));

    pd.colorTargets.clear();
    EXPECT_FALSE(r.dev->CreateRenderPipeline(pd).IsValid());
    EXPECT_TRUE(HasError(*r.val, "no colour target and no depth"));
}

// ---- Validation: lifetime & writes ----------------------------------------------------------------
TEST(RHIValidation, StaleAndDoubleDestroyAreReportedNotForwarded) {
    Rig r;
    rhi::BufferDesc bd; bd.size = 32; bd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
    auto b = r.dev->CreateBuffer(bd);
    const size_t before = r.null->BufferCount();
    r.dev->Destroy(b);
    EXPECT_EQ(r.null->BufferCount(), before - 1);
    EXPECT_TRUE(r.val->Errors().empty());
    r.dev->Destroy(b); // double destroy
    EXPECT_TRUE(HasError(*r.val, "already destroyed"));
    EXPECT_EQ(r.null->BufferCount(), before - 1); // the Null device never saw the second Destroy

    const std::array<uint8_t, 4> data{};
    r.dev->WriteBuffer(b, 0, std::as_bytes(std::span<const uint8_t>(data)));
    EXPECT_TRUE(HasError(*r.val, "WriteBuffer: not a live buffer"));
    r.dev->Destroy(BufferHandle{}); // null handle: silently ignored, like delete nullptr
}

TEST(RHIValidation, WriteBoundsAndUsage) {
    Rig r;
    rhi::BufferDesc bd; bd.size = 16; bd.usage = rhi::BufferUsage::Uniform; // no CopyDst
    auto nocopy = r.dev->CreateBuffer(bd);
    const std::vector<uint8_t> data(8, 1);
    r.dev->WriteBuffer(nocopy, 0, std::as_bytes(std::span<const uint8_t>(data)));
    EXPECT_TRUE(HasError(*r.val, "lacks the CopyDst"));

    r.val->ClearErrors();
    r.dev->WriteBuffer(r.frameUbo, 250, std::as_bytes(std::span<const uint8_t>(data))); // 250 + 8 > 256
    EXPECT_TRUE(HasError(*r.val, "into a 256 B buffer"));
    r.val->ClearErrors();
    r.dev->WriteBuffer(r.frameUbo, 248, std::as_bytes(std::span<const uint8_t>(data)));
    EXPECT_TRUE(r.val->Errors().empty());
    ASSERT_TRUE(r.null->BufferContents(r.frameUbo) != nullptr);
    EXPECT_EQ(std::to_integer<int>((*r.null->BufferContents(r.frameUbo))[248]), 1);

    r.dev->WriteTexture(r.albedo, std::as_bytes(std::span<const uint8_t>(data)));
    EXPECT_TRUE(HasError(*r.val, "expected 64"));
}

// ---- Validation: frame lifecycle ------------------------------------------------------------------
TEST(RHIValidation, FrameLifecycle) {
    Rig r;
    auto cmd = r.dev->CreateCommandList();
    r.dev->Submit(*cmd); // one-off work (uploads, mip generation) is legal outside a frame
    EXPECT_TRUE(r.val->Errors().empty());
    EXPECT_EQ(r.null->Submitted().size(), 1u);
    r.dev->EndFrame();
    EXPECT_TRUE(HasError(*r.val, "no frame is open"));
    r.dev->BeginFrame();
    r.dev->BeginFrame();
    EXPECT_TRUE(HasError(*r.val, "previous frame was not ended"));
    EXPECT_EQ(r.dev->FrameIndex(), 1u); // the second BeginFrame was not forwarded
    r.dev->EndFrame();
}

TEST(RHIValidation, SubmitWithOpenPassOrDebugGroupFails) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = r.swapchain->Acquire();
    ASSERT_TRUE(bb.has_value());
    auto cmd = r.dev->CreateCommandList();
    cmd->BeginRenderPass(r.Pass(*bb));
    r.dev->Submit(*cmd);
    EXPECT_TRUE(HasError(*r.val, "render pass is still open"));
    cmd->EndRenderPass();
    cmd->PushDebugGroup("x");
    r.dev->Submit(*cmd);
    EXPECT_TRUE(HasError(*r.val, "unbalanced"));
    cmd->PopDebugGroup();
    cmd->PopDebugGroup();
    EXPECT_TRUE(HasError(*r.val, "no matching PushDebugGroup"));
    r.dev->EndFrame();
}

// ---- Validation: command lists --------------------------------------------------------------------
TEST(RHIValidation, ValidFrameRecordsExpectedStreamAndNoErrors) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = r.swapchain->Acquire();
    ASSERT_TRUE(bb.has_value());
    auto cmd = r.dev->CreateCommandList();
    cmd->PushDebugGroup("forward");
    r.RecordValidFrame(*cmd, *bb, 3);
    cmd->PopDebugGroup();
    r.dev->Submit(*cmd);
    r.swapchain->Present();
    r.dev->EndFrame();

    EXPECT_TRUE(r.val->Errors().empty());
    ASSERT_EQ(r.null->Submitted().size(), 1u);
    const rhi::CommandStream& s = r.null->Submitted()[0];
    EXPECT_EQ(rhi::CountCommands<rhi::CmdBeginRenderPass>(s), 1u);
    EXPECT_EQ(rhi::CountCommands<rhi::CmdSetPipeline>(s), 1u);
    EXPECT_EQ(rhi::CountCommands<rhi::CmdDrawIndexed>(s), 3u);
    EXPECT_EQ(rhi::CountCommands<rhi::CmdEndRenderPass>(s), 1u);
    // 2 frame/material groups + 3 per-object groups
    EXPECT_EQ(rhi::CountCommands<rhi::CmdSetBindGroup>(s), 5u);
    // dynamic offsets travel with the command: 0, 256, 512 for the three per-object groups
    std::vector<uint32_t> offsets;
    for (const rhi::Command& c : s)
        if (auto* sb = std::get_if<rhi::CmdSetBindGroup>(&c); sb && sb->set == 2) offsets.push_back(sb->dynamicOffsets.at(0));
    ASSERT_EQ(offsets.size(), 3u);
    EXPECT_EQ(offsets[0], 0u);
    EXPECT_EQ(offsets[1], 256u);
    EXPECT_EQ(offsets[2], 512u);
}

TEST(RHIValidation, DrawNeedsPipelineBindGroupsAndBuffers) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = *r.swapchain->Acquire();
    auto cmd = r.dev->CreateCommandList();

    cmd->DrawIndexed(3); // outside a pass
    EXPECT_TRUE(HasError(*r.val, "must be called inside a render pass"));

    cmd->BeginRenderPass(r.Pass(bb));
    cmd->DrawIndexed(3);
    EXPECT_TRUE(HasError(*r.val, "no (live) pipeline"));

    cmd->SetPipeline(r.pipeline);
    cmd->DrawIndexed(3);
    EXPECT_TRUE(HasError(*r.val, "bind group for set 0 is not set"));

    cmd->SetBindGroup(0, r.frameGroup);
    cmd->SetBindGroup(1, r.materialGroup);
    const uint32_t off0 = 0;
    cmd->SetBindGroup(2, r.objectGroup, std::span<const uint32_t>(&off0, 1));
    cmd->DrawIndexed(3);
    EXPECT_TRUE(HasError(*r.val, "vertex buffer for slot 0 is not set"));

    cmd->SetVertexBuffer(0, r.vertexBuffer);
    cmd->DrawIndexed(3);
    EXPECT_TRUE(HasError(*r.val, "no index buffer set"));

    cmd->SetIndexBuffer(r.indexBuffer, rhi::IndexType::UInt32);
    cmd->DrawIndexed(37); // 37 * 4 B > 144 B
    EXPECT_TRUE(HasError(*r.val, "run past the end of the index buffer"));

    r.val->ClearErrors();
    cmd->DrawIndexed(36);
    EXPECT_TRUE(r.val->Errors().empty());
    cmd->EndRenderPass();
    r.dev->Submit(*cmd);
    r.dev->EndFrame();
    // only the one valid draw reached the backend
    EXPECT_EQ(rhi::CountCommands<rhi::CmdDrawIndexed>(r.null->Submitted()[0]), 1u);
}

TEST(RHIValidation, DynamicOffsetAlignmentAndRange) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = *r.swapchain->Acquire();
    auto cmd = r.dev->CreateCommandList();
    cmd->BeginRenderPass(r.Pass(bb));

    uint32_t off = 100; // not a multiple of 256
    cmd->SetBindGroup(2, r.objectGroup, std::span<const uint32_t>(&off, 1));
    EXPECT_TRUE(HasError(*r.val, "not a multiple of 256"));

    off = 256 * 8; // ring is 256 * 8 bytes: this slice starts at the end
    cmd->SetBindGroup(2, r.objectGroup, std::span<const uint32_t>(&off, 1));
    EXPECT_TRUE(HasError(*r.val, "runs past the end of the buffer"));

    off = 256 * 7; // last slice: 256 * 7 + 64 <= 2048
    r.val->ClearErrors();
    cmd->SetBindGroup(2, r.objectGroup, std::span<const uint32_t>(&off, 1));
    EXPECT_TRUE(r.val->Errors().empty());

    cmd->SetBindGroup(2, r.objectGroup); // forgot the dynamic offset
    EXPECT_TRUE(HasError(*r.val, "expects 1 dynamic offsets, got 0"));
    cmd->EndRenderPass();
    r.dev->EndFrame();
}

TEST(RHIValidation, PipelineMustMatchRenderPassFormats) {
    Rig r;
    // an sRGB swapchain while the pipeline was built for BGRA8Unorm
    auto sc = r.dev->CreateSwapchain(nullptr, {64, 64, Format::BGRA8Srgb, true});
    r.dev->BeginFrame();
    auto bb = *sc->Acquire();
    rhi::TextureDesc dd; dd.width = 64; dd.height = 64; dd.format = Format::Depth32Float; dd.usage = rhi::TextureUsage::DepthStencil;
    auto d = r.dev->CreateTexture(dd);

    auto cmd = r.dev->CreateCommandList();
    rhi::RenderPassDesc p;
    p.colors[0].target = bb.texture; p.colorCount = 1; p.depth.target = d;
    cmd->BeginRenderPass(p);
    cmd->SetPipeline(r.pipeline);
    EXPECT_TRUE(HasError(*r.val, "colour target 0 is BGRA8Unorm, the pass attachment is BGRA8Srgb"));
    cmd->EndRenderPass();

    // no depth attachment in the pass while the pipeline expects one
    rhi::RenderPassDesc nodepth;
    nodepth.colors[0].target = bb.texture; nodepth.colorCount = 1;
    cmd->BeginRenderPass(nodepth);
    cmd->SetPipeline(r.pipeline);
    EXPECT_TRUE(HasError(*r.val, "depth format Depth32Float does not match the pass"));
    cmd->EndRenderPass();
    r.dev->EndFrame();
}

TEST(RHIValidation, RenderPassAttachmentRules) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = *r.swapchain->Acquire();
    auto cmd = r.dev->CreateCommandList();

    cmd->BeginRenderPass(rhi::RenderPassDesc{});
    EXPECT_TRUE(HasError(*r.val, "no attachments"));
    cmd->EndRenderPass();

    rhi::RenderPassDesc p;
    p.colors[0].target = r.albedo; p.colorCount = 1; // Sampled-only texture
    cmd->BeginRenderPass(p);
    EXPECT_TRUE(HasError(*r.val, "lacks the RenderTarget usage"));
    cmd->SetPipeline(r.pipeline); // inside an invalid pass: dropped silently, no cascade of errors
    cmd->EndRenderPass();

    rhi::TextureDesc small; small.width = 8; small.height = 8; small.format = Format::BGRA8Unorm; small.usage = rhi::TextureUsage::RenderTarget;
    auto other = r.dev->CreateTexture(small);
    rhi::RenderPassDesc mismatch;
    mismatch.colors[0].target = bb.texture; mismatch.colors[1].target = other; mismatch.colorCount = 2;
    cmd->BeginRenderPass(mismatch);
    EXPECT_TRUE(HasError(*r.val, "different sizes"));
    cmd->EndRenderPass();

    cmd->BeginRenderPass(r.Pass(bb));
    cmd->BeginRenderPass(r.Pass(bb));
    EXPECT_TRUE(HasError(*r.val, "already open"));
    cmd->EndRenderPass();
    cmd->EndRenderPass();
    EXPECT_TRUE(HasError(*r.val, "no render pass is open"));
    r.dev->EndFrame();
}

TEST(RHIValidation, CopyRules) {
    Rig r;
    r.dev->BeginFrame();
    auto bb = *r.swapchain->Acquire();
    auto cmd = r.dev->CreateCommandList();

    rhi::BufferDesc sd; sd.size = 64; sd.usage = rhi::BufferUsage::CopySrc; sd.name = "staging";
    auto staging = r.dev->CreateBuffer(sd);
    rhi::BufferDesc dd; dd.size = 64; dd.usage = rhi::BufferUsage::CopyDst; dd.name = "dst";
    auto dst = r.dev->CreateBuffer(dd);

    cmd->CopyBuffer(staging, dst, 64);
    EXPECT_TRUE(r.val->Errors().empty());
    cmd->CopyBuffer(staging, dst, 65);
    EXPECT_TRUE(HasError(*r.val, "range out of bounds"));
    cmd->CopyBuffer(dst, staging, 8);
    EXPECT_TRUE(HasError(*r.val, "source lacks the CopySrc"));

    rhi::TextureCopy tc; tc.width = 4; tc.height = 4;
    cmd->CopyBufferToTexture(staging, r.albedo, tc); // 4x4 RGBA8 = 64 B
    EXPECT_TRUE(r.val->Errors().size() == 2u);
    tc.width = 5;
    cmd->CopyBufferToTexture(staging, r.albedo, tc);
    EXPECT_TRUE(HasError(*r.val, "region outside the mip level"));

    cmd->BeginRenderPass(r.Pass(bb));
    cmd->CopyBuffer(staging, dst, 8);
    EXPECT_TRUE(HasError(*r.val, "not allowed inside a render pass"));
    cmd->EndRenderPass();
    r.dev->EndFrame();
}

TEST(RHIValidation, SwapchainBackBufferIsUsableButNotDestroyable) {
    Rig r;
    auto bb = r.swapchain->Acquire();
    ASSERT_TRUE(bb.has_value());
    r.dev->Destroy(bb->texture);
    EXPECT_TRUE(HasError(*r.val, "swapchain owns it"));

    r.val->ClearErrors();
    r.swapchain->Present();
    r.swapchain->Present(); // second Present without Acquire
    EXPECT_TRUE(HasError(*r.val, "no successful Acquire"));

    // after Resize the old back buffer handle is no longer a valid attachment
    auto old = r.swapchain->Acquire();
    r.swapchain->Resize(400, 300);
    r.dev->BeginFrame();
    auto cmd = r.dev->CreateCommandList();
    rhi::RenderPassDesc p; p.colors[0].target = old->texture; p.colorCount = 1;
    r.val->ClearErrors();
    cmd->BeginRenderPass(p);
    EXPECT_TRUE(HasError(*r.val, "not a live texture"));
    cmd->EndRenderPass();
    r.dev->EndFrame();
}

TEST(RHIValidation, RecordNativeReachesBackend) {
    Rig r;
    r.dev->BeginFrame();
    auto cmd = r.dev->CreateCommandList();
    int calls = 0;
    rhi::GraphicsAPI seen = rhi::GraphicsAPI::Vulkan;
    cmd->RecordNative([&](const rhi::NativeCommandContext& c) { ++calls; seen = c.api; });
    r.dev->Submit(*cmd);
    r.dev->EndFrame();
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(seen, rhi::GraphicsAPI::None);
    EXPECT_EQ(rhi::CountCommands<rhi::CmdNative>(r.null->Submitted()[0]), 1u);
}

TEST(RHIValidation, ManyFramesDeferredDestroyKeepsGpuObjectCountBounded) {
    Rig r;
    const size_t baseline = r.null->LiveGpuObjects();
    for (int frame = 0; frame < 50; ++frame) {
        r.dev->BeginFrame();
        rhi::BufferDesc bd; bd.size = 64; bd.usage = rhi::BufferUsage::Uniform;
        auto temp = r.dev->CreateBuffer(bd);
        r.dev->Destroy(temp);
        r.dev->EndFrame();
        EXPECT_LE(r.null->LiveGpuObjects(), baseline + r.dev->FramesInFlight());
    }
    r.dev->WaitIdle();
    EXPECT_EQ(r.null->LiveGpuObjects(), baseline);
}

TEST(RHIFormat, MipLevelCount) {
    EXPECT_EQ(rhi::MipLevelCount(1, 1), 1u);
    EXPECT_EQ(rhi::MipLevelCount(2, 2), 2u);
    EXPECT_EQ(rhi::MipLevelCount(64, 64), 7u);
    EXPECT_EQ(rhi::MipLevelCount(1024, 512), 11u);
    EXPECT_EQ(rhi::MipLevelCount(100, 30), 7u);
}

TEST(RHIValidation, GenerateMipmapsRules) {
    Rig r;
    auto cmd = r.dev->CreateCommandList();
    rhi::TextureDesc td; td.width = 16; td.height = 16; td.mipLevels = rhi::MipLevelCount(16, 16); td.format = Format::RGBA8Unorm;
    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc | rhi::TextureUsage::CopyDst; td.name = "mips";
    auto ok = r.dev->CreateTexture(td);
    cmd->GenerateMipmaps(ok);
    EXPECT_TRUE(r.val->Errors().empty());

    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst; td.name = "nosrc";
    cmd->GenerateMipmaps(r.dev->CreateTexture(td));
    EXPECT_TRUE(HasError(*r.val, "Sampled, CopySrc and CopyDst"));
    cmd->GenerateMipmaps(r.albedo); // single mip, and missing usages
    EXPECT_TRUE(r.val->Errors().size() >= 2u);

    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc | rhi::TextureUsage::CopyDst; td.mipLevels = 1; td.name = "flat";
    r.val->ClearErrors();
    cmd->GenerateMipmaps(r.dev->CreateTexture(td));
    EXPECT_TRUE(HasError(*r.val, "single mip level"));

    r.dev->BeginFrame();
    auto bb = *r.swapchain->Acquire();
    cmd->BeginRenderPass(r.Pass(bb));
    cmd->GenerateMipmaps(ok);
    EXPECT_TRUE(HasError(*r.val, "not allowed inside a render pass"));
    cmd->EndRenderPass();
    r.dev->EndFrame();
    r.dev->Submit(*cmd);
    EXPECT_EQ(rhi::CountCommands<rhi::CmdGenerateMipmaps>(r.null->Submitted()[0]), 1u);
}

TEST(RHIValidation, SamplerAnisotropyNeedsLinearFilters) {
    rhi::ValidationDevice dev(std::make_unique<rhi::Null::NullDevice>());
    rhi::SamplerDesc sd;
    sd.maxAnisotropy = 16.0f;
    EXPECT_TRUE(dev.CreateSampler(sd).IsValid()); // all Linear: fine
    sd.magFilter = rhi::FilterMode::Nearest;      // the pixel-art sampler + anisotropy: WebGPU rejects it, some Vulkan drivers ignore Nearest
    EXPECT_FALSE(dev.CreateSampler(sd).IsValid());
    EXPECT_TRUE(HasError(dev, "needs Linear min, mag AND mip filters"));
    sd.maxAnisotropy = 1.0f;
    EXPECT_TRUE(dev.CreateSampler(sd).IsValid());
    sd.maxAnisotropy = 32.0f;
    EXPECT_FALSE(dev.CreateSampler(sd).IsValid());
}

TEST(RHIValidation, WriteAndCopyAlignment) {
    Rig r;
    const std::vector<uint8_t> data(8, 1);
    r.dev->WriteBuffer(r.frameUbo, 2, std::as_bytes(std::span<const uint8_t>(data)));
    EXPECT_TRUE(HasError(*r.val, "not a multiple of 4"));
    r.val->ClearErrors();
    const std::vector<uint8_t> odd(5, 1);
    r.dev->WriteBuffer(r.frameUbo, 4, std::as_bytes(std::span<const uint8_t>(odd))); // ends mid-buffer on byte 9: the backend would clobber 3 neighbours
    EXPECT_TRUE(HasError(*r.val, "end on a 4-byte boundary or at the end of the buffer"));
    r.val->ClearErrors();
    r.dev->WriteBuffer(r.frameUbo, 256 - 5 - 3 + 3, std::as_bytes(std::span<const uint8_t>(odd)).subspan(0, 0)); // empty write is harmless
    r.val->ClearErrors();
    rhi::BufferDesc oddBuffer; oddBuffer.size = 13; oddBuffer.usage = rhi::BufferUsage::CopyDst; // 13-byte buffer
    auto ob = r.dev->CreateBuffer(oddBuffer);
    r.dev->WriteBuffer(ob, 8, std::as_bytes(std::span<const uint8_t>(odd)));            // 8 + 5 == 13: ends at the end of the buffer: fine
    EXPECT_TRUE(r.val->Errors().empty());

    rhi::BufferDesc sd; sd.size = 64; sd.usage = rhi::BufferUsage::CopySrc;
    rhi::BufferDesc dd; dd.size = 64; dd.usage = rhi::BufferUsage::CopyDst;
    auto src = r.dev->CreateBuffer(sd);
    auto dst = r.dev->CreateBuffer(dd);
    auto cmd = r.dev->CreateCommandList();
    cmd->CopyBuffer(src, dst, 10);
    EXPECT_TRUE(HasError(*r.val, "multiples of 4"));
    r.val->ClearErrors();
    cmd->CopyBuffer(src, dst, 16, 4, 8);
    EXPECT_TRUE(r.val->Errors().empty());
}

TEST(RHIValidation, CopyBufferToTextureRowPitchAlignment) {
    Rig r;
    r.null->MutableCaps().copyRowPitchAlignment = 256; // behave like WebGPU
    rhi::BufferDesc bd; bd.size = 2048; bd.usage = rhi::BufferUsage::CopySrc; bd.name = "staging";
    auto staging = r.dev->CreateBuffer(bd);
    auto cmd = r.dev->CreateCommandList();

    rhi::TextureCopy tc; tc.width = 4; tc.height = 4; // 16 B rows: tightly packed is NOT a multiple of 256
    cmd->CopyBufferToTexture(staging, r.albedo, tc);
    EXPECT_TRUE(HasError(*r.val, "must be a multiple of 256"));

    r.val->ClearErrors();
    tc.bytesPerRow = 256; // padded rows: fine
    cmd->CopyBufferToTexture(staging, r.albedo, tc);
    EXPECT_TRUE(r.val->Errors().empty());

    tc.bytesPerRow = 0; tc.height = 1; // a single row is exempt
    cmd->CopyBufferToTexture(staging, r.albedo, tc);
    EXPECT_TRUE(r.val->Errors().empty());
}
