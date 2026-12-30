#pragma once

#include <vector>
#include <chrono>
#include <optional>
#include <functional>
#include "stdafx.h"

#include <atomic>
#include <mutex>
#include <string>
#include "common/modulelogger.h"
#include "common/uuid.h"
#include "common/sound/audiodevicedescriptor.h"
#include "emulator/platform.h"
#include "corestate.h"
#include "emulator/notifications.h"

using unreal::UUID;

class Core;
class PollMonitor;
class Tape;
class Emulator;
class Joystick;
namespace controllers { class ControllerManager; }
class Keyboard;
class Mouse;
class MouseManager;
class VirtualNetwork;
class ZxNetUsb;
class ComPort;
class ISerialPeer;
class Atm2IoEsp;
class ZiFi;
class MainLoop;
class Memory;
class WD1772;
class WD1793;
class UPD765;
class IdeController;
class PortDecoder;
class SlotManager;
class Screen;
class UlaContention;
class TapeFastLoad;
class TapeTurboController;
class DiskFastLoad;
class DiskAutostart;
class SoundManager;
#ifdef ENABLE_RECORDING
class RecordingManager;
#endif
class DebugManager;
class Z80Disassembler;
class FeatureManager;
class IBreakpointConditionMachine;
class MediaManager;
class BusManager;
class EthernetGateway;
namespace coordinator  // emulator/coordinator/ports.h
{
class IMachineOps;
}

// TTD manager lives in the ttd namespace - forward-declare so the context
// can hold a pointer without pulling the full TTD headers into every consumer.
namespace ttd { class TimeTravelController; class ITimeTravelHooks; class ITTDWriteSink; class TTDCoverageIndex; class TTDAccessProbe; class TTDPortJournal; class ITTDDisplayParticipant; }
namespace rzx { class RzxPlayer; class RzxRecorder; class IRzxInTap; }

#include "debugger/ttd/ttdprobe.h"  // inline member - needs full definition
#include "debugger/history/devicehistory.h"  // inline member: the histories of the machine's devices

// Create callback type for audio
// User in emulator/sound/soundmanager and client/GUI
// void audioCallback(int16_t* samples, size_t numSamples);
typedef void (*AudioCallback)(void* obj, int16_t*, size_t);

/// A machine-level action a device needs to request. The action is
/// Emulator-level (a reset coordinates TTD / RZX / autostart), the trigger
/// lives in a device (the ZX-Evo AVR's F12 / Ctrl+Alt), so the device asks
/// through this sink instead of reaching its Emulator
class ISoftResetSink
{
public:
    virtual ~ISoftResetSink() = default;
    /// The reset button: the Z80 resets, keys the host still holds stay down
    /// (TS-BIOS: hold Symbol Shift at reset to enter its setup)
    virtual void RequestSoftReset() = 0;
    /// Power cycle (the AVR's Ctrl+Alt+key): the FPGA loads its configuration
    /// again, held keys do not survive
    virtual void RequestHardReset() = 0;
};

class Z80;

/// A machine's handler of the RST $08 restart (the Next's esxDOS API without its firmware, NextEsxDos): asked at the
/// instruction start at #0008, after the RST was taken
class IRst8Trap
{
public:
    virtual ~IRst8Trap() = default;
    /// True: the call was served (registers, memory and PC past the call byte as the DOS leaves them), the instruction
    /// at #0008 does not run
    virtual bool HandleRst8(Z80& cpu) = 0;
};

class EmulatorContext
{
    /// region <Child object references>
public:
    // Unique identifier for this emulator instance
    unreal::UUID emulatorId;

    // Advanced logger instance
    ModuleLogger* pModuleLogger = nullptr;

	// Global emulator configuration (MemoryRead from ini file)
	CONFIG config;

    // Runtime state
    CoreState coreState;

	// Emulated system state (ports, flags including peripheral devices)
	EmulatorState emulatorState;

	// Temporary state for all extended platform features
	// TODO: rework and put into appropriate platform / state classes
	TEMP temporary;

	// Host system properties / context
	HOST host;

    // Main emulation loop
    MainLoop* pMainLoop = nullptr;

	// Computer system instance
	Core* pCore = nullptr;

	// Keyboard controller instance
	Keyboard* pKeyboard = nullptr;

	// Mouse controller instance
	Mouse* pMouse = nullptr;

