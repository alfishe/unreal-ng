#include "stdafx.h"

#include "ttdvdac4.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "emulator/platforms/tsconf/vdac4/esp/espapphost.h"
#include "emulator/platforms/tsconf/vdac4/esp/espxtensaruntime.h"
#include "emulator/platforms/tsconf/vdac4/vdac4board.h"
#include "emulator/platforms/tsconf/vdac4/vdac4bomzh.h"
#include "emulator/platforms/tsconf/vdac4/vdac4esp.h"
#include "emulator/platforms/tsconf/vdac4/vdac4espstate.h"
#include "emulator/platforms/tsconf/vdac4/vdac4tang.h"

namespace ttd
{

namespace
{

/// 64-bit hash, 8 bytes a step (the host state is hashed at every capture)
uint64_t Hash64(const uint8_t* data, size_t size, uint64_t seed = 0x9E3779B97F4A7C15ull)
{
    uint64_t h = seed ^ (size * 0xFF51AFD7ED558CCDull);
    size_t i = 0;
    for (; i + 8 <= size; i += 8)
    {
        uint64_t w;
        std::memcpy(&w, data + i, 8);
        h = (h ^ (w * 0xC4CEB9FE1A85EC53ull)) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < size; ++i)
        h = (h ^ data[i]) * 0x100000001B3ull;
    return h ^ (h >> 32);
}

/// A 4 KB piece of the ESP memory: four independent lanes (a quarter of the time of Hash64's one chain; the whole
/// 9 MB in about 0.5 ms on the M3 Ultra), the piece's place in the seed
uint64_t PieceHash(const uint8_t* data, size_t size, uint64_t seed)
{
    auto mix = [](uint64_t v) {
        v ^= v >> 33;
        v *= 0xFF51AFD7ED558CCDull;
        v ^= v >> 33;
        v *= 0xC4CEB9FE1A85EC53ull;
        return v ^ (v >> 33);
    };
    uint64_t a = seed, b = seed ^ 0x9E3779B97F4A7C15ull, c = seed + 0x632BE59BD9B4E019ull, d = ~seed;
    size_t i = 0;
    for (; i + 32 <= size; i += 32)
    {
        uint64_t w[4];
        std::memcpy(w, data + i, 32);
        a = (a ^ w[0]) * 0x100000001B3ull;
        a ^= a >> 29;
        b = (b ^ w[1]) * 0x100000001B3ull;
        b ^= b >> 29;
        c = (c ^ w[2]) * 0x100000001B3ull;
        c ^= c >> 29;
        d = (d ^ w[3]) * 0x100000001B3ull;
        d ^= d >> 29;
    }
    for (; i < size; ++i)
        a = (a ^ data[i]) * 0x100000001B3ull;
    return mix(a ^ mix(b + 1) ^ mix(c + 2) ^ mix(d + 3) ^ size);
}

constexpr uint32_t kMemHashTag = 0x4D344456;  // "VD4M": the ESP memory's hashes after the key blob's fields
constexpr uint32_t kBoundsTag = 0x42344456;   // "VD4B": the journal's length at each capture of the span (2026-11-30)
constexpr uint32_t kMaxBounds = 4096;
constexpr const char* kEspRegionNames[] = {"vdac4.esp.psram", "vdac4.esp.sram", "vdac4.esp.rom"};

/// A self-delimiting blob: u32 total length (itself included), then the body
void BeginSized(std::vector<uint8_t>& out)
{
    out.assign(4, 0);
}
void EndSized(std::vector<uint8_t>& out)
{
    const uint32_t size = static_cast<uint32_t>(out.size());
    std::memcpy(out.data(), &size, 4);
}
uint32_t SizedLength(const uint8_t* src)
{
    uint32_t size = 0;
    std::memcpy(&size, src, 4);
    return size;
}

/// Memory with its zero runs dropped: (u32 zeros, u32 literal bytes, bytes)... up to `size`
uint64_t Word(const uint8_t* at)
{
    uint64_t w;
    std::memcpy(&w, at, sizeof(w));
    return w;
}

/// Runs of zeros and literals; a literal run ends where 32 zero bytes in a row begin (shorter zero gaps stay in
/// it). Scanned by 8-byte words: a run of 32 zeros holds at least three whole aligned words
void PutSparse(Vdac4EspStateWriter& w, const uint8_t* m, size_t size)
{
    auto zeroEnd = [&](size_t k) {
        while (k < size && (k & 7) != 0 && m[k] == 0)
            ++k;
        while (k + 8 <= size && Word(m + k) == 0)
            k += 8;
        while (k < size && m[k] == 0)
            ++k;
        return k;
    };
    size_t i = 0;
    while (i < size)
    {
        const size_t start = zeroEnd(i);  // m[start] is not zero (or the end)
        size_t end = size;                // where the literal ends
        size_t k = (start + 8) & ~size_t(7);
        while (k + 8 <= size)
        {
            if (Word(m + k) != 0)
            {
                k += 8;
                continue;
            }
            size_t runStart = k;
            while (runStart > start && m[runStart - 1] == 0)
                --runStart;
            const size_t runEnd = zeroEnd(k);
            if (runEnd - runStart >= 32)
            {
                end = runStart;
                break;
            }
            k = (runEnd + 7) & ~size_t(7);
        }
        w.U32(static_cast<uint32_t>(start - i));
        w.U32(static_cast<uint32_t>(end - start));
        w.Bytes(m + start, end - start);
        i = end;
    }
}

void PutSparse(Vdac4EspStateWriter& w, const std::vector<uint8_t>& memory)
{
    PutSparse(w, memory.data(), memory.size());
}

/// PutSparse's runs into `memory` (`size` bytes). `write` false only checks that they fill it exactly
bool GetSparse(Vdac4EspStateReader& r, uint8_t* memory, size_t size, bool write)
{
    size_t i = 0;
    while (i < size && r.Ok())
    {
        const uint32_t zeros = r.U32();
        const uint32_t literal = r.U32();
        if (!r.Ok() || zeros > size - i || literal > size - i - zeros)
            return false;
        if (write)
            std::memset(memory + i, 0, zeros);
        i += zeros;
        if (write)
            r.Bytes(memory + i, literal);
        else
            r.Skip(literal);
        i += literal;
    }
    return r.Ok() && i == size;
}

constexpr uint32_t kEspMagic = 0x45344456;      // "VD4E"
constexpr uint32_t kCpuFullMagic = 0x46344456;  // "VD4F": the host now and its memory
constexpr uint32_t kCpuKeyMagic = 0x4B344456;   // "VD4K": keyframe state + journal (the engine's blob)
constexpr uint32_t kCpuKey2Magic = 0x4C344456;  // "VD4L": keyframe state + the Quake II core's + journal
constexpr size_t kEspMaxState = 12u << 20;      // the firmware's resources (7.5 MB at most) and the rest
constexpr size_t kCpuMaxState = 16u << 20;      // memory 8.7 MB, host state, journal
constexpr size_t kCpuMaxEngineBlob = 4u << 20;  // the host state (tens of KB), a journal (an APP_START carries its ELF)
constexpr uint32_t kQ2FullMagic = 0x51344456;   // "VD4Q": the Quake II core's state and its SDRAM
constexpr size_t kQ2MaxKey = 256u * 1024;       // Vdac4BomzhCore::Save: about 33 KB, a command and a WRITE chunk
constexpr size_t kQ2MaxEngineBlob = 1u << 20;   // registers and tables (about 33 KB), a picture (at most 3 MB: never)
constexpr size_t kQ2MaxState = 12u << 20;       // the SDRAM's runs (8 MB and their headers), the blob

/// Vdac4EspCpu's engine blob, read: the ESP's keyframe state, the Quake II core's (empty: not running, or a blob
/// from before it), the journal since, the hash now, the journal length at the capture before
struct CpuKeyBlob
{
    std::vector<uint8_t> key, q2Key, journal;
    uint64_t hash = 0;
    uint64_t prev = 0;
    bool hasMemory = false;  ///< the ESP memory's hashes follow (blobs since 2026-11-27)
    uint64_t memory[3] = {};
    bool hasBounds = false;  ///< the span's capture lengths follow (blobs since 2026-11-30)
    std::vector<uint32_t> bounds;
};

bool ReadCpuKeyBlob(const uint8_t* state, size_t size, CpuKeyBlob& out, size_t maxState)
{
    Vdac4EspStateReader r(state, size);
    const uint32_t magic = r.U32();
    if (magic != kCpuKeyMagic && magic != kCpuKey2Magic)
        return false;
    r.Blob(out.key, maxState);
    if (magic == kCpuKey2Magic)
        r.Blob(out.q2Key, kQ2MaxKey);
    r.Blob(out.journal, maxState);
    out.hash = r.U64();
    out.prev = r.AtEnd() ? 0 : r.U64();
    // Tagged parts, each at most once
    while (r.Ok() && !r.AtEnd())
    {
        const uint32_t tag = r.U32();
        if (tag == kMemHashTag && !out.hasMemory)
        {
            out.hasMemory = true;
            for (uint64_t& h : out.memory)
                h = r.U64();
        }
        else if (tag == kBoundsTag && !out.hasBounds)
        {
            out.hasBounds = true;
            const uint32_t count = r.U32();
            if (!r.Ok() || count > kMaxBounds)
                return false;
            out.bounds.resize(count);
            uint32_t last = 0;
            for (uint32_t& b : out.bounds)
            {
                b = r.U32();
                // Ascending, inside the journal: a capture's length
                if (b < last || b > out.journal.size())
                    return false;
                last = b;
            }
        }
        else
            return false;
    }
    return r.Ok() && r.AtEnd();
}

/// The replay point's key: the ESP's keyframe and the core's with it
uint64_t KeyHash(const std::vector<uint8_t>& key, const std::vector<uint8_t>& q2Key)
{
    const uint64_t h = Hash64(key.data(), key.size());
    return q2Key.empty() ? h : Hash64(q2Key.data(), q2Key.size(), h);
}

}  // namespace

/// region <Vdac4Tang>

namespace
{
constexpr size_t kTangStateSize = 48;

void PutTang(const Vdac4Tang::State& s, std::vector<uint8_t>& out)
{
    out.clear();
    Vdac4EspStateWriter w(out);
    w.U8(static_cast<uint8_t>(s.personality));
    w.U8(s.armed);
    w.U8(s.msel);
    w.U8(s.selected);
    w.U32(s.ftCfg);
    w.U64(s.armAt);
    w.U64(s.loadDoneAt);
    w.U64(s.lastEvoTraffic);
    w.U32(s.windowBytes);
    w.U8(s.windowFirst);
    w.U8(s.windowAllZero);
    w.U8(s.ftSeen);
    w.U8(s.reserved);
    w.U32(s.ftAddr);
    w.U32(s.scratch);
}
}  // namespace

size_t TTDVdac4Tang::TTDStateSize() const
{
    return kTangStateSize;
}

void TTDVdac4Tang::TTDSaveState(uint8_t* dst) const
{
    std::vector<uint8_t> bytes;
    PutTang(_tang.GetState(), bytes);
    std::memcpy(dst, bytes.data(), kTangStateSize);
}

void TTDVdac4Tang::TTDLoadState(const uint8_t* src)
{
    Vdac4EspStateReader r(src, kTangStateSize);
    Vdac4Tang::State s;
    const uint8_t personality = r.U8();
    s.personality = personality == 0 ? Vdac4Tang::Personality::Loading
                    : personality == 2 ? Vdac4Tang::Personality::Ft
                    : personality == 3 ? Vdac4Tang::Personality::Q2
                                       : Vdac4Tang::Personality::Ts;
    s.armed = r.U8();
    s.msel = r.U8();
    s.selected = r.U8();
    s.ftCfg = r.U32();
    s.armAt = r.U64();
    s.loadDoneAt = r.U64();
    s.lastEvoTraffic = r.U64();
    s.windowBytes = r.U32();
    s.windowFirst = r.U8();
    s.windowAllZero = r.U8();
    s.ftSeen = r.U8();
    s.reserved = r.U8();
    s.ftAddr = r.U32();
    s.scratch = r.U32();
    if (r.Ok())
        _tang.SetState(s);
}

uint64_t TTDVdac4Tang::TTDHashState() const
{
    std::vector<uint8_t> bytes;
    PutTang(_tang.GetState(), bytes);
    return Hash64(bytes.data(), bytes.size());
}

/// endregion </Vdac4Tang>

/// region <Vdac4Esp>

size_t TTDVdac4Esp::TTDStateSize() const
{
    return kEspMaxState;
}

void TTDVdac4Esp::TTDSaveStateTo(std::vector<uint8_t>& out) const
{
    BeginSized(out);
    Vdac4EspStateWriter w(out);
    w.U32(kEspMagic);
    const Vdac4Board::ClockState clock = _board.GetClock();
    w.U64(clock.lastNs);
    w.U64(clock.offsetNs);
    w.U64(clock.backSteps);
    w.U64(_baseUs);
    w.U64(_baseFrames);
    std::vector<uint8_t> esp;
    _board.Esp().Save(esp);
    w.Blob(esp);
    EndSized(out);
}

void TTDVdac4Esp::TTDSaveState(uint8_t* dst) const
{
    std::vector<uint8_t> out;
    TTDSaveStateTo(out);
    std::memcpy(dst, out.data(), out.size());
}

void TTDVdac4Esp::TTDLoadState(const uint8_t* src)
{
    const uint32_t size = SizedLength(src);
    if (size < 4 || size > kEspMaxState)
        return;
    Vdac4EspStateReader r(src + 4, size - 4);
    if (r.U32() != kEspMagic)
        return;
    Vdac4Board::ClockState clock;
    clock.lastNs = r.U64();
    clock.offsetNs = r.U64();
    clock.backSteps = r.U64();
    const uint64_t baseUs = r.U64();
    const uint64_t baseFrames = r.U64();
    std::vector<uint8_t> esp;
    if (!r.Blob(esp, kEspMaxState) || !r.AtEnd())
        return;
    // A job in flight reached a machine that is restored now: nothing of it is handed over
    _board.Runtime().DropJobs();
    _board.SetClock(clock);
    _baseUs = baseUs;
    _baseFrames = baseFrames;
    _board.Esp().Load(esp.data(), esp.size());
}

uint64_t TTDVdac4Esp::TTDHashState() const
{
    std::vector<uint8_t> out;
    TTDSaveStateTo(out);
    return Hash64(out.data(), out.size());
}

TTDDeviceDescriptor TTDVdac4Esp::TTDDescribe() const
{
    TTDDeviceDescriptor d = TTDSerializable::TTDDescribe();
    // The ESP talks to the Tang (LINK) and its FT812: they are restored first
    d.restoreAfter.push_back({TTDDeviceType::Vdac4Tang, "vdac4tang"});
    return d;
}

/// endregion </Vdac4Esp>

/// region <Vdac4EspCpu>

/// The Quake II core of a replay on its own thread (ttd-design.md §13). The ESP's replay reads nothing of the core
/// (its LINK reads come from the journal), so the core's work only has to follow the ESP's writes in order, each at
/// the ESP's time it had: Write queues them, the thread runs them (Vdac4BomzhCore::LinkWriteAt), Mark queues a
/// window capture of the core at that point. Drain waits until the thread ran all; only then may anyone else touch
/// the core or the window's core part
class TTDVdac4EspCpu::Q2Feeder
{
public:
    Q2Feeder() : _thread([this]() { Run(); }) {}
    ~Q2Feeder()
    {
        {
            std::lock_guard<std::mutex> lock(_lock);
            _stop = true;
        }
        _wake.notify_one();
        _thread.join();
    }
    Q2Feeder(const Q2Feeder&) = delete;
    Q2Feeder& operator=(const Q2Feeder&) = delete;

