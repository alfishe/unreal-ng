#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/inifile.h"
#include "emulator/coordinator/ports.h"

// Forward declaration to avoid circular dependency
class EmulatorContext;

namespace
{
// Feature settings filename
constexpr const char* kFeaturesIni = "features.ini";
}  // namespace

namespace Features
{
// Feature IDs
constexpr const char* const kDebugMode = "debugmode";
constexpr const char* const kMemoryTracking = "memorytracking";
constexpr const char* const kBreakpoints = "breakpoints";
constexpr const char* const kCallTrace = "calltrace";
constexpr const char* const kSoundGeneration = "sound";
constexpr const char* const kSoundHQ = "soundhq";
constexpr const char* const kScreenHQ = "screenhq";
constexpr const char* const kRecording = "recording";
constexpr const char* const kSharedMemory = "sharedmemory";
constexpr const char* const kOpcodeProfiler = "opcodeprofiler";
constexpr const char* const kTimeTravel = "timetravel";
constexpr const char* const kOverscan = "overscan";
constexpr const char* const kPortTrace = "porttrace";
constexpr const char* const kDeviceAccess = "deviceaccess";
constexpr const char* const kZXDLSS = "zxdlss";
constexpr const char* const kFastTape = "fasttape";
constexpr const char* const kTurboTape = "turbotape";
constexpr const char* const kFastDisk = "fastdisk";
constexpr const char* const kTurboMode = "turbomode";
constexpr const char* const kHud = "hud";
constexpr const char* const kKempstonMouse = "kempstonmouse";
constexpr const char* const kKempstonJoystick = "kempstonjoystick";
constexpr const char* const kGSLightweight = "gs_lightweight";
constexpr const char* const kNetwork = "network";
constexpr const char* const kContention = "contention";
constexpr const char* const kTTDRestart = "ttdrestart";
constexpr const char* const kEsxDos = "esxdos";
constexpr const char* const kFdcMicrocode = "fdcmicrocode";
constexpr const char* const kEspJit = "esp_jit";
constexpr const char* const kLowLatency = "lowlatency";
constexpr const char* const kSectionTimer = "sectiontimer";

// Feature Aliases
constexpr const char* const kDebugModeAlias = "dbg";
constexpr const char* const kMemoryTrackingAlias = "memtrack";
constexpr const char* const kBreakpointsAlias = "bp";
constexpr const char* const kCallTraceAlias = "ct";
constexpr const char* const kSoundGenerationAlias = "snd";
constexpr const char* const kSoundHQAlias = "hq";
constexpr const char* const kScreenHQAlias = "vhq";
constexpr const char* const kRecordingAlias = "rec";
constexpr const char* const kSharedMemoryAlias = "shm";
constexpr const char* const kOpcodeProfilerAlias = "op";
constexpr const char* const kTimeTravelAlias = "ttd";
constexpr const char* const kOverscanAlias = "osc";
constexpr const char* const kPortTraceAlias = "pt";
constexpr const char* const kDeviceAccessAlias = "dacc";
constexpr const char* const kZXDLSSAlias = "dlss";
constexpr const char* const kFastTapeAlias = "ftape";
constexpr const char* const kTurboTapeAlias = "ttape";
constexpr const char* const kFastDiskAlias = "fdisk";
constexpr const char* const kTurboModeAlias = "turbo";
constexpr const char* const kHudAlias = "hud";
constexpr const char* const kKempstonMouseAlias = "kmouse";
constexpr const char* const kKempstonJoystickAlias = "kjoy";
constexpr const char* const kGSLightweightAlias = "gslw";
constexpr const char* const kNetworkAlias = "net";
constexpr const char* const kContentionAlias = "cont";
constexpr const char* const kTTDRestartAlias = "ttdre";
constexpr const char* const kEsxDosAlias = "esx";
constexpr const char* const kFdcMicrocodeAlias = "fdcmc";
constexpr const char* const kEspJitAlias = "jit";
constexpr const char* const kLowLatencyAlias = "ll";
constexpr const char* const kSectionTimerAlias = "st";

// Feature Descriptions
constexpr const char* const kDebugModeDesc = "Master debug mode, enables/disables all debug features for performance";
constexpr const char* const kMemoryTrackingDesc = "Collect memory access counters and statistics";
constexpr const char* const kBreakpointsDesc = "Enable or disable breakpoint handling";
constexpr const char* const kCallTraceDesc = "Collect call trace information for debugging";
constexpr const char* const kSoundGenerationDesc = "Enable or disable sound generation";
constexpr const char* const kSoundHQDesc =
    "Enable high-quality DSP (FIR filters, oversampling). Disable for low-quality/faster audio.";
constexpr const char* const kScreenHQDesc =
    "Enable per-t-state video rendering for demo multicolor effects. Disable for batch 8-pixel rendering (25x faster).";
constexpr const char* const kRecordingDesc = "Enable recording subsystem (video, audio, GIF capture)";
constexpr const char* const kSharedMemoryDesc =
    "Export emulator memory via shared memory for external tool access. Disable for benchmarking/headless usage.";
constexpr const char* const kOpcodeProfilerDesc =
    "Track Z80 opcode execution stats and trace for debugging and crash forensics.";
constexpr const char* const kTimeTravelDesc =
    "Record execution history for rewind and reverse debugging (time-travel debug).";
constexpr const char* const kOverscanDesc =
    "Pentagon overscan mode (384x304). Shows invisible border areas for demo development. Pentagon only.";
constexpr const char* const kPortTraceDesc =
    "Structured port I/O trace recorder (ring buffer of IN/OUT events for peripheral diagnostics).";
constexpr const char* const kDeviceAccessDesc =
    "Device access watch: every port access counted per device of the slot registry and per channel (half-row, "
    "register), with the bits the code tests and the code sites, over a 50-frame window. A media load opens a 30 s "
    "window without it; on, it counts all the time.";
constexpr const char* const kZXDLSSDesc =
    "ZX DLSS: the renderer also records what it drew (plane B: color index, ink/paper, attribute the beam used, "
    "screen or border) for temporal video analysis. Needs ScreenHQ. Zero cost when off.";
constexpr const char* const kFastTapeDesc =
    "Fast tape loading: serve vanilla ROM tape loads instantly via the LD-BYTES trap. Custom loaders fall back to signal emulation.";
constexpr const char* const kTurboTapeDesc =
    "Turbo tape loading: engage turbo mode automatically while the tape signal path plays, so blocks the LD-BYTES trap cannot serve "
    "(headerless, custom-timed, pulse streams) still load at warp speed. Warp ends with the read-gap watchdog, end-of-tape or any stop.";
constexpr const char* const kFastDiskDesc =
    "Fast disk loading: FDC timing compression and TR-DOS ROM read-loop traps for instant floppy disk operations.";
constexpr const char* const kTurboModeDesc =
    "Turbo mode: run the whole emulation as fast as possible (max speed, audio muted unless turbo_audio is on). "
    "Forced off and blocked from re-enabling while TTD recording is active, so the recorded run reflects real "
    "timing and no code path is skipped by the accelerated loop.";
constexpr const char* const kHudDesc =
    "On-screen HUD: indicators and messages over the emulator picture. Zero cost when disabled.";

constexpr const char* const kKempstonMouseDesc =
    "Kempston Mouse on the bus (when fitted by the machine config [INPUT] Mouse=KEMPSTON). Off: the mouse ports are not decoded.";

constexpr const char* const kKempstonJoystickDesc =
    "Kempston joystick on the bus (when fitted by the machine config [INPUT] Joystick=KEMPSTON). Off: #1F reads 0x00 and the host keys are not bound.";

constexpr const char* const kNetworkDesc =
    "Network adapters on the bus (when fitted by the machine config [NETWORK] Card=, e.g. ZXNETUSB). Off: the card is "
    "unplugged and its ports read #FF, as on a machine without it.";

constexpr const char* const kEspJitDesc =
    "ESP32 code (the VDAC4 board's apps) runs translated to host code. Off runs it in the interpreter: the same "
    "results, slower; for code the translator gets wrong. UNREAL_XTENSA_JIT=0/1 overrides it.";
constexpr const char* const kGSLightweightDesc =
    "General Sound lightweight personality: fit the in-tree ProTracker player card (no coprocessor firmware needed). Off keeps the "
    "personality from [SOUND] GSType; runtime switching carries the host mailbox across.";

constexpr const char* const kContentionDesc =
    "Video memory contention on the machines that have it (48K / 128K / +2 ULA, +2A / +3 gate array): the CPU waits "
    "for the screen fetches, and on the ULA machines a refresh with I in the screen's memory corrupts the picture "
    "(ULA snow). Off runs those machines uncontended and without snow, for comparison. No effect on machines without "
    "contention. Cannot change while the machine is bound to a TTD timeline (it changes timing).";

constexpr const char* const kEsxDosDesc =
    "ZX Spectrum Next esxDOS mode: without a boot ROM (the bare machine) the emulator serves the esxDOS API (RST $08 "
    "calls #80 and up: files, directories, the file map and stream, the date) against the FAT volume of SD card 0, so "
    "a program that uses it runs without NextZXOS. Off: RST $08 runs the ROM as on the board. Cannot change while the "
    "machine is bound to a TTD timeline or an RZX recording plays.";

constexpr const char* const kFdcMicrocodeDesc =
    "WD1793 (Beta 128) on the chip's own microprogram, equal to the reverse engineered die cycle by cycle. Off: the "
    "state machine. A switch drops a command in flight. Cannot change while the machine is bound to a TTD timeline or an RZX recording plays.";

constexpr const char* const kLowLatencyDesc =
    "Low latency: each frame is shown as soon as it is made, not when its sound is heard, and the sound path is "
    "shortened (audio ring of 15 ms instead of 40 ms, down to 6-15 ms where the host holds it, raised only as far as it needs). The "
    "picture comes about 50 ms sooner and leads "
    "the sound by the shortened audio path's delay. Off by default; Steam Deck Game Mode turns it on. A temporal "
    "effect (ZX DLSS) still delays the picture by its look-ahead.";

constexpr const char* const kTTDRestartDesc =
    "Start a new TTD session after one ends. A machine reset, a snapshot load, an autostart and a change of the machine itself "
    "(ROM reload, model switch, General Sound card or slot change) END the current recording session; with this on a new "
    "session starts at the next frame boundary, off (default) leaves the machine without a recording until one is started. "
    "The black box always starts a new one.";

constexpr const char* const kSectionTimerDesc =
    "Section timer (marker profiling): the T-states of code sections between markers at full speed, net of the "
    "interrupts inside. On starts it with the default markers: the opcode pairs LD B,B / LD C,C (op1) and LD D,D / "
    "LD E,E (op2) the code under test places itself (not on the Sprinter, whose accelerator takes LD r,r as commands, "
    "nor on the Next), plus the labels X / X.End; address pairs are added on top. Off stops it and frees its memory. "
    "Zero cost when off; not saved (each session starts with it off).";

// Categories
constexpr const char* const kCategoryDebug = "debug";
constexpr const char* const kCategoryAnalysis = "analysis";
constexpr const char* const kCategoryPerformance = "performance";

// Feature States
constexpr const char* const kStateOn = "on";
constexpr const char* const kStateOff = "off";
constexpr const char* const kStateLow = "low";
constexpr const char* const kStateHigh = "high";
}  // namespace Features

