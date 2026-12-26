#include "stdafx.h"

#include "evedisplaylog.h"

#include <algorithm>

void EveDisplayLog::Start(size_t capacity)
{
    std::lock_guard lock(_mutex);
    _capacity = std::clamp<size_t>(capacity, 1, kMaxCapacity);
    ResetLocked();
    _on = true;
}

void EveDisplayLog::Stop()
{
    std::lock_guard lock(_mutex);
    _on = false;
}

void EveDisplayLog::Clear()
{
    std::lock_guard lock(_mutex);
    ResetLocked();
}

bool EveDisplayLog::IsOn() const
{
    std::lock_guard lock(_mutex);
    return _on;
}

void EveDisplayLog::ResetLocked()
{
    _ring.assign(_capacity, Entry{});
    _next = 0;
    _count = 0;
    _totals = Totals{};
    _seq = 0;
    _haveChangedApply = false;
    _lastChangedFrame = 0;
    _requestPending = false;
    _requestClock = 0;
}

void EveDisplayLog::Record(Entry entry)
{
    std::lock_guard lock(_mutex);
    if (!_on)
        return;
    entry.seq = ++_seq;
    entry.held = -1;
    entry.latencyClocks = -1;
    Totals& t = _totals;
    if (entry.kind == Kind::Requested)
    {
        t.requested[static_cast<size_t>(entry.source) % t.requested.size()]++;
        _requestPending = true;
        _requestClock = entry.clock;
    }
    else
    {
        t.applied++;
        t.hz = entry.hz;
        if (entry.mode == kModeLine)
            t.lineSwaps++;
        else if (entry.mode == kModeFrame)
            t.frameSwaps++;
        if (entry.unscanned)
            t.unscanned++;
        if (entry.midFrame)
            t.midFrame++;
        // A request's clock can be ahead of its apply (CMD_SWAP in firmware time): no latency then
        if (_requestPending && entry.source != Source::State && entry.clock >= _requestClock)
        {
            const uint64_t latency = entry.clock - _requestClock;
            entry.latencyClocks = static_cast<int64_t>(latency);
            t.latencyCount++;
            t.latencySum += latency;
            t.latencyMax = std::max(t.latencyMax, latency);
        }
        _requestPending = false;
        if (entry.changed)
        {
            t.changed++;
            // The first FT812 frame that shows the new list: a frame swap's is the next one (its chipFrame is
            // before the frame's increment), a line swap's the one being scanned
            const uint64_t shownFrom = entry.chipFrame + (entry.mode == kModeFrame && !entry.unscanned ? 1 : 0);
            if (_haveChangedApply && shownFrom >= _lastChangedFrame)
            {
                const uint64_t held = shownFrom - _lastChangedFrame;
                entry.held = static_cast<int64_t>(held);
                // Held 0: two lists in one FT812 frame (line swaps), counted with 1
                t.hold[std::clamp<uint64_t>(held, 1, kHoldBuckets) - 1]++;
                t.holdSum += held;
                t.holdCount++;
                if (held > t.holdMax)
                {
                    t.holdMax = held;
                    t.holdMaxSeq = entry.seq;
                }
            }
            _haveChangedApply = true;
            _lastChangedFrame = shownFrom;
        }
        else
            t.unchanged++;
    }
    t.events++;
    if (_count == _capacity)
        t.dropped++;
    else
        _count++;
    _ring[_next] = entry;
    _next = (_next + 1) % _capacity;
}

EveDisplayLog::Snapshot EveDisplayLog::GetSnapshot(size_t last) const
{
    std::lock_guard lock(_mutex);
    Snapshot snapshot;
    snapshot.on = _on;
    snapshot.capacity = _capacity;
    snapshot.totals = _totals;
    const size_t n = std::min(last, _count);
    snapshot.entries.reserve(n);
    for (size_t i = 0; i < n; i++)
        snapshot.entries.push_back(_ring[(_next + _capacity - n + i) % _capacity]);
    return snapshot;
}
