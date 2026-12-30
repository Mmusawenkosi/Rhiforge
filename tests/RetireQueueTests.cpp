// SPDX-License-Identifier: Apache-2.0
#include "RHI/RetireQueue.hpp"

#include <gtest/gtest.h>

#include <memory>

namespace {
    std::shared_ptr<void> Tracked(int& released) {
        return std::shared_ptr<void>(nullptr, [&released](void*) { ++released; });
    }
}

TEST(RetireQueue, UnsealedItemsAreNeverCollected) {
    int released = 0;
    rhi::RetireQueue<std::shared_ptr<void>> queue;
    queue.Retire(Tracked(released));
    queue.Collect(UINT64_MAX);
    EXPECT_EQ(released, 0);
    EXPECT_EQ(queue.Pending(), 1u);
}

TEST(RetireQueue, ReleasesOnlyAfterItsFence) {
    int released = 0;
    rhi::RetireQueue<std::shared_ptr<void>> queue;
    queue.Retire(Tracked(released));
    queue.Seal(5);
    queue.Retire(Tracked(released));
    queue.Seal(9);
    queue.Collect(4);
    EXPECT_EQ(released, 0);
    queue.Collect(5);
    EXPECT_EQ(released, 1);
    queue.Collect(9);
    EXPECT_EQ(released, 2);
}

TEST(RetireQueue, DrainAllReleasesEverything) {
    int released = 0;
    rhi::RetireQueue<std::shared_ptr<void>> queue;
    queue.Retire(Tracked(released));
    queue.Seal(5);
    queue.Retire(Tracked(released));
    queue.DrainAll();
    EXPECT_EQ(released, 2);
    EXPECT_EQ(queue.Pending(), 0u);
}