    /// Writes go to `core`, captures into `window` until Drain
    void Begin(Vdac4BomzhCore* core, ScrubWindow* window)
    {
        _core = core;
        _window = window;
    }
    void Write(uint32_t address, uint32_t value)
    {
        _filling.push_back({_core->ClockNs(), address, value});
        if (_filling.size() >= kBatch)
            Hand();
    }
    void Mark()
    {
        _filling.push_back({0, kMarkAddress, 0});
        Hand();
    }
    void Drain()
    {
        Hand();
        std::unique_lock<std::mutex> lock(_lock);
        _done.wait(lock, [this]() { return _queue.empty() && !_busy; });
    }

private:
    struct Item
    {
        uint64_t ns;
        uint32_t address;
        uint32_t value;
    };
    /// No LINK address (the core's end at 0x80000): a capture
    static constexpr uint32_t kMarkAddress = UINT32_MAX;
    static constexpr size_t kBatch = 2048;

    void Hand()
    {
        if (_filling.empty())
            return;
        {
            std::lock_guard<std::mutex> lock(_lock);
            _queue.push_back(std::move(_filling));
            if (!_spare.empty())
            {
                _filling = std::move(_spare.back());
                _spare.pop_back();
            }
            else
                _filling = {};
        }
        _filling.clear();
        _filling.reserve(kBatch);
        _wake.notify_one();
    }