/// @brief FeatureManager manages runtime togglable features for debugging, analysis, and performance.
///
/// Features can be enabled/disabled or set to a specific mode. States are persisted in features.ini (UTF-8).
///
/// Usage:
/// - Register features at startup with metadata and default values.
/// - Query or set feature state/mode at runtime.
/// - Load/save state from/to features.ini.
/// - Integrate with CLI for user control.
class FeatureManager : public coordinator::IModeListener
{
public:
    // Explicitly require EmulatorContext for construction
    explicit FeatureManager(EmulatorContext* context);
    FeatureManager() = delete;

    /// @brief Struct describing a feature toggle.
    struct FeatureInfo
    {
        std::string id;                           // Unique identifier (canonical name)
        std::string alias;                        // Optional short/alt name
        std::string description;                  // Description for docs/help
        bool enabled = false;                     // Current on/off state
        std::string mode = "default";             // Current mode (default: "default")
        std::vector<std::string> availableModes;  // Supported modes (e.g., {"off", "on", "detailed"})
        std::string category;                     // Category for grouping (optional)
    };

    void registerFeature(const FeatureInfo& info);
    void removeFeature(const std::string& idOrAlias);
    void clear();
    bool setFeature(const std::string& idOrAlias, bool enabled);
    bool setMode(const std::string& idOrAlias, const std::string& mode);
    std::string getMode(const std::string& idOrAlias) const;
    bool isEnabled(const std::string& idOrAlias) const;
    /// The stored choice, also while something holds the feature off. A device keeps it (onFeatureChanged tells every
    /// change) and asks isEnabled() only when it is on: that one takes a lock and a search by name
    bool isChosen(const std::string& idOrAlias) const;
    /// @brief Whether a feature by this id or alias exists (tells "refused" from "unknown")
    bool hasFeature(const std::string& idOrAlias) const;
    /// @brief Why setFeature(idOrAlias, enabled) would be refused right now, as one
    /// sentence a user can act on; empty when it would not be (or the feature is unknown).
    /// TTD holds features while it records or replays: see isTtdRecordingActive /
    /// isTtdTimelineBound, and TimeTravelController::RecordingGuard for the capture flags.
    std::string refusalReason(const std::string& idOrAlias, bool enabled) const;
    /// @brief What a feature does on this machine now, for the answer to a switch (every plane adds it): `text` one
    /// line (empty: nothing to add), `json` a JSON object of the feature's own fields (empty: none). The section timer
    /// says which opcode markers are on, or why not
    struct FeatureDetail
    {
        std::string text;
        std::string json;
    };
    FeatureDetail detail(const std::string& idOrAlias) const;
    std::vector<FeatureInfo> listFeatures() const;
    void setDefaults();
    void loadFromFile(const std::string& path);
    void saveToFile(const std::string& path) const;
    void onFeatureChanged(const std::string& changedFeatureId = "");
    /// @brief A feature's state as the instance starts (Emulator::Init, before its devices exist): no notification,
    /// no refusal check. The caller propagates it (Init's onFeatureChanged). False when the id is unknown
    bool setInitialState(const std::string& idOrAlias, bool enabled);
    void onTtdRecordingStarted();
    void onTtdRecordingStopped();
    bool isTtdRecordingActive() const;
    /// @brief True while the machine is bound to a TTD timeline: recording, replaying
    /// history (seek/step) or positioned in it (Detached). Features that change what
    /// the guest code does (fasttape, turbotape, fastdisk) are off for all of it, or a
    /// replay would diverge from what was recorded - except fasttape and turbotape in the
    /// engine's recording at its live head, which records the tape trap as an edit. Pacing-only acceleration (turbo
    /// mode, speed) is locked by isTtdRecordingActive() alone (the engine keeps turbo).
    bool isTtdTimelineBound() const;
    /// @brief True while an RZX recording plays or is being made: fasttape, turbotape
    /// and fastdisk read as off (they change the CPU path the recording follows or
    /// stores; a replay without them would leave it)
    bool isRzxBound() const;

