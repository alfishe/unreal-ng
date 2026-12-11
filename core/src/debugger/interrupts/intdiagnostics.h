#pragma once

/// @file intdiagnostics.h
/// @brief Frame INT event capture (docs/emulator/analysis/interrupts.md, inspeccy-borrowings F4 step 2): records of
/// the pulses that ended untaken, of acceptances while a guard was busy and of late acceptances, with the CPU state
/// at that moment; per (page, PC) counts of where the CPU was when pulses were lost.
///
/// The always-on counters live in the CPU (Z80::IntPulseStats); this is the optional part. Installed in the CPU with
/// Z80::SetIntDiagnostics (the CPU held): the CPU calls it only from its out-of-line pulse functions (a pulse ended
/// untaken, an acknowledge of the frame pulse), so the capture costs nothing per instruction, and nothing at all
/// when it is not installed. A TTD replay pass never reaches it (the CPU does not count replayed pulses).
///
/// Records go into a preallocated ring (the newest max_events kept; `omitted` counts the overwritten ones); guards
/// are read with the debugger's side-effect-free reads; nothing is symbolized during the run.
///
/// Configuration (JSON):
///   {"version": 1, "events": ["missed", "guard_busy", "late"], "max_events": 256, "late_t": 200,
///    "guards": [{"name": "busy", "at": "$5C78" | "ram2:$0100", "symbol": "UpdateGuard", "type": "u8" | "u16le",
///                "idle": 0}]}

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "emulator/memory/memory.h"

struct EmulatorContext;
class Z80;

namespace interrupts
{

/// Why a record was made. The missed kinds follow Z80::IntPulseStats' reasons
enum class EventKind : uint8_t
{
    MissedDi,        ///< IFF1 = 0 when the window ended, not halted
    MissedDiHalt,    ///< halted with IFF1 = 0
    MissedEiShadow,  ///< the window ended on an EI shadow or a pending prefix
    MissedIff1Set,   ///< IFF1 = 1: no boundary inside the window allowed an acceptance
    MissedNmi,       ///< an NMI acceptance dropped the pulse
    GuardBusy,       ///< accepted while a guard held a non-idle value
    Late,            ///< the first acceptance came more than late_t T-states after the rise
    Count
};
constexpr size_t kEventKinds = static_cast<size_t>(EventKind::Count);
const char* EventKindName(EventKind kind);
inline bool IsMissed(EventKind kind) { return kind <= EventKind::MissedNmi; }

constexpr uint32_t kMaxGuards = 16;
constexpr uint32_t kDefaultMaxEvents = 256;
constexpr uint32_t kMaxMaxEvents = 65536;
constexpr uint32_t kMaxBuckets = 256;

struct GuardSpec
{
    std::string name;
    std::string at;      ///< "$5C78" (a Z80 address: whatever is mapped there) or "ram2:$0100" (a physical page)
    std::string symbol;  ///< instead of `at`: a label (its page when it has one)
    bool wide = false;   ///< u16le, else u8
    uint32_t idle = 0;
};

struct Config
{
    bool missed = true;
    bool guardBusy = true;
    bool late = false;
    uint32_t maxEvents = kDefaultMaxEvents;  ///< 0: counts only
    uint32_t lateT = 0;                      ///< `late` records an acceptance later than this; 0 with late on = 200
    std::vector<GuardSpec> guards;
    std::string source = "inline";  ///< the file, or "inline"
};

/// JSON text into a configuration; false with the reason
bool ParseConfig(const std::string& text, Config& out, std::string& error);
/// "missed,late" into the three switches; false with the reason
bool ParseEvents(const std::string& text, Config& out, std::string& error);

/// The test plans' `irq:<field>` metrics: the CPU's frame INT counters (raised, accepted, retriggered, missed,
/// missed_di, missed_di_halt, missed_ei_shadow, missed_iff1_set, missed_nmi, masked) and the capture's guard_busy /
/// late counts (0 while it never ran). The index of the field, -1 for an unknown one
int MetricField(const std::string& field);
uint64_t MetricValue(int field, const Z80& cpu, const class IntDiagnostics* diagnostics);

/// One record, fixed size
struct Event
{
    uint64_t index = 0;  ///< 0-based since the start (or the last reset)
    uint64_t frame = 0;
    uint32_t t = 0;      ///< T-state in the frame
    uint32_t latency = 0;  ///< acceptances: T-states from the rise; missed: 0
    uint32_t page = 0;   ///< the global page PC executes from (RAM pages first)
    uint16_t pc = 0;
    uint16_t sp = 0;
    EventKind kind = EventKind::MissedDi;
    uint8_t iff1 = 0;
    uint8_t iff2 = 0;
    uint8_t im = 0;
    uint8_t halted = 0;
    uint16_t guardBusyMask = 0;  ///< bit i: guard i held a non-idle value
    std::array<uint16_t, kMaxGuards> guardValues{};
};

/// Where the CPU was when pulses were lost
struct Bucket
{
    uint32_t page = 0;
    uint16_t pc = 0;
    uint64_t count = 0;
};

struct GuardState
{
    GuardSpec spec;
    std::string where;  ///< as resolved: "$5C78" or "RAM 2:$0100"
    uint64_t busy = 0;  ///< acceptances with a non-idle value
};

/// A consistent copy for the report
struct Snapshot
{
    bool active = false;
    Config config;
    std::vector<GuardState> guards;
    std::array<uint64_t, kEventKinds> counts{};  ///< events by kind, recorded or not
    uint64_t recorded = 0;  ///< records made (index of the next one)
    uint64_t omitted = 0;   ///< records overwritten in the ring, or not kept (max_events 0)
    uint64_t bucketOverflow = 0;  ///< missed pulses at a (page, PC) past the 256 buckets
    std::vector<Event> events;    ///< oldest first
    std::vector<Bucket> buckets;  ///< by count, most first
};

class IntDiagnostics
{
public:
    explicit IntDiagnostics(EmulatorContext* context);
    ~IntDiagnostics();
    IntDiagnostics(const IntDiagnostics&) = delete;
    IntDiagnostics& operator=(const IntDiagnostics&) = delete;

