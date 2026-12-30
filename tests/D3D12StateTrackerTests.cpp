#include <gtest/gtest.h>

#include "RHI/d3d12/D3D12StateTracker.hpp"

namespace {
    using rhi::TextureHandle;
    using rhi::Dx12::ListStateTracker;

    constexpr uint32_t kCommon = 0, kTarget = 1, kSample = 2, kCopy = 3;
    const TextureHandle kTex = TextureHandle::Make(1, 1);

    TEST(D3D12StateTracker, FirstUseIsResolvedAtSubmitAgainstTheRealState) {
        ListStateTracker list;
        uint32_t global = kCommon;
        EXPECT_FALSE(list.Require(kTex, kCopy));
        global = kSample; // an upload reached the queue after recording
        const auto barriers = list.Resolve([&](TextureHandle) { return &global; });
        ASSERT_EQ(barriers.size(), 1u);
        EXPECT_EQ(barriers[0].before, kSample);
        EXPECT_EQ(barriers[0].after, kCopy);
        EXPECT_EQ(global, kCopy);
    }

    TEST(D3D12StateTracker, LaterChangesAreRecordedByTheListItself) {
        ListStateTracker list;
        EXPECT_FALSE(list.Require(kTex, kTarget));
        EXPECT_FALSE(list.Require(kTex, kTarget));
        const auto before = list.Require(kTex, kSample);
        ASSERT_TRUE(before);
        EXPECT_EQ(*before, kTarget);
        EXPECT_EQ(list.Current(kTex), kSample);
    }

    TEST(D3D12StateTracker, SubmitOrderNotRecordingOrderDecides) {
        ListStateTracker first, second;
        first.Require(kTex, kTarget);
        second.Require(kTex, kCopy);
        uint32_t global = kCommon;
        const auto global_of = [&](TextureHandle) { return &global; };
        EXPECT_EQ(second.Resolve(global_of).at(0).before, kCommon);
        EXPECT_EQ(first.Resolve(global_of).at(0).before, kCopy);
        EXPECT_EQ(global, kTarget);
    }

    TEST(D3D12StateTracker, DestroyedTexturesAndResubmitsProduceNothing) {
        ListStateTracker list;
        list.Require(kTex, kCopy);
        EXPECT_TRUE(list.Resolve([](TextureHandle) -> uint32_t* { return nullptr; }).empty());
        EXPECT_FALSE(list.Current(kTex));
    }

    TEST(D3D12StateTracker, BuffersAreTrackedLikeTextures) {
        using rhi::BufferHandle;
        using rhi::Dx12::BufferStateTracker;
        const BufferHandle buffer = BufferHandle::Make(3, 1);
        BufferStateTracker compute, graphics;
        compute.Require(buffer, kSample);        // first use: a UAV write in the compute list
        compute.Require(buffer, kTarget);
        graphics.Require(buffer, kCopy);         // the graphics list copies it afterwards
        uint32_t global = kCommon;
        const auto stateOf = [&](BufferHandle) { return &global; };
        EXPECT_EQ(compute.Resolve(stateOf).at(0).after, kSample);
        EXPECT_EQ(global, kTarget);
        const auto fix = graphics.Resolve(stateOf);
        ASSERT_EQ(fix.size(), 1u);
        EXPECT_EQ(fix[0].before, kTarget); // where the compute list left it
        EXPECT_EQ(fix[0].after, kCopy);
    }
}
