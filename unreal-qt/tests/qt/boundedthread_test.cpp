/// @file boundedthread_test.cpp
/// @brief A worker its owner stops with a bounded wait (platform/boundedthread.h): one that ends is joined, one stuck
/// in a call that cannot be interrupted is let go at the deadline and ends later on what it keeps alive itself.

#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "_helpers/testwaithelper.h"
#include "platform/boundedthread.h"

namespace
{
/// What a worker uses: kept alive by the worker's own reference, as the timed GL presenter's state
struct Work
{
    std::mutex mutex;
    std::condition_variable cv;
    bool release = false;
    std::atomic<bool> entered{false};

    /// A call that cannot be interrupted: it returns only when the test says so
    void Block()
    {
        entered = true;
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return release; });
    }

    void Release()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            release = true;
        }
        cv.notify_all();
    }
};
}  // namespace

TEST(BoundedThread_Test, AWorkerThatEndsIsJoined)
{
    auto work = std::make_shared<Work>();
    BoundedThread thread;
    thread.Start([work] { work->entered = true; });
    EXPECT_TRUE(thread.JoinFor(std::chrono::seconds(5)));
    EXPECT_FALSE(thread.Joinable());
    EXPECT_TRUE(work->entered);
}

TEST(BoundedThread_Test, NothingStartedIsJoinedAtOnce)
{
    BoundedThread thread;
    EXPECT_TRUE(thread.JoinFor(std::chrono::nanoseconds(0)));
}

TEST(BoundedThread_Test, AStuckWorkerIsLetGoAndEndsLaterOnWhatItKeeps)
{
    std::weak_ptr<Work> watch;
    std::shared_ptr<Work> control;
    auto finished = std::make_shared<std::atomic<bool>>(false);
    {
        auto work = std::make_shared<Work>();
        watch = work;
        control = work;
        BoundedThread thread;
        thread.Start([work, finished] {
            work->Block();
            *finished = true;
        });
        work.reset();
        ASSERT_TRUE(TestWait::For([&] { return control->entered.load(); }));
        // The owner's wait ends at its deadline with the worker still inside the call
        EXPECT_FALSE(thread.JoinFor(std::chrono::milliseconds(20)));
        EXPECT_FALSE(thread.Joinable());
        EXPECT_FALSE(*finished);
    }  // the owner is gone; the worker still holds its state
    control->Release();
    control.reset();
    ASSERT_TRUE(TestWait::For([&] { return watch.expired(); })) << "the let-go worker did not end";
    EXPECT_TRUE(*finished);
}
