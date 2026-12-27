#include "stdafx.h"

#include "evedisplaylog.h"

#include <algorithm>

void EveDisplayLog::Start(size_t capacity, bool hazards)
{
    std::lock_guard lock(_mutex);
    _capacity = std::clamp<size_t>(capacity, 1, kMaxCapacity);
    _hazards = hazards;
    ResetLocked();
    _on = true;
}

void EveDisplayLog::CountHazardFrame(bool drawn)
{
    std::lock_guard lock(_mutex);
    if (!_on)
        return;
    _totals.framesChecked++;
    if (!drawn)
        _totals.framesUnknown++;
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
    _totals.hazardsOn = _hazards;
    _seq = 0;
    _haveChangedApply = false;
    _lastChangedFrame = 0;
    _requestPending = false;
    _requestClock = 0;
    _kept.clear();
}

uint64_t EveDisplayLog::ShownFrom(const Entry& entry)
{
    return entry.chipFrame + (entry.mode == kModeFrame && !entry.unscanned ? 1 : 0);
}

uint64_t EveDisplayLog::KeepLocked(const uint32_t* words, size_t count, uint32_t macro0, uint32_t macro1)
{
    while (count > 0 && words[count - 1] == 0)
        count--;
    // FNV-1a over the words, the count and the macros
    uint64_t hash = 14695981039346656037ull;
    auto mix = [&hash](uint32_t value) {
        for (int i = 0; i < 4; i++)
        {
            hash ^= (value >> (8 * i)) & 0xFF;
            hash *= 1099511628211ull;
        }
    };
    for (size_t i = 0; i < count; i++)
        mix(words[i]);
    mix(static_cast<uint32_t>(count));
    mix(macro0);
    mix(macro1);
    // A collision (other words, same hash) takes the next free id
    for (uint64_t id = hash == 0 ? 1 : hash;; id = id + 1 == 0 ? 1 : id + 1)
    {
        auto it = _kept.find(id);
        if (it == _kept.end())
        {
            const size_t bytes = count * sizeof(uint32_t);
            if (_totals.listBytes + bytes > kMaxKeptBytes)
            {
                _totals.listsNotKept++;
                return 0;
            }
            Kept& kept = _kept[id];
            kept.list.id = id;
            kept.list.words.assign(words, words + count);
            kept.list.macro0 = macro0;
            kept.list.macro1 = macro1;
            kept.refs = 1;
            _totals.listsKept++;
            _totals.listBytes += bytes;
            return id;
        }
        const KeptList& list = it->second.list;
        if (list.macro0 == macro0 && list.macro1 == macro1 && list.words.size() == count &&
            std::equal(list.words.begin(), list.words.end(), words))
        {
            it->second.refs++;
            return id;
        }
    }
}

void EveDisplayLog::ReleaseLocked(uint64_t id)
{
    if (id == 0)
        return;
    auto it = _kept.find(id);
    if (it == _kept.end() || --it->second.refs > 0)
        return;
    _totals.listsKept--;
    _totals.listBytes -= it->second.list.words.size() * sizeof(uint32_t);
    _kept.erase(it);
}

void EveDisplayLog::Record(Entry entry, const uint32_t* words, size_t count, uint32_t macro0, uint32_t macro1)
{
    std::lock_guard lock(_mutex);
    if (!_on)
        return;
    entry.seq = ++_seq;
    entry.held = -1;
    entry.latencyClocks = -1;
    entry.listId = 0;
    Totals& t = _totals;
    if (entry.kind == Kind::Hazard)
    {
        t.hazardFrames++;
        t.hostHazardBlocks += entry.hostHazards;
        t.coproHazardBlocks += entry.coproHazards;
    }
    else if (entry.kind == Kind::Requested)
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
        if (words != nullptr)
            entry.listId = KeepLocked(words, count, macro0, macro1);
        if (entry.changed)
        {
            t.changed++;
            const uint64_t shownFrom = ShownFrom(entry);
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
    {
        t.dropped++;
        ReleaseLocked(_ring[_next].listId);
    }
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

std::optional<EveDisplayLog::ListAt> EveDisplayLog::ListAtLocked(const Entry& entry) const
{
    auto it = _kept.find(entry.listId);
    if (it == _kept.end())
        return std::nullopt;
    ListAt at;
    at.seq = entry.seq;
    at.shownFrom = ShownFrom(entry);
    at.entry = entry;
    at.list = it->second.list;
    return at;
}

std::optional<EveDisplayLog::ListAt> EveDisplayLog::ListOfEvent(uint64_t seq) const
{
    std::lock_guard lock(_mutex);
    // Newest first
    for (size_t i = 0; i < _count; i++)
    {
        const Entry& e = _ring[(_next + _capacity - 1 - i) % _capacity];
        if (e.seq <= seq && e.kind == Kind::Applied && e.listId != 0)
            return ListAtLocked(e);
    }
    return std::nullopt;
}

std::optional<EveDisplayLog::ListAt> EveDisplayLog::ListOfFrame(uint64_t frame) const
{
    std::lock_guard lock(_mutex);
    for (size_t i = 0; i < _count; i++)
    {
        const Entry& e = _ring[(_next + _capacity - 1 - i) % _capacity];
        if (e.kind == Kind::Applied && e.listId != 0 && ShownFrom(e) <= frame)
            return ListAtLocked(e);
    }
    return std::nullopt;
}