	// The one mouse input path: every source in, every mouse device of the machine out
	MouseManager* pMouseManager = nullptr;

	// Kempston joystick instance
	Joystick* pJoystick = nullptr;
	controllers::ControllerManager* pControllerManager = nullptr;  ///< the machine's connectors and retro devices

	// Virtual network of this machine (network adapters TDD §5): present only
	// while a network adapter is fitted
	VirtualNetwork* pVirtualNetwork = nullptr;

	// ZXNETUSB network card on the ZX-Bus (W5300), when fitted
	ZxNetUsb* pZxNetUsb = nullptr;

	// COM port (16550 UART on #xxEF and its peer), when [NETWORK] ComPort= fits one
	ComPort* pComPort = nullptr;
	// The peer on the machine's own serial port when that port is no 16550 on
	// #xxEF (ATM Turbo 2+ keyboard controller's RS-232), when fitted
	ISerialPeer* pMachineSerialPeer = nullptr;
	ISerialPeer* pMachineSerialPeer2 = nullptr;   ///< the peer on the machine's second serial port (the Next's UART 1)
	ISerialPeer* pJoystickSerialPeer = nullptr;   ///< the peer on the Next's joystick connector (NR #0B UART mode)
	// The ATM2IOESP card on the ATM Turbo 2+ INTERNAL I/O connector, when fitted (NetworkManager owns it)
	Atm2IoEsp* pAtm2IoEsp = nullptr;
	// The TS AVR firmware's ZiFi block beside the #xxEF COM port (TS-Conf, ZX-Evo + TS firmware); NetworkManager owns it
	ZiFi* pZiFi = nullptr;
	EthernetGateway* pEthernetGateway = nullptr;   // the virtual network's switch + router for frame-level cards

	// Memory controller instance
	Memory* pMemory = nullptr;

	// Model-specific port decoder
	PortDecoder* pPortDecoder = nullptr;

    // Machine-level soft reset, requested by a device (the ZX-Evo AVR's F12)
    ISoftResetSink* pSoftResetSink = nullptr;

    // Tape input instance
    Tape* pTape = nullptr;

    // Fast tape loading trap (LD-BYTES $0556 hook) instance
    TapeFastLoad* pTapeFastLoad = nullptr;

    // Turbo tape loading controller (auto-warp while the signal path plays)
    TapeTurboController* pTapeTurboController = nullptr;

    // BDI - Beta Disk Interface controller instance
    WD1793* pBetaDisk = nullptr;

    // Floppy controllers of edge-connector cards (MGT +D: a WD1772), stepped after every instruction. A card adds its controller
    // when it attaches and removes it before it is deleted; cardFdcCount == 0 on every machine without such a card.
    // MainLoop::OnCPUStep steps them only while one of them is awake (RefreshCardFdcWork): a machine without one, or
    // with an idle card (asleep), pays a flag test
    static constexpr size_t kMaxCardFdcs = 2;
    WD1772* cardFdcs[kMaxCardFdcs] = {};
    size_t cardFdcCount = 0;
    bool AddCardFdc(WD1772* fdc)
    {
        if (!fdc || cardFdcCount >= kMaxCardFdcs)
            return false;
        for (size_t i = 0; i < cardFdcCount; i++)
            if (cardFdcs[i] == fdc)
                return true;
        cardFdcs[cardFdcCount++] = fdc;
        RefreshCardFdcWork();
        return true;
    }
    /// MainLoop steps the cards' controllers while one is awake (WD1772::setSleeping, AddCardFdc, RemoveCardFdc)
    void RefreshCardFdcWork();
    void RemoveCardFdc(WD1772* fdc)
    {
        for (size_t i = 0; i < cardFdcCount; i++)
        {
            if (cardFdcs[i] == fdc)
            {
                for (size_t j = i + 1; j < cardFdcCount; j++)
                    cardFdcs[j - 1] = cardFdcs[j];
                cardFdcs[--cardFdcCount] = nullptr;
                RefreshCardFdcWork();
                return;
            }
        }
    }

    // ZX Spectrum +3 floppy controller (NEC uPD765A); nullptr on every other model
    UPD765* pUPD765 = nullptr;

    // IDE board (channel, units, their media slots); owned by Core, always present
    // (scheme NONE: no units, no slots)
    IdeController* pIdeController = nullptr;

    // Fast disk loading trap instance
    DiskFastLoad* pDiskFastLoad = nullptr;
    DiskAutostart* pDiskAutostart = nullptr;

