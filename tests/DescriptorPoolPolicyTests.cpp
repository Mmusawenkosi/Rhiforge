#include <gtest/gtest.h>

#include "RHI/DescriptorPoolPolicy.hpp"

using namespace rhi;

TEST(DescriptorPoolBook, FillsOnePoolThenStartsAnother) {
    DescriptorPoolBook book(4);
    bool create = false;
    EXPECT_EQ(book.Acquire(create), 0u);
    EXPECT_TRUE(create);
    for (int i = 0; i < 3; ++i) { EXPECT_EQ(book.Acquire(create), 0u); EXPECT_FALSE(create); }
    EXPECT_EQ(book.Acquire(create), 1u); // pool 0 is full
    EXPECT_TRUE(create);
    EXPECT_EQ(book.PoolCount(), 2u);
    EXPECT_EQ(book.LiveSets(), 5u);
}

TEST(DescriptorPoolBook, FreedSetsMakeRoomAgain) {
    DescriptorPoolBook book(2);
    bool create = false, destroy = false;
    const uint32_t a = book.Acquire(create), b = book.Acquire(create);
    EXPECT_EQ(a, 0u); EXPECT_EQ(b, 0u);
    book.Release(a, destroy);                 // one slot free in pool 0
    EXPECT_FALSE(destroy);
    EXPECT_EQ(book.Acquire(create), 0u);      // reuses pool 0 instead of growing
    EXPECT_FALSE(create);
    EXPECT_EQ(book.PoolCount(), 1u);
}

TEST(DescriptorPoolBook, EmptiedPoolsAreDestroyedButOneSpareIsKept) {
    DescriptorPoolBook book(2, 1);
    bool create = false, destroy = false;
    std::vector<uint32_t> sets;
    for (int i = 0; i < 6; ++i) sets.push_back(book.Acquire(create)); // 3 pools of 2
    EXPECT_EQ(book.PoolCount(), 3u);

    int destroyed = 0;
    for (const uint32_t s : sets) { book.Release(s, destroy); destroyed += destroy ? 1 : 0; }
    EXPECT_EQ(destroyed, 2);                // 3 pools drained: 2 destroyed, 1 spare retained
    EXPECT_EQ(book.PoolCount(), 1u);
    EXPECT_EQ(book.LiveSets(), 0u);
}

TEST(DescriptorPoolBook, CreateDestroyLoopDoesNotThrashVkPools) {
    DescriptorPoolBook book(4, 1);
    bool create = false, destroy = false;
    int poolsCreated = 0, poolsDestroyed = 0;
    for (int i = 0; i < 1000; ++i) {
        const uint32_t s = book.Acquire(create);
        poolsCreated += create ? 1 : 0;
        book.Release(s, destroy);
        poolsDestroyed += destroy ? 1 : 0;
    }
    EXPECT_EQ(poolsCreated, 1);   // the single spare pool is reused every iteration
    EXPECT_EQ(poolsDestroyed, 0);
}

TEST(DescriptorPoolBook, RecyclesHolesAndIgnoresDoubleRelease) {
    DescriptorPoolBook book(1, 0); // one set per pool, no spare: every drained pool is destroyed
    bool create = false, destroy = false;
    const uint32_t a = book.Acquire(create), b = book.Acquire(create);
    EXPECT_NE(a, b);
    book.Release(a, destroy);
    EXPECT_TRUE(destroy);
    book.Release(a, destroy);                 // already gone: ignored, no underflow
    EXPECT_FALSE(destroy);
    EXPECT_EQ(book.LiveSets(), 1u);
    EXPECT_EQ(book.Acquire(create), a);       // the hole is recycled, not a new index
    EXPECT_TRUE(create);                      // ...and the caller must create a fresh VkDescriptorPool there
}

TEST(DescriptorPoolBook, StressKeepsAccountingConsistent) {
    DescriptorPoolBook book(8, 1);
    bool create = false, destroy = false;
    std::vector<uint32_t> live;
    uint32_t seed = 12345;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int i = 0; i < 20000; ++i) {
        if (live.empty() || (next() % 3) != 0) live.push_back(book.Acquire(create));
        else { const size_t k = next() % live.size(); book.Release(live[k], destroy); live[k] = live.back(); live.pop_back(); }
        ASSERT_EQ(book.LiveSets(), live.size());
        ASSERT_TRUE(book.PoolCount() * book.SetsPerPool() >= live.size());
    }
    for (const uint32_t s : live) book.Release(s, destroy);
    EXPECT_EQ(book.LiveSets(), 0u);
    EXPECT_LE(book.PoolCount(), 1u); // everything drained: only the spare is left
}

TEST(TransientPoolPlan, BumpsThroughPoolsAndTrimsAfterAQuietFrame) {
    TransientPoolPlan plan(3);
    bool create = false;
    for (int i = 0; i < 7; ++i) plan.Acquire(create); // 7 sets -> 3 pools (3+3+1)
    EXPECT_EQ(plan.PoolCount(), 3u);

    EXPECT_EQ(plan.Reset(), 0u); // the busy frame used all 3 pools: keep them
    EXPECT_EQ(plan.PoolCount(), 3u);

    plan.Acquire(create);        // a quiet frame: one set, pool 0 only
    EXPECT_FALSE(create);        // pool 0 survives the reset
    EXPECT_EQ(plan.Reset(), 2u); // pools 1 and 2 were idle all frame: destroy them
    EXPECT_EQ(plan.PoolCount(), 1u);
}

TEST(TransientPoolPlan, IndicesAreDenseAndCreatedExactlyOnce) {
    TransientPoolPlan plan(2);
    bool create = false;
    EXPECT_EQ(plan.Acquire(create), 0u); EXPECT_TRUE(create);
    EXPECT_EQ(plan.Acquire(create), 0u); EXPECT_FALSE(create);
    EXPECT_EQ(plan.Acquire(create), 1u); EXPECT_TRUE(create);
    plan.Reset();
    EXPECT_EQ(plan.Acquire(create), 0u); EXPECT_FALSE(create); // reused after the reset, not recreated
    EXPECT_EQ(plan.Acquire(create), 0u);
    EXPECT_EQ(plan.Acquire(create), 1u); EXPECT_FALSE(create); // pool 1 still exists from the previous frame
}

TEST(DescriptorPoolBook, AbandonForgetsAPoolThatCouldNotBeCreated) {
    DescriptorPoolBook book(4, 1);
    bool create = false;
    const uint32_t pool = book.Acquire(create);
    ASSERT_TRUE(create);
    book.Abandon(pool);                       // vkCreateDescriptorPool failed
    EXPECT_EQ(book.PoolCount(), 0u);
    EXPECT_EQ(book.LiveSets(), 0u);
    const uint32_t again = book.Acquire(create);
    EXPECT_EQ(again, pool);                   // the hole is recycled...
    EXPECT_TRUE(create);                      // ...and the caller is told to create the pool again
}

TEST(TransientPoolPlan, RollbackUndoesAFailedAcquire) {
    TransientPoolPlan plan(2);
    bool create = false;
    plan.Acquire(create);                     // pool 0 (new)
    plan.Acquire(create);
    EXPECT_EQ(plan.Acquire(create), 1u);      // pool 1 (new)
    EXPECT_TRUE(create);
    plan.Rollback();                          // creating pool 1 failed
    EXPECT_EQ(plan.PoolCount(), 1u);
    EXPECT_EQ(plan.Acquire(create), 1u);      // the next attempt asks for pool 1 again
    EXPECT_TRUE(create);
}
