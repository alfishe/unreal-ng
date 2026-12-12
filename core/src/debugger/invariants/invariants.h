#pragma once

/// @file invariants.h
/// @brief Live invariants (docs/emulator/analysis/invariants.md): facts a program must keep while it runs, checked by
/// breakpoint taps, with a record per violation, an optional stop, and a failed test plan.
///
/// Rule kinds:
///   readonly           write taps over the ranges (Z80 addresses, or a physical page's offsets: caught through any
///                      slot the page is mapped into)
///   exec_only_in       execution taps over the Z80 addresses outside the ranges
///   sp_within lo..hi   one execution tap over the whole space comparing SP at each instruction start; one violation
///                      per excursion (SP back inside re-arms it); the record names the instruction that moved SP
///   write_before_read  read + write taps over the ranges and a byte map: the first read of a byte not written since
///                      the load is a violation (once per byte). initial "written" (default: what is there at the
///                      load counts as written) or "unwritten" (RAM the program must set itself)
///
/// Actions (per rule, else the file's): record (default); stop (the machine stops as at a breakpoint; a direct run
/// ends: before the instruction for the execution kinds, after it for memory kinds); fail (stop, and a running test
/// plan fails at the step).
///
/// Free when no rule is loaded: no tap, nothing armed. Loaded rules cost what the equivalent user watchpoints and
/// execution breakpoints cost (taps share their filters and resolve).
///
/// Rule file: JSON {"version": 1, "rules": [{name, kind, ranges | lo hi, initial?, on_violation?}], "max_violations"?,
/// "on_violation"?}; or Inspeccy's .inv text ("readonly8k = [10:0000-10:1fff]", "readonly16k = [2:0000-2:00ff)",
/// '#' comments; 8K page p is RAM page p/2, offset (p % 2) * $2000). A range is "$8000-$9FFF", "$8000" (one byte),
/// "ram2:$0000-$1FFF", "rom1", "cache0:$0100" (a physical page's offsets; the page alone is all of it).

#include <atomic>
#include <memory>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "debugger/breakpoints/breakpointmanager.h"

struct EmulatorContext;

namespace invariants
{

enum class Kind : uint8_t
{
    ReadOnly,
    ExecOnlyIn,
    SpWithin,
    WriteBeforeRead,
};

enum class Action : uint8_t
{
    Record,
    Stop,
    Fail,
};

const char* KindName(Kind kind);
/// The name of the bug a violation of the kind is, as findings name them: code_overwritten, exec_outside,
/// stack_out_of_bounds, read_unwritten
const char* BugName(Kind kind);
const char* ActionName(Action action);

struct Range
{
    bool physical = false;  ///< a page's offsets (start..end within 0..$3FFF), else Z80 addresses
    MemoryBankModeEnum type = BANK_RAM;
    uint16_t page = 0;
    uint16_t start = 0;
    uint16_t end = 0;  ///< inclusive
    std::string text;  ///< as written
};

struct Rule
{
    std::string name;
    Kind kind = Kind::ReadOnly;
    Action action = Action::Record;
    std::vector<Range> ranges;
    uint16_t lo = 0;       ///< sp_within
    uint16_t hi = 0xFFFF;  ///< sp_within, inclusive
    bool initialWritten = true;  ///< write_before_read
};

struct RuleSet
{
    std::vector<Rule> rules;
    uint32_t maxViolations = 1000;  ///< records kept; later violations are counted (dropped)
    std::string source;             ///< the file, or "inline"
};

constexpr uint32_t kMaxRules = 64;
constexpr uint32_t kMaxRangesPerRule = 256;
constexpr uint32_t kMaxViolationsLimit = 1000000;

/// JSON or .inv text into rules; false with the reason (and where) in `error`
bool ParseRules(const std::string& text, RuleSet& out, std::string& error);
/// One range ("$8000-$9FFF", "ram2:$0000-$1FFF", "rom1"); false with the reason
bool ParseRange(const std::string& text, Range& out, std::string& error);

/// One violation as recorded on the emulation thread
struct Violation
{
    uint64_t index = 0;   ///< 0-based, in the order they happened (since the load)
    uint32_t rule = 0;
    uint16_t address = 0;  ///< the CPU address accessed or executed; sp_within: SP
    uint16_t page = 0xFFFF;  ///< the global page of the access (RAM pages first, as the profile names them)
    int value = -1;        ///< the byte written or read; -1 for the execution kinds
    uint16_t pc = 0;       ///< the instruction (sp_within: the one that moved SP)
    uint16_t sp = 0;
    uint64_t frame = 0;
    uint32_t t = 0;        ///< T-state in the frame
};

/// One place violations happen: the same rule, address and instruction (sp_within: the instruction alone, the address
/// its first SP), every violation counted, recorded or not
struct Place
{
    uint32_t rule = 0;
    uint16_t address = 0;
    uint16_t page = 0xFFFF;
    uint16_t pc = 0;
    uint64_t count = 0;
    uint64_t first = 0;       ///< the index of the first violation here
    uint64_t lastFrame = 0;
};

/// The places counted at most: more are counted in placesOverflow
inline constexpr size_t kMaxPlaces = 4096;

struct Counts
{
    uint64_t total = 0;     ///< violations since the load
    uint64_t recorded = 0;  ///< kept (at most maxViolations)
    uint64_t dropped = 0;   ///< past maxViolations
    uint64_t failures = 0;  ///< violations of fail rules
};

/// The rules of one emulator and their taps (DebugManager::GetInvariants)
class Engine : public IBreakpointTapSink
{
public:
    explicit Engine(EmulatorContext* context);
    ~Engine() override;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /// Replace the rules (and the violations) with `set`, arming its taps; on a refusal nothing stays armed
    bool Load(RuleSet set, std::string& error);
    /// Remove the rules, their taps and the violations
    void Clear();
    bool Armed() const { return _sink != BRK_NO_TAP; }
    RuleSet Rules() const;
    Counts GetCounts() const;
    std::vector<uint64_t> PerRule() const;
    /// The records from index `since` on, at most `limit`
    std::vector<Violation> Violations(uint64_t since, uint32_t limit) const;
    uint64_t Failures() const { return _failures.load(std::memory_order_acquire); }
    /// The places, most violations first; `overflow`: violations at places past kMaxPlaces
    std::vector<Place> Places(uint64_t& overflow) const;
    /// The first record of a fail rule from index `since` on, if any
    bool FirstFailure(uint64_t since, Violation& out) const;

    void OnTap(const BreakpointTapHit& hit) override;

private:
    struct RangeState
    {
        std::vector<uint8_t> written;  ///< write_before_read: a flag per byte of the range
    };
    struct RuleState
    {
        std::vector<RangeState> ranges;
        bool spOutside = false;
        uint16_t lastPc = 0;  ///< sp_within: the previous instruction start
    };

    bool Arm(std::string& error);
    bool AddTap(uint32_t cookie, uint8_t access, const Range& range, bool stops, std::string& error);
    void Note(uint32_t rule, uint16_t address, int value, uint16_t pc);
    uint16_t PageOf(uint16_t address) const;
    static size_t IndexIn(const Range& range, uint16_t address);

    EmulatorContext* _context;
    BreakpointManager* _manager = nullptr;
    uint8_t _sink = BRK_NO_TAP;
    RuleSet _set;
    std::vector<RuleState> _state;
    std::unique_ptr<std::atomic<uint64_t>[]> _perRule;  ///< violations per rule (the rule count's entries)

    mutable std::mutex _mutex;  ///< the records (written on a violation only)
    std::vector<Violation> _records;
    std::unordered_map<uint64_t, size_t> _placeIndex;  ///< (rule, address, pc) -> _places
    std::vector<Place> _places;
    uint64_t _placesOverflow = 0;
    std::atomic<uint64_t> _total{0};
    std::atomic<uint64_t> _failures{0};
};

}  // namespace invariants