    // RST $08 handler (the Next's esxDOS mode, feature "esxdos"); nullptr while nothing serves it
    IRst8Trap* pRst8Trap = nullptr;

    // The operands of breakpoint conditions only the machine answers (NR(x), HC, VC, CPC: the Next's decoder);
    // nullptr on a machine without them
    const IBreakpointConditionMachine* pConditionMachine = nullptr;

	// Video controller parameters and logic
	Screen* pScreen = nullptr;

	// Standalone ULA contention component (memory/IO contention + floating bus)
	UlaContention* pUlaContention = nullptr;

    // Audio callback (will be triggered after each video frame render and provide audio samples for host system)
    // Using std::atomic to ensure proper memory ordering between UI thread (setting) and emulator thread (reading)
    std::atomic<void*> pAudioManagerObj;
    std::atomic<AudioCallback> pAudioCallback;

    /// Audio ring occupancy cell in STEREO FRAMES, owned by the app-side
    /// sound manager (outlives the emulator) and registered together with the
    /// audio callback. The DRC controller (SoundManager::updateDrcControl)
    /// reads it once per frame as its process variable; MainLoop reads it for
    /// the emergency refill path. nullptr = no audio device attached -> DRC
    /// disengaged (unity bypass).
    std::atomic<const std::atomic<uint32_t>*> pAudioRingOccupancy{nullptr};

    /// Native sample rate of the attached audio device (audio-sync design
    /// Fix 3). 0 = same as CORE_SAMPLING_RATE. The DRC resampler uses
    /// device/core as its base ratio; ring occupancy is in DEVICE-rate frames.
    std::atomic<uint32_t> pAudioDeviceSampleRate{0};

    /// Full realtime-observable device/ring state (audiodevicedescriptor.h),
    /// owned by the frontend's sound manager. Superset of the two cells
    /// above (occupancy cell points INTO it); monitoring consumers (WebAPI,
    /// diagnostics) read it lock-free. nullptr = no device attached.
    std::atomic<const AudioDeviceDescriptor*> pAudioDeviceDescriptor{nullptr};

    /// Video presentation latency in microseconds (EMA), stamped by the GUI
    /// frame source at paint time: wall-clock delta between the emulation
    /// thread latching the finished frame and the GUI copying it for paint.
    /// Together with AudioDeviceDescriptor::audioLatencyMs this yields the
    /// realtime A/V offset (audio late = audioLatency - videoLatency).
    std::atomic<uint32_t> pVideoPresentLatencyUs{0};

    // Sound manager
    SoundManager* pSoundManager = nullptr;

    // The slot set of the machine (ZX-bus slots, emulator/slots/slotmanager.h): planned at creation
    SlotManager* pSlotManager = nullptr;

#ifdef ENABLE_RECORDING
    // Recording manager (video/audio capture for recordings)
    RecordingManager* pRecordingManager = nullptr;
#endif

	// Debug manager (includes Breakpoints, Labels and Disassembler)
	DebugManager* pDebugManager = nullptr;

    // Feature toggle manager
    FeatureManager* pFeatureManager = nullptr;

    /// What the core calls into time travel (frame boundary, loads, input, guards): the
    /// controller below. Null when time travel is not constructed
    ttd::ITimeTravelHooks* pTimeTravelHooks = nullptr;
    /// The time-travel controller (owned by Emulator, lives across the lifetime of the
    /// context); the verbs (TTDControl) drive it. Null on a bare context
    ttd::TimeTravelController* pTimeTravelController = nullptr;

    // Media manager: every storage slot and the media in them (owned by
    // Emulator; created before Core so peripherals can register their slots,
    // destroyed after Core so they can unregister)
    MediaManager* pMediaManager = nullptr;

    // Bus analyzer: every peripheral bus of the machine and its cards (owned by Emulator; created before Core
    // so bus owners can register, destroyed after Core; docs/inprogress/2026-10-11-bus-analyzer)
    BusManager* pBusManager = nullptr;

    // The machine state coordinator (owned by Emulator, set by Emulator::WireCoordinator): a subsystem whose change is
    // a machine operation runs it here (coordinator::RunCommit: the rules, the TTD session effect, the log). Null in a
    // bare context: the change runs alone
    coordinator::IMachineOps* pMachineOps = nullptr;