    /// @brief The machine's mode changed (the coordinator's broadcast, architecture §5). A replay runs on the
    /// instrumented memory path whatever the 'debugmode' feature says: the manager holds debug mode on while the
    /// machine replays and gives the feature its say back after. The one writer of Z80::isDebugMode (M4)
    void OnModeChanged(const coordinator::ModeState& from, const coordinator::ModeState& to) override;
    /// @brief Debug mode as the CPU runs it: the feature, a replay's hold, the taps' hold, or the breakpoints' hold
    /// with the 'breakpoints' feature on
    bool debugModeInEffect() const;
    /// @brief Read taps are armed, or write taps on a machine without the fast write's hook
    /// (BreakpointManager::ApplyTapDemand, breakpoint-taps §4): the CPU runs the debug path and memory breakpoints are
    /// checked while it holds, whatever 'debugmode' and 'breakpoints' say (a breakpoint the user set while they were
    /// off takes effect too). Emulation thread or CPU held
    void setTapDebugHold(bool on);
    bool tapDebugHold() const;
    /// @brief A collector that runs on the debug path is on (memory tracking, call trace, opcode profiler): with
    /// debug mode off it stops and the tracker frees what it gathered. Whoever gives debug mode back without having
    /// asked for these (a TTD recording that stops, the BASIC editor monitor, the Qt debugger window going away)
    /// leaves it on while this holds. Breakpoints do not hold it: they gather nothing
    bool debugCaptureOn() const;

