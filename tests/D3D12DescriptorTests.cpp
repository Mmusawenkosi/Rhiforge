// The D3D12 descriptor bookkeeping (roadmap 1.2 - 1.5). No SDK needed.
#include <gtest/gtest.h>

#include "RHI/d3d12/D3D12Descriptors.hpp"

namespace {
    using namespace rhi::Dx12;

    TEST(D3D12Descriptors, ExhaustionFailsInsteadOfWrapping) {
        DescriptorAllocator a(1, 4);
        EXPECT_EQ(a.Allocate(), 1u);
        EXPECT_EQ(a.Allocate(), 2u);
        EXPECT_EQ(a.Allocate(), 3u);
        EXPECT_FALSE(a.Allocate());
        a.Free(2);
        EXPECT_EQ(a.Allocate(), 2u);
    }

    TEST(D3D12Descriptors, ChurnDoesNotLeak) {
        DescriptorAllocator a(1, 4096);
        for (int i = 0; i < 10000; ++i) {
            const auto one = a.Allocate();
            const auto mips = a.Allocate(12);
            ASSERT_TRUE(one && mips);
            a.Free(*one);
            a.Free(*mips, 12);
        }
        EXPECT_EQ(a.Used(), 0u);
        EXPECT_TRUE(a.Allocate(4095));
    }

    TEST(D3D12Descriptors, FreedNeighboursCoalesce) {
        DescriptorAllocator a(0, 9);
        const auto x = a.Allocate(3), y = a.Allocate(3), z = a.Allocate(3);
        ASSERT_TRUE(x && y && z);
        a.Free(*x, 3);
        a.Free(*z, 3);
        EXPECT_FALSE(a.Allocate(6));
        a.Free(*y, 3);
        EXPECT_EQ(a.Allocate(9), 0u);
    }

    TEST(D3D12Descriptors, RingNeverWrapsAndReportsOnce) {
        DescriptorRing r;
        r.Init(3);
        EXPECT_EQ(r.Allocate(), 1u);
        EXPECT_EQ(r.Allocate(), 2u);
        EXPECT_FALSE(r.Allocate());
        EXPECT_TRUE(r.ShouldReport());
        EXPECT_FALSE(r.ShouldReport());
        r.Reset();
        EXPECT_EQ(r.Allocate(), 1u);
    }
}