    /// Resolve the guards, allocate the ring, forget what was captured, and install in the CPU. The caller holds the
    /// CPU (Emulator::CpuHold). On a refusal nothing changes
    bool Start(Config config, std::string& error);
    /// Uninstall; what was captured stays readable. The caller holds the CPU
    void Stop();
    /// Forget the records, buckets and counts (the configuration stays)
    void Reset();
    bool Active() const { return _active; }
    Snapshot Read() const;

    /// region <CPU hooks (emulation thread)>
    void OnMissed(const Z80& cpu, EventKind kind);
    /// @p first the pulse's first acknowledge (else a retrigger); @p latency T-states from the rise
    void OnAccepted(const Z80& cpu, uint64_t latency, bool first);
    /// endregion </CPU hooks>

private:
    struct ResolvedGuard
    {
        const uint8_t* host = nullptr;  ///< a physical location, else read through the Z80 address
        uint16_t addr = 0;
        bool wide = false;
        uint32_t idle = 0;
    };

    uint16_t ReadGuard(const ResolvedGuard& g) const;
    void Record(const Z80& cpu, EventKind kind, uint32_t latency, uint16_t busyMask,
                const std::array<uint16_t, kMaxGuards>& values);
    uint16_t ReadGuards(std::array<uint16_t, kMaxGuards>& values) const;

    EmulatorContext* _context = nullptr;
    Memory* _memory = nullptr;
    mutable std::mutex _mutex;  ///< the hooks run at most a few times a frame; readers on other threads
    bool _active = false;
    Config _config;
    std::vector<ResolvedGuard> _resolved;
    std::vector<GuardState> _guards;
    std::vector<Event> _ring;  ///< max_events slots
    uint64_t _recorded = 0;
    std::array<uint64_t, kEventKinds> _counts{};
    std::array<Bucket, kMaxBuckets> _buckets{};
    uint32_t _bucketCount = 0;
    uint64_t _bucketOverflow = 0;
};

}  // namespace interrupts