    /// @brief An active stopping breakpoint exists (BreakpointManager::ApplyTapDemand): while 'breakpoints' is on, the
    /// CPU runs the debug path whatever 'debugmode' says, so the breakpoint fires (a hidden debugger window switching
    /// 'debugmode' off cannot leave it accepted and inert). No breakpoints: 'debugmode' alone decides
    void setBreakpointDebugHold(bool on);
    /// A card CPU is debugged with a stop (its stopping breakpoints, an armed step): the card catches up at every
    /// instruction start of the main CPU (Z80::cardTight; tight mode, GS debugger design §5.2). The debug mode and
    /// the memory interface stay as they are
    void setCardTightHold(bool on);
    bool cardTightHold() const;
    bool breakpointDebugHold() const;

    EmulatorContext* context() const
    {
        return _context;
    }

private:
    /// True when TTD or an RZX playback forces this feature off (see isTtdTimelineBound /
    /// isTtdRecordingActive / isRzxBound)
    bool isMaskedByTtd(const std::string& id) const;
    /// The TTD backend keeps turbo mode and the fast loaders in a recording (ITimeTravelHooks::RecordsShortcuts)
    bool ttdRecordsShortcuts() const;
    /// Turbo mode is held off: a recording that locks acceleration and does not keep it (RecordsShortcuts false)
    bool ttdLocksTurboMode() const;
    /// Fast tape, turbo tape or fast disk (@p id) is held off: bound to a timeline, except fast tape and turbo tape
    /// in the engine's recording at its live head (the tape trap is a recorded edit there); fast disk also while a
    /// black box records
    bool ttdLocksFastLoader(const std::string& id) const;

