#pragma once

/// @file plan.h
/// @brief Test plans (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): a JSON list of steps run in
/// one go against one paused machine - change state, run with a T-state budget, call a routine and stop at its
/// return, repeat, compare registers / memory / saved values / timing, capture the screen or a snapshot - answered by
/// one report: what was observed and, on failure, the first failing step with a bounded state around it.
///
/// Three stages, each its own function so a surface can stop after any of them:
/// - Parse: the JSON's shape (fields, types, ranges, limits, nesting); no machine.
/// - Validate: against the machine (symbols, pages, artifact paths and collisions, the checkpoint format, the model).
///   An invalid plan changes nothing.
/// - Execute: the steps, on the caller's thread as direct runs; the first failing step ends the plan.
/// PlanControl (plancontrol.h) is the verb every plane calls.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "debugger/checks/checks.h"
#include "emulator/state/statenode.h"

class Emulator;

namespace plan
{

/// region <Limits (Inspeccy's, so plans move between the two)>
constexpr size_t kMaxPlanBytes = 4u << 20;
constexpr size_t kMaxExpandedSteps = 100000;
constexpr size_t kMaxObservationBytes = 16u << 20;
constexpr size_t kMaxArtifacts = 256;
constexpr size_t kMaxNameBytes = 128;
constexpr unsigned kMaxRepeatDepth = 8;
constexpr size_t kMaxWriteBytes = 0x4000;    ///< one 16K page
constexpr size_t kMaxReadBytes = 0x4000;
constexpr size_t kMismatchWindow = 32;      ///< expect_memory: bytes shown from the first mismatch
constexpr uint64_t kMaxRunTStates = 14000000000ull;
constexpr uint32_t kMaxRunFrames = 200000;
/// endregion </Limits>

/// Where bytes are: a CPU address, a physical page + offset, or a symbol (resolved at validation)
struct Location
{
    enum class Kind : uint8_t
    {
        None,
        Address,
        Page,
        Symbol,
    };
    enum class Space : uint8_t
    {
        Ram,
        Rom,
        Cache,
    };
    Kind kind = Kind::None;
    uint16_t addr = 0;     ///< Address; Symbol once resolved (page-less symbols)
    uint16_t page = 0;     ///< Page; Symbol once resolved with a page
    uint16_t offset = 0;   ///< Page: offset in the page (0..#3FFF)
    Space space = Space::Ram;
    std::string symbol;
    bool resolvedPage = false;  ///< Symbol: the label carries a page (then page / offset hold it)
};

/// A scalar the plan compares: a constant, or read from the machine at the step
struct Operand
{
    enum class Kind : uint8_t
    {
        Constant,
        Register,
        Memory,       ///< `location` read as `type`
        SymbolValue,  ///< a symbol's own value ({"symbol": "LIMIT"} without a type)
        Saved,        ///< a `let` baseline
        Metric,
    };
    Kind kind = Kind::Constant;
    int64_t value = 0;      ///< Constant; SymbolValue once resolved
    std::string name;       ///< Register, Saved, Metric (as written), SymbolValue (the symbol)
    Location location;      ///< Memory
    checks::ValueType type = checks::ValueType::U8;
    std::optional<int64_t> mask;
    std::optional<int64_t> add;
};

enum class Op : uint8_t
{
    Set,
    Write,
    Fill,
    Port,
    NextReg,
    Input,
    Run,
    RunFrames,
    RunUntil,
    Call,
    Repeat,
    Let,
    Expect,
    ExpectRegs,
    ExpectMemory,
    ExpectScreen,
    Read,
    ReadRegs,
    ReadState,
    Capture,
    Checkpoint,
};

/// "set", "write", ... as the plan names it
const char* OpName(Op op);

struct Step
{
    Op op = Op::ReadRegs;
    std::string name;
    size_t sourceIndex = 0;   ///< the step's index in its own list (the report's repeat path uses it)