    // TTD silent-replay mode flag (parent TDD 8.2 + Appendix C).
    //
    // Set by TimeTravelController::EnterReplayMode() before any intra-frame
    // replay (SeekTo with tInFrame > 0, StepBackInstruction, reverse-search
    // probes). Cleared by ExitReplayMode(). Read by every suppression site
    // listed in Appendix C - breakpoints skip, analyzers dispatch no-op,
    // keyboard matrix mutation blocked, recording capture skipped, video
    // frame refresh notifications dropped, audio host buffer muted (device
    // state still advances).
    //
    // Plain bool (not atomic) - replay runs under the existing pause
    // discipline: EnterReplayMode / RunTStates / ExitReplayMode happen on
    // the control thread with the emulator paused, and the suppression
    // checks are read from the same thread.
    bool ttdReplayActive = false;

    /// Blocks every SD card of the machine moved (Z-Controller, NeoGS, Next, ...), for the status bar's storage LED:
    /// host-side, not machine state; a time-travel replay does not count (the LED shows what the machine does now)
    std::atomic<uint64_t> sdCardActivity{0};

    /// A tool's access through the machine's own paths runs (a debugger's port write, PortWrite): memory and port
    /// breakpoints do not fire on it. Set only where nothing else drives the machine (a coherent moment), so a
    /// plain bool; checked behind the breakpoint filters, never on a path without breakpoints
    bool toolAccessActive = false;

    /// The sound chips report their register writes (ReportChipRegisterWrite): set by the main CPU's breakpoint manager
    /// while a chip register breakpoint is active (platform-debugging P3). Read on the chips' OUT paths
    bool chipRegisterWatch = false;

    /// The machine tells its events (GSReportHostEvent: interrupts, NMI, the DivMMC automap, esxDOS calls, the DMA):
    /// set by the main CPU's breakpoint manager while an event breakpoint is active (platform-debugging P5)
    bool machineEventWatch = false;

    /// The wait accounting (debugger/waits/pollmonitor.h) while it is on, else null: the status reads it counts (FT812
    /// registers over the VDAC2 SPI, TS-Conf registers, the VDAC4 ESP link, user ports) and the frame end test it.
    /// Owned by DebugManager; set and cleared while the CPU is held (waits::Execute)
    PollMonitor* pPollMonitor = nullptr;

    /// A beam breakpoint is active on the main CPU: the machines without their own beam watch (TS-Conf's engine) look
    /// at the raster after every step (platform-debugging P6). Set by the main CPU's breakpoint manager
    bool beamWatch = false;

    /// A device that can replace the machine's picture (VDAC2's FT812) and so takes
    /// part in what a TTD position shows (ttddisplayparticipant.h); set by the device
    ttd::ITTDDisplayParticipant* pTtdDisplayParticipant = nullptr;

    /// Per-step work gate: one bit per rare job that must run around every
    /// instruction. Z80::StepInstruction loads it once per step (relaxed); zero
    /// keeps the step on its plain path, any bit sends it through
    /// Z80::StepInstructionWithWork. One gate for all such jobs, so adding a
    /// job costs a machine that does not use it nothing (see
    /// docs/guidelines/performance-guidelines.md, "combined gate").
    /// Bits are set and cleared atomically (SetStepWork): TTD raises its bit
    /// from other threads, machines raise theirs on the emulation thread.
    enum StepWorkBits : uint32_t
    {
        kStepWorkTtdInput = 1u << 0,         ///< TTD journal playback armed or live input queued (TimeTravelController::ServiceInput)
        kStepWorkInterruptSource = 1u << 1,  ///< the machine owns INT (Z80::SetInterruptSource)
        kStepWorkMachineStep = 1u << 2,      ///< a machine engine runs after every step (Z80::SetMachineStepHook)
        kStepWorkRzx = 1u << 3,              ///< an RZX recording plays (rzxPlayer: frame ends, fetch counting)
        kStepWorkDeviceInt = 1u << 4,        ///< a device holds /INT low (Z80::SetDeviceIntLine)
        kStepWorkEngine = 1u << 5,           ///< the machine runs on its own instruction engine (Z80::SetEngine)
        kStepWorkPcHistory = 1u << 6,        ///< a debugger records the PC history (PcHistory::Arm)
        kStepWorkScriptEdits = 1u << 7,      ///< a logic callback's writes wait for the boundary (ScriptCallbackManager)
        kStepWorkExecHistory = 1u << 8,      ///< the main CPU's execution history `cpu` is on (PcHistory, exechistory.h)
        kStepWorkRzxRecord = 1u << 9,        ///< an RZX recording is being made (rzxRecorder: frame closes, fetch counting)
        // Next free: 1u << 10
    };
    std::atomic<uint32_t> stepWork{0};

