#pragma once

/// @file runneroptions.h
/// @brief unreal-runner's command line: the options, their parse and validation (everything refused here is exit 4,
/// before the core starts). No core state is touched, so the tests run it without a machine.
/// Reference: docs/emulator/tools/unreal-runner.md

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace runner
{

/// The exit codes (docs/emulator/tools/unreal-runner.md §Exit codes)
enum ExitCode : int
{
    kExitOk = 0,          ///< the budget was reached, the --until-* condition held, the plan passed
    kExitNotMet = 1,      ///< the --until-* condition did not hold within --max-frames
    kExitCpuStopped = 2,  ///< the CPU stopped: HALT with interrupts off
    kExitIo = 3,          ///< an input could not be read or loaded, or an output could not be written
    kExitUsage = 4,       ///< an invalid command line, unknown model, incompatible options
    kExitPlanFailed = 9,  ///< a plan step failed
};

enum class MediaKind
{
    Auto,  ///< by the extension: a snapshot, a tape or a disk
    Snapshot,
    Tape,
    Disk,
};

struct MediaArg
{
    MediaKind kind = MediaKind::Auto;
    std::string path;
    uint8_t drive = 0;  ///< disks: 0..3 (A..D), from "--disk file:B"
};

/// One key press of the schedule: the frame it goes down (counted from the run's start), the key name(s), the frames
/// held
struct KeyEvent
{
    uint32_t frame = 0;
    std::string key;  ///< a key name, or keys joined with '+'
    uint32_t hold = 2;
};

struct Options
{
    bool help = false;
    bool version = false;

    // Machine
    std::string model;    ///< empty: the snapshot's model, else PENTAGON for a disk, else the config default
    uint32_t ramKb = 0;   ///< 0: the model's default
    std::string dataDir;  ///< configs/, rom/ when not beside the binary; empty: UNREAL_DATA_DIR, else none

    // Media, in the order given (positional arguments are Auto)
    std::vector<MediaArg> media;
    bool autostart = true;  ///< a disk boots TR-DOS and runs, a tape gets LOAD "" typed

    // Budget: at most one of tstates / frames / seconds, or the --until-* group (capped by maxFrames)
    std::optional<uint64_t> tstates;
    std::optional<uint32_t> frames;
    std::optional<double> seconds;  ///< emulated seconds: frames at the model's INT rate
    std::optional<uint16_t> untilPc;
    std::optional<uint16_t> untilPage;    ///< with untilPc: the RAM page at PC
    std::string untilText;                ///< the ROM-font OCR of the screen holds it
    std::optional<uint32_t> untilStable;  ///< the screen held for N frame ends
    std::string untilIf;                  ///< a frame-end condition (the breakpoint condition language)
    uint32_t maxFrames = 3000;

    // Input
    std::vector<KeyEvent> keys;

    // Symbols
    std::vector<std::string> labels;

    // Outputs (relative ones are under outDir)
    std::string outDir = "unreal-runner-out";
    std::string status = "status.json";
    bool noStatus = false;
    bool sound = false;  ///< --sound: synthesize sound without --audio too (off by default: nobody listens)
    std::string screenshot;
    std::string checkpoint;
    std::string audio;

    // Plans
    std::string plan;
    std::string planOut;

    // Logging: 0 errors only, 1 warnings, 2 info
    int verbosity = 0;

    /// A budget of any kind was given
    bool HasBudget() const
    {
        return tstates || frames || seconds || HasUntil();
    }
    bool HasUntil() const
    {
        return untilPc || !untilText.empty() || untilStable || !untilIf.empty();
    }
};

/// Parse `args` (without the program name). False with `error` for anything invalid; --help / --version parse alone
bool Parse(const std::vector<std::string>& args, Options& options, std::string& error);

/// "10:P*20,40:O" (frame:KEY[+KEY][*hold]) into events; false with `error`
bool ParseKeys(const std::string& text, std::vector<KeyEvent>& events, std::string& error);

/// `path` under `outDir` unless it is absolute (an empty path stays empty)
std::string ResolveOutput(const std::string& outDir, const std::string& path);

std::string Usage();

}  // namespace runner