    void Run()
    {
        std::unique_lock<std::mutex> lock(_lock);
        for (;;)
        {
            _wake.wait(lock, [this]() { return _stop || !_queue.empty(); });
            if (_queue.empty())
                return;  // _stop
            std::vector<Item> batch = std::move(_queue.front());
            _queue.pop_front();
            _busy = true;
            lock.unlock();
            for (const Item& item : batch)
            {
                if (item.address == kMarkAddress)
                    WindowAppendQ2(*_window, _core);
                else
                    _core->LinkWriteAt(item.address, item.value, item.ns);
            }
            batch.clear();
            lock.lock();
            _spare.push_back(std::move(batch));
            _busy = false;
            if (_queue.empty())
                _done.notify_all();
        }
    }

    Vdac4BomzhCore* _core = nullptr;
    ScrubWindow* _window = nullptr;
    std::vector<Item> _filling;  ///< the producer's (the replay's thread)
    std::mutex _lock;
    std::condition_variable _wake, _done;
    std::deque<std::vector<Item>> _queue;
    std::vector<std::vector<Item>> _spare;
    bool _busy = false;
    bool _stop = false;
    std::thread _thread;  ///< last: starts once the rest is made
};

TTDVdac4EspCpu::~TTDVdac4EspCpu() = default;

TTDVdac4EspCpu::TTDVdac4EspCpu(Vdac4Board& board) : _board(board)
{
    if (const char* env = std::getenv("UNREAL_VDAC4_TTD_KEYFRAME"); env && *env)
    {
        const long every = std::strtol(env, nullptr, 10);
        if (every >= 1 && every <= 1000)
            _keyEvery = _keyEveryQ2 = static_cast<uint32_t>(every);
    }
    if (const char* env = std::getenv("UNREAL_VDAC4_TTD_MEMORY_CHECK"); env && *env && *env != '0')
        _memCheck = true;
    vdac4::EspMemory& memory = _board.Runtime().Host().Memory();
    _trackers[0].Bind(memory.PsramBytes().data(), memory.PsramBytes().size());
    _trackers[1].Bind(memory.SramBytes().data(), memory.SramBytes().size());
    _trackers[2].Bind(memory.RomBytes().data(), memory.RomBytes().size());
}

size_t TTDVdac4EspCpu::TTDStateSize() const
{
    return kCpuMaxState;
}

void TTDVdac4EspCpu::TTDSaveStateTo(std::vector<uint8_t>& out) const
{
    // A job in flight (a frame end, a bus access) writes this memory on the ESP thread: the state is the one after it
    _board.Runtime().WaitIdle();
    vdac4::EspAppHost& host = _board.Runtime().Host();
    BeginSized(out);
    Vdac4EspStateWriter w(out);
    w.U32(kCpuFullMagic);
    host.SaveState(_scratch);
    w.Blob(_scratch);
    vdac4::EspMemory& memory = host.Memory();
    PutSparse(w, memory.PsramBytes());
    PutSparse(w, memory.SramBytes());
    PutSparse(w, memory.RomBytes());
    EndSized(out);
}

void TTDVdac4EspCpu::TTDSaveState(uint8_t* dst) const
{
    std::vector<uint8_t> out;
    TTDSaveStateTo(out);
    std::memcpy(dst, out.data(), out.size());
}

void TTDVdac4EspCpu::TTDLoadState(const uint8_t* src)
{
    const uint32_t size = SizedLength(src);
    if (size < 4 || size > kCpuMaxState)
        return;
    Vdac4EspStateReader r(src + 4, size - 4);
    if (r.U32() != kCpuFullMagic)
        return;
    std::vector<uint8_t> state;
    if (!r.Blob(state, kCpuMaxState))
        return;
    vdac4::EspAppHost& host = _board.Runtime().Host();
    vdac4::EspMemory& memory = host.Memory();
    std::vector<uint8_t>* parts[] = {&memory.PsramBytes(), &memory.SramBytes(), &memory.RomBytes()};
    // A check first (the memory stays as it is if the state does not fit), then straight into the buffers the
    // CPU maps: no copy of 9 MB to allocate and clear on every live-state restore of a seek
    Vdac4EspStateReader check = r;
    for (std::vector<uint8_t>* part : parts)
        if (!GetSparse(check, part->data(), part->size(), false))
            return;
    if (!check.AtEnd())
        return;
    _board.Runtime().DropJobs();
    for (std::vector<uint8_t>* part : parts)
        (void)GetSparse(r, part->data(), part->size(), true);
    host.LoadState(state.data(), state.size());
    // The memory moved without marks, the journal does not start from it: the next capture is a keyframe
    _keyDue = true;
    MarkAllMemory();
    _memValid = false;
}

uint64_t TTDVdac4EspCpu::HostHash() const
{
    _board.Runtime().WaitIdle();
    _board.Runtime().Host().SaveState(_scratch);
    return Hash64(_scratch.data(), _scratch.size());
}

uint64_t TTDVdac4EspCpu::TTDHashState() const
{
    return HostHash();
}

TTDDeviceDescriptor TTDVdac4EspCpu::TTDDescribe() const
{
    TTDDeviceDescriptor d = TTDSerializable::TTDDescribe();
    // The firmware's load sets the runtime's view of the app; the host comes after it
    d.restoreAfter.push_back({TTDDeviceType::Vdac4Esp, "vdac4esp"});
    return d;
}

void TTDVdac4EspCpu::TTDRecordingStarted()
{
    _keyDue = true;
    _points.clear();  // another session's memory: let it go
    _window = ScrubWindow{};
    _bounds.clear();
    _board.Runtime().WaitIdle();
    _memWatch = true;
    _memValid = false;
    (void)_board.Runtime().Host().WatchWrites(true);
}

void TTDVdac4EspCpu::TTDRecordingStopped()
{
    _board.Runtime().WaitIdle();
    _memWatch = false;
    _memValid = false;
    (void)_board.Runtime().Host().WatchWrites(false);
    _writes.clear();
    _writes.shrink_to_fit();
    _board.Runtime().Host().JournalStop();
    _keyState.clear();
    _keyState.shrink_to_fit();
    _q2Key.clear();
    _q2Key.shrink_to_fit();
    _keyDue = true;
}

void TTDVdac4EspCpu::TTDRegions(std::vector<TTDDeviceRegion>& out)
{
    static constexpr TTDRegionId kIds[] = {TTDRegionId::Vdac4EspPsram, TTDRegionId::Vdac4EspSram,
                                           TTDRegionId::Vdac4EspRom};
    static constexpr const char* kNames[] = {"vdac4.esp.psram", "vdac4.esp.sram", "vdac4.esp.rom"};
    for (size_t i = 0; i < 3; ++i)
    {
        TTDDeviceRegion r;
        r.desc.id = kIds[i];
        r.desc.name = kNames[i];
        r.desc.ownerType = static_cast<uint16_t>(TTDDeviceType::Vdac4EspCpu);
        r.desc.memory = _trackers[i].Memory();
        r.desc.bytes = static_cast<uint32_t>(_trackers[i].Bytes());
        r.desc.pieces = _trackers[i].Pieces();
        r.desc.storedAtKeyframes = true;
        r.tracker = &_trackers[i];
        out.push_back(r);
    }
}

void TTDVdac4EspCpu::MarkAllMemory()
{
    for (TTDRegionTracker& tracker : _trackers)
        tracker.MarkAll();
}

uint8_t* TTDVdac4EspCpu::RegionBytes(size_t r) const
{
    vdac4::EspMemory& memory = _board.Runtime().Host().Memory();
    std::vector<uint8_t>* parts[] = {&memory.PsramBytes(), &memory.SramBytes(), &memory.RomBytes()};
    return parts[r]->data();
}

size_t TTDVdac4EspCpu::RegionSize(size_t r) const
{
    vdac4::EspMemory& memory = _board.Runtime().Host().Memory();
    std::vector<uint8_t>* parts[] = {&memory.PsramBytes(), &memory.SramBytes(), &memory.RomBytes()};
    return parts[r]->size();
}

void TTDVdac4EspCpu::HashAllMemory()
{
    for (size_t r = 0; r < 3; ++r)
    {
        const uint8_t* bytes = RegionBytes(r);
        const size_t size = RegionSize(r);
        std::vector<uint64_t>& hashes = _pieceHash[r];
        hashes.resize((size + kTTDPieceSize - 1) / kTTDPieceSize);
        uint64_t sum = 0;
        for (size_t p = 0; p < hashes.size(); ++p)
        {
            const size_t at = p * kTTDPieceSize;
            hashes[p] = PieceHash(bytes + at, std::min<size_t>(kTTDPieceSize, size - at), (uint64_t(r) << 32) | p);
            sum += hashes[p];
        }
        _memSum[r] = sum;
    }
    ++_stats.memoryFullHashes;
}

void TTDVdac4EspCpu::UpdateMemoryHash()
{
    vdac4::EspAppHost& host = _board.Runtime().Host();
    _writes.clear();
    const bool all = host.TakeWrites(_writes);
    if (all || !_memValid)
    {
        HashAllMemory();
        _memValid = _memWatch;
        return;
    }
    // The pieces the ranges touch, once each, in the three regions (a range elsewhere, the extmem page, is no
    // part of the TTD state)
    size_t offsets[3] = {0, _pieceHash[0].size(), _pieceHash[0].size() + _pieceHash[1].size()};
    _pieceDirty.assign(offsets[2] + _pieceHash[2].size(), 0);
    for (const auto& [ptr, length] : _writes)
        for (size_t r = 0; r < 3; ++r)
        {
            const uint8_t* base = RegionBytes(r);
            const size_t size = RegionSize(r);
            if (ptr < base || ptr >= base + size)
                continue;
            const size_t from = static_cast<size_t>(ptr - base);
            const size_t to = std::min(size, from + length);
            for (size_t p = from / kTTDPieceSize; p * kTTDPieceSize < to; ++p)
                _pieceDirty[offsets[r] + p] = 1;
            break;
        }
    for (size_t r = 0; r < 3; ++r)
    {
        const uint8_t* bytes = RegionBytes(r);
        const size_t size = RegionSize(r);
        for (size_t p = 0; p < _pieceHash[r].size(); ++p)
        {
            if (!_pieceDirty[offsets[r] + p])
                continue;
            const size_t at = p * kTTDPieceSize;
            const uint64_t h =
                PieceHash(bytes + at, std::min<size_t>(kTTDPieceSize, size - at), (uint64_t(r) << 32) | p);
            _memSum[r] += h - _pieceHash[r][p];
            _pieceHash[r][p] = h;
            ++_stats.memoryPiecesHashed;
        }
    }
    if (!_memCheck)
        return;
    // The check of the watch itself (A/B and new ESP code): a write the watch did not see shows here
    const std::vector<uint64_t> kept[3] = {_pieceHash[0], _pieceHash[1], _pieceHash[2]};
    const uint64_t sums[3] = {_memSum[0], _memSum[1], _memSum[2]};
    HashAllMemory();
    for (size_t r = 0; r < 3; ++r)
        if (sums[r] != _memSum[r])
        {
            ++_stats.watchMisses;
            for (size_t p = 0; p < kept[r].size(); ++p)
                if (kept[r][p] != _pieceHash[r][p])
                    std::fprintf(stderr, "vdac4 ttd: the write watch missed %s piece %zu (offset 0x%zx)\n",
                                 kEspRegionNames[r], p, p * kTTDPieceSize);
        }
}

void TTDVdac4EspCpu::TTDCaptureBegins(bool rescan)
{
    vdac4::EspXtensaRuntime& runtime = _board.Runtime();
    vdac4::EspAppHost& host = runtime.Host();
    runtime.WaitIdle();  // a frame end flushed it already; a capture never sees a job running
    ++_sinceKey;
    // The Quake II core started or stopped, or took a write no replay gives back (the firmware's): a keyframe, so
    // the core runs, or does not, for the whole span and the span's replay is all its input
    Vdac4Tang& tang = _board.Tang();
    const uint64_t q2Epoch = tang.Q2Epoch();
    const uint64_t q2Outside = tang.Q2OutsideInputs();
    const bool q2Moved = q2Epoch != _q2Epoch || q2Outside != _q2Outside;
    _q2Epoch = q2Epoch;
    _q2Outside = q2Outside;
    // A journal over its limit keys this capture, so the blob carries it no more: whatever one frame sent (an
    // APP_START's ELF of megabytes), the blob stays the host state and at most kJournalLimit of journal
    const bool key = rescan || _keyDue || _keyState.empty() || host.Journal() != vdac4::EspAppHost::JournalMode::Record ||
                     _sinceKey >= KeyframeFrames(tang.Q2Core() != nullptr) ||
                     host.JournalBytes().size() > kJournalLimit || q2Moved;
    _keyedNow = key;
    if (key)
    {
        host.SaveState(_keyState);
        host.JournalBegin();
        _q2Key.clear();
        if (const Vdac4BomzhCore* core = tang.Q2Core())
        {
            Vdac4EspStateWriter w(_q2Key);
            core->Save(w);
        }
        _sinceKey = 0;
        _keyDue = false;
        ++_stats.keyframes;
        // The engine stores the pieces that changed since the last keyframe (a rescan offers them all anyway)
        if (_armed && !rescan)
            MarkAllMemory();
        _hashNow = Hash64(_keyState.data(), _keyState.size());
        _journalLast = _journalPrev = 0;
        _bounds.clear();
    }
    else
    {
        // the read run in progress closed: the blob holds every input so far
        _journalPrev = _journalLast;
        _journalLast = host.JournalBytes().size();
        _hashNow = HostHash();
        // The capture before this one ends there (the keyframe's, length 0, is the span's start)
        if (_journalPrev > 0 && (_bounds.empty() || _bounds.back() < _journalPrev) && _bounds.size() < kMaxBounds)
            _bounds.push_back(static_cast<uint32_t>(_journalPrev));
    }
    if (_memWatch)
        UpdateMemoryHash();
}

void TTDVdac4EspCpu::TTDBeforeRestore()
{
    // Before anything is restored: a job in flight (a pause inside a frame) finishes, nothing of it is handed
    // over, and its FT worker's writes land before the Tang and its chip are restored, not after
    _board.Runtime().DropJobs();
    // Between keyframes the ESP memory moves on unmarked, and a restore re-runs it: every piece is restored
    if (_armed)
        MarkAllMemory();
    _memValid = false;
    // A seek inside one run of an app brings the same code bytes back: the load keeps the translated code then
    _board.Runtime().Host().HoldCode();
    _regionsLeft = false;
    _sdramLeft = false;
}

bool TTDVdac4EspCpu::TTDLoadRestoresRegions(const uint8_t* state, size_t size)
{
    // The load below goes on from a replay point when one has this keyframe and a journal this one begins with:
    // it copies the point's memory whole, so the engine need not decode the keyframe's first
    _regionsLeft = false;
    CpuKeyBlob blob;
    if (!ReadCpuKeyBlob(state, size, blob, kCpuMaxState) || blob.key.empty())
        return false;
    const uint64_t keyHash = KeyHash(blob.key, blob.q2Key);
    _regionsLeft = blob.hasBounds ? WindowCovers(keyHash, blob.journal) && _window.q2 == !blob.q2Key.empty()
                                  : FindReplayPoint(keyHash, blob.journal) != nullptr;
    // The SDRAM goes with them only where the span runs the Quake II core: the point or the window holds it then
    _sdramLeft = _regionsLeft && !blob.q2Key.empty();
    return _regionsLeft;
}

size_t TTDVdac4EspCpu::TTDStateWithoutRegionsLimit() const
{
    // The keyframe's host state (tens of KB), a journal of at most kJournalLimit (a capture that finds more keys
    // itself, TTDCaptureBegins), the framing
    return kCpuMaxEngineBlob;
}

bool TTDVdac4EspCpu::TTDStateWithoutRegions(std::vector<uint8_t>& state) const
{
    state.clear();
    Vdac4EspStateWriter w(state);
    // The keyframe's parts first, the journal growing last: a capture stores the pieces of the blob that changed
    w.U32(kCpuKey2Magic);
    w.Blob(_keyState);
    w.Blob(_q2Key);
    w.Blob(_board.Runtime().Host().JournalData());
    w.U64(_hashNow);
    w.U64(_journalPrev);
    if (_memWatch)
    {
        w.U32(kMemHashTag);
        for (uint64_t h : _memSum)
            w.U64(h);
    }
    // The span's capture lengths: a restore replays it capture by capture into the scrub window
    w.U32(kBoundsTag);
    w.U32(static_cast<uint32_t>(_bounds.size()));
    for (uint32_t b : _bounds)
        w.U32(b);
    return true;
}

bool TTDVdac4EspCpu::TTDLoadDiverged(std::string& detail)
{
    if (_loadDivergence.empty())
        return false;
    detail.swap(_loadDivergence);
    _loadDivergence.clear();
    return true;
}

bool TTDVdac4EspCpu::TTDLoadStateWithoutRegions(const uint8_t* state, size_t size)
{
    _loadDivergence.clear();
    CpuKeyBlob blob;
    if (!ReadCpuKeyBlob(state, size, blob, kCpuMaxState))
        return false;
    std::vector<uint8_t>& key = blob.key;
    std::vector<uint8_t>& journal = blob.journal;
    const uint64_t hash = blob.hash;
    const uint64_t prev = blob.prev;
    const bool regionsLeft = _regionsLeft;
    _regionsLeft = false;
    if (key.empty())
        return true;  // nothing recorded yet (the registry's probe)

    // The engine restored the keyframe's memory; the keyframe's state, then the ESP again up to this frame. A
    // replay point on the way (the same keyframe, a journal this one begins with) saves the start of that run
    vdac4::EspXtensaRuntime& runtime = _board.Runtime();
    vdac4::EspAppHost& host = runtime.Host();
    runtime.DropJobs();
    ++_stats.restores;
    const uint64_t keyHash = KeyHash(key, blob.q2Key);

    // The Quake II core ran at the keyframe: it goes with the ESP (the Tang, restored first, runs it again), fed the
    // LINK writes of the replay. The engine restored its SDRAM to the keyframe's (the region moves at keyframes only)
    Vdac4Tang& tang = _board.Tang();
    Vdac4BomzhCore* q2 = nullptr;
    if (!blob.q2Key.empty())
    {
        q2 = tang.Q2Core() != nullptr ? tang.Q2Model() : nullptr;
        if (q2 == nullptr)
        {
            ++_stats.divergences;
            _stats.lastDivergence = _loadDivergence = "the Quake II core of the keyframe does not run";
        }
    }
    // Its work goes to the feeder's thread (Q2Feeder): the core follows the ESP's writes while the ESP runs on
    if (q2 != nullptr && !_feeder)
        _feeder = std::make_unique<Q2Feeder>();
    struct FeedQ2
    {
        vdac4::EspAppHost& host;
        Q2Feeder* feeder;
        FeedQ2(vdac4::EspAppHost& h, Q2Feeder* f, Vdac4BomzhCore* core, ScrubWindow& window) : host(h), feeder(f)
        {
            if (core == nullptr)
            {
                feeder = nullptr;
                return;
            }
            feeder->Begin(core, &window);
            host.SetReplayLinkSink([f](uint32_t address, uint32_t value) { f->Write(address, value); },
                                   [f](uint32_t ftAddress, const uint8_t* words, size_t count) {
                                       // Vdac4Tang::Q2ReplayLinkFtWrite's writes
                                       f->Write(Vdac4Tang::LinkFtAddr, ftAddress);
                                       for (size_t i = 0; i < count; ++i)
                                       {
                                           const uint8_t* p = words + 4 * i;
                                           f->Write(Vdac4Tang::LinkFtData,
                                                    static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                                                        (static_cast<uint32_t>(p[2]) << 16) |
                                                        (static_cast<uint32_t>(p[3]) << 24));
                                       }
                                   });
        }
        /// The core has run every write so far (its state, its SDRAM and the window's core part are whole)
        void Drain()
        {
            if (feeder != nullptr)
                feeder->Drain();
        }
        ~FeedQ2()
        {
            Drain();
            if (feeder != nullptr)
                host.SetReplayLinkSink({}, {});
        }
        FeedQ2(const FeedQ2&) = delete;
        FeedQ2& operator=(const FeedQ2&) = delete;
    } feed(host, _feeder.get(), q2, _window);

    size_t from = 0;
    std::string error;
    bool replayed = true;
    bool atPoint = false;
    if (blob.hasBounds)
    {
        // The scrub window: inside its span a move by pages, past its end a replay on from its last capture, else
        // the span replayed from the keyframe into a new window, capture by capture
        const bool covered = WindowCovers(keyHash, journal) && _window.q2 == !blob.q2Key.empty();
        if (!covered && regionsLeft)
        {
            // Cannot happen (the same blob found the window a moment ago): the engine left the memory to it
            ++_stats.divergences;
            _stats.lastDivergence = _loadDivergence = "scrub window lost: the ESP memory was not restored";
            _window = ScrubWindow{};
            _keyDue = true;
            return true;
        }
        if (covered)
        {
            // The last capture at or before the journal's end
            size_t j = 0;
            for (size_t i = 0; i < _window.entries.size() && _window.entries[i].length <= journal.size(); ++i)
                j = i;
            WindowMoveTo(j, q2);
            const WindowCapture& e = _window.entries[j];
            bool back = host.LoadState(e.state.data(), e.state.size());
            if (back && q2 != nullptr)
            {
                back = j < _window.core.states.size();
                if (back)
                {
                    const std::vector<uint8_t>& q2State = _window.core.states[j];
                    Vdac4EspStateReader r(q2State.data(), q2State.size());
                    back = q2->Load(r);
                }
            }
            if (!back)
            {
                // cannot happen (its own save): the memory is the window's, not the keyframe's
                ++_stats.divergences;
                _stats.lastDivergence = _loadDivergence = "scrub window state does not load";
                _window = ScrubWindow{};
                _keyDue = true;
                return true;
            }
            host.SetJournalReadMap(e.reads);
            from = e.length;
            ++_stats.windowHits;
            if (regionsLeft)
                ++_stats.regionsLeft;
        }
        else
        {
            // The keyframe: the engine restored its memory
            if (!host.LoadState(key.data(), key.size()))
            {
                ++_stats.divergences;
                _stats.lastDivergence = "keyframe state does not load";
                return false;
            }
            if (q2 != nullptr)
            {
                Vdac4EspStateReader r(blob.q2Key.data(), blob.q2Key.size());
                if (!q2->Load(r) || !r.AtEnd())
                {
                    ++_stats.divergences;
                    _stats.lastDivergence = _loadDivergence = "the Quake II core's keyframe state does not load";
                }
            }
            WindowStart(keyHash, q2);
            ++_stats.windowBuilds;
        }
        // On to the journal's end, capture by capture: each one the window does not hold yet goes into it
        const bool growing = from == _window.entries.back().length && _window.at + 1 == _window.entries.size();
        // The ESP memory is the shadow's now: from here the write watch tells the pages a capture compares (on for
        // the replay when no recording keeps it on)
        const bool watchOn = growing && !_memWatch && host.WatchWrites(true);
        _windowWatch = growing && (_memWatch || watchOn);
        if (_windowWatch)
        {
            _writes.clear();
            _windowWatch = !host.TakeWrites(_writes);
        }
        for (uint32_t bound : blob.bounds)
        {
            if (bound <= from || bound >= journal.size())
                continue;
            if (!host.JournalReplay(journal.data(), journal.size(), from, bound, error))
            {
                replayed = false;
                break;
            }
            from = bound;
            if (growing)
                WindowAppend(bound, q2);
        }
        atPoint = from == journal.size();
        if (replayed)
            replayed = host.JournalReplay(journal.data(), journal.size(), from, journal.size(), error);
        else
            host.JournalBegin();  // stopped inside: the journal starts here (the next capture keys anyway)
        if (replayed && growing && !atPoint)
            WindowAppend(static_cast<uint32_t>(journal.size()), q2);
        feed.Drain();
        _window.bytes += std::exchange(_window.core.bytes, 0);
        _windowWatch = false;
        if (watchOn)
            (void)host.WatchWrites(false);
        if (replayed && growing && journal.size() > _window.journal.size())
            _window.journal = journal;
        if (!replayed)
            _window = ScrubWindow{};
    }
    else
    {
        if (const ReplayPoint* point = FindReplayPoint(keyHash, journal))
        {
            vdac4::EspMemory& memory = host.Memory();
            // In place: the CPU maps these buffers
            std::copy(point->psram.begin(), point->psram.end(), memory.PsramBytes().begin());
            std::copy(point->sram.begin(), point->sram.end(), memory.SramBytes().begin());
            std::copy(point->rom.begin(), point->rom.end(), memory.RomBytes().begin());
            bool q2Back = q2 == nullptr;
            if (q2 != nullptr && point->q2Sdram.size() == Vdac4BomzhCore::kMemoryBytes)
            {
                Vdac4EspStateReader r(point->q2State.data(), point->q2State.size());
                q2Back = q2->Load(r);
                if (q2Back)
                    std::copy(point->q2Sdram.begin(), point->q2Sdram.end(), q2->Memory());
            }
            if (q2Back && host.LoadState(point->state.data(), point->state.size()))
            {
                host.SetJournalReadMap(point->reads);
                from = point->journal.size();
                ++_stats.replayPointHits;
                }
            else
                _points.clear();  // cannot happen (its own save): start over from the keyframe
        }
        if (from == 0 && regionsLeft)
        {
            // Cannot happen (the same blob found the point a moment ago, its own save loads): the engine left the
            // memory to the point, so the keyframe's is not in it
            ++_stats.divergences;
            _stats.lastDivergence = _loadDivergence = "replay point lost: the ESP memory was not restored";
            _keyDue = true;
            return true;
        }
        if (from > 0 && regionsLeft)
            ++_stats.regionsLeft;
        if (from == 0 && !host.LoadState(key.data(), key.size()))
        {
            ++_stats.divergences;
            _stats.lastDivergence = "keyframe state does not load";
            return false;
        }
        if (from == 0 && q2 != nullptr)
        {
            Vdac4EspStateReader r(blob.q2Key.data(), blob.q2Key.size());
            if (!q2->Load(r) || !r.AtEnd())
            {
                ++_stats.divergences;
                _stats.lastDivergence = _loadDivergence = "the Quake II core's keyframe state does not load";
            }
        }
        if (prev > from && prev < journal.size())
        {
            replayed = host.JournalReplay(journal.data(), journal.size(), from, prev, error);
            feed.Drain();
            if (replayed)
                KeepReplayPoint(keyHash, journal.data(), prev, q2 != nullptr);
            from = prev;
        }
        atPoint = from == journal.size();
        if (replayed)
            replayed = host.JournalReplay(journal.data(), journal.size(), from, journal.size(), error);
        else
            host.JournalBegin();  // stopped inside: the journal starts here (the next capture keys anyway)
        feed.Drain();
    }
    _stats.replayedBytes += journal.size() - std::min(journal.size(), from);
    // The memory too (§6.3): the replay's writes the watch holds are of no use, the whole memory is hashed once
    std::string memoryDiffers;
    // Served by the window and standing at its capture: the live memory is the shadow, whose hashes moved with it
    const bool windowHashes = blob.hasBounds && replayed && !_window.entries.empty() &&
                              _window.entries[_window.at].length == journal.size();
    if (replayed && blob.hasMemory && windowHashes)
    {
        for (size_t r = 0; r < 3; ++r)
        {
            _pieceHash[r] = _window.pieceHash[r];
            _memSum[r] = _window.memSum[r];
        }
        _writes.clear();
        (void)host.TakeWrites(_writes);
        _memValid = _memWatch;
        for (size_t r = 0; r < 3; ++r)
            if (_memSum[r] != blob.memory[r])
                memoryDiffers += (memoryDiffers.empty() ? "" : ", ") + std::string(kEspRegionNames[r]);
    }
    else if (replayed && blob.hasMemory)
    {
        HashAllMemory();
        _writes.clear();
        (void)host.TakeWrites(_writes);
        _memValid = _memWatch;
        for (size_t r = 0; r < 3; ++r)
            if (_memSum[r] != blob.memory[r])
                memoryDiffers += (memoryDiffers.empty() ? "" : ", ") + std::string(kEspRegionNames[r]);
    }
    const bool hostSame = replayed && HostHash() == hash;
    if (!hostSame || !memoryDiffers.empty())
    {
        ++_stats.divergences;
        _stats.lastDivergence = !replayed  ? error
                                : !hostSame ? "replay ended at another host state"
                                            : "replay ended at another ESP memory (" + memoryDiffers + ")";
        _loadDivergence = _stats.lastDivergence;
        _points.clear();  // a point on the way may hold the same difference
        _window = ScrubWindow{};
    }
    else if (!atPoint && !blob.hasBounds)
        KeepReplayPoint(keyHash, journal.data(), journal.size(), q2 != nullptr);
    _keyState.swap(key);
    _q2Key.swap(blob.q2Key);
    _journalLast = journal.size();
    _journalPrev = prev;
    // The next capture is a rescan (the engine's after every restore): a keyframe
    _keyDue = true;
    return true;
}

bool TTDVdac4EspCpu::WindowCovers(uint64_t keyHash, const std::vector<uint8_t>& journal) const
{
    // The same span, the same inputs as far as both go: a capture of it, or its end to go on from
    if (_window.entries.empty() || _window.keyHash != keyHash)
        return false;
    const size_t common = std::min(journal.size(), _window.journal.size());
    return std::equal(journal.begin(), journal.begin() + static_cast<std::ptrdiff_t>(common), _window.journal.begin());
}

uint8_t* TTDVdac4EspCpu::WindowRegion(size_t r, Vdac4BomzhCore* q2, size_t& size) const
{
    if (r < 3)
    {
        size = RegionSize(r);
        return RegionBytes(r);
    }
    size = q2 != nullptr && q2->Memory() != nullptr ? Vdac4BomzhCore::kMemoryBytes : 0;
    return size ? q2->Memory() : nullptr;
}

void TTDVdac4EspCpu::WindowRehash(size_t r, size_t page)
{
    const std::vector<uint8_t>& shadow = _window.shadow[r];
    const size_t at = page * kTTDPieceSize;
    const uint64_t h = PieceHash(shadow.data() + at, std::min<size_t>(kTTDPieceSize, shadow.size() - at),
                                 (uint64_t(r) << 32) | page);
    _window.memSum[r] += h - _window.pieceHash[r][page];
    _window.pieceHash[r][page] = h;
}

void TTDVdac4EspCpu::WindowStart(uint64_t keyHash, Vdac4BomzhCore* q2)
{
    _window = ScrubWindow{};
    _window.keyHash = keyHash;
    _window.q2 = q2 != nullptr;  // the keyframe's core runs (a q2Key without it diverged already)
    for (size_t r = 0; r < 4; ++r)
    {
        size_t size = 0;
        const uint8_t* bytes = WindowRegion(r, q2, size);
        _window.shadow[r].assign(bytes, bytes + size);
        _window.bytes += size;
    }
    // The live memory is the shadow now: its hashes are the window's
    HashAllMemory();
    for (size_t r = 0; r < 3; ++r)
    {
        _window.pieceHash[r] = _pieceHash[r];
        _window.memSum[r] = _memSum[r];
    }
    _window.at = 0;
    WindowAppend(0, q2);
}

void TTDVdac4EspCpu::WindowAppend(uint32_t length, Vdac4BomzhCore* q2)
{
    ScrubWindow& w = _window;
    if (w.full)
        return;
    vdac4::EspAppHost& host = _board.Runtime().Host();
    if (!w.entries.empty())
    {
        // The pages that changed since the capture before: the shadow holds that capture's memory. With the write
        // watch only the pages written since are compared (the others are the shadow's)
        bool watched = false;
        if (_windowWatch)
        {
            _writes.clear();
            watched = !host.TakeWrites(_writes);
            _windowWatch = watched;
        }
        size_t offsets[3] = {0, 0, 0};
        if (watched)
        {
            for (size_t r = 1; r < 3; ++r)
                offsets[r] = offsets[r - 1] + (RegionSize(r - 1) + kTTDPieceSize - 1) / kTTDPieceSize;
            _pieceDirty.assign(offsets[2] + (RegionSize(2) + kTTDPieceSize - 1) / kTTDPieceSize, 0);
            for (const auto& [ptr, length] : _writes)
                for (size_t r = 0; r < 3; ++r)
                {
                    const uint8_t* base = RegionBytes(r);
                    const size_t size = RegionSize(r);
                    if (ptr < base || ptr >= base + size)
                        continue;
                    const size_t from = static_cast<size_t>(ptr - base);
                    const size_t to = std::min(size, from + length);
                    for (size_t p = from / kTTDPieceSize; p * kTTDPieceSize < to; ++p)
                        _pieceDirty[offsets[r] + p] = 1;
                    break;
                }
        }
        WindowStep step;
        for (size_t r = 0; r < 3; ++r)
        {
            size_t size = 0;
            const uint8_t* live = WindowRegion(r, q2, size);
            uint8_t* shadow = w.shadow[r].data();
            for (size_t at = 0; at < size; at += kTTDPieceSize)
            {
                if (watched && !_pieceDirty[offsets[r] + at / kTTDPieceSize])
                    continue;
                const size_t n = std::min<size_t>(kTTDPieceSize, size - at);
                if (std::memcmp(live + at, shadow + at, n) == 0)
                    continue;
                step.pages.push_back(static_cast<uint32_t>(r << 24 | at / kTTDPieceSize));
                step.before.insert(step.before.end(), shadow + at, shadow + at + n);
                step.after.insert(step.after.end(), live + at, live + at + n);
                std::memcpy(shadow + at, live + at, n);
                WindowRehash(r, at / kTTDPieceSize);
            }
        }
        w.bytes += step.before.size() + step.after.size() + step.pages.size() * sizeof(uint32_t);
        w.steps.push_back(std::move(step));
    }
    WindowCapture& e = w.entries.emplace_back();
    e.length = length;
    host.SaveState(e.state);
    e.reads = host.JournalReadMap();
    w.bytes += e.state.size() + e.reads.size() * 16;
    w.at = w.entries.size() - 1;
    // The core's part where the core is: on the feeder's thread once it ran the writes so far
    if (q2 != nullptr && _feeder)
        _feeder->Mark();
    else
        WindowAppendQ2(w, q2);
    if (w.bytes > kWindowBytesLimit)
        w.full = true;
}

void TTDVdac4EspCpu::WindowAppendQ2(ScrubWindow& w, Vdac4BomzhCore* q2)
{
    WindowQ2& c = w.core;
    std::vector<uint8_t>& state = c.states.emplace_back();
    if (q2 == nullptr)
        return;
    if (c.states.size() > 1 && q2->Memory() != nullptr && w.shadow[3].size() == Vdac4BomzhCore::kMemoryBytes)
    {
        WindowStep step;
        const uint8_t* live = q2->Memory();
        uint8_t* shadow = w.shadow[3].data();
        for (size_t at = 0; at < Vdac4BomzhCore::kMemoryBytes; at += kTTDPieceSize)
        {
            if (std::memcmp(live + at, shadow + at, kTTDPieceSize) == 0)
                continue;
            step.pages.push_back(static_cast<uint32_t>(3u << 24 | at / kTTDPieceSize));
            step.before.insert(step.before.end(), shadow + at, shadow + at + kTTDPieceSize);
            step.after.insert(step.after.end(), live + at, live + at + kTTDPieceSize);
            std::memcpy(shadow + at, live + at, kTTDPieceSize);
        }
        c.bytes += step.before.size() + step.after.size() + step.pages.size() * sizeof(uint32_t);
        c.steps.push_back(std::move(step));
    }
    else if (c.states.size() > 1)
        c.steps.emplace_back();
    Vdac4EspStateWriter writer(state);
    q2->Save(writer);
    c.bytes += state.size();
}

void TTDVdac4EspCpu::WindowMoveTo(size_t to, Vdac4BomzhCore* q2)
{
    ScrubWindow& w = _window;
    // The shadow, step by step, to that capture's memory
    auto apply = [this, &w](const WindowStep& step, bool back) {
        const std::vector<uint8_t>& bytes = back ? step.before : step.after;
        size_t offset = 0;
        for (uint32_t page : step.pages)
        {
            const size_t r = page >> 24;
            std::vector<uint8_t>& shadow = w.shadow[r];
            const size_t at = static_cast<size_t>(page & 0xFFFFFF) * kTTDPieceSize;
            const size_t n = std::min<size_t>(kTTDPieceSize, shadow.size() - at);
            std::memcpy(shadow.data() + at, bytes.data() + offset, n);
            offset += n;
            if (r < 3)
                WindowRehash(r, page & 0xFFFFFF);
        }
    };
    // The core's steps beside the ESP's, one per capture after the first (none while the core does not run)
    const bool core = w.core.steps.size() == w.steps.size();
    while (w.at > to)
    {
        --w.at;
        apply(w.steps[w.at], true);
        if (core)
            apply(w.core.steps[w.at], true);
    }
    while (w.at < to)
    {
        apply(w.steps[w.at], false);
        if (core)
            apply(w.core.steps[w.at], false);
        ++w.at;
    }
    WindowSyncLive(q2);
}

void TTDVdac4EspCpu::WindowSyncLive(Vdac4BomzhCore* q2)
{
    // Whatever the live memory went through since (a run, the engine's restore of a keyframe, a live state), the
    // pages that differ from the shadow are written back: the live memory is the capture's
    for (size_t r = 0; r < 4; ++r)
    {
        size_t size = 0;
        uint8_t* live = WindowRegion(r, q2, size);
        const uint8_t* shadow = _window.shadow[r].data();
        if (size != _window.shadow[r].size())
            continue;
        for (size_t at = 0; at < size; at += kTTDPieceSize)
        {
            const size_t n = std::min<size_t>(kTTDPieceSize, size - at);
            if (std::memcmp(live + at, shadow + at, n) == 0)
                continue;
            std::memcpy(live + at, shadow + at, n);
            ++_stats.windowPagesMoved;
        }
    }
}

TTDVdac4EspCpu::ReplayPoint* TTDVdac4EspCpu::FindReplayPoint(uint64_t keyHash, const std::vector<uint8_t>& journal)
{
    ReplayPoint* best = nullptr;
    for (ReplayPoint& p : _points)
        if (p.keyHash == keyHash && p.journal.size() <= journal.size() &&
            (!best || p.journal.size() > best->journal.size()) &&
            std::equal(p.journal.begin(), p.journal.end(), journal.begin()))
            best = &p;
    if (best)
        best->used = ++_pointClock;
    return best;
}

void TTDVdac4EspCpu::KeepReplayPoint(uint64_t keyHash, const uint8_t* journal, size_t size, bool q2)
{
    ReplayPoint* slot = nullptr;
    for (ReplayPoint& p : _points)
        if (p.keyHash == keyHash && p.journal.size() == size && std::equal(journal, journal + size, p.journal.begin()))
        {
            p.used = ++_pointClock;  // the same point again: it holds this already
            return;
        }
    _points.reserve(kReplayPoints);
    if (_points.size() < kReplayPoints)
        slot = &_points.emplace_back();
    if (!slot)
        slot = &*std::min_element(_points.begin(), _points.end(),
                                  [](const ReplayPoint& a, const ReplayPoint& b) { return a.used < b.used; });
    vdac4::EspAppHost& host = _board.Runtime().Host();
    slot->keyHash = keyHash;
    slot->journal.assign(journal, journal + size);
    host.SaveState(slot->state);
    slot->reads = host.JournalReadMap();
    vdac4::EspMemory& memory = host.Memory();
    slot->psram.assign(memory.PsramBytes().begin(), memory.PsramBytes().end());
    slot->sram.assign(memory.SramBytes().begin(), memory.SramBytes().end());
    slot->rom.assign(memory.RomBytes().begin(), memory.RomBytes().end());
    // The Quake II core the replay fed: its state and SDRAM at this point too
    slot->q2State.clear();
    slot->q2Sdram.clear();
    Vdac4BomzhCore* core = q2 ? _board.Tang().Q2Model() : nullptr;
    if (core != nullptr && core->Memory() != nullptr)
    {
        Vdac4EspStateWriter w(slot->q2State);
        core->Save(w);
        slot->q2Sdram.assign(core->Memory(), core->Memory() + Vdac4BomzhCore::kMemoryBytes);
    }
    else
    {
        slot->q2State.shrink_to_fit();
        slot->q2Sdram.shrink_to_fit();
    }
    slot->used = ++_pointClock;
}

/// endregion </Vdac4EspCpu>

/// region <Vdac4Q2>

TTDVdac4Q2::TTDVdac4Q2(Vdac4Tang& tang, const TTDVdac4EspCpu& espCpu) : _tang(tang), _espCpu(espCpu)
{
    // The model (and its SDRAM) exists from here on: the region is the same memory for every session
    if (Vdac4BomzhCore* core = _tang.Q2Model(); core && core->IsReady())
        _tracker.Bind(core->Memory(), Vdac4BomzhCore::kMemoryBytes);
}

size_t TTDVdac4Q2::TTDStateSize() const
{
    return kQ2MaxState;
}

bool TTDVdac4Q2::TTDStateWithoutRegions(std::vector<uint8_t>& state) const
{
    state.clear();
    Vdac4EspStateWriter w(state);
    _tang.SaveQ2(w, Vdac4Tang::Q2Part::Live);
    return true;
}

size_t TTDVdac4Q2::TTDStateWithoutRegionsLimit() const
{
    return kQ2MaxEngineBlob;
}

bool TTDVdac4Q2::TTDLoadStateWithoutRegions(const uint8_t* state, size_t size)
{
    // After Vdac4EspCpu: its keyframe and replay gave the core; this checkpoint's Evo side and picture now
    _loadDivergence.clear();
    Vdac4EspStateReader r(state, size);
    bool matches = true;
    if (!_tang.LoadQ2(r, Vdac4Tang::Q2Part::Live, &matches) || !r.AtEnd())
        return false;
    if (!matches)
        _loadDivergence = "the Quake II core's replay ended at another state";
    return true;
}

bool TTDVdac4Q2::TTDLoadDiverged(std::string& detail)
{
    if (_loadDivergence.empty())
        return false;
    detail = _loadDivergence;
    _loadDivergence.clear();
    return true;
}

void TTDVdac4Q2::TTDSaveStateTo(std::vector<uint8_t>& out) const
{
    BeginSized(out);
    Vdac4EspStateWriter w(out);
    w.U32(kQ2FullMagic);
    std::vector<uint8_t> blob;
    Vdac4EspStateWriter whole(blob);
    _tang.SaveQ2(whole, Vdac4Tang::Q2Part::Whole);
    w.Blob(blob);
    const uint8_t* memory = _tracker.Memory();
    w.Bool(memory != nullptr);
    if (memory)
        PutSparse(w, memory, _tracker.Bytes());
    EndSized(out);
}

void TTDVdac4Q2::TTDSaveState(uint8_t* dst) const
{
    std::vector<uint8_t> out;
    TTDSaveStateTo(out);
    std::memcpy(dst, out.data(), out.size());
}

void TTDVdac4Q2::TTDLoadState(const uint8_t* src)
{
    const uint32_t size = SizedLength(src);
    if (size < 4 || size > kQ2MaxState)
        return;
    Vdac4EspStateReader r(src + 4, size - 4);
    if (r.U32() != kQ2FullMagic)
        return;
    std::vector<uint8_t> blob;
    if (!r.Blob(blob, kQ2MaxEngineBlob))
        return;
    const bool hasMemory = r.Bool();
    uint8_t* memory = _tracker.Memory();
    if (!r.Ok() || hasMemory != (memory != nullptr))
        return;
    if (memory)
    {
        // Checked first: the SDRAM stays as it is if the state does not fit
        Vdac4EspStateReader check = r;
        if (!GetSparse(check, memory, _tracker.Bytes(), false) || !check.AtEnd())
            return;
        (void)GetSparse(r, memory, _tracker.Bytes(), true);
        // The memory moved without marks: a recording stores it whole at its next capture (LoadQ2 moves the
        // Tang's epoch, so that capture is a keyframe of the ESP)
        _tracker.MarkAll();
    }
    else if (!r.AtEnd())
        return;
    Vdac4EspStateReader whole(blob.data(), blob.size());
    (void)_tang.LoadQ2(whole, Vdac4Tang::Q2Part::Whole);
}

uint64_t TTDVdac4Q2::TTDHashState() const
{
    std::vector<uint8_t> blob;
    Vdac4EspStateWriter w(blob);
    _tang.SaveQ2(w, Vdac4Tang::Q2Part::Whole);
    return Hash64(blob.data(), blob.size());
}

TTDDeviceDescriptor TTDVdac4Q2::TTDDescribe() const
{
    TTDDeviceDescriptor d = TTDSerializable::TTDDescribe();
    // The Tang's state says whether the core runs; the ESP's keyframe and replay give the core (Vdac4EspCpu restores
    // after the Tang); this checkpoint's Evo side and picture come last
    d.restoreAfter.push_back({TTDDeviceType::Vdac4EspCpu, "vdac4espcpu"});
    return d;
}

void TTDVdac4Q2::TTDRegions(std::vector<TTDDeviceRegion>& out)
{
    if (_tracker.Memory() == nullptr)
        return;
    TTDDeviceRegion r;
    r.desc.id = TTDRegionId::Vdac4Q2Sdram;
    r.desc.name = "vdac4.q2.sdram";
    r.desc.ownerType = static_cast<uint16_t>(TTDDeviceType::Vdac4Q2);
    r.desc.memory = _tracker.Memory();
    r.desc.bytes = static_cast<uint32_t>(_tracker.Bytes());
    r.desc.pieces = _tracker.Pieces();
    r.desc.storedAtKeyframes = true;
    r.tracker = &_tracker;
    out.push_back(r);
}

void TTDVdac4Q2::TTDBeforeCapture()
{
    // The SDRAM moves with the ESP's keyframes: offered whole at one (the engine keeps the pieces that changed),
    // never in between, where the ESP's replay computes it again
    if (_armed && _espCpu.LastCaptureKeyed())
        _tracker.MarkAll();
}

void TTDVdac4Q2::TTDBeforeRestore()
{
    // Between keyframes the SDRAM moved on unmarked, and a restore re-runs it: every piece is restored
    if (_armed)
        _tracker.MarkAll();
}

/// endregion </Vdac4Q2>

}  // namespace ttd