    // set / expect_regs: registers in JSON order
    std::vector<std::pair<std::string, uint16_t>> registers;
    // write / fill / expect_memory / read
    Location location;
    std::vector<uint8_t> bytes;  ///< write / expect_memory: the hex
    uint32_t length = 0;         ///< fill / read
    uint8_t value = 0;           ///< fill / port / nextreg
    // port / nextreg
    uint16_t port = 0;
    uint8_t index = 0;
    // input: key schedule items ("F:KEY*H")
    std::vector<std::string> keys;
    // run / call
    uint64_t tstates = 0;
    bool hasUntilPc = false;
    uint16_t untilPc = 0;
    bool hasUntilPage = false;
    uint16_t untilPage = 0;
    bool breakpoints = false;  ///< run / run_frames / run_until / call: user breakpoints stop the step too
    uint16_t pc = 0;           ///< call
    std::string pcSymbol;      ///< call: resolved at validation into pc
    uint16_t returnPc = 0;     ///< call
    // run_frames
    uint32_t frames = 0;
    // run_until: the frame-watch options as given (if, text, screen, stable_frames, event, match) + max_frames
    std::vector<std::pair<std::string, std::string>> watchOptions;
    uint32_t maxFrames = 0;
    // repeat
    uint32_t count = 0;
    std::vector<Step> steps;
    // let / expect
    std::string saveName;
    Operand left;
    Operand right;
    checks::Compare compare = checks::Compare::Eq;
    // expect_screen: one of digest / unchanged / changed / text
    std::string screenRule;
    std::string reference;   ///< expect_screen similar: the reference image (PNG)
    double minSsim = 0.0;    ///< its threshold (mean greyscale SSIM, 8 x 8 windows unless `ssimWindow`)
    int ssimWindow = 8;
    bool screenArea = false;  ///< capture / similar: the working picture (area "screen") instead of the whole frame
    uint64_t digest = 0;
    std::string text;
    // capture / checkpoint
    std::string path;
    bool completedFrame = false;  ///< capture mode `completed`
};

struct Plan
{
    int version = 1;
    /// `start: {snapshot: path}`: loaded before the first step, and the plan's counters start after it (a fixed start
    /// state: two runs from it give the same report). Empty: the machine as it stands
    std::string startSnapshot;
    /// `invariants`: live rules (docs/emulator/analysis/invariants.md) loaded after the start and before the first step,
    /// replacing the loaded ones (they stay loaded after the plan): the rule document (kept as JSON text) or a rule file
    std::string invariantsText;
    std::string invariantsFile;
    std::vector<Step> steps;
    size_t expandedSteps = 0;  ///< steps the repeats expand to (at most kMaxExpandedSteps)
};

/// The JSON's shape: every field known, typed and in range, the limits, the nesting. Numbers are JSON integers or
/// strings in any notation ("$8000", "#8000", "0x8000", "8000h", decimal). A key given twice in JSON text keeps its
/// last value (the JSON reader's rule, statenodejson.h)
bool Parse(const StateNode& root, Plan& plan, std::string& error);
/// JSON text (at most kMaxPlanBytes)
bool ParseText(const std::string& json, Plan& plan, std::string& error);

/// Against the machine: symbols (LabelManager), pages, the model (nextreg needs the Next), artifact paths, a snapshot
/// format for checkpoints. Resolves symbols in place. The output policy: every artifact's folder exists, no two
/// outputs share a path, and no output is an input - the machine's snapshot file and its media sources, plus
/// `inputs` (the plan file) - by path, symlink or hard link. `outputs`: other files the caller writes (the report)
bool Validate(Plan& plan, Emulator& emulator, std::string& error, const std::vector<std::string>& inputs = {},
              const std::vector<std::string>& outputs = {});

struct Observation
{
    size_t step = 0;     ///< expanded index
    std::string name;
    std::string op;
    StateNode data = StateNode::Object();
};

struct Artifact
{
    std::string kind;  ///< "capture", "checkpoint"
    std::string path;
    size_t step = 0;
};

struct Report
{
    bool ok = false;
    std::string error;          ///< the plan did not start (parse / validation / machine state); then nothing ran
    size_t completedSteps = 0;  ///< expanded steps done
    uint64_t tstates = 0;       ///< since the plan started (CPU T-states)
    uint64_t frames = 0;        ///< frame ends passed since the plan started
    std::vector<Observation> observations;
    std::vector<Artifact> artifacts;
    bool truncated = false;     ///< observations stopped at kMaxObservationBytes
    /// With `invariants`: the violations during the plan ({violations {total, recorded, dropped, failures}, records}:
    /// the first 20, as the invariants verb answers them); Null without
    StateNode invariants;

    struct Failure
    {
        bool failed = false;
        size_t step = 0;               ///< expanded index
        std::string name;
        std::string op;
        std::vector<size_t> repeatPath;  ///< iteration of each enclosing repeat, outermost first
        std::string message;           ///< what went wrong, in one sentence
        std::string comparison;        ///< expect: eq / ne / ...
        StateNode actual;
        StateNode expected;
        StateNode detail = StateNode::Object();  ///< expect_memory: the window; expect_regs: the register
        StateNode state = StateNode::Object();   ///< pc, sp, the page at pc, registers, 8 stack words
    } failure;
};

/// Runs a validated plan on the paused machine
Report Execute(const Plan& plan, Emulator& emulator);

/// The report as every plane sends it
StateNode ReportNode(const Report& report);
/// Summary lines: "plan ok: 41 steps, 912340 T, 13 frames" or the failure, then one line per observation (at most
/// `maxLines` observation lines)
std::string ReportText(const Report& report, size_t maxLines = 40);

}  // namespace plan
