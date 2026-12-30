// Phases 4-6: robustness, performance and diagnostics — everything testable without a GPU.
// Phase 4: device loss (fault injection), the shutdown leak report, frames-in-flight deletion.
// Phase 5: per-frame counters (GL skip counters live in GLBackendTests' fake; the device stats
//          contract itself is checked here), staging-ring cursor math.
// Phase 6: command-trace grammar (the frame dump format), recent-frame traces.
#include "RHI/Device.hpp"

#include "RHI/CommandStream.hpp"
#include "RHI/null/NullDevice.hpp"
#include "RHI/Validation.hpp"
#include <algorithm>
#include <gtest/gtest.h>

using namespace rhi;

namespace {
    // A device + validation wrapper, the standard test rig.
    struct Rig {
        std::unique_ptr<Null::NullDevice> null;
        ValidationDevice* validation = nullptr;
        Rig() : null(std::make_unique<Null::NullDevice>()) {}
    };
}

// ---- Phase 4: fault injection -----------------------------------------------------------------------
TEST(Phase45, InjectedDeviceLossSkipsFramesWithoutCrashing) {
    Rig rig;
    auto cmd = rig.null->CreateCommandList();
    cmd->BeginRenderPass(RenderPassDesc{});
    cmd->Draw(3);
    cmd->EndRenderPass();
    rig.null->BeginFrame();
    rig.null->Submit(*cmd);
    ASSERT_FALSE(rig.null->Submitted().empty());

    rig.null->InjectDeviceLossForTesting(); // the fault-injection hook (Phase 4 task 1)
    EXPECT_TRUE(rig.null->IsDeviceLost());
    auto cmd2 = rig.null->CreateCommandList();
    cmd2->BeginRenderPass(RenderPassDesc{});
    cmd2->Draw(3);
    cmd2->EndRenderPass();
    rig.null->BeginFrame();
    rig.null->Submit(*cmd2); // a lost device swallows the frame
    EXPECT_EQ(rig.null->Submitted().size(), 1u); // still only the first stream
    // Swapchain acquire skips too (the app loop must stay alive).
    auto swapchain = rig.null->CreateSwapchain(nullptr, {});
    EXPECT_FALSE(swapchain->Acquire().has_value());
}

TEST(Phase45, LeakReportListsLiveResourcesAndClearsOnDestroy) {
    Rig rig;
    BufferDesc b; b.size = 256; b.usage = BufferUsage::Uniform; b.name = "ring.ubo";
    TextureDesc t; t.width = 64; t.height = 64; t.usage = TextureUsage::Sampled; t.name = "atlas";
    BufferHandle bh = rig.null->CreateBuffer(b);
    TextureHandle th = rig.null->CreateTexture(t);
    ASSERT_TRUE(bh && th);
    std::vector<std::string> live = rig.null->DescribeLiveResources();
    ASSERT_EQ(live.size(), 2u);
    EXPECT_NE(std::find_if(live.begin(), live.end(), [](const std::string& s) { return s.find("ring.ubo") != std::string::npos; }), live.end());
    rig.null->Destroy(bh);
    rig.null->Destroy(th);
    rig.null->WaitIdle(); // flush deferred releases
    EXPECT_TRUE(rig.null->DescribeLiveResources().empty()); // clean shutdown: no report
}

TEST(Phase45, DeferredDeletionTiesToFramesInFlight) {
    Rig rig; // framesInFlight = 2 (the Null default, same as the Vulkan backend)
    BufferDesc d; d.size = 16; d.usage = BufferUsage::Uniform;
    BufferHandle h = rig.null->CreateBuffer(d);
    const size_t before = rig.null->LiveGpuObjects();
    rig.null->Destroy(h);
    EXPECT_EQ(rig.null->LiveGpuObjects(), before); // still "on the GPU": frame N+1 may read it
    rig.null->BeginFrame(); rig.null->EndFrame();
    EXPECT_EQ(rig.null->LiveGpuObjects(), before); // one frame: not yet
    rig.null->BeginFrame(); rig.null->EndFrame();
    EXPECT_EQ(rig.null->LiveGpuObjects(), before - 1); // two frames later: released
}

// ---- Phase 6: traces ---------------------------------------------------------------------------------
TEST(Phase45, TraceGrammarIsOneLinePerCommand) {
    Rig rig;
    auto cmd = rig.null->CreateCommandList();
    RenderPassDesc pass; pass.name = "Forward";
    cmd->BeginRenderPass(pass);
    cmd->PushDebugGroup("objects");
    cmd->SetViewport(Viewport{0, 0, 100, 100, 0, 1});
    cmd->Draw(36, 2);
    cmd->PopDebugGroup();
    cmd->EndRenderPass();
    rig.null->BeginFrame();
    rig.null->Submit(*cmd);
    const std::vector<std::string> trace = rig.null->RecentFrameTraces();
    ASSERT_FALSE(trace.empty());
    EXPECT_EQ(trace[0], "BeginRenderPass 'Forward'");
    EXPECT_NE(std::find(trace.begin(), trace.end(), "PushDebugGroup 'objects'"), trace.end());
    EXPECT_EQ(trace[2], "SetViewport");
    EXPECT_EQ(trace[3], "Draw 36 x2");
    EXPECT_EQ(trace[4], "PopDebugGroup");
    EXPECT_EQ(trace.back(), "EndRenderPass");
}

TEST(Phase45, ValidationForwardsLossAndTraceApi) {
    auto null = std::make_unique<Null::NullDevice>();
    Null::NullDevice* inner = null.get();
    ValidationDevice validation(std::move(null));
    EXPECT_FALSE(validation.IsDeviceLost());
    inner->InjectDeviceLossForTesting();
    EXPECT_TRUE(validation.IsDeviceLost()); // forwarded through the decorator
    EXPECT_TRUE(validation.RecentFrameTraces().empty()); // forwarded, empty without submits
}

// ---- Phase 5: the stats contract ----------------------------------------------------------------------
TEST(Phase45, StatsReportResourceCountsAndFrameIndex) {
    Rig rig;
    BufferDesc b; b.size = 128; b.usage = BufferUsage::Uniform;
    rig.null->CreateBuffer(b);
    rig.null->BeginFrame();
    const DeviceStats s = rig.null->GetStats();
    EXPECT_EQ(s.buffers, 1u);
    EXPECT_GE(s.frameIndex, 1u);
    EXPECT_EQ(s.gpuMemoryBudget, 0u); // Null reports no driver budget: the overlay falls back
}