    /// Find a feature by id or alias. Caller must hold _mutex.
    FeatureInfo* findFeature(const std::string& idOrAlias);
    const FeatureInfo* findFeature(const std::string& idOrAlias) const;

    /// @brief Engage/disengage Core turbo mode to match the 'turbomode' feature and
    /// the current TTD-recording gate. Unlike fasttape/turbotape/fastdisk (which are
    /// polled lazily and only need isEnabled() masked), nothing polls turbo mode every
    /// frame, so the engine state has to be pushed here explicitly. Idempotent: only
    /// calls Core if the actual state disagrees with the desired one.
    void syncTurboModeWithTtdState();
    /// @brief Z80::isDebugMode from debugModeInEffect(), then the memory interface and the caches that follow it
    void applyDebugMode();
    bool _replayDebugHold = false;  ///< the machine replays: debug mode on (OnModeChanged)
    bool _tapDebugHold = false;     ///< taps need the debug path (setTapDebugHold)
    bool _breakpointDebugHold = false;  ///< stopping breakpoints exist (setBreakpointDebugHold)
    bool _cardTightHold = false;        ///< a card CPU is debugged with a stop (setCardTightHold)

    EmulatorContext* _context;
    std::unordered_map<std::string, FeatureInfo> _features;  // id -> FeatureInfo
    std::unordered_map<std::string, std::string> _aliases;   // alias -> id
    mutable bool _dirty = false;                             // Track if the state changed and save is required

    // TTD recording lock, driven only by TimeTravelController (onTtdRecordingStarted /
    // onTtdRecordingStopped) - not by the 'timetravel' feature toggle, which merely
    // arms the capture machinery. Masking needs no saved states: the stored feature
    // values are untouched and show through again once the lock is released.
    std::atomic<bool> _ttdShortcutOverrideActive{false};  ///< read without the lock (isTtdRecordingActive)

    /// Guards _features/_aliases/_dirty: the WebAPI/HTTP thread mutates them
    /// while the MessageCenter worker reads them (e.g. HudModel feature
    /// notifications). Recursive so public methods may call each other.
    mutable std::recursive_mutex _mutex;
};