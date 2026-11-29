#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

/// A worker thread its owner stops with a bounded wait. A worker stuck in a call that cannot be interrupted (the timed
/// GL swap's glXWaitForSbcOML has no timeout, a swap may wait for a display that is off) is let go after the wait
/// instead of holding the owner, the GUI thread, for good: the body keeps what it uses alive itself (a shared_ptr
/// captured), since it may end after its owner is gone.
class BoundedThread
{
public:
    BoundedThread() = default;
    BoundedThread(const BoundedThread&) = delete;
    BoundedThread& operator=(const BoundedThread&) = delete;

    /// Never joins: a worker still running when the object goes is let go
    ~BoundedThread()
    {
        if (_thread.joinable())
            _thread.detach();
    }

    template <typename Body>
    void Start(Body body)
    {
        _ended = std::make_shared<Ended>();
        _thread = std::thread([ended = _ended, body = std::move(body)]() mutable {
            body();
            {
                std::lock_guard<std::mutex> lock(ended->mutex);
                ended->done = true;
            }
            ended->cv.notify_all();
        });
    }

    bool Joinable() const { return _thread.joinable(); }

    /// The worker ended within `timeout` and is joined (true; also when none was started), or it still runs and is let
    /// go (false). The caller has told it to stop before.
    bool JoinFor(std::chrono::nanoseconds timeout)
    {
        if (!_thread.joinable())
            return true;
        if (_thread.get_id() == std::this_thread::get_id())
        {
            _thread.detach();
            return false;
        }
        bool done = false;
        {
            std::unique_lock<std::mutex> lock(_ended->mutex);
            done = _ended->cv.wait_for(lock, timeout, [&] { return _ended->done; });
        }
        if (done)
            _thread.join();
        else
            _thread.detach();
        return done;
    }

private:
    struct Ended
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    std::shared_ptr<Ended> _ended;
    std::thread _thread;
};
