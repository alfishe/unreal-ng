#include "debugger/waits/pollmonitor.h"

#include <algorithm>

#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

const char* PollSourceName(PollSource source)
{
    switch (source)
    {
        case PollSource::Ft812Register:
            return "ft812";
        case PollSource::TsConfRegister:
            return "tsconf";
        case PollSource::Vdac4Link:
            return "vdac4_link";
        case PollSource::Port:
            return "port";
        case PollSource::Count:
            break;
    }
    return "?";
}

void ReportPollRead(EmulatorContext& context, PollSource source, uint32_t address, uint32_t value, int32_t pc)
{
    PollMonitor* monitor = context.pPollMonitor;
    if (!monitor || context.ttdReplayActive || !monitor->SourceOn(source))
        return;
    const Z80* z80 = context.pCore ? context.pCore->GetZ80() : nullptr;
    if (!z80)
        return;
    const uint64_t now = context.emulatorState.cpu_t_states + z80->t;
    const uint16_t at = static_cast<uint16_t>(pc >= 0 ? pc : z80->m1_pc);
    const uint32_t page = context.pMemory ? context.pMemory->ExecPhysOffset(at) >> 14 : 0;
    monitor->Read(source, address, value, at, page, now);
}

namespace
{
void OnFlow(void* context, Z80*, Z80::FlowEvent event, uint16_t, uint16_t slot, uint16_t ret)
{
    auto* monitor = static_cast<PollMonitor*>(context);
    switch (event)
    {
        case Z80::FlowEvent::Call:
            monitor->Call(static_cast<uint16_t>(ret - 3), slot);  // CALL nn, CALL cc,nn: 3 bytes
            break;
        case Z80::FlowEvent::Rst:
            monitor->Call(static_cast<uint16_t>(ret - 1), slot);
            break;
        case Z80::FlowEvent::Ret:
            monitor->Return(slot);
            break;
    }
}
}  // namespace

PollMonitor::~PollMonitor()
{
    Unhook();
}

void PollMonitor::Start(const Settings& settings, Z80* cpu, Memory* memory)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _settings = settings;
    ResetCounters();
    Unhook();
    _depth = 0;
    _memory = memory;
    if (cpu && cpu->AddFlowHook(&OnFlow, this))
        _cpu = cpu;
    _on = true;
}

void PollMonitor::Stop()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _on = false;
    Unhook();
}

void PollMonitor::Unhook()
{
    if (_cpu)
        _cpu->RemoveFlowHook(this);
    _cpu = nullptr;
}

void PollMonitor::Call(uint16_t at, uint16_t slot)
{
    // The stack grows down: frames at or below the new slot were abandoned (a jump out, an SP reload)
    while (_depth > 0 && _stack[_depth - 1].slot <= slot)
        _depth--;
    if (_depth == kMaxFrames)
    {
        std::move(_stack + 1, _stack + kMaxFrames, _stack);  // the outermost goes: the report keeps the innermost
        _depth--;
    }
    Frame& frame = _stack[_depth++];
    frame.slot = slot;
    frame.caller.pc = at;
    frame.caller.page = _memory ? static_cast<uint32_t>(_memory->ExecPhysOffset(at) >> 14) : 0;
}

void PollMonitor::Return(uint16_t slot)
{
    // Frames below the popped slot were abandoned; the one at it returns (none: an interrupt's return, a RET to a
    // pushed address)
    while (_depth > 0 && _stack[_depth - 1].slot < slot)
        _depth--;
    if (_depth > 0 && _stack[_depth - 1].slot == slot)
        _depth--;
}

bool PollMonitor::Site::operator==(const Site& other) const
{
    if (pc != other.pc || page != other.page || depth != other.depth)
        return false;
    for (size_t i = 0; i < depth; i++)
        if (!(callers[i] == other.callers[i]))
            return false;
    return true;
}