    void SetStepWork(uint32_t bits, bool on)
    {
        if (on)
            stepWork.fetch_or(bits, std::memory_order_release);
        else
            stepWork.fetch_and(~bits, std::memory_order_release);
    }
    bool HasStepWork(uint32_t bits) const { return (stepWork.load(std::memory_order_acquire) & bits) != 0; }

    /// TTD port journals while a session records or replays them, else null:
    /// Z80::in hands every IN result to ttdPortReads (recorded, or replaced by
    /// the recorded value on replay), Z80::out every OUT to ttdPortWrites
    /// (recorded, or checked). One predictable branch per IN / OUT when null
    ttd::TTDPortJournal* ttdPortReads = nullptr;
    ttd::TTDPortJournal* ttdPortWrites = nullptr;
    /// TTD's interrupt-vector journal (Phase 3; machines with an IInterruptSource):
    /// every vector the CPU took, recorded or played back; null when off
    ttd::TTDPortJournal* ttdVectors = nullptr;
    /// The TTD session's wall time (host local civil microseconds, taken once
    /// when a recording starts; INT64_MIN = none): every real-time clock of the
    /// machine anchors its emulated time at it (Phase 3, Step 5)
    int64_t ttdSessionWallMicros = INT64_MIN;
    /// The machine's emulated microseconds at that moment
    /// (PortDecoder::EmulatedMicroseconds): a clock entering emulated time
    /// later still reads the one session time base
    uint64_t ttdSessionEmulatedMicros = 0;

    /// The IN hook of whichever RZX module runs (rzxPlayer or rzxRecorder, at the end of
    /// this class), else null: Z80::in hands it every IN result, one predictable null test
    /// per IN when neither runs. It keeps the place the player's pointer had, so the hot
    /// fields around it keep their offsets
    rzx::IRzxInTap* rzxIn = nullptr;

    // Phase 4 - reverse-search access probe (parent TDD 9.2). Inline
    // instance: every hot-path call site (MemoryWriteDebug, MemoryReadDebug,
    // Z80 M1 cycle, DecodePortOut) reads `ttdProbe.IsArmed()` with one
    // predictable branch. Cost when not armed: ~1 cycle.
    ttd::TTDAccessProbe ttdProbe;

    // The histories of the machine's devices (debugger/history/devicehistory.h), by registry id: each device
    // registers its own while it lives; every automation plane reads and configures them here
    history::Registry histories;

    // Per-frame coverage collection (reverse-search index). Read on the
    // instruction-fetch path, so it is a plain bool rather than a call into
    // TimeTravelController: one predictable, almost-always-false branch. Set by
    // StartRecording and cleared by StopRecording / InvalidateSession, all of
    // which run on the control thread with the emulator paused.
    bool ttdCoverageActive = false;
    /// The recording session's coverage index while it records with coverage on, null
    /// otherwise (Phase 5, C1d): the core records into it inline, like a direct call
    ttd::TTDCoverageIndex* ttdCoverage = nullptr;
    /// Who takes memory writes (debug write path) and port OUTs while time travel
    /// records: the engine's controller (Phase 5, C1d)
    ttd::ITTDWriteSink* ttdWriteSink = nullptr;
    /// endregion </Child object references>

    /// region <Run-control claim (GDB TDD 3.3 / parent TDD 7.2)>
    //
    // Advisory owner token: while a surface (GDB, Qt timeline, WebAPI, ...) holds the claim
    // with the target paused, other surfaces' Resume/Step/Seek/state-writes are refused.
    // Pause and read-only queries are always allowed. The claim is NOT taken automatically
    // by Emulator::Pause() - explicit surfaces take it, and the automation gate
    // (EnterImplicitRunControl) takes it for a client that changes the machine without one.
    //
    // Mutex guards take/release only; never held during emulator work.
public:
    struct RunControlState
    {
        bool claimed = false;
        std::string surfaceLabel;  // "gdb", "webapi", "qt-timeline", "lua", "cli", ... for error/UI
        std::string ownerUuid;     // String form for diagnostics / JSON responses
        std::string client;        // the client's own name (an automation session), if it gave one
        std::string peer;          // where the client connects from (host:port), empty for an in-process script
        int64_t sinceMs = 0;       // when the claim was taken (system clock, ms since the epoch)
        uint32_t leaseMs = 0;      // idle lease of an HTTP session (0: ends with its connection / explicitly)
        uint32_t leaseLeftMs = 0;  // how long until the idle lease ends without a request of the session (0: no lease)
        bool implicit = false;     // the automation gate opened it: the client drove the machine without taking control
        /// Clients in their re-take cooldown after the user took control back: "label/client" -> seconds left
        std::vector<std::pair<std::string, int64_t>> cooldowns;
    };

