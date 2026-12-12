#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "debugger/analyzers/ianalyzer.h"
#include "debugger/breakpoints/breakpointmanager.h"

class EmulatorContext;

/// SectionTimerAnalyzer: the time of code sections between markers, the machine never stopped
/// (breakpoints-and-traces.md, "Section timing"; POC 050). Two kinds of marker pairs: address pairs (an entry address
/// and one or more exit addresses, exec taps on them) and opcode pairs (an LD r,r of one register opens a pass, of
/// another closes it: the code under test marks itself, BreakpointManager::SetOpcodeTaps). The CPU's int_accept /
/// int_return events give the interrupts: a pass's gross time is exit minus entry, its net time the gross minus the
/// interrupts that ran inside it (acknowledge to the return's end, contention and waits included). Time is global:
/// the CPU T-states of the closed frames (EmulatorState::cpu_t_states, each frame at its own scaled length, so a speed
/// change mid-run keeps the lengths right) + T in the frame, so a pass may cross frames. A section with no exit is a
/// period: each visit of its entry closes the previous pass and opens the next (one turn of a main loop); it nests in
/// nothing, so other sections' exits never end it. Each section has a budget (T-states; the frame by default, the frame
/// plus the INT window for a period): the passes over it are counted; the median and p95 are computed when
/// the results are read, from the kept passes.
///
/// The feature 'sectiontimer' (off by default) gates all of it: off, Start and the edits are refused and the timer
/// holds no memory and no tap; switching it on starts the timer with the default markers (the opcode pairs where the
/// machine allows them, the labels X / X.End), switching it off stops it and frees everything.
///
/// The state machine: an entry pushes a pass; an entry of an open section drops it and the passes above it (it left
/// without its exit), unless the sections are recursive; an exit closes the innermost open pass of its section and
/// drops the passes above it (open periods stay); an exit with no open pass is an orphan once the section was entered. A break condition
/// stops the machine at the exit of the pass that meets it, in a run that honours breakpoints (run_frames does not:
/// nothing is stopped or recorded there). The passes are a ring of the last `capacity`; the statistics count every
/// pass. The results are read at any time (a lock per marker hit). The pairs can be added, changed and removed while
/// the timer runs (the taps re-armed with the CPU held): an unchanged section keeps its results, a changed or removed
/// one loses them. Every change goes out as NC_SECTION_TIMER: started, stopped, cleared, markers, and break at a stop
class SectionTimerAnalyzer : public IAnalyzer, public IBreakpointTapSink
{
public:
    static constexpr const char* kId = "section-timer";
    static constexpr size_t kDefaultCapacity = 100000;
    static constexpr size_t kMaxCapacity = 10000000;
    /// The passes one read lists by default and at most (every plane pages with offset / limit)
    static constexpr size_t kDefaultReadLimit = 1000;
    static constexpr size_t kMaxReadLimit = 10000;
    /// The stack words a pass keeps with `stack` (from SP up, at the start marker)
    static constexpr size_t kStackWords = 8;
    /// The distinct addresses a section's passes started at, kept per section (an opcode pair may sit in many places)
    static constexpr size_t kMaxStarts = 8;
    using StackWords = std::array<uint16_t, kStackWords>;