size_t PollMonitor::SiteHash::operator()(const Site& site) const
{
    uint64_t h = (static_cast<uint64_t>(site.page) << 24) ^ (static_cast<uint64_t>(site.pc) << 4) ^ site.depth;
    for (size_t i = 0; i < site.depth; i++)
        h = h * 0x100000001B3ull ^ ((static_cast<uint64_t>(site.callers[i].page) << 16) | site.callers[i].pc);
    return static_cast<size_t>(h ^ (h >> 29));
}

PollMonitor::Site PollMonitor::SiteOf(uint16_t pc, uint32_t page) const
{
    Site site;
    site.pc = pc;
    site.page = page;
    const size_t depth = std::min(_depth, kCallers);
    site.depth = static_cast<uint8_t>(depth);
    for (size_t i = 0; i < depth; i++)
        site.callers[i] = _stack[_depth - 1 - i].caller;
    return site;
}

void PollMonitor::Clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    ResetCounters();
}

void PollMonitor::ResetCounters()
{
    _keys.clear();
    _coveredUntil = 0;
    _frames = 0;
    _frameT = 0;
    _waitT = 0;
    _frameWaitT = 0;
    _lastFrameWaitT = 0;
    _lastFrameT = 0;
    _reads = 0;
    _untracked = 0;
}

bool PollMonitor::WatchesPort(uint16_t port) const
{
    for (const PortRule& rule : _settings.ports)
        if (((port ^ rule.port) & rule.mask) == 0)
            return true;
    return false;
}

void PollMonitor::Read(PollSource source, uint32_t address, uint32_t value, uint16_t pc, uint32_t page, uint64_t now)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_on)
        return;
    _reads++;
    const uint64_t id = (static_cast<uint64_t>(source) << 32) | address;
    auto it = _keys.find(id);
    if (it == _keys.end())
    {
        if (_keys.size() >= kMaxKeys)
        {
            _untracked++;
            return;
        }
        it = _keys.emplace(id, KeyState{}).first;
    }
    KeyState& key = it->second;
    key.reads++;
    const Site where = SiteOf(pc, page);
    PcState& site = key.pcs[where];

    // One poll loop: the same instruction again, soon (max_gap); time going back (a reset, a snapshot, a time travel
    // restore) or another instruction starts a new chain
    const bool chained = key.history != 0 && now >= key.lastTime && now - key.lastTime <= _settings.maxGap &&
                         where == key.lastSite;
    const uint64_t gap = chained ? now - key.lastTime : 0;
    if (chained && gap < site.loopT)
        site.loopT = static_cast<uint32_t>(gap);
    // ... and no longer than twice the loop's period: work between two polls (the next DMA's setup) is not waiting
    const bool loop = chained && gap <= 2ull * site.loopT;
    if (!loop)
    {
        ConfirmPending(key);  // the loop ended: a poll of two reads was one
        if (key.runT > key.longestWaitT)
            key.longestWaitT = key.runT;
        key.runT = 0;
        key.history = 1;
        key.prevValue = value;
        key.lastValue = value;
        key.lastTime = now;
        key.lastSite = where;
        return;
    }
    const bool same = value == key.lastValue;
    const bool sameBefore = key.history >= 2 && key.lastValue == key.prevValue;
    if (key.pending)
    {
        if (same)
            ConfirmPending(key);  // the status holds after the change: that poll ended with it
        else
            key.pending = false;  // it changes again: a value that changes at every read, no poll
    }
    if (same || sameBefore)
        Book(key, site, key.lastTime, gap);
    else if (key.history == 1)
    {
        // The chain's first read, then a change: a poll of two reads, or a value that changes at every read
        key.pending = true;
        key.pendingFrom = key.lastTime;
        key.pendingGap = gap;
        key.pendingSite = where;
    }
    if (!same)
    {
        // The status changed: the wait (if any) ended with this read
        if (key.runT > key.longestWaitT)
            key.longestWaitT = key.runT;
        key.runT = 0;
    }
    key.prevValue = key.lastValue;
    key.lastValue = value;
    key.lastTime = now;
    key.lastSite = where;
    if (key.history < 2)
        key.history++;
}