    /// Automation sessions (execution arbiter design §6a, X7): the claim is also the session an automation client
    /// opens explicitly. `client`: the client's name (also the key of its re-take cooldown); `lease`: an
    /// HTTP session ends after that long without a request of it (TouchRunControl), 0 = no lease; `peer`: where the
    /// client connects from ("192.168.1.5:51234"; empty for an in-process script) - the GUI shows it to the user.
    /// An explicit take takes over an implicit session of another client (it gives way, "superseded"): an implicit
    /// session makes an un-sessioned client visible and revocable, it reserves nothing. An explicit session is never
    /// taken over; only the user takes control back (RevokeRunControl)
    bool TakeRunControl(const unreal::UUID& owner, const std::string& surfaceLabel, std::string* errorReason,
                        const std::string& client, std::chrono::milliseconds lease, const std::string& peer = {});
    /// The user takes control back at the GUI: the session ends, its direct run (if one is under way) is aborted at the
    /// next instruction, its owner is refused from now on (IsRunControlRevoked: revoked_by_user), and the same client
    /// cannot take control again for the cooldown (revoked_cooldown) unless the user allows it (AllowRunControlRetake)
    bool RevokeRunControl(const std::string& by = "gui");
    /// The owner's session was taken back by the user: its requests answer revoked_by_user (never retried)
    bool IsRunControlRevoked(const unreal::UUID& owner) const;
    /// A request of this session arrived: its idle lease starts again
    void TouchRunControl(const unreal::UUID& owner);
    /// The user allows a client (or, with an empty key, every client) to take control again before its cooldown ends
    void AllowRunControlRetake(const std::string& clientKey = {});
    /// The re-take cooldown after a take-back (tests shorten it; default 300 s)
    void SetRunControlRetakeCooldown(uint32_t seconds);

    /// The automation gate's answer for a request that changes the machine without a session
    struct ImplicitControl
    {
        bool allowed = false;      // go on, as `owner`
        bool opened = false;       // this request opened the session
        unreal::UUID owner;
        std::string error;         // refused: "held_by_other" (someone else's session) | "revoked_by_user"
        std::string message;       // for a human or an agent: who holds it, and how to resolve it
        RunControlState holder;    // held_by_other: the session that holds control (its kind, client, lease left)
    };
    /// One line for a refusal: who holds control, which kind of session, and how to resolve it (an implicit session:
    /// take control explicitly, which takes it over, or wait for its lease; an explicit one: wait, or ask the user)
    static std::string DescribeHolder(const RunControlState& holder);
    /// The automation gate (owner decision 2026-10-11): a client that changes the machine without having taken control
    /// gets a session implicitly - the GUI shows it and locks, the user can take control back, as for one it took
    /// itself. `identity` tells one client from another (surface, client, peer host): the same identity goes on in its
    /// implicit session, renewing its lease; another is refused while it is held. A client the user took control
    /// back from is refused (revoked_by_user) until its re-take cooldown ends. `client`, `lease`, `peer` as in
    /// TakeRunControl
    ImplicitControl EnterImplicitRunControl(const std::string& surfaceLabel, const std::string& identity,
                                            const std::string& client, std::chrono::milliseconds lease,
                                            const std::string& peer = {});
    /// The client takes control explicitly while the gate holds an implicit session for it: that session ends
    /// (quietly, no "released" toast) so the explicit take succeeds. Nothing when the claim is not its implicit one.
    /// Also how a client without the id ends its own implicit session (DELETE /control/session with no header).
    /// True when it ended one
    bool ReleaseImplicitRunControl(const std::string& identity);
    /// The owner of the implicit session the gate holds for `identity`; nil when the claim is not that one. The same
    /// client goes on in that session without its id, so telling it the id gives it nothing new
    unreal::UUID ImplicitRunControlOwner(const std::string& identity) const;
    /// Tests move the run-control clock (leases, cooldowns) instead of waiting; an empty function = steady_clock
    void SetRunControlClock(std::function<std::chrono::steady_clock::time_point()> clock);

    /// Attempt to take the run-control claim.
    /// @param owner UUID of the claiming surface (use UUID::Generate() at surface startup).
    /// @param surfaceLabel Human-readable label for error messages and UI.
    /// @param errorReason Optional: filled with a reason string when returning false.
    /// @return true if claim taken (or already held by the same owner - idempotent);
    ///         false if held by a different owner.
    bool TakeRunControl(const unreal::UUID& owner, const std::string& surfaceLabel,
                        std::string* errorReason = nullptr);

    /// Release the claim. No-op if @p owner does not match the current holder.
    void ReleaseRunControl(const unreal::UUID& owner);

    /// Identity check: does @p owner currently hold the claim? No blocking.
    bool HasRunControl(const unreal::UUID& owner) const;

    /// Is the claim held by anyone?
    bool IsRunControlClaimed() const;

    /// Snapshot for UI status / diagnostics. Thread-safe.
    RunControlState GetRunControlState() const;

    /// How long until the claim's state changes with time alone, with no notification of its own: the idle lease of
    /// a session runs out (seen, and "expired" posted, at the next query) or a re-take cooldown ends. nullopt: nothing
    /// waits on the clock. The push planes arm a one-shot timer for it instead of re-reading on a beat
    std::optional<std::chrono::milliseconds> RunControlTimeToChange() const;

private:
    struct RunControlClaim
    {
        unreal::UUID owner;                   // Nil UUID = unclaimed
        std::string surfaceLabel;
        std::string client;
        std::string peer;
        int64_t sinceMs = 0;
        std::chrono::milliseconds lease{0};
        std::string implicitIdentity;  // the client the automation gate opened it for ("" = taken explicitly)
        std::chrono::steady_clock::time_point lastActivity{};
        std::vector<std::string> revokedOwners;                                         // owners taken back
        std::vector<std::pair<std::string, std::chrono::steady_clock::time_point>> cooldowns;  // client key -> until
        uint32_t retakeCooldownSeconds = 300;
        std::function<std::chrono::steady_clock::time_point()> clock;  // tests: SetRunControlClock
        mutable std::mutex mutex;     // Guards take/release only; never held during emulator work
    };
    /// The run-control clock (the test's, else steady_clock); called with the claim's mutex held
    std::chrono::steady_clock::time_point RunControlNow() const;
    /// The state as GetRunControlState returns it; called with the claim's mutex held
    RunControlState RunControlStateLocked() const;
    /// An HTTP session whose lease ran out ends (called from the queries; posts "expired")
    void ExpireIdleRunControl() const;
    bool TakeRunControlAs(const unreal::UUID& owner, const std::string& surfaceLabel, std::string* errorReason,
                          const std::string& client, std::chrono::milliseconds lease, const std::string& peer,
                          const std::string& implicitIdentity);
    void PostRunControlChanged(const std::string& event, const std::string& label, const std::string& client,
                               const std::string& owner, const std::string& by = {}) const;
    RunControlClaim _runControlClaim;
    /// endregion </Run-control claim>

    /// region <Parent object references>
public:
    Emulator* pEmulator;
    /// endregion </Parent object references>

    /// region <Timing helpers>
    //
    // config holds the RASTER BASE timings (Pentagon: 71680 T per frame, 224 per
    // line; ZX48/128 and Scorpion: 69888 / 224). The Z80 actually executes those
    // scaled by the composed clock multiplier, so anything reporting or bounding
    // CPU time must scale too - reading config.frame raw reports 3.5 MHz numbers
    // while the CPU is running at 7 or 14 MHz.

    /// @brief Composed CPU clock multiplier relative to the base 3.5 MHz clock
    /// @details Two independent things fold into this value:
    ///          - guest HARDWARE turbo (Scorpion ZS-256 7 MHz, ATM/Profi 14 MHz),
    ///            which keeps the 20 ms frame and genuinely gives the guest N x
    ///            T-states inside it;
    ///          - the host speed control, which instead makes frames run faster in
    ///            wall-clock time.
    ///          For CPU-time purposes the composed value is the correct one. Code
    ///          that must tell the two apart (audio sample budgeting) uses
    ///          EmulatorState::HostSpeedMultiplier() instead.
    /// @return Clock multiplier (1, 2, 4, ...); never 0
    /// @note EmulatorState::current_z80_frequency_multiplier is 0 until Core
    ///       initialises it; that transient is reported as x1 so callers polling
    ///       during start-up never see a zero-length frame.
    /// @see EmulatorState::HostSpeedMultiplier
    uint8_t GetCpuClockMultiplier() const
    {
        const uint8_t multiplier = emulatorState.current_z80_frequency_multiplier;
        return multiplier > 0 ? multiplier : 1;
    }

    /// @brief T-states the Z80 executes per emulated frame at the current clock
    /// @details This is the per-frame limit that Z80::Z80FrameCycle and the
    ///          Emulator run loops enforce: the raster base scaled by the composed
    ///          clock multiplier. At 3.5 MHz on Pentagon it is 71680; at 14 MHz the
    ///          same frame is 286720 T-states long.
    /// @return T-states per frame at the current CPU clock
    /// @see GetBaseFrameTStates, GetCpuClockMultiplier
    uint32_t GetFrameTStates() const { return emulatorState.BaseToCpuT(config.frame); }

    /// @brief Raster base T-states per frame, unscaled by the clock multiplier
    /// @details Pentagon 71680; ZX48/128 and Scorpion ZS-256 69888. This is the
    ///          hardware raster figure and does not move when the CPU clock changes.
    /// @return T-states per frame at the base 3.5 MHz clock
    /// @see GetFrameTStates
    uint32_t GetBaseFrameTStates() const { return config.frame; }

    /// @brief T-states per raster line at the current clock
    /// @return T-states per line, scaled by the composed clock multiplier
    /// @see GetBaseLineTStates
    uint32_t GetLineTStates() const { return config.t_line * GetCpuClockMultiplier(); }

    /// @brief Raster base T-states per line, unscaled by the clock multiplier
    /// @return T-states per line at the base 3.5 MHz clock (224 on every model here)
    /// @see GetLineTStates
    uint32_t GetBaseLineTStates() const { return config.t_line; }

    /// @brief In-frame T-state at which the INT pulse starts, at the current clock
    /// @return Offset from frame start, in T-states at the current CPU clock
    /// @see GetIntEndTState
    uint32_t GetIntStartTState() const { return config.intstart * GetCpuClockMultiplier(); }

    /// @brief In-frame T-state at which the INT pulse ends, at the current clock
    /// @details INT is asserted for config.intlen T-states starting at
    ///          config.intstart, both scaled by the clock multiplier.
    /// @return Offset from frame start, in T-states at the current CPU clock
    /// @note May exceed GetFrameTStates() when the pulse straddles the frame
    ///       boundary; Z80::Z80FrameCycle wraps it explicitly.
    /// @see GetIntStartTState
    uint32_t GetIntEndTState() const
    {
        return (config.intstart + config.intlen) * GetCpuClockMultiplier();
    }

    /// endregion </Timing helpers>

    /// region <RZX modules>
public:
    /// Read only under their step-work bits (cold): kept at the end of the class, so adding
    /// them moved none of the fields the CPU reads per step
    /// The RZX player while a recording plays, else null (emulator/rzx/): the steps end its
    /// frames and count its fetches; it answers rzxIn. Set and cleared with kStepWorkRzx, on
    /// the emulation thread or with the machine paused
    rzx::RzxPlayer* rzxPlayer = nullptr;
    /// The RZX recorder while one records, else null (emulator/rzx/rzxrecorder.h): the steps
    /// close its frames and count its fetches; it is rzxIn. Set and cleared with kStepWorkRzxRecord
    rzx::RzxRecorder* rzxRecorder = nullptr;
    /// endregion </RZX modules>

    /// region <Constructors / destructors>
public:
    EmulatorContext();                      // Default constructor with LogTrace default logging level
    EmulatorContext(LoggerLevel level);     // Constructor allowing to specify default logging level
    EmulatorContext(Emulator* emulator, LoggerLevel level = LoggerLevel::LogTrace);    // Constructor registering reference to parent Emulator object
    virtual ~EmulatorContext();

    /// The contexts alive in the process: a machine that is gone (a failed create included) has freed its context
    static size_t LiveCount();
    /// endregion </Constructors / destructors>
};