    enum class Kind : uint8_t
    {
        Address,  ///< entry address, exit addresses
        Opcode    ///< an LD r,r opens, another one closes
    };
    struct Section
    {
        std::string name;
        Kind kind = Kind::Address;
        uint16_t entry = 0;
        std::vector<uint16_t> exits;
        uint8_t startOpcode = 0;  ///< Kind::Opcode
        uint8_t endOpcode = 0;
        uint64_t budget = 0;      ///< T-states a pass may take; 0: the machine's frame (scaled) when the pass closes
        /// Kind::Address with no exit: a period section
        bool IsPeriod() const { return kind == Kind::Address && exits.empty(); }
    };
    struct OpcodePair
    {
        std::string name;
        uint8_t start = 0;
        uint8_t end = 0;
    };
    /// What a spec asks of the opcode markers
    enum class Opcodes : uint8_t
    {
        Default,  ///< on where the machine allows them
        On,       ///< on, refused where the machine does not allow them
        Off
    };
    enum class Op : uint8_t
    {
        Greater,
        Less,
        GreaterEqual,
        LessEqual,
        Equal,
        NotEqual
    };
    /// A pass of `section` whose gross (or net) time meets `op value` stops the machine at its exit
    struct BreakIf
    {
        uint16_t section = 0;
        Op op = Op::Greater;
        uint64_t value = 0;
        bool net = false;
        std::string text;  ///< as given, for the reports
    };
    struct Config
    {
        std::vector<Section> sections;  ///< both kinds
        std::vector<uint16_t> extra;    ///< taps with no action
        std::vector<BreakIf> breakIf;
        bool recursive = false;       ///< an entry of an open section nests a pass instead of dropping the open one
        uint32_t frameT = 0;          ///< T-states a frame for the global clock; 0: the machine's
        size_t capacity = kDefaultCapacity;  ///< the ring: the last passes kept one by one; the statistics count all
        bool stack = false;           ///< each pass keeps the top kStackWords words of the stack at its start
        std::string notes;            ///< what an imported spec does differently here (an Inspeccy spans file)
    };
    /// The text form every automation plane takes (labels from the loaded symbols, or numbers: #8000, $8000,
    /// 0x8000, 8000h, 32768)
    struct Spec
    {
        /// "NAME" (the labels NAME and NAME.End), "name=ENTRY:EXIT[,EXIT...]" or "name=ENTRY:" (a period section), each
        /// optionally followed by "@BUDGET" (T-states, or "frame": the default); none: every label X with an X.End
        std::vector<std::string> sections;
        std::vector<std::string> extra;
        /// "[net:]NAME<op>T", op one of > < >= <= == !=
        std::vector<std::string> breakIf;
        bool recursive = false;
        uint32_t frameT = 0;
        size_t capacity = kDefaultCapacity;
        bool stack = false;
        Opcodes opcodes = Opcodes::Default;
        /// "name=START:END" or "START:END" (named opN): START / END an LD r,r of one register by its opcode (#40,
        /// $49, 0x52) or its register (b c d e h l a); none: DefaultOpcodePairs
        std::vector<std::string> opcodePairs;
        /// An Inspeccy span statistics file (`{"version":1,"spans":[{name, start, end?, budget_cycles?}]}`, a location
        /// `{"pc": N | "$hex"}` or `{"symbol": NAME}`): its spans join `sections` (no `end`: a period section). A
        /// page-qualified location is refused; the re-entry difference goes into the result's notes
        std::string spansFile;
    };
    struct Pass
    {
        uint16_t section = 0;
        uint16_t sp = 0;  ///< SP at the start marker
        uint16_t pc = 0;  ///< the start marker's address
        uint32_t t = 0;
        uint32_t tinframe = 0;  ///< t in TTD time (the model's top clock: TtdTInFrame), a TTD seek's tinframe
        uint32_t interrupts = 0;
        uint64_t frame = 0;
        uint64_t elapsed = 0;
        uint64_t net = 0;
    };
    struct Stats
    {
        uint64_t count = 0;
        uint64_t min = 0;
        uint64_t max = 0;
        uint64_t sum = 0;
        uint64_t netMin = 0;
        uint64_t netMax = 0;
        uint64_t netSum = 0;
        uint64_t interrupted = 0;  ///< passes an interrupt ran inside
        uint64_t last = 0;
        uint64_t maxFrame = 0;     ///< where the longest pass started
        uint64_t maxStart = 0;     ///< ... on the timer's clock (EmulatorState::cpu_t_states + T): max_tstate_abs
        uint64_t overBudget = 0;   ///< passes longer than the budget
        uint64_t budgetT = 0;      ///< the budget the last pass was checked against (T-states)
        uint32_t maxT = 0;
        uint32_t maxTinframe = 0;  ///< maxT in TTD time
        uint16_t maxPc = 0;
        uint8_t startCount = 0;    ///< the first kMaxStarts distinct start addresses
        std::array<uint16_t, kMaxStarts> starts{};
    };
    /// The pass a break condition stopped the machine at (only a stop that took place)
    struct BreakStop
    {
        bool hit = false;
        Pass pass;
        std::string condition;
    };
    /// The opcode markers on this machine now: whether they are on, why not, which pairs
    struct OpcodeMarkers
    {
        bool enabled = false;   ///< in the timer's markers (armed while the timer runs)
        bool allowed = true;    ///< false where the machine gives LD r,r a meaning (Sprinter) or is excluded (Next)
        std::string reason;     ///< why they are off (empty when on)
        std::vector<OpcodePair> pairs;  ///< on: the armed pairs; off: the pairs SetOpcodeMarkers(true) arms
        std::string text;       ///< one line for a person or an agent
    };
    /// The median and p95 of a section's kept passes (gross and net), computed at read time
    struct Percentiles
    {
        uint64_t passes = 0;  ///< the kept passes they cover
        bool all = false;     ///< they cover every pass of the section (the ring dropped none of it)
        uint64_t median = 0;
        uint64_t p95 = 0;
        uint64_t netMedian = 0;
        uint64_t netP95 = 0;
    };
    /// A copy of the results, taken under the lock
    struct Result
    {
        bool feature = false;  ///< the feature 'sectiontimer' is on
        bool active = false;
        uint32_t frameT = 0;
        size_t capacity = 0;
        bool stack = false;
        std::vector<Section> sections;
        std::vector<Stats> stats;
        std::vector<Percentiles> percentiles;  ///< parallel to sections; empty when not asked for
        std::vector<Pass> passes;        ///< [offset, offset + limit) of the kept ones, oldest first
        std::vector<StackWords> stacks;  ///< the passes' stack words (with `stack`), parallel to passes
        uint64_t first = 0;              ///< the number of passes[0] counted from the timer's first pass
        uint64_t passesTotal = 0;
        uint64_t passesKept = 0;
        uint64_t overwritten = 0;        ///< passes the ring dropped (passesTotal - passesKept)
        uint64_t hits = 0;
        uint64_t orphans = 0;
        uint64_t dropped = 0;
        uint64_t open = 0;  ///< passes entered and not closed yet
        BreakStop stop;
        OpcodeMarkers opcodeMarkers;
        std::string notes;  ///< Config::notes
    };

    explicit SectionTimerAnalyzer(EmulatorContext* context);
    ~SectionTimerAnalyzer() override;

    std::string getName() const override { return "SectionTimerAnalyzer"; }
    std::string getUUID() const override { return "section-timer"; }
    void onActivate(AnalyzerManager* manager) override;
    void onDeactivate() override;

    /// The machine's timer (its debug manager's analyzer), null without one
    static SectionTimerAnalyzer* Find(EmulatorContext* context);

    /// The opcode pairs a spec without any gets: op1 = LD B,B / LD C,C, op2 = LD D,D / LD E,E
    static const std::vector<OpcodePair>& DefaultOpcodePairs();
    /// An LD r,r of one register (#40 #49 #52 #5B #64 #6D #7F): the opcodes a marker may be
    static bool IsMarkerOpcode(uint8_t opcode);
    /// "LD B,B (#40)"
    static std::string OpcodeName(uint8_t opcode);
    /// Why this machine takes no opcode markers (empty: it does). Sprinter: its accelerator takes LD r,r as commands;
    /// ZX Spectrum Next: excluded
    std::string OpcodeMarkersRefusal() const;

    /// What every plane does: resolve the spec, stop a running timer, configure, activate (false with the reason;
    /// a timer running before keeps running when the spec does not resolve). Refused while the feature is off
    bool Start(const Spec& spec, std::string& error);
    /// Disarm the taps; the results stay readable. False when it was not running
    bool Stop();
    /// Drop the results (and the open passes); a running timer goes on measuring
    void Clear();
    bool IsActive() const;
    /// The feature went on (start with the default markers when not running) or off (stop and free everything)
    void OnFeatureChanged(bool on);
    /// Stop and free every buffer, the markers and the configuration (the feature off)
    void Release();
    /// The bytes the timer's buffers hold (capacity, not size): zero after Release
    size_t AllocatedBytes() const;

    /// The marker pairs now (both kinds, in section order); the opcode markers' state in `opcodes`
    std::vector<Section> ListPairs(OpcodeMarkers* opcodes = nullptr) const;
    /// Add a pair: Kind::Address "NAME" or "name=ENTRY:EXIT[,EXIT]", Kind::Opcode "name=START:END" or "START:END".
    /// While the timer runs its taps are re-armed; the other sections keep their results. False with the reason
    bool AddPair(Kind kind, const std::string& text, std::string& error);
    /// Replace the pair `name` (its kind stays) with `text`: its results are dropped, the others' stay
    bool UpdatePair(const std::string& name, const std::string& text, std::string& error);
    /// Remove the pair `name` and its results (and the break conditions on it)
    bool RemovePair(const std::string& name, std::string& error);
    /// On: the opcode pairs come back (the ones turned off, else the default ones); refused where the machine does
    /// not allow them. Off: every opcode pair goes, with its results
    bool SetOpcodeMarkers(bool on, std::string& error);
    OpcodeMarkers GetOpcodeMarkers() const;

    /// The sections of an Inspeccy span statistics file as section texts ("name=START:END@BUDGET"); false with the
    /// reason (unreadable, not version 1, a page-qualified location)
    static bool SectionsFromInspeccySpans(const std::string& json, std::vector<std::string>& sections,
                                          std::string& error);
    /// Resolve a text spec to a config: false with the reason (an unknown label, no section, a bad condition)
    bool Resolve(const Spec& spec, Config& config, std::string& error) const;
    /// Set while deactivated (activate arms the taps); clears the results
    void configure(const Config& config);
    const Config& config() const { return _config; }

    /// The results now: the statistics, the kept passes from `offset` (at most `limit`), the counters; with
    /// `withPercentiles` the median and p95 per section (a copy of every kept pass's times under the lock, sorted out
    /// of it: O(capacity))
    Result GetResult(size_t offset = 0, size_t limit = SIZE_MAX, bool withPercentiles = true) const;
    /// GetResult as JSON: {"feature", "active", "frame_t", "capacity", "stack", "sections": [{name, kind, entry, exits
    /// | start_opcode, end_opcode, period, budget, count, min, max, avg, median, p95, net_min, net_max, net_avg,
    /// net_median, net_p95, percentiles {basis: all | last, passes}, budget_t, over_budget, max_pct, median_pct,
    /// p95_pct, interrupted, last, max_frame, max_t, max_tstate_abs}], "passes": [[name, frame, t, elapsed, net, interrupts, sp(, [8 stack words])]], "first",
    /// "passes_total", "passes_kept", "passes_overwritten", "hits", "orphan", "dropped", "open", "stopped": {...} or
    /// null, "opcode_markers": {...}}
    static std::string ToJson(const Result& result);
    /// {"enabled", "allowed", "reason", "pairs": [{name, start, end, start_name, end_name}], "text"}
    static std::string OpcodeMarkersJson(const OpcodeMarkers& markers);
    /// {"active", "pairs": [{name, kind, entry, exits | start_opcode, end_opcode, text}], "opcode_markers": {...}}
    static std::string PairsJson(const std::vector<Section>& pairs, const OpcodeMarkers& markers, bool active);
    /// A pair as its text form ("Work=#8001:#8005", "op1=LD B,B:LD C,C")
    static std::string PairText(const Section& section);
    /// A short table for a terminal or an agent: a line per section, then the counters and the stop
    static std::string ToText(const Result& result);
    /// The POC's form: ToJson of every kept pass
    std::string resultJson() const { return ToJson(GetResult()); }

    void OnTap(const BreakpointTapHit& hit) override;

private:
    static constexpr uint32_t kCookieAccept = 0xFFFFFFF0u;
    static constexpr uint32_t kCookieReturn = 0xFFFFFFF1u;
    static constexpr uint32_t kCookieOpcode = 0xFFFFFFF2u;

    /// An address's actions in order: exits first, so an address that ends one section and opens the next closes
    /// the old pass first. Entry: section + 1, exit: -(section + 1)
    struct Marker
    {
        uint16_t address = 0;
        std::vector<int32_t> actions;
    };
    struct Open
    {
        uint16_t section = 0;
        uint16_t sp = 0;
        uint16_t pc = 0;
        uint32_t t = 0;
        uint32_t tinframe = 0;
        uint32_t interrupts = 0;
        uint64_t serial = 0;
        uint64_t start = 0;
        uint64_t frame = 0;
        uint64_t interruptT = 0;
        StackWords stack{};
    };
    struct Pending
    {
        uint64_t start = 0;
        std::vector<uint64_t> inside;  ///< the serials of the passes open at the accept
    };

