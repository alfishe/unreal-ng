#pragma once

// Serial strands: work queued under a key runs on that key's own thread, one item at a time, in the order queued.
// The WebAPI runs the short time-travel verbs of an emulator here (ttd_api.cpp, RespondTTD): they take the session's
// control lock, and on one of drogon's two HTTP workers a verb waiting for it (a find-event holds it for seconds)
// stalled every request and socket of every client on that worker; with both workers waiting the whole API stopped
// answering, pings included, and a client (TTD Studio) dropped the connection and could not get back in. A strand per
// emulator keeps the order of one client's calls (a bookmark added, then the list read) and lets another emulator's
// calls run beside it.
//
// A strand's thread ends after `idle` without work and is joined by the next Run or by the destructor, so an idle
// server holds no strand threads; the destructor runs what is still queued (each item answers its caller) and joins.
// The work keeps the asker's operation source (coordinator::SetThreadSource), as LongCallPool does.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "emulator/coordinator/machineop.h"

class SerialStrands
{
public:
    static SerialStrands& Instance()
    {
        static SerialStrands strands;
        return strands;
    }

    explicit SerialStrands(std::chrono::milliseconds idle = std::chrono::seconds(2)) : _idle(idle) {}

    /// Queue `work` on the strand of `key`, starting the strand's thread when it has none
    void Run(const std::string& key, std::function<void()> work)
    {
        std::vector<std::thread> finished;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            finished.swap(_finished);
            std::unique_ptr<Strand>& strand = _strands[key];
            const bool start = !strand;
            if (start)
                strand = std::make_unique<Strand>();
            strand->queue.push_back([source = coordinator::CurrentSource(), work = std::move(work)]() {
                const coordinator::SourceScope scope(source);
                work();
            });
            if (start)
                strand->thread = std::thread([this, key]() { Loop(key); });
            else
                strand->ready.notify_one();
        }
        for (std::thread& thread : finished)
            thread.join();
    }

    /// Strands with a thread now (the ones with work or idle less than `idle`)
    size_t ActiveStrands() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _strands.size();
    }

    ~SerialStrands()
    {
        std::vector<std::thread> threads;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stopping = true;
            for (auto& [key, strand] : _strands)
                strand->ready.notify_all();
        }
        // A strand leaves the map when its queue is empty: wait for every one to finish
        std::unique_lock<std::mutex> lock(_mutex);
        _gone.wait(lock, [this]() { return _strands.empty(); });
        threads.swap(_finished);
        lock.unlock();
        for (std::thread& thread : threads)
            thread.join();
    }

    SerialStrands(const SerialStrands&) = delete;
    SerialStrands& operator=(const SerialStrands&) = delete;

private:
    struct Strand
    {
        std::deque<std::function<void()>> queue;
        std::condition_variable ready;
        std::thread thread;
    };

    void Loop(const std::string& key)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        Strand* strand = _strands[key].get();
        for (;;)
        {
            if (strand->queue.empty() && !_stopping)
                strand->ready.wait_for(lock, _idle, [&]() { return _stopping || !strand->queue.empty(); });
            if (strand->queue.empty())
            {
                // Idle (or stopping) with nothing left: leave; the next Run or the destructor joins the thread
                _finished.push_back(std::move(strand->thread));
                _strands.erase(key);
                _gone.notify_all();
                return;
            }
            std::function<void()> work = std::move(strand->queue.front());
            strand->queue.pop_front();
            lock.unlock();
            work();
            work = nullptr;  // what the work captured goes before the next item, not after it
            lock.lock();
        }
    }

    const std::chrono::milliseconds _idle;
    mutable std::mutex _mutex;
    std::condition_variable _gone;
    std::map<std::string, std::unique_ptr<Strand>> _strands;
    std::vector<std::thread> _finished;
    bool _stopping = false;
};
