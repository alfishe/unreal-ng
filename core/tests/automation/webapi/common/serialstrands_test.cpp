#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../../../automation/webapi/src/common/serialstrands.h"
#include "_helpers/testwaithelper.h"

/// SerialStrands: the WebAPI's per-emulator queues for the time-travel verbs that take the session's control lock
/// (ttd_api.cpp, RespondTTD). One key's work runs in the order queued, another key's beside it; a strand's thread
/// ends when idle; what the work captured (drogon's answer callback) goes once it ran; the destructor runs what is
/// queued and joins

using namespace std::chrono_literals;

TEST(SerialStrands_Test, OneKeyRunsInTheOrderQueued)
{
    SerialStrands strands(5ms);
    constexpr int kItems = 2000;
    std::vector<int> order;
    order.reserve(kItems);
    std::atomic<int> done{0};
    for (int i = 0; i < kItems; ++i)
        strands.Run("emu", [i, &order, &done]() {
            order.push_back(i);  // one strand: never two items at once
            done.fetch_add(1);
        });
    ASSERT_TRUE(TestWait::ForAtLeast(done, kItems));
    for (int i = 0; i < kItems; ++i)
        ASSERT_EQ(order[i], i) << "item " << i;
}

TEST(SerialStrands_Test, AnotherKeyRunsWhileOneWaits)
{
    // The case that froze the API: a verb waiting for the control lock behind a find-event; another emulator's calls
    // (and its own later ones only after it) must not wait for it
    SerialStrands strands(5ms);
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<int> blockedStarted{0}, blockedDone{0}, behindDone{0}, otherDone{0};
    strands.Run("emu-a", [&, released]() {
        blockedStarted.fetch_add(1);
        released.wait();
        blockedDone.fetch_add(1);
    });
    strands.Run("emu-a", [&]() { behindDone.fetch_add(1); });
    for (int i = 0; i < 100; ++i)
        strands.Run("emu-b", [&]() { otherDone.fetch_add(1); });

    ASSERT_TRUE(TestWait::ForAtLeast(blockedStarted, 1));
    EXPECT_TRUE(TestWait::ForAtLeast(otherDone, 100)) << "emu-b waited for emu-a";
    EXPECT_EQ(behindDone.load(), 0) << "emu-a's second call overtook its first";
    release.set_value();
    EXPECT_TRUE(TestWait::ForAtLeast(behindDone, 1));
    EXPECT_EQ(blockedDone.load(), 1);
}

TEST(SerialStrands_Test, ThreadsEndWhenIdleAndComeBack)
{
    SerialStrands strands(2ms);
    std::atomic<int> done{0};
    constexpr int kKeys = 32;
    for (int k = 0; k < kKeys; ++k)
        for (int i = 0; i < 10; ++i)
            strands.Run("emu-" + std::to_string(k), [&]() { done.fetch_add(1); });
    ASSERT_TRUE(TestWait::ForAtLeast(done, kKeys * 10));
    EXPECT_TRUE(TestWait::For([&]() { return strands.ActiveStrands() == 0; })) << strands.ActiveStrands() << " left";

    // A key whose strand ended gets a new one
    strands.Run("emu-0", [&]() { done.fetch_add(1); });
    EXPECT_TRUE(TestWait::ForAtLeast(done, kKeys * 10 + 1));
    EXPECT_TRUE(TestWait::For([&]() { return strands.ActiveStrands() == 0; }));
}

TEST(SerialStrands_Test, WhatTheWorkCapturedGoesOnceItRan)
{
    // The work holds drogon's answer callback (and through it the request and the connection): kept past its run,
    // every call would leak them
    SerialStrands strands(1s);  // the strand stays: its queue, not its exit, must let go
    auto token = std::make_shared<int>(0);
    std::atomic<int> done{0};
    for (int i = 0; i < 100; ++i)
        strands.Run("emu", [token, &done]() { done.fetch_add(1); });
    ASSERT_TRUE(TestWait::ForAtLeast(done, 100));
    EXPECT_TRUE(TestWait::For([&]() { return token.use_count() == 1; })) << token.use_count() - 1 << " copies held";
    EXPECT_EQ(strands.ActiveStrands(), 1u);
}

TEST(SerialStrands_Test, TheDestructorRunsWhatIsQueuedAndJoins)
{
    auto token = std::make_shared<int>(0);
    std::atomic<int> started{0}, done{0};
    std::atomic<bool> go{false};
    {
        SerialStrands strands(1s);
        strands.Run("emu", [&, token]() {
            started.fetch_add(1);
            while (!go.load())
                std::this_thread::yield();
            done.fetch_add(1);
        });
        for (int i = 0; i < 50; ++i)
            strands.Run(i % 2 ? "emu" : "other", [&, token]() { done.fetch_add(1); });
        ASSERT_TRUE(TestWait::ForAtLeast(started, 1));
        go.store(true);
    }
    EXPECT_EQ(done.load(), 51) << "each queued item answers its caller";
    EXPECT_EQ(token.use_count(), 1);
}

TEST(SerialStrands_Test, RunRacingTheIdleExitLosesNothing)
{
    // idle 0: a strand leaves the moment its queue is empty, so a Run lands before, during or after the exit. Two
    // threads queue on the same key; every item must run once. The other side queues until this side is done
    // (bounded); this side waits for each of its items and then queues the next at once, racing the exit that follows
    // the item. Every second item it first holds the other side and waits for the strand to leave: that it leaves is
    // asserted, and the two sides then race to start the next one. Sampling the strand count between items instead
    // missed the short gap under load (26 of 4,400 runs at load 88)
    SerialStrands strands(0ms);
    constexpr int kMine = 30;
    constexpr int kOtherMax = 100000;
    std::atomic<int> done{0}, otherQueued{0};
    std::atomic<bool> otherStarted{false}, hold{false}, mineFinished{false};
    std::thread other([&]() {
        otherStarted.store(true);
        while (!mineFinished.load() && otherQueued.load() < kOtherMax)
        {
            strands.Run("emu", [&]() { done.fetch_add(1); });
            otherQueued.fetch_add(1);
            while (hold.load() && !mineFinished.load())
                std::this_thread::yield();
            std::this_thread::yield();
        }
    });
    ASSERT_TRUE(TestWait::For([&]() { return otherStarted.load(); }));
    std::atomic<int> mineDone{0};
    int left = 0;
    for (int i = 0; i < kMine; ++i)
    {
        if (i % 2 == 0)
        {
            hold.store(true);
            if (TestWait::For([&]() { return strands.ActiveStrands() == 0; }))
                ++left;
            hold.store(false);
        }
        strands.Run("emu", [&]() {
            done.fetch_add(1);
            mineDone.fetch_add(1);
        });
        if (!TestWait::ForAtLeast(mineDone, i + 1))
        {
            mineFinished.store(true);
            other.join();
            FAIL() << "item " << i << " lost";
        }
    }
    mineFinished.store(true);
    other.join();
    const int total = kMine + otherQueued.load();
    EXPECT_TRUE(TestWait::ForAtLeast(done, total)) << done.load() << " of " << total;
    EXPECT_EQ(done.load(), total) << "an item ran twice";
    EXPECT_TRUE(TestWait::For([&]() { return strands.ActiveStrands() == 0; }));
    EXPECT_EQ(left, kMine / 2) << "the strand stayed with its queue empty";
    EXPECT_GT(otherQueued.load(), 0);
}
