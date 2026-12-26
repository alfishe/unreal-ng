#pragma once

/// @file pollmonitor.h
/// @brief Wait accounting: the CPU time a program spends polling a status until it changes (a DMA busy bit, the
/// FT812's REG_DLSWAP, the coprocessor's REG_CMD_READ, a link marker), told apart from work. The frame cost
/// (GET /frame_cost) sees only HALT as idle; a poll loop looks like work there. docs/emulator/analysis/waits.md
///
/// The sources report every status read they decode (Read): an FT812 register read of 1..4 bytes over the VDAC2 SPI
/// (EveHostCard), a TS-Conf register read (#xxAF), a VDAC4 ESP link buffer read (Vdac4EspSpi RDBUF), a port the user
/// names. The time between two reads of the same status is wait when they are one poll loop's: the same reading
/// instruction (PC), no further apart than twice the shortest interval seen at that PC (the loop's period; max_gap
/// CPU T-states at most), and the status did not change between them, or had not changed before (the read that sees
/// the change ends the wait). A poll of two reads (busy, then idle) counts once the status holds or the loop ends; a
/// loop whose value changes at every read (a counter read as data) is none. Work between two polls (setting up the
/// next DMA, drawing) is longer than the loop:
///
///     reads   80  80  80  00 ...work... 00 ...work... 80  80  00     (one PC, a 41 T loop)
///     wait      ==========                              ======
///
/// A reading instruction is a site with its callers: the innermost kCallers calls (CALL / RST) open when it read,
/// from a shadow call stack the monitor keeps from the CPU's calls and returns (Z80::AddFlowHook) while it is on. A
/// status read inside a shared routine (the SPI transfer every FT812 read goes through) then tells apart the loops that
/// call it, and the report names them. The stack follows the stack slots, so a routine left by a jump, an SP reload
/// or an interrupt's return drops the frames it abandoned; the calls open when the monitor starts are not known.
///
/// Time is the CPU's monotonic T-state count (EmulatorState::cpu_t_states + Z80::t). The total per frame counts each
/// T-state once when two statuses are polled in one loop (the per-status numbers each count their own).
///
/// Cost: off, the sources test one pointer (EmulatorContext::pPollMonitor) and no flow hook listens; on, a locked map
/// update per read and a few stores per CALL / RST / RET.
/// The emulation thread reports, any thread reads (Snapshot).

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

/// Where a status read comes from
enum class PollSource : uint8_t
{
    Ft812Register = 0,  ///< an FT812 register read over the VDAC2 card's SPI (address: the chip address)
    TsConfRegister,     ///< a TS-Conf register read, port #xxAF (address: the register)
    Vdac4Link,          ///< a VDAC4 ESP link buffer read, RDBUF (address: the buffer offset; value: its first byte)
    Port,               ///< a port the user named (address: the port)
    Count
};

const char* PollSourceName(PollSource source);

class EmulatorContext;
class Memory;
class Z80;

/// A source's report (behind its `if (context->pPollMonitor)` test): the time and the PC from the main CPU, nothing
/// during a time travel replay (it re-runs time already counted) or while the source is off. `pc` < 0: the
/// instruction at the CPU's last M1
void ReportPollRead(EmulatorContext& context, PollSource source, uint32_t address, uint32_t value, int32_t pc = -1);

class PollMonitor
{
public:
    static constexpr uint32_t kDefaultMaxGap = 4096;  ///< CPU T-states between two reads of one poll loop
    static constexpr size_t kTopPcs = 8;
    static constexpr size_t kMaxKeys = 4096;          ///< statuses tracked; reads of more are counted, not split
    static constexpr size_t kCallers = 3;             ///< the callers a site keeps, innermost first
    static constexpr size_t kMaxFrames = 64;          ///< the shadow call stack's depth (the outermost dropped)

    /// A port the user watches: (port & mask) == (value & mask)
    struct PortRule
    {
        uint16_t port = 0;
        uint16_t mask = 0xFFFF;
    };

    struct Settings
    {
        uint32_t maxGap = kDefaultMaxGap;
        uint32_t sources = (1u << static_cast<uint32_t>(PollSource::Ft812Register)) |
                           (1u << static_cast<uint32_t>(PollSource::TsConfRegister)) |
                           (1u << static_cast<uint32_t>(PollSource::Vdac4Link));
        std::vector<PortRule> ports;
    };

    /// A call open at a read: the CALL / RST instruction's address and the physical page it ran from
    struct Caller
    {
        uint16_t pc = 0;
        uint32_t page = 0;
        bool operator==(const Caller& other) const { return pc == other.pc && page == other.page; }
    };

    /// A reading instruction of a status, with its callers
    struct PcView
    {
        uint16_t pc = 0;
        uint32_t page = 0;     ///< the physical page the instruction ran from (Memory::ExecPhysOffset >> 14)
        std::vector<Caller> callers;  ///< innermost first, kCallers at most; none: called before the monitor started
        uint64_t count = 0;    ///< its reads that ended a wait interval
        uint32_t loopT = 0;    ///< the shortest interval between two of its reads (the poll loop's period); 0: none
    };