void PollMonitor::Book(KeyState& key, PcState& site, uint64_t from, uint64_t gap)
{
    key.waitIntervals++;
    key.waitT += gap;
    key.frameWaitT += gap;
    key.runT += gap;
    site.count++;
    // The total: each T-state once over all statuses
    const uint64_t to = from + gap;
    const uint64_t begin = std::max(from, _coveredUntil);
    if (to > begin)
    {
        _waitT += to - begin;
        _frameWaitT += to - begin;
    }
    _coveredUntil = std::max(_coveredUntil, to);
}

void PollMonitor::ConfirmPending(KeyState& key)
{
    if (!key.pending)
        return;
    key.pending = false;
    const auto site = key.pcs.find(key.pendingSite);  // there since the pending read (no insertion: no rehash)
    if (site != key.pcs.end())
        Book(key, site->second, key.pendingFrom, key.pendingGap);
    if (key.runT > key.longestWaitT)
        key.longestWaitT = key.runT;
    key.runT = 0;
}

void PollMonitor::FrameEnd(uint64_t frameT)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_on)
        return;
    // A poll of two reads still open goes to the frame it ran in
    for (auto& [id, key] : _keys)
        ConfirmPending(key);
    _frames++;
    _frameT += frameT;
    // A wait that crossed the frame end is booked to the frame it ended in: the frame's share can pass its length by
    // at most max_gap, so it is capped
    _lastFrameWaitT = std::min(_frameWaitT, frameT);
    _lastFrameT = frameT;
    _frameWaitT = 0;
    for (auto& [id, key] : _keys)
    {
        key.lastFrameWaitT = key.frameWaitT;
        key.frameWaitT = 0;
    }
}

PollMonitor::Snapshot PollMonitor::GetSnapshot() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    Snapshot s;
    s.on = _on;
    s.settings = _settings;
    s.frames = _frames;
    s.frameT = _frameT;
    s.waitT = _waitT;
    s.lastFrameWaitT = _lastFrameWaitT;
    s.lastFrameT = _lastFrameT;
    s.currentFrameWaitT = _frameWaitT;
    s.reads = _reads;
    s.untracked = _untracked;
    s.keys.reserve(_keys.size());
    for (const auto& [id, key] : _keys)
    {
        KeyView view;
        view.source = static_cast<PollSource>(id >> 32);
        view.address = static_cast<uint32_t>(id);
        view.reads = key.reads;
        view.waitIntervals = key.waitIntervals;
        view.waitT = key.waitT;
        view.lastFrameWaitT = key.lastFrameWaitT;
        view.longestWaitT = std::max(key.longestWaitT, key.runT);
        view.lastValue = key.lastValue;
        for (const auto& [where, site] : key.pcs)
        {
            PcView pv;
            pv.pc = where.pc;
            pv.page = where.page;
            pv.callers.assign(where.callers, where.callers + where.depth);
            pv.count = site.count;
            pv.loopT = site.loopT == UINT32_MAX ? 0 : site.loopT;
            view.pcs.push_back(pv);
        }
        std::sort(view.pcs.begin(), view.pcs.end(), [](const PcView& a, const PcView& b) {
            if (a.count != b.count)
                return a.count > b.count;
            if (a.page != b.page)
                return a.page < b.page;
            if (a.pc != b.pc)
                return a.pc < b.pc;
            if (a.callers.size() != b.callers.size())
                return a.callers.size() < b.callers.size();
            for (size_t i = 0; i < a.callers.size(); i++)
                if (!(a.callers[i] == b.callers[i]))
                    return a.callers[i].page != b.callers[i].page ? a.callers[i].page < b.callers[i].page
                                                                  : a.callers[i].pc < b.callers[i].pc;
            return false;
        });
        if (view.pcs.size() > kTopPcs)
            view.pcs.resize(kTopPcs);
        s.keys.push_back(std::move(view));
    }
    std::sort(s.keys.begin(), s.keys.end(), [](const KeyView& a, const KeyView& b) {
        if (a.waitT != b.waitT)
            return a.waitT > b.waitT;
        if (a.reads != b.reads)
            return a.reads > b.reads;
        return a.source != b.source ? a.source < b.source : a.address < b.address;
    });
    return s;
}