    bool FeatureOn() const;
    bool ResolveAddress(const std::string& text, uint16_t& address, std::string& error) const;
    bool ParseAddressSection(const std::string& text, Section& section, std::string& error) const;
    static bool ParseOpcodePair(const std::string& text, size_t index, OpcodePair& pair, std::string& error);
    /// A section that may join `sections` in place of the one at `replacing` (SIZE_MAX: none): a new name, opcodes
    /// no other pair uses, opcode pairs only where the machine allows them
    bool Admissible(const std::vector<Section>& sections, const Section& section, size_t replacing,
                    std::string& error) const;
    bool Start(const Spec& spec, std::string& error, bool allowEmpty);
    /// The markers from _config (under the lock)
    void BuildMarkers();
    /// Register the sink and arm every tap of _config (address, interrupt, opcode)
    void ArmTaps();
    /// Re-arm a running timer's taps after an edit (the CPU held by the caller)
    void Rearm();
    /// Drop the results of section `s` (its passes, its open passes, its statistics); with `remove` the section goes
    /// too and the later ones move down. Under the lock
    void DropSection(size_t s, bool remove);
    uint64_t Now() const;
    void Entry(uint16_t section, uint16_t pc);
    /// Removes the open pass at index and those opened inside it (periods survive); `closing`: the caller records it
    void DropFrom(size_t index, bool closing);
    void Exit(uint16_t section);
    void Accept(uint32_t acknowledgeT);
    void Return();
    void Reset();
    void Record(const Pass& pass, const StackWords& stack);
    size_t KeptIndex(size_t i) const { return (_ringStart + i) % _passes.size(); }
    OpcodeMarkers OpcodeMarkersLocked() const;
    /// Posts NC_SECTION_TIMER (`stop` for "break"); never under _lock
    void Publish(const char* event, const BreakStop* stop = nullptr) const;

    EmulatorContext* _context = nullptr;
    BreakpointManager* _breakpoints = nullptr;
    uint8_t _sink = BRK_NO_TAP;
    uint16_t _stopTap = 0xFFFF;  ///< the int_accept tap: the breakpoint an opcode marker's stop reports
    bool _active = false;

    Config _config;
    uint32_t _frameT = 0;
    std::vector<Marker> _markers;
    std::array<int32_t, 256> _opcodeActions{};  ///< the opcode markers: entry section + 1, exit -(section + 1), 0 none
    bool _hasOpcodeMarkers = false;
    std::vector<OpcodePair> _opcodePairs;  ///< the pairs SetOpcodeMarkers(true) brings back (empty: the default ones)
    std::string _opcodesOff;               ///< why the opcode markers are off when the machine allows them
    std::vector<Open> _open;
    std::vector<Pending> _pending;
    std::vector<bool> _entered;
    uint64_t _serial = 0;

    // The results: written on the emulation thread under the lock, read by any thread
    mutable std::mutex _lock;
    std::vector<Pass> _passes;        ///< the ring; full: _ringStart is the oldest
    std::vector<StackWords> _stacks;  ///< parallel to _passes with `stack`
    size_t _ringStart = 0;
    std::vector<Stats> _stats;
    uint64_t _passesTotal = 0;
    uint64_t _hits = 0;
    uint64_t _orphans = 0;
    uint64_t _dropped = 0;
    BreakStop _stop;
    bool _stopPending = false;  ///< Exit stopped the machine: OnTap publishes _stop once out of the lock
    /// An opcode marker on an instruction that is an address marker too: the opcode tap (told first) applied both
    /// kinds' actions in nesting order; the address tap of that same instruction start is then a repeat
    bool _combinedValid = false;
    uint16_t _combinedPc = 0;
    uint64_t _combinedAt = 0;
    /// The actions at one instruction start in nesting order: the exits innermost open pass first, then the entries
    void ApplyInOrder(std::vector<int32_t>& actions, uint16_t pc);
};