    /// One status, as read back
    struct KeyView
    {
        PollSource source = PollSource::Port;
        uint32_t address = 0;
        uint64_t reads = 0;
        uint64_t waitIntervals = 0;  ///< read-to-read intervals counted as wait
        uint64_t waitT = 0;          ///< their T-states
        uint64_t lastFrameWaitT = 0; ///< in the last closed frame
        uint64_t longestWaitT = 0;   ///< the longest unbroken wait
        uint32_t lastValue = 0;
        std::vector<PcView> pcs;     ///< the PCs that read it, most waiting reads first (kTopPcs)
    };

    struct Snapshot
    {
        bool on = false;
        Settings settings;
        uint64_t frames = 0;         ///< frames closed while on
        uint64_t frameT = 0;         ///< their CPU T-states
        uint64_t waitT = 0;          ///< wait over all statuses, each T-state once
        uint64_t lastFrameWaitT = 0;
        uint64_t lastFrameT = 0;
        uint64_t currentFrameWaitT = 0;
        uint64_t reads = 0;
        uint64_t untracked = 0;      ///< reads past kMaxKeys statuses
        std::vector<KeyView> keys;   ///< most wait first
    };

    /// Off -> on: the counters start from zero; `cpu` (may be null) gives the callers, `memory` their pages. The
    /// caller holds the CPU (Emulator::CpuHold)
    void Start(const Settings& settings, Z80* cpu = nullptr, Memory* memory = nullptr);
    /// The CPU held too: the flow hook goes
    void Stop();
    ~PollMonitor();
    /// Forget the counters; stays on or off
    void Clear();
    bool IsOn() const { return _on; }

    bool SourceOn(PollSource source) const { return (_settings.sources >> static_cast<uint32_t>(source)) & 1u; }
    /// A port the user named (PollSource::Port)
    bool WatchesPort(uint16_t port) const;

    /// A status read: `now` the CPU's monotonic T-state count, `pc` the reading instruction's, `page` the physical
    /// page it ran from
    void Read(PollSource source, uint32_t address, uint32_t value, uint16_t pc, uint32_t page, uint64_t now);
    /// A frame of `frameT` CPU T-states closed (Core::AdjustFrameCounters)
    void FrameEnd(uint64_t frameT);

    /// The shadow call stack (the flow hook; the emulation thread): a CALL / RST at `at` pushed its return address
    /// to `slot`; a return popped the one at `slot`
    void Call(uint16_t at, uint16_t slot);
    void Return(uint16_t slot);
    /// Its open calls (tests)
    size_t Depth() const { return _depth; }

    Snapshot GetSnapshot() const;

private:
    /// A reading instruction and its callers: a site's identity
    struct Site
    {
        uint16_t pc = 0;
        uint8_t depth = 0;
        uint32_t page = 0;
        Caller callers[kCallers]{};
        bool operator==(const Site& other) const;
    };
    struct SiteHash
    {
        size_t operator()(const Site& site) const;
    };

    struct PcState
    {
        uint64_t count = 0;
        uint32_t loopT = UINT32_MAX;
    };

    struct Frame
    {
        uint16_t slot = 0;
        Caller caller;
    };

    struct KeyState
    {
        uint64_t reads = 0;
        uint64_t waitIntervals = 0;
        uint64_t waitT = 0;
        uint64_t frameWaitT = 0;
        uint64_t lastFrameWaitT = 0;
        uint64_t runT = 0;
        uint64_t longestWaitT = 0;
        uint64_t lastTime = 0;
        uint32_t lastValue = 0;
        uint32_t prevValue = 0;
        Site lastSite;        ///< the last read's
        uint8_t history = 0;  ///< reads seen since the chain started (saturates at 2)
        /// A chain's first interval that saw a change: wait if the status then holds or the loop ends (a poll of two
        /// reads), none if it changes again (a value that changes at every read)
        bool pending = false;
        uint64_t pendingFrom = 0;
        uint64_t pendingGap = 0;
        Site pendingSite;
        std::unordered_map<Site, PcState, SiteHash> pcs;
    };

    void ResetCounters();
    /// An interval of `key` that is wait: its counters and the total (each T-state once over all statuses)
    void Book(KeyState& key, PcState& site, uint64_t from, uint64_t gap);
    void ConfirmPending(KeyState& key);
    /// The read's site: `pc` on `page` with the innermost open calls
    Site SiteOf(uint16_t pc, uint32_t page) const;
    void Unhook();

    mutable std::mutex _mutex;
    bool _on = false;
    Settings _settings;
    std::unordered_map<uint64_t, KeyState> _keys;  ///< (source << 32) | address
    uint64_t _coveredUntil = 0;  ///< the total's wait counted up to this time (two statuses in one loop count once)
    uint64_t _frames = 0;
    uint64_t _frameT = 0;
    uint64_t _waitT = 0;
    uint64_t _frameWaitT = 0;
    uint64_t _lastFrameWaitT = 0;
    uint64_t _lastFrameT = 0;
    uint64_t _reads = 0;
    uint64_t _untracked = 0;

    // The shadow call stack: the emulation thread's only (the flow hook, Read); reset with the CPU held (Start)
    Z80* _cpu = nullptr;
    Memory* _memory = nullptr;
    Frame _stack[kMaxFrames]{};
    size_t _depth = 0;
};
