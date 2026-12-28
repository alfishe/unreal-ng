#pragma once

#ifndef _INCLUDED_EMULATOR_H_
#define _INCLUDED_EMULATOR_H_

#include "stdafx.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/featuremanager.h"
#include "common/autoresetevent.h"
#include "common/uuid.h"
#include "corestate.h"
#include "cpu/z80.h"
#include "debugger/disassembler/z80disasm.h"
#include "debugger/targets/debugcpuid.h"
#include "emulator/config.h"
#include "emulator/cpu/core.h"
#include "emulator/execution/executionarbiter.h"
#include "emulator/mainloop.h"
#include "emulatorcontext.h"
#include "emulator/notifications.h"
#include "emulator/rzx/rzxsession.h"
#include "loaders/snapshot/snapshotcapture.h"
#include "loaders/snapshot/snapshotpipeline.h"
#include "loaders/snapshot/snapshotreport.h"


class BreakpointManager;
class Screen;
struct DisplayViewport;
struct FramebufferDescriptor;

namespace ttd
{
enum class TTDGuardedAction : uint8_t;  // debugger/ttd/timetravelhooks.h
class TTDSessionPort;                   // debugger/ttd/ttdsessionport.h
}

namespace coordinator  // emulator/coordinator/
{
class MachineCoordinator;
class IMachineOps;
class OperationLog;
class OpStage;
}

/// region <Types>

enum EmulatorStateEnum : uint8_t
{
    StateUnknown = 0,
    StateInitialized,
    StateRun,
    StatePaused,
    StateResumed,
    StateStopped,
    StateDestroying,  // Prevents new operations during destruction
    StateRetired      // Removed from the manager: stopped, detached, refuses changes; alive until its last holder lets go
};

inline const char* getEmulatorStateName(EmulatorStateEnum value)
{
    static const char* names[] = {"StateUnknown", "StateInitialized", "StateRun",       "StatePaused",
                                  "StateResumed", "StateStopped",     "StateDestroying", "StateRetired"};

    return names[value];
};

/// endregion </Types>

class FloppyDriveSlots;
enum class FrontPanelSwitch : uint8_t;  // emulator/ports/portdecoder.h
class TapeSlot;

/// The tool edits an `edited` event reports (Emulator::TakeToolEdits)
struct ToolEditSummary
{
    std::string source;  ///< the last edit's
    std::string cpu;
    std::string what;
    std::string page;
    int32_t address = -1;  ///< -1: none
    uint32_t length = 0;
    uint32_t count = 0;
};

class Emulator : public ISoftResetSink
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_CORE;
    const uint16_t _SUBMODULE = PlatformCoreSubmodulesEnum::SUBMODULE_CORE_GENERIC;

    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    // Emulator identity
    unreal::UUID _uuid;                                           // Auto-generated UUID
    std::string _emulatorId;                              // Symbolic representation  of the UUID
    std::string _symbolicId;                              // Optional user-provided symbolic ID
    std::chrono::system_clock::time_point _createdAt;     // When instance was created
    std::chrono::system_clock::time_point _lastActivity;  // When last operation was performed
    // Written under _stateMutex; atomic for the unlocked "being destroyed" checks of the API entry points
    std::atomic<EmulatorStateEnum> _state{StateUnknown};
    mutable std::mutex _stateMutex;

    std::atomic<bool> _initialized{false};
    mutable std::mutex _mutexInitialization;

    std::thread* _asyncThread = nullptr;

    LoggerLevel _loggerLevel = LoggerLevel::LogTrace;
    EmulatorContext* _context = nullptr;

    // Programmatically-requested machine model (CreateEmulatorWithModel):
    // applied by Init() right after config load, overriding the INI's
    // HIMEM/RamSize selection before any model-dependent subsystem initializes
    bool _hasPreferredModel = false;
    MEM_MODEL _preferredModel = MM_PENTAGON;
    uint32_t _preferredRamSize = 0;
    std::function<void(CONFIG&)> _configOverride;
    std::string _customConfigPath;  // Optional custom config file path
    std::string _initError;         // why Init() refused the configuration ("" for other failures)

    Config* _config = nullptr;
    Core* _core = nullptr;
    FloppyDriveSlots* _floppySlots = nullptr;  // fdd.a-d registered with the media manager while the drives exist
    TapeSlot* _tapeSlot = nullptr;             // "tape", registered while the deck exists
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;
    MainLoop* _mainloop = nullptr;
    DebugManager* _debugManager = nullptr;
    BreakpointManager* _breakpointManager = nullptr;
    FeatureManager* _featureManager = nullptr;  // Feature toggle manager
    std::atomic<bool> _hiddenGroupMember{false};  // see SetHiddenGroupMember
    std::mutex _speedInterceptorMutex;
    std::function<bool(uint8_t)> _speedInterceptor;  // see SetSpeedChangeInterceptor

    // RZX playback, created on first use. _rzxMutex serializes the commands
    // (play, stop, seek: a seek may play for seconds); _rzxSessionMutex only
    // guards the pointer, so a status read never waits for a command
    mutable std::mutex _rzxMutex;
    mutable std::mutex _rzxSessionMutex;
    std::unique_ptr<rzx::RzxSession> _rzxSession;
    rzx::RzxSession& RzxSessionLocked();
    /// The common body of the snapshot loads: RZX stop, TTD guard, pause,
    /// `load`, frame restart, resume, NC_FILE_LOADED
    /// Pause, run `load` and restart the frame. `load` receives the options to plan with: the caller's, plus a beforeCommit that ends
    /// the TTD recording session when (and only when) the plan has decided the snapshot will be committed
    bool LoadSnapshotStaged(const std::function<bool(std::string& error, const snapshot::Options& planned)>& load,
                            const std::string& openedPath, const snapshot::Options& options);
    /// What the snapshot pipeline did with the last load (empty before the first one)
    snapshot::Report _lastSnapshotReport;
    mutable std::mutex _snapshotPathMutex;   ///< guards coreState.snapshotFilePath

    // The tool edits not yet taken by an `edited` event (TakeToolEdits): one NC_DEBUG_EDITED in the message queue per
    // instance at a time, whatever the edit rate (a script writing byte by byte); re-posted after kToolEditsRepost
    // when nobody took the last one (no WebAPI), so the queue sees at most ten a second
    std::mutex _toolEditsMutex;
    ToolEditSummary _toolEdits;
    bool _toolEditsPosted = false;
    std::chrono::steady_clock::time_point _toolEditsPostedAt{};

    // The machine state coordinator (docs/inprogress/2026-10-09-machine-state-coordinator/): every operation on the
    // whole machine goes through it. Created with the emulator, before every participant; WireCoordinator links it
    class CoordinatorPorts;   ///< the emulator's ports: the machine thread, the clock, the owner of its own operations
    struct SnapshotRequest;
    struct AutostartRequest;
    std::unique_ptr<coordinator::MachineCoordinator> _coordinator;
    std::unique_ptr<CoordinatorPorts> _coordinatorPorts;
    std::unique_ptr<ttd::TTDSessionPort> _ttdSessionPort;
    /// Every link between the coordinator and the participants, in one place (architecture §3.3). Called again when
    /// a participant arrives (the media manager in Init); owners already linked are left as they are
    void WireCoordinator();
    /// The emulator's own operations, run by the coordinator (stage: where the TTD session effect lands)
    void ResetNow(bool hardReset, coordinator::OpStage& stage);
    bool AutostartNow(AutostartRequest& request, coordinator::OpStage& stage);
    bool AutostartPlusDNow(AutostartRequest& request, coordinator::OpStage& stage);
    /// An MGT disk goes to the +D's drive (`slotId` set): "" or the refusal (no +D, a drive the +D has not)
    std::string MgtDriveSlot(const std::string& path, uint8_t drive, std::string& slotId) const;
    bool LoadSnapshotNow(SnapshotRequest& request, coordinator::OpStage& stage);
    snapshot::SaveResult _lastSaveResult;

    // Control flow
    std::atomic<bool> _stopRequested{false};  // Stop() on any thread, the loop polls it

    /// Direct stepping (RunNFrames, RunTStates, RunUntil*, ...) drives the Z80 on the caller's thread while
    /// the emulation thread is parked. A GUI that reads the machine (debugger, memory views) must not do so
    /// meanwhile: the memory map changes under it. Depth, not a flag: the calls may nest
    std::atomic<int> _directStepDepth{0};
    /// The machine's thread is parked inside another CPU's run (OnTargetBreakpointHit / OnTargetStep)
    std::atomic<bool> _parkedInsideCardRun{false};
    /// LeaveCardRun under way, and whether the machine's thread has paused for it
    std::atomic<bool> _leavingCardRun{false};
    std::atomic<bool> _cardRunLeft{false};
    /// The outermost direct run's CPU hold and its thread: at each frame boundary it lends the CPU to the holds
    /// queued behind it (ExecutionArbiter::LendCpu) - a TTD stop, a save, a reader do not wait for a long run_frames
    const execution::HoldToken* _lendingHold = nullptr;
    std::thread::id _lendingThread;
    // The debugger snapshot's change counter and the registers at the previous stop (tdd 2026-10-04-debugger-snapshot
    // §4.5): updated at stops, run starts and tool edits, never per instruction
    std::atomic<uint64_t> _debugSeq{0};
    std::mutex _debugSeqMutex;              ///< WaitDebugChange's condition variable only
    std::condition_variable _debugSeqChanged;
    mutable std::mutex _prevStopMutex;
    Z80State _prevStopState{};
    bool _hasPrevStop = false;

public:
    /// A breakpoint stop: which breakpoint, where (PC, memory address or port) and on what access
    struct BreakpointStop
    {
        bool hit = false;
        uint16_t breakpointId = 0xFFFF;
        uint16_t address = 0;
        BreakpointHitKind kind = BreakpointHitKind::Execute;
        /// Whose breakpoint: another CPU's (a card) stopped the machine at that CPU's instruction `cpuPc`
        DebugCpuId cpu = DebugCpuId::Main;
        uint16_t cpuPc = 0;
        /// No breakpoint (`hit` false): a step of `cpu` ended at `cpuPc` (OnTargetStep)
        bool step = false;
        /// Another CPU's stop in the emulator's own run: where the main CPU parked with it
        MainPosition main;
        /// A breakpoint's or step's stop: both lanes as it stopped (StopPositionsNow, the emulation thread)
        StopPositions positions;
    };

    /// Why the emulator stopped last (the debugger snapshot's `pause`)
    struct DebugStop
    {
        enum class Reason : uint8_t
        {
            None,         ///< not stopped since it was created
            Pause,        ///< a pause request (a client, the GUI)
            Breakpoint,   ///< a breakpoint (`breakpoint`)
            Step,         ///< a direct step / run ended
            Watch,        ///< an armed frame watch held at a frame end (framewatch::Manager::LastPause says which)
        } reason = Reason::None;
        BreakpointStop breakpoint;
        /// The stop's number: one more at every stop. An event that comes after it without a stop of its own (a
        /// time travel move, an edit, a late delivery of the stop's own event) finds it unchanged: a debugger brings
        /// a processor's view to the front once per stop, not once per event
        uint64_t serial = 0;
        /// The machine was resumed since this stop (a Run reached the emulation thread): an event of the stop that
        /// comes after it is stale, also while a pause asked for meanwhile has not recorded its own stop yet
        bool resumed = false;
    };

private:
    DebugStop _lastStop;   // guarded by _prevStopMutex
    /// The breakpoint that stopped the current / last direct run (OnBreakpointHit)
    BreakpointStop _directStop;
    /// A breakpoint's pause: Pause() puts it into its NC_EMULATOR_STATE_CHANGE payload, then clears it
    BreakpointStop _pendingPauseCause;
    /// The owner of that breakpoint ("dezog", "gdb", "interactive"): the origin its pause carries
    std::string _pendingPauseOwner;
    /// The emulator is stopped at an execution breakpoint at this PC (nothing executed since)
    bool _stoppedAtExecBreakpoint = false;
    uint16_t _stoppedAtExecPc = 0;
    /// The direct run's first instruction may pass the execution breakpoint the emulator is stopped at
    bool _passExecBreakpointArmed = false;
    uint16_t _passExecBreakpointPc = 0;
    /// A direct run's loops end on a stop request or on a breakpoint stop
    bool RunHalted() const
    {
        return _stopRequested || _directStop.hit || _arbiter.ServingAborted() || t_directRunRefused;
    }
    /// This thread's direct run did not get the CPU (a deadlock, not a wait: 60 s): it does not run at all, rather
    /// than drive the Z80 next to the holder
    static inline thread_local bool t_directRunRefused = false;
    /// The machine this thread executes in a direct run now (DirectStepScope as a driver; nested runs restore it)
    static inline thread_local const Emulator* t_drivingEmulator = nullptr;
    /// The last direct run ended because it was aborted (the user took control back from an automation session)
    std::atomic<bool> _lastDirectRunAborted{false};
    /// Marks a direct-stepping call for its duration and holds the host audio output meanwhile (a direct run is
    /// never paced to real time: the machine computes the same samples, the speakers get nothing, as while
    /// paused); the last one out posts NC_EXECUTION_CPU_STEP so a GUI that
    /// skipped updates meanwhile refreshes once, at the end. The first one in starts a new run: no breakpoint
    /// stop yet, and the first instruction may leave the execution breakpoint the emulator is stopped at
    class DirectStepScope
    {
    public:
        /// `tag`: the command as the user knows it ("run_frames"): a pause queued behind it names it.
        /// `endsAfterFrames`: the run ends that many frames ahead (run_frames N), so turbo decimation may skip the
        /// frames before its last two; 0: it ends where nobody knows yet (a step, a run to a point), every frame is
        /// drawn (MainLoop::SetDirectRunDrawFrom: a screenshot after the run shows its last frame)
        DirectStepScope(Emulator& emulator, const char* tag, unsigned endsAfterFrames = 0);
        ~DirectStepScope();
        DirectStepScope(const DirectStepScope&) = delete;
        DirectStepScope& operator=(const DirectStepScope&) = delete;

    private:
        Emulator& _emulator;
        /// The CPU for this run (execution arbiter, design §6 X2): a driving command. Outermost, it parks the main
        /// loop and applies the pause ("stepping leaves the machine paused"); nothing else is served meanwhile - a
        /// Resume() or a silent pause from another thread waits for its end. Nested (a step inside a silent pause,
        /// on the loop's own thread) it is inline and leaves the intent alone
        execution::HoldToken _hold;
        /// This scope is a new driver of the Z80 (not nested in one that already drives)
        bool _driver = false;
        /// This scope's hold is the one lent between frames (Emulator::_lendingHold)
        bool _lends = false;
        /// It did not get the CPU: the run does not step (t_directRunRefused)
        bool _refused = false;
        /// The machine this thread drove before this scope (t_drivingEmulator, restored at its end)
        const Emulator* _prevDriving = nullptr;
        /// The host audio hold this direct run takes (reason DirectRun): it is not paced to real time, so its
        /// frames must not reach the speakers sped up. Taken after the depth marks the run active, released before
        /// it unmarks it, so Resume's reconcile never sees this hold without its run
        SoundHostOutputHold _hostHold;
    };

    // Emulator state
    /// Decides whether the Z80 executes: intents (pause / run), commands that hold the CPU, the main loop's parking
    /// (docs/inprogress/2026-10-09-execution-arbiter/design.md). Pause() / Resume() are its compat front
    execution::ExecutionArbiter _arbiter;
    /// StartAsync submitted the start's Run intent for the Start() its thread runs
    bool _startIntentSubmitted = false;
    /// StartAsync / StartAsyncPaused: `pauseAs` set queues that pause behind the start's run intent
    void StartAsyncWithPause(const execution::Requester* pauseAs, const std::string& pauseReason);
    /// The breakpoint cause of each Pause edge, by edge seq: taken at the edge (gate), posted with its broadcast
    std::mutex _edgeCausesMutex;
    std::vector<std::pair<uint64_t, BreakpointStop>> _edgeCauses;
    /// At the moment an intent edge applies, before the machine can run (under the arbiter's lock)
    void OnIntentEdgeGate(const execution::IntentEdge& edge, bool parked);
    /// After it applied, outside the lock: state and broadcasts
    void OnIntentEdge(const execution::IntentEdge& edge);
    /// Threads executing this machine's Z80 right now: the main loop between its parks, or a direct run. More than
    /// one is a bug (the one the arbiter removed); counted, logged, asserted by the tests
    std::atomic<int> _activeDrivers{0};
    std::atomic<uint64_t> _driverViolations{0};
    std::atomic<bool> _isRunning{false};  // Atomic to support idempotent Stop()
    // Serializes Stop(): a caller that loses the _isRunning CAS below must still
    // block until the thread that won it has actually joined, not just signaled.
    // Without this, IsRunning() goes false (and _asyncThread->join() can still be
    // in flight) before the emulation thread has left MainLoop::Run() - a second
    // caller that skips its own Stop() because IsRunning() already reads false
    // (e.g. EmulatorManager::RemoveEmulatorInstance()) could free Core's Screen /
    // SoundManager / TimeTravelController while that thread is still mid-frame.
    std::mutex _stopMutex;
    volatile bool _isDebug = false;
    std::atomic<bool> _isReleased{false};

    // Context leases (LeaseContext): readers hold _leaseMutex shared; the
    // removal sets _retiring, then takes it exclusively before Stop()/Retire()
    mutable std::shared_timed_mutex _leaseMutex;
    std::atomic<bool> _retiring{false};
    /// Retire() has run: stopped, detached, refusing changes; the memory stays until the last shared_ptr goes
    std::atomic<bool> _isRetired{false};
    /// The emulation thread has left Start() (StopFor waits on it with a timeout instead of an unbounded join)
    std::mutex _loopExitMutex;
    std::condition_variable _loopExitCv;
    bool _loopExited = true;
    std::function<void()> _threadExitHook;
    std::atomic<bool> _romReloadPending{false};  ///< RequestRomReload: reread the ROM at the next Reset

    // Step-over synchronization
    AutoResetEvent _stepOverSyncEvent;
    /// The step over's temporary breakpoint while its run is under way (0: none). Its cleanup (the breakpoint
    /// removed, the breakpoints it deactivated back on, the feature flags restored) runs on the thread that claims
    /// this id by exchanging it with 0: the emulation thread when the breakpoint fires (OnBreakpointHit), a control
    /// thread when a step cancels it (after parking the machine), or the release. Before, a MessageCenter observer did
    /// it on the dispatcher thread while the emulation thread still read the breakpoint map
    /// (EmulatorStepOverObserver_Test.DestroyedEmulatorLeavesNoHandlerBehind crashed in GetBreakpointById)
    std::atomic<uint16_t> _pendingStepOverBpId{0};
    bool _stepOverRestoreDebugMode = false;             // feature flags to restore when the step over ends
    bool _stepOverRestoreBreakpoints = false;
    bool _stepOverOwnsBreakpoint = false;   // false: the step reuses a breakpoint of the user's, which stays
    /// A step over that steps across a CALL resumes the machine to a temporary breakpoint: the machine then runs
    /// paced to real time, but it is a debugger step and must be silent like every other step. The host output
    /// hold (reason DirectRun) lasts from that resume to the stop: the breakpoint, a cancel or any pause
    SoundHostOutputHold _stepOverHostHold;
    std::vector<uint16_t> _stepOverDeactivatedBps;      // Breakpoints deactivated during step-over
    /// The cleanup of a step over whose breakpoint id this thread claimed; `restoreFeatures`: the run ended at its
    /// breakpoint (a cancel leaves the flags to the step that cancels it, as before)
    void FinishStepOver(uint16_t breakpointId, bool restoreFeatures);

    // Frame step target (persistent to prevent cumulative drift)
    unsigned _frameStepTargetPos = 0;                   // Target t-state position within frame
    bool _hasFrameStepTarget = false;                   // Whether target has been set

    /// The direct-run timeline (RunNFrames, RunTStates on the timeline): where the last such run that reached its
    /// target stopped, and how many T-states its last instruction ran past that target. A timeline run that starts
    /// exactly there (same frame, t, frame length, PC and SP: nothing moved the machine since) counts its budget from
    /// that target, not from where the machine stands, so a run split into calls ends where one call ends (run 100
    /// frames == 30 + 70 == 100 x 1). Any other run (a step, the running machine, a time travel seek) moves the
    /// machine away from the stored position and so ends the timeline; one that leaves it exactly there leaves the
    /// state the timeline describes
    struct RunTimeline
    {
        bool valid = false;
        uint64_t frame = 0;
        uint32_t t = 0;
        uint32_t frameLimit = 0;
        uint16_t pc = 0;
        uint16_t sp = 0;
        uint64_t overshoot = 0;
    };
    RunTimeline _runTimeline;
    /// The T-states the last timeline run ran past its target when the machine still stands where it ended, else 0
    uint64_t RunTimelineCarry() const;
    /// A timeline run reached its target, its last instruction `overshoot` T-states past it
    void NoteRunTimelineEnd(uint64_t overshoot);

    // Line-step anchor (prevents horizontal drift when stepping by scanlines)
    // Stores the initial offset within a scanline; subsequent steps target the same offset.
    int _lineStepAnchorOffset = -1;                     // -1 = not set (first line-step will capture it)
    /// endregion </Fields>

    /// region <Constructors / destructors>
public:
    explicit Emulator(LoggerLevel level);
    explicit Emulator(const std::string& symbolicId, LoggerLevel level = LoggerLevel::LogTrace);
    virtual ~Emulator();
    /// endregion </Constructors / destructors>

    /// ISoftResetSink: device-initiated resets (the ZX-Evo AVR). They run on
    /// the trigger's thread (keyboard dispatch / WebAPI) - the same
    /// external-thread contract as the GUI reset action
    void RequestSoftReset() { Reset(); }
    void RequestHardReset() { Reset(true); }

private:
    void RetireNoGuard();
    void ReleaseNoGuard();

public:
    // Initialization operations
    /// Request a specific machine model (applied during Init() right after
    /// config load, overriding the INI's HIMEM/RamSize). Must be called
    /// before Init(). Lifecycle intent lives here, not in CONFIG.
    void SetPreferredModel(MEM_MODEL model, uint32_t ramSize)
    {
        _preferredModel = model;
        _preferredRamSize = ramSize;
        _hasPreferredModel = true;
    }

    /// Adjust this instance's configuration after it is loaded and the
    /// preferred model is applied, before any device is created from it.
    /// Must be called before Init(). Per instance - unlike the process-wide
    /// Config::SetConfigLoadedHook - so one caller cannot change another
    /// instance's hardware (MachineStateTransfer fits the source's cards).
    void SetConfigOverride(std::function<void(CONFIG&)> configOverride)
    {
        _configOverride = std::move(configOverride);
    }
    /// The override this instance was created with (empty when none): a restart of the same machine with another
    /// slot set (SlotChange) applies it again, so a machine variant's board or a create-time option survives
    const std::function<void(CONFIG&)>& GetConfigOverride() const
    {
        return _configOverride;
    }

    /// Set a custom config file path. Must be called before Init().
    /// If set, this path is used instead of the default config search.
    void SetCustomConfigPath(const std::string& path)
    {
        _customConfigPath = path;
    }

    [[nodiscard]] bool Init();
    /// Retire (if not yet) and free everything: the context, Core, every device. For the last owner (~Emulator) and
    /// direct callers (tests, a failed Init). EmulatorManager never calls it: a removal retires, the last holder frees
    void Release();
    /// The removal's end (EmulatorManager, after Stop): the instance stops being a live machine. No emulation thread,
    /// no host input, no audio callback, no coordinator session; the arbiter refuses execution and the coordinator
    /// refuses machine-changing operations. Nothing is freed: a holder of a shared_ptr (a GUI handler that runs late,
    /// a WebAPI request in flight) keeps reading a stopped, valid machine. Idempotent
    void Retire();
    bool IsRetired() const { return _isRetired.load(); }
    /// The configuration loader of this instance (what the INI said beyond CONFIG: the media set, [MIDI] Bank=);
    /// nullptr before Init
    const Config* GetConfigLoader() const
    {
        return _config;
    }
    /// Why Init() refused the machine's configuration (the slot set's conflicts, ZX-bus slots Q8); "" when it did
    /// not, or failed for another reason
    const std::string& GetInitError() const
    {
        return _initError;
    }

    /// A hidden member of a multi-instance machine (a ZX-Poly slave): left out
    /// of instance listings, index lookup and "most recent" selection, but
    /// still addressable by its ID (debugger, WebAPI)
    void SetHiddenGroupMember(bool hidden) { _hiddenGroupMember = hidden; }
    bool IsHiddenGroupMember() const { return _hiddenGroupMember; }

    // Timestamp helpers
    void UpdateLastActivity();
    std::chrono::system_clock::time_point GetCreationTime() const;
    std::chrono::system_clock::time_point GetLastActivityTime() const;
    std::string GetUptimeString() const;

    // ID management
    unreal::UUID GetUUID() const;
    std::string GetSymbolicId() const;
    void SetSymbolicId(const std::string& symbolicId);

    // Info methods
    void GetSystemInfo();

    // Performance management
    BaseFrequency_t GetSpeed();
    void SetSpeed(BaseFrequency_t speed);
    bool SetSpeedMultiplier(uint8_t multiplier);
    /// Why the host speed may not change now ("" = it may): TTD keeps a history recorded at 1x
    std::string SpeedLockReason() const;

    /// A group that runs this instance in lockstep with others (the ZX-Poly
    /// master) takes host speed changes itself: SetSpeedMultiplier hands the
    /// validated multiplier to `interceptor`, which queues it for the next frame
    /// boundary, where the group gives it to every member at once. Without it
    /// a change written from another thread could reach the master one frame
    /// before the slaves. An empty function removes it
    void SetSpeedChangeInterceptor(std::function<bool(uint8_t)> interceptor);

    /// @brief Why a recording-destructive action is refused right now (empty when allowed) -
    /// ITimeTravelHooks::RecordingGuard. Surfaces ask the coordinator instead (Ask*)
    std::string RecordingGuard(ttd::TTDGuardedAction action) const;

    /// @brief Run an edit of the machine made by a tool (a script, a debugger surface: memory, registers, ports,
    /// sectors) as an operation of the coordinator (OpKind::ToolEdit, logged with @p source) so a TTD session stays
    /// consistent: while one exists the edit is recorded as an event of it (a replay applies it) and, from any
    /// thread but the emulation one, the machine is parked for it (the dirty-page tracker belongs to the emulation
    /// thread). Live, the edit runs as it comes. The edit must reach TTD itself: Memory::DirectWriteToZ80Memory for
    /// the CPU view, Memory::MarkRamPageEdited after writing a physical RAM page.
    /// Refused in the recorded past (a replay, a point of a stopped session's history; owner 2026-10-11): the edit
    /// does not run, the reason comes back (empty: done) for the surface to report
    std::string EditMemoryFromTool(const char* source, const std::function<void()>& edit);
    /// What a tool edits, for the NC_DEBUG_EDITED an edit that went through posts (DebugEditedPayload): `what` is
    /// "registers", "memory" (the CPU's view), "page" (a physical page, `address` the offset), "port" or "state"
    struct ToolEdit
    {
        const char* source = nullptr;
        const char* cpu = "main";
        const char* what = "state";
        int32_t address = -1;  ///< -1: none
        uint32_t length = 0;
        std::string page;      ///< "page": the page ("RAM5")

        static ToolEdit Of(const char* source, const char* what, int32_t address = -1, size_t length = 0,
                           const char* cpu = "main")
        {
            ToolEdit e;
            e.source = source;
            e.what = what;
            e.address = address;
            e.length = static_cast<uint32_t>(length);
            e.cpu = cpu;
            return e;
        }
    };
    /// The tool edits since the last call, merged: `count` edits; `what` / `cpu` are "mixed" when they differ, the
    /// address range spans every memory or page edit of one kind (none when they cannot be spanned). The `edited`
    /// event takes them on its NC_DEBUG_EDITED (DebugEventHub); count 0: another event took them already
    ToolEditSummary TakeToolEdits();
    /// EditMemoryFromTool with what it edits (the edited event's fields)
    std::string EditMemoryFromTool(const ToolEdit& what, const std::function<void()>& edit);
    /// EditMemoryFromTool for a script: a refusal throws (std::runtime_error, the reason), so it is a script error
    void EditMemoryFromToolOrThrow(const char* source, const std::function<void()>& edit);
    void EditMemoryFromToolOrThrow(const ToolEdit& what, const std::function<void()>& edit);
private:
    void NoteToolEdit(const ToolEdit& what);  ///< an edit that went through: merged, NC_DEBUG_EDITED when none waits
public:
    /// A CPU register set by a tool (EditMemoryFromTool): false, with nothing changed or recorded, for an unknown
    /// register or a value above its maximum (Z80::SetRegisterValue), or refused (@p refusal: why)
    bool SetRegisterFromTool(const char* source, const std::string& name, uint16_t value,
                             std::string* refusal = nullptr);
    uint8_t GetSpeedMultiplier() const;
    void EnableTurboMode(bool withAudio = false);
    void DisableTurboMode();
    bool IsTurboMode() const;

    // Integration interfaces
    EmulatorContext* GetContext();
    ModuleLogger* GetLogger();
    MainLoop* GetMainLoop();
    Memory* GetMemory();
    DebugManager* GetDebugManager();
    BreakpointManager* GetBreakpointManager();
    FramebufferDescriptor GetFramebuffer();
    /// @param occupancyFrames Optional ring-occupancy cell (stereo frames)
    ///        owned by the caller; enables the DRC rate controller
    /// @param deviceDescriptor Optional full device/ring descriptor
    ///        (audiodevicedescriptor.h) for realtime monitoring; owned by the
    ///        caller and must outlive the registration
    void SetAudioCallback(void* obj, AudioCallback callback,
                          const std::atomic<uint32_t>* occupancyFrames = nullptr,
                          const AudioDeviceDescriptor* deviceDescriptor = nullptr);

    /// Report the attached audio device's native sample rate (0 = no
    /// device). The DRC resampler converts core->device at this base ratio.
    /// A rate CHANGE (device hotplug/reroute) re-derives the core rate from
    /// the priority chain (runtime pin > device > [SOUND] CoreRate): without
    /// a pin the full sound pipeline re-rates at the next frame boundary;
    /// with a pin only the DRC base ratio follows the device.
    void SetAudioDeviceSampleRate(uint32_t rate);
    void ClearAudioCallback();

    /// The master mute: an instance starts muted; the GUI (its bound instance) or an automation plane unmutes it
    void SetHostAudioMuted(bool muted);

    /// Realtime device/ring monitoring state (nullptr = no device attached)
    const AudioDeviceDescriptor* GetAudioDeviceDescriptor() const;

    /// The machine state coordinator: run an operation on the whole machine, ask whether it would be refused (the
    /// reason every surface shows), the machine's mode
    coordinator::IMachineOps& MachineOps();
    /// The last operations on this machine: who did what, at which frame, with which result (always on)
    const coordinator::OperationLog& GetOperationLog() const;
    /// A media change a surface asks about before it prepares the change itself (AskMediaChange)
    enum class MediaChange : uint8_t
    {
        LoadTape,
        LoadDisk,
        CreateDisk
    };
    /// Why @p change would be refused right now (empty: it would go ahead), asked of the machine state coordinator:
    /// a refusal is logged with the caller's source and the sentence the operation itself gives. For a surface about
    /// to prepare the change (an upload, a staged file, a dialog). While a TTD recording runs the engine says empty
    /// (the change will be an event of the recording). @p drive: the floppy drive; @p what: the file
    std::string AskMediaChange(MediaChange change, uint8_t drive = 0, const std::string& what = {});
    /// Why replacing this machine by another model, or moving another machine's state into it, would be refused right
    /// now (empty: it would go ahead), asked of the machine state coordinator (a refusal is logged). @p what: for the
    /// log ("to TSL", "state from <id>")
    std::string AskModelSwitch(const std::string& what);

    // Emulator control cycle
    void Reset(bool hardReset = false);
    /// The reset a user or an automation plane asks for: Reset after dropping a queued key sequence (it was meant for
    /// the program the reset leaves). The machine's own resets (a board's reset key combo) call Reset
    void ResetFromHost(bool hardReset = false);
    /// A host reset or a load leaves the program a queued key sequence was meant for: it is dropped (logged)
    void DropQueuedKeys(const char* why);

    /// Pulse the Z80 NMI line - accepted at the next instruction boundary
    /// (11T, PC pushed, vector #0066, IFF2<-IFF1). Safe to call while running.
    void RequestNMI();

    /// "Magic button": Scorpion pages the Shadow Monitor at #0000 (#1FFD bit 1) and
    /// pulses NMI, so the handler at #0066 executes monitor code; Profi raises the
    /// CF_TRDOS DOS-latch (same effect as the #3Dxx M1 trap) when DS80=0, then
    /// pulses NMI. Every other model falls back to a plain NMI. Safe to call while
    /// running.
    void RequestMNI();

    /// A front-panel switch (FrontPanelSwitch, e.g. the Profi's TURBO). Set operates it as an outside input: through
    /// the TTD input journal (journaled while recording, refused while a recording replays), applied on the
    /// emulation thread. Returns false when the machine has no such switch or the input was refused. Get answers
    /// -1 when the machine has no such switch, else 0 / 1
    bool SetFrontPanelSwitch(FrontPanelSwitch sw, bool on);
    int GetFrontPanelSwitch(FrontPanelSwitch sw) const;

    void Start();
    void StartAsync();
    /// StartAsync with a pause queued right behind the start's run intent, before the emulation thread exists: the
    /// loop's first park holds it, so the machine stands at power-on (frame 0, no instruction run) whatever the
    /// thread's timing. A Pause() issued after StartAsync() returns races the new thread's first park (the machine
    /// may run a frame first). Wait for the park with PauseAndWait / WaitForPauseConfirmation
    void StartAsyncPaused(const execution::Requester& requester, const std::string& reason = "pause");
    void Pause();   // a pause with the Internal origin; a surface uses Pause(Requester); a still CPU: CpuHold
    void Resume();  // a run with the Internal origin; a surface uses Resume(Requester)
    /// A pause asked by a surface (execution arbiter intent): GUI, WebAPI, CLI, scripts, GDB, DeZog, TTD. The origin
    /// is kept with the pause (who set it) and broadcast with it. Behind a command another thread serves (a direct
    /// run, a hold) it is queued and the call returns at once: Pending, the command named in `detail` - the pause
    /// applies when that ends (a pause never aborts a command). Otherwise it waits for the main loop to park, up to
    /// 5 s (a starved host)
    execution::Result Pause(const execution::Requester& requester, const std::string& reason = "pause");
    /// The same, but waiting for the pause behind a command too, up to `budget`; still queued then: Busy (it stays
    /// queued and applies when the command ends)
    execution::Result PauseAndWait(const execution::Requester& requester, std::chrono::milliseconds budget,
                                   const std::string& reason = "pause");
    /// A run asked by a surface. Refused while another surface holds the run-control claim; with `onlyIfOwner`,
    /// refused when the pause in force was set by somebody else (DeZog's session close, the TTD resume verb)
    execution::Result Resume(const execution::Requester& requester, bool onlyIfOwner = false);
    void WaitWhilePaused();              // Block until resumed (used by breakpoint handlers)
    /// Block until the Z80 thread has actually parked in response to a prior Pause().
    /// Returns true on confirmation, false on timeout. Callers that mutate emulator
    /// state (TTD seek/step, snapshot restore, memory patches) MUST call this between
    /// Pause() and the mutation to close the race in which the in-flight frame loop
    /// overwrites the freshly written state. See MainLoop::WaitForPauseConfirmation.
    bool WaitForPauseConfirmation(uint32_t timeout_ms = 1000);
    void Stop();
    /// Stop() bounded: false when the emulation thread has not left within @p timeout. The thread is then detached
    /// and still runs; the instance must never be freed (EmulatorManager keeps it as stuck)
    [[nodiscard]] bool StopFor(std::chrono::milliseconds timeout);
    /// Tests: runs on the emulation thread after the main loop has returned, before the thread reports its exit
    /// (holding it there makes a stuck thread for StopFor)
    void SetThreadExitHookForTest(std::function<void()> hook) { _threadExitHook = std::move(hook); }

    // File format operations
    /// `reportedPath`: the file named in the load notification and the core
    /// state instead of `path` (an RZX start snapshot written to a temporary file)
    /// `options.commit`: "" = the plan decides, "legacy" = today's commit, or a registered policy name
    bool LoadSnapshot(const std::string& path, const std::string& reportedPath = {},
                      const snapshot::Options& options = {});
    /// What loading this file would do on this machine, touching nothing: the image of the file (banks as hashes,
    /// registers, paging, extensions) and the plan's report (who would commit, or the refusal and why). False + `error`
    /// when the file is not a snapshot this emulator can read
    bool InspectSnapshot(const std::string& path, const snapshot::Options& options, StateNode& result,
                         std::string& error);
    /// The same dry plan, as data: the file's image and the plan's report; `proceeds` = the load would go ahead
    bool PlanSnapshot(const std::string& path, const snapshot::Options& options, snapshot::Image& image,
                      snapshot::Report& plan, bool& proceeds, std::string& error);
    /// The snapshot pipeline's report of the last load: the commit that ran (or the refusal and why), the verdicts that
    /// led to it, the format's per-block outcomes, warnings. Read it after the load returned
    const snapshot::Report& LastSnapshotReport() const { return _lastSnapshotReport; }
    /// The file of the last snapshot loaded or saved (empty before the first one). A load and a save may finish on
    /// different threads, and the status surfaces read it from theirs: a copy, under its own lock
    std::string SnapshotFilePath() const;
    void SetSnapshotFilePath(const std::string& path);
    /// A snapshot image already in memory (`extension`: sna, z80, szx), loaded
    /// like a file: paused, TTD rules, the frame restarted, NC_FILE_LOADED with
    /// `reportedPath`
    bool LoadSnapshotData(const std::vector<uint8_t>& data, const std::string& extension,
                          const std::string& reportedPath, const snapshot::Options& options = {});
    /// The raw load of an in-memory image into the machine, nothing around it
    /// (no pause, no TTD handling, no frame restart, no notification): for a
    /// caller that already owns the machine - an RZX snapshot block applied on
    /// the emulation thread. False with `error`
    bool ApplySnapshotData(const std::vector<uint8_t>& data, const std::string& extension, std::string& error,
                           const snapshot::Options& options = {});

    /// RZX playback (emulator/rzx/rzxsession.h): the recording's start snapshot
    /// is loaded, then every IN returns the recorded value and the interrupts
    /// follow the recorded fetch counts until the end, a desync or StopRzx().
    /// The machine continues live afterwards. ModelMismatch names the model to
    /// switch to (rzx::PlayResult::requiredModel)
    rzx::PlayResult PlayRzx(const std::string& path, const rzx::PlayerOptions& options = {});
    rzx::PlayResult PlayRzx(std::shared_ptr<const rzx::File> file, const std::string& sourcePath,
                            const rzx::PlayerOptions& options = {});
    bool StopRzx();
    /// Move the RZX playback to the boundary after `frame` frames (keyframes
    /// make a seek back cost at most one keyframe interval of play)
    bool SeekRzx(uint64_t frame, std::string* error = nullptr);
    bool IsRzxPlaying() const;
    rzx::SessionStatus GetRzxStatus() const;
    /// RZX recording (rzxsession.h): the machine's state now becomes the start
    /// snapshot, every IN and interrupt interval is recorded until StopRzxRecording(),
    /// a reset, a snapshot load or the emulator's end; each of them writes `path`
    rzx::RecordResult StartRzxRecording(const std::string& path);
    rzx::RecordResult StopRzxRecording();
    bool IsRzxRecording() const;
    /// The RZX session when a recording was played on this machine (its player
    /// kept after the end), else null: time travel records its position
    rzx::RzxSession* LoadedRzxSession();
    /// `ext` (no dot, any case) is an RZX recording
    static bool IsRzxExtension(const std::string& ext);

    /// Where the engine writes each recording as it records (a folder per session under it,
    /// ttdrecordingfolders.h) for instances created from now on. The application sets
    /// ~/.unreal-ng/ttd (ttd::RecordingsRoot); empty (the default, tests): nothing is written
    static void SetDefaultTtdRecordingRoot(const std::string& root);
    /// Save the machine's snapshot view as .sna, .z80 or .szx (by the extension): pauses, waits until the machine has parked, writes.
    /// False = refused or failed, and LastSaveResult() says why (the machine's state is untouched); nothing is written then
    bool SaveSnapshot(const std::string& path);
    /// The outcome of the last SaveSnapshot: the format, what the file says it was made on, the refusal reason with a
    /// machine-readable `needs`, warnings
    const snapshot::SaveResult& LastSaveResult() const { return _lastSaveResult; }
    /// Which snapshot formats the machine can be saved in right now and why not (reasons, what would work instead)
    snapshot::SaveFormats SnapshotSaveFormats();
    /// A tape file (any TapeLoaderRegistry format) or a folder into the tape
    /// slot, at once; the deck stops and plays the new tape from its start.
    /// While a TTD recording runs it is an event of the recording: it lands at the next frame boundary
    bool LoadTape(const std::string& path, std::string* error = nullptr);
    /// The tape out of the deck. While a TTD recording runs it is an event of the recording: it lands at the next frame
    /// boundary
    bool EjectTape(std::string* error = nullptr);
    /// `ext` (no dot, any case) is a format a tape loader reads
    static bool IsTapeExtension(const std::string& ext);
    /// @param drive Target floppy drive, 0-3 (A-D). Must name a drive this machine actually has;
    ///               anything else is a hard failure (see `error`), never a silent fallback to A.
    /// @param error When non-null and the call fails, receives a human-readable reason
    ///               (invalid/absent drive, file not found, unsupported extension, format-specific
    ///               loader errors). The Qt UI's own drag-and-drop / Open File flow always passes
    ///               drive 0 today (unreal-qt/src/mainwindow.cpp) - that is a UI default, not a
    ///               limitation of this method; every other caller (WebAPI, CLI, MCP, Lua, Python)
    ///               must pass the drive the caller actually asked for.
    /// While a TTD recording runs the insert is an event of the recording: it lands at the next frame boundary
    bool LoadDisk(const std::string& path, uint8_t drive = 0, std::string* error = nullptr);

    /// Take the disk out of `drive` (0-3, A-D) and free it; the other drives are untouched.
    /// @param force Eject even when the disk has unsaved writes (they are lost); without it a
    ///              dirty disk stays in and `error` says so
    /// @param error When non-null and the call fails, receives a human-readable reason
    /// An empty drive is not an error. Like LoadDisk, while a TTD recording runs it is an event of the recording: it
    /// lands at the next frame boundary
    bool EjectDisk(uint8_t drive, bool force = false, std::string* error = nullptr);

    /// Layout of a blank disk from CreateBlankDisk()
    enum class BlankDiskFormat
    {
        Auto,         ///< Plus3 on a +3 (its own controller), Unformatted elsewhere
        Unformatted,  ///< No sectors: for the machine's own FORMAT command (TR-DOS, +3DOS)
        Plus3,        ///< +3DOS: 9 x 512-byte sectors per track, formatted (filler #E5)
        Trdos,        ///< TR-DOS: 16 x 256-byte sectors per track, formatted with an empty catalogue (as FORMAT leaves it)
    };

    /// Parse "auto" / "unformatted" (raw) / "plus3" / "trdos" (case-insensitive); false for anything else
    static bool ParseBlankDiskFormat(const std::string& text, BlankDiskFormat& format);
    static const char* BlankDiskFormatName(BlankDiskFormat format);

    /// Create a blank disk and insert it into `drive`, owned like a loaded image (the previous image of
    /// the drive is released). The drive's path reads "<blank>" until the disk is saved.
    /// @param cylinders 1..86 Unformatted, 40 or 80 Trdos / Plus3; 0 = the format's default (Unformatted / Trdos 80, Plus3 40)
    /// @param sides 1 or 2; 0 = the format's default (Unformatted / Trdos 2, Plus3 1)
    /// @param error When non-null and the call fails, receives a human-readable reason
    /// @param resolved When non-null, receives the format and geometry actually used
    /// While a TTD recording runs the insert is an event of the recording: it lands at the next frame boundary
    struct BlankDiskResult
    {
        BlankDiskFormat format = BlankDiskFormat::Unformatted;
        uint8_t cylinders = 0;
        uint8_t sides = 0;
    };
    bool CreateBlankDisk(uint8_t drive, BlankDiskFormat format = BlankDiskFormat::Auto, uint8_t cylinders = 0,
                         uint8_t sides = 0, std::string* error = nullptr, BlankDiskResult* resolved = nullptr);

    /// Outcome of AutostartDisk()
    struct DiskAutostartResult
    {
        bool mounted = false;  // Disk image was mounted in drive A
        bool started = false;  // Machine was reset into TR-DOS to run the disk
        bool ttdSessionEnded = false;  // The boot ended the TTD session (D42; a black box starts a new one)
        std::string message;   // Human readable outcome (says so when the TTD session ended)
        // An MGT disk on the +D (PlusDAutostart): the plan (run, run+load, system-disk+load, mount), the start
        // command it types, where G+DOS comes from (disk, system-disk). The steps run after the call returns: their
        // progress is DiskAutostart::PlusD().GetStatus() (`state fdc` autostart)
        std::string plan;
        std::string command;
        std::string dos;
        std::string basic;  // MGT: the BASIC the steps run in: "48", "128" (the 128K's menu, then 128 BASIC)
    };

    /// Mount a disk image and, when the machine can run TR-DOS, quick-reset straight into TR-DOS so the
    /// disk starts by itself (boot file, single BASIC program, or an injected commander). A machine without
    /// TR-DOS keeps running untouched: the disk is only mounted and the problem is reported (log + HUD)
    /// @param drive Must be 0 (A) - TR-DOS/Beta 128's own "RUN boot" convention only ever boots from drive
    ///              A, this is a hardware constraint, not a missing feature. Any other value is a hard
    ///              failure (`mounted=false`, `message` explains why) rather than a silent fallback to A.
    /// @param basic MGT on the +D only: "" = the machine's own (48 BASIC on a 48K; on a 128K the reset goes to its
    ///              menu and the steps choose 128 BASIC), "48" = 48 BASIC on any machine (a 128K user's choice for
    ///              48K works), "128" = 128 BASIC (refused on a 48K)
    DiskAutostartResult AutostartDisk(const std::string& path, uint8_t drive = 0, const std::string& basic = "");

    /// The file is an MGT image (by its probe: 819200 bytes of 80 x 2 x 10 x 512)
    static bool IsMgtDisk(const std::string& path);

    /// Result of SaveDisk()
    struct DiskSaveResult
    {
        bool saved = false;          // Image is on disk (at savedPath)
        bool retargeted = false;     // The requested format refused the image; it was written as UDI instead
        std::string savedPath;       // Path actually written
        std::string reason;          // Refusal reason / error message
    };

    /// Save the disk image in drive `drive` (0..3).
    /// @param path   Target file; empty = the image's own file path (a disk from a folder, a Hobeta file or a
    ///               blank disk has none). The extension selects the format (trd, scl, fdi, udi, dsk, td0,
    ///               mgt / img, hfe, scp; anything else = trd); the disk then stands for that file.
    /// @param allowRetarget  When the selected format refuses the image (TRD / SCL hold only 16 x 256-byte
    ///               TR-DOS tracks, FDI drops FM / non-nominal tracks with a warning but does not refuse),
    ///               save losslessly to `<path without extension>.udi` instead, keep the original file untouched
    ///               and post NC_FDD_DISK_SAVE_RETARGETED with the reason.
    DiskSaveResult SaveDisk(uint8_t drive = 0, const std::string& path = std::string(), bool allowRetarget = true);

    // Supported file extensions (for UI file dialogs)
    static std::vector<std::string> SupportedSnapshotExtensions();
    static std::vector<std::string> SupportedTapeExtensions();
    static std::vector<std::string> SupportedDiskExtensions();

    // Controlled emulator behavior
    void RunSingleCPUCycle(bool skipBreakpoints = true);
    /// One instruction that always executes: the execution breakpoint at PC is passed (no hit, no count) as when
    /// stepping on from a stop on it; breakpoints and watchpoints the instruction reaches still fire (ZEsarUX's
    /// cpu-step, a debugger's step at a breakpoint it did not stop on)
    void StepPastBreakpointAtPc();
    /// Returns the instructions executed: fewer than asked when a breakpoint stopped the run (LastDirectStop)
    unsigned RunNCPUCycles(unsigned cycles, bool skipBreakpoints = false);
    void RunFrame(bool skipBreakpoints = true);                   // Run until next frame boundary
    /// What a counted direct run did (RunNFrames, RunTStates): every surface's answer is built from it
    struct DirectRunResult
    {
        uint64_t tstates = 0;    ///< CPU T-states run by this call
        uint64_t frames = 0;     ///< frame ends passed
        bool reached = false;    ///< it ran all it was asked; false: a breakpoint, a stop or an abort ended it first
    };
    /// Run N frames' worth of T-states (64-bit budget, TStateRunBudget) on the direct-run timeline: the target is N
    /// frames after the previous timeline run's target when the machine still stands where that run ended
    /// (RunTimeline), else N frames after the current position. Splitting a run into calls does not change where it
    /// ends: 100 == 30 + 70 == 100 x 1, the same T-state and the same machine state
    DirectRunResult RunNFrames(unsigned frames, bool skipBreakpoints = true);
    void StepOver();                                              // Execute instruction, skip calls and subroutines
    void StepOut();                                               // Run until the current subroutine returns (SP-tracking)

    // Cancel any pending step-over breakpoint (cleanup before starting a new step command)
    void CancelPendingStepOver();

    // Atomic debug stepping — zero overhead in non-debug mode (never called from hot path)
    /// Run exact N t-states (1 = ULA step / 2 pixels); the run ends with the instruction that reaches the target.
    /// `onTimeline`: the target is N T-states after the previous timeline run's target (RunTimeline), as the
    /// automation planes' run_tstates does, so slices of a run end where one run ends; false (the default, the
    /// internal callers: time travel, analysis) counts from the current position as before.
    /// `stopAtFrameEnd`: the run also ends at the first frame end it passes. A frame's remainder counted before the
    /// run is too long when the guest slows its clock inside the frame (an ATM3 boot leaves 14 MHz: the remainder of
    /// a 4 x 69,888 T frame ran on at 3.5 MHz into three more frames); time travel's frame replays stop there
    DirectRunResult RunTStates(uint64_t tStates, bool skipBreakpoints = true, bool onTimeline = false,
                               bool stopAtFrameEnd = false);
    void RunUntilScanline(unsigned targetLine, bool skipBreakpoints = true);  // Run until scanline N boundary
    void RunNScanlines(unsigned count, bool skipBreakpoints = true);          // Run N complete scanlines from current position (drift-free)
    void ResetLineStepAnchor();                                               // Clear scanline-step anchor (call when switching away from line stepping)
    void RunUntilNextScreenPixel(bool skipBreakpoints = true);                // Skip vblank/borders to first paper pixel
    void RunUntilInterrupt(bool skipBreakpoints = true);                      // Run until Z80 accepts maskable interrupt (iff1 1→0)
    /// notifyDebugger = false skips the NC_EXECUTION_CPU_STEP post: for machine-internal
    /// stepping (a ZX-Poly group advancing its slaves after every master instruction).
    /// skipBreakpoints = false: a breakpoint ends the run first (run to the cursor; LastDirectStop says which)
    void RunUntilCondition(std::function<bool(const Z80State&)> predicate, uint64_t maxTStates = 0,
                           bool notifyDebugger = true, bool skipBreakpoints = true);
    /// Runs whole frames until `atFrameEnd` holds at a frame end (the next frame's first instruction not run yet),
    /// `maxFrames` frame ends passed, or the run halts (a breakpoint with skipBreakpoints false, an abort). `atStart`
    /// runs once the run holds the CPU, before the first step (a watcher takes its baseline there); false ends the run
    /// before any step (a refused spec). Returns the frame ends passed; `met` tells whether atFrameEnd held (framewatch::RunUntil)
    unsigned RunFramesUntil(unsigned maxFrames, const std::function<bool()>& atStart,
                            const std::function<bool()>& atFrameEnd, bool skipBreakpoints, bool& met);

    /// Start the current frame again after machine state was replaced from
    /// outside the frame flow (reset, snapshot load). See MainLoop::RestartFrame
    void RestartFrame();

    /// A machine that takes another's whole state (MachineStateTransfer) continues the other's run timeline from
    /// where it now stands: the next RunNFrames of both ends at the same point, as their states are the same
    void ContinueRunTimelineOf(const Emulator& source);
    /// End the direct-run timeline: the next RunNFrames / timeline RunTStates counts from where the machine stands.
    /// A snapshot does not hold the timeline's carry, so a run from a loaded snapshot starts this way; a test plan
    /// ends it at its start and after each checkpoint, so a run split at a checkpoint ends where the whole run ends
    void EndRunTimeline() { _runTimeline.valid = false; }

private:
    /// The one stepping primitive of every Emulator::Run* path: a single
    /// Z80::StepInstruction and, when it reached the frame limit, the full
    /// frame boundary (Core::FinishCPUFrame + MainLoop::CompleteFrame) - the
    /// same sequence as the continuous main loop, so every path produces the
    /// same machine trajectory, TTD checkpoints and device frame calls.
    /// @param frameCompleted set when this step closed a frame
    Z80::StepResult ExecuteStep(bool skipBreakpoints, bool* frameCompleted = nullptr);

public:

    // Actions
    bool LoadROM(std::string path);
    /// Reread the configured ROM at the next Reset (a BIOS selection at runtime: SprinterBios). Reset
    /// stops TTD recording first; the reload invalidates the TTD session as LoadROM does
    void RequestRomReload() { _romReloadPending = true; }
    bool RomReloadPending() const { return _romReloadPending; }
    /// The symbol bundles (data/symbols/manifest.json, in the resources or next to the executable) that match the
    /// loaded ROM pages go into the label manager as sets of origin "bundle"; UNREAL_SYMBOL_BUNDLES=0 turns it off
    void ApplySymbolBundles();
    /// The shipped symbol bundles' folder (`symbols/` beside `rom/`); "" when UNREAL_SYMBOL_BUNDLES=0 turns them off
    static std::string SymbolBundleFolder();

    // Debug methods
    void DebugOn();
    void DebugOff();

    // Video mode methods
    /// @brief Enable/disable Pentagon overscan mode (384x304 with extra border)
    /// @param enable true to enable overscan, false for standard 352x288
    /// @return true if mode changed, false if model doesn't support overscan
    bool SetOverscanMode(bool enable);

    /// @brief Check if currently in overscan mode
    bool IsOverscanMode() const;

    /// @brief Set display viewport for cropping framebuffer
    /// Only meaningful in overscan mode (M_P384)
    void SetDisplayViewport(const DisplayViewport& viewport);

    /// @brief Get current display viewport
    const DisplayViewport& GetDisplayViewport() const;

    Z80State* GetZ80State();

    // Identity and state methods
    const std::string& GetId() const;
    EmulatorStateEnum GetState();

    /// Release() has run: the context and every subsystem are gone. Only the last owner (~Emulator) or a direct
    /// caller releases; a removed instance is retired instead (IsRetired) and stays readable while held
    bool IsReleased() const { return _isReleased; }

    /// A short-lived guarantee that the machine is live, not being removed: EmulatorManager::RemoveEmulator() waits
    /// (bounded) for the live leases before it stops and retires the instance. Empty (false) once the removal has
    /// begun or the instance is released - the holder then must not change the machine. Memory safety does not
    /// depend on it: the memory stays while a shared_ptr<Emulator> is held. Keep a lease for one handler at most,
    /// and never remove the leased instance (or wait for a thread that does) while holding it.
    class ContextLease
    {
    public:
        ContextLease() = default;
        ContextLease(ContextLease&& other) noexcept
            : _lock(std::move(other._lock)), _context(std::exchange(other._context, nullptr))
        {
        }
        ContextLease& operator=(ContextLease&& other) noexcept
        {
            _lock = std::move(other._lock);
            _context = std::exchange(other._context, nullptr);
            return *this;
        }
        ContextLease(const ContextLease&) = delete;
        ContextLease& operator=(const ContextLease&) = delete;

        EmulatorContext* get() const { return _context; }
        EmulatorContext* operator->() const { return _context; }
        explicit operator bool() const { return _context != nullptr; }

    private:
        friend class Emulator;
        ContextLease(std::shared_lock<std::shared_timed_mutex>&& lock, EmulatorContext* context)
            : _lock(std::move(lock)), _context(context)
        {
        }

        std::shared_lock<std::shared_timed_mutex> _lock;
        EmulatorContext* _context = nullptr;
    };
    ContextLease LeaseContext();

    /// The removal has begun (EmulatorManager): LeaseContext() refuses from now on
    bool IsRetiring() const { return _retiring.load(); }
    /// EmulatorManager, first step of a removal: refuse new leases
    void BeginRetirement();
    /// EmulatorManager, before Stop()/Retire(): wait until every lease taken
    /// before BeginRetirement() has ended. Hold no lock a lease holder may wait for
    void WaitForContextLeases();
    /// The same, bounded: false when a lease is still held after @p timeout. Safe for a removal, which then retires
    /// (frees nothing): the holder goes on reading a retired machine
    [[nodiscard]] bool WaitForContextLeases(std::chrono::milliseconds timeout);
    void SetState(EmulatorStateEnum state);

    // Status methods
    bool IsRunning();
    bool IsPaused();
    /// The execution arbiter (intents, commands, parking): the one place that decides whether the Z80 executes
    execution::ExecutionArbiter& GetArbiter() { return _arbiter; }
    /// One relaxed load: the main loop must park at this instruction boundary (Z80FrameCycle, MainLoop::Run)
    bool ShouldPark() const { return _arbiter.ShouldYield(); }
    /// A thread starts / stops executing the Z80 (MainLoop around a frame, a direct run). Two at once is a violation
    void DriverEnter();
    void DriverLeave();
    /// The last direct run (RunNFrames, RunTStates, ...) was cut short by an abort: the user took control back from the
    /// automation session that asked for it. The surfaces answer that call with revoked_by_user
    bool LastDirectRunAborted() const { return _lastDirectRunAborted.load(); }
    /// Moments two threads executed the Z80 at once (0 on a correct run)
    uint64_t DriverViolations() const { return _driverViolations.load(std::memory_order_relaxed); }
    /// The machine's state may be changed from this thread right now: not running, paused, or this thread holds the
    /// CPU (a CpuHold, a direct run, the emulation thread itself)
    bool CanMutateNow();

    /// The CPU held for a piece of work that changes the machine (execution arbiter command, design §6 X3): the main
    /// loop parked, no direct run on another thread, nothing else served meanwhile. It never changes the pause and
    /// never broadcasts - a Pause() or Resume() asked meanwhile queues and applies after it. Nested holds (this thread
    /// already holds the CPU) are free. Replaces the "if running: Pause(); sleep; ...; Resume()" brackets
    class CpuHold
    {
    public:
        CpuHold(Emulator& emulator, const char* tag,
                std::chrono::milliseconds timeout = std::chrono::seconds(5));
        ~CpuHold();
        CpuHold(const CpuHold&) = delete;
        CpuHold& operator=(const CpuHold&) = delete;
        /// False when the CPU was not handed over in time (logged): the work then runs as the old bracket did
        bool Held() const { return _held; }

    private:
        Emulator& _emulator;
        execution::HoldToken _token;
        bool _held = false;
    };

    /// True when no emulation thread is drawing: not running, or paused and confirmed parked (the pause loop
    /// was reached, not merely requested). Then the frame buffers and registers are safe to read from another
    /// thread. False while the thread runs, or between a pause request and its confirmation
    bool IsEmulationParked();
    /// Run `work` on the caller's thread while the emulation stays parked: a confirmed pause and no direct run on any
    /// thread. Resume() waits for it (the pause flag cannot flip meanwhile), so the caller is the only thread driving
    /// the machine. Returns false, without running `work`, when the machine is not parked. `work` must not pause,
    /// resume or step this emulator
    bool RunWhileParked(const std::function<void()>& work);
    /// A direct-stepping call is driving the Z80 on some thread right now (see DirectStepScope)
    bool IsDirectStepping() const { return _directStepDepth.load(std::memory_order_acquire) > 0; }
    /// This thread executes this machine in a direct run now (RunNFrames, a step, a time travel replay): it holds the
    /// CPU as the main loop's thread does, nothing else drives the machine until the run ends
    bool DrivesOnThisThread() const { return t_drivingEmulator == this; }
    /// The machine is stopped inside another CPU's run (a General Sound breakpoint or step): the main CPU stands
    /// inside a host port access or inside the frame end (its frame counter already moved, the frame's boundary work
    /// not done). Neither is a moment time travel can capture or restore at: a recording starts at the next frame
    /// boundary, a move in time waits until the machine leaves it (TTD branches debuggers.md §7)
    bool IsParkedInsideCardRun() const { return _parkedInsideCardRun.load(std::memory_order_acquire); }
    /// Take the machine out of the card's run for a move in time (TTD branches D-3: a live card step or a card
    /// breakpoint left it there). The machine runs on, the cards' stops dropped, to the next main CPU instruction
    /// start in tight mode (the rest of the card's catch-up, of the main CPU's instruction or of the frame end), and
    /// pauses after that instruction: a moment time travel can move from. A main CPU breakpoint on the way stops it
    /// first, as well. From another thread than the machine's, which must not hold the CPU; true at once when the
    /// machine is not inside a card's run. False with @p error when it did not get out within @p timeoutMs (paused
    /// again) or cannot be asked from here
    bool LeaveCardRun(std::string& error, uint32_t timeoutMs = 2000);
    /// LeaveCardRun is under way: the cards do not park (GSCardTarget::Park), tight mode stays on
    bool LeavingCardRun() const { return _leavingCardRun.load(std::memory_order_acquire); }
    /// The machine's thread at a main CPU instruction start after the card's catch-up (DebugManager::CatchUpCards):
    /// a LeaveCardRun under way pauses the machine there (it parks after this instruction)
    void NoteMainBoundaryAfterCardRun();

    /// The debugger snapshot's `seq`: grows at every stop, run start and tool edit of this emulator (equal = nothing
    /// changed for a debugger view)
    uint64_t DebugSeq() const { return _debugSeq.load(std::memory_order_acquire); }
    /// Something a debugger view shows changed (a stop, a tool's register or memory edit)
    void NoteDebugChange();
    /// Block until DebugSeq() differs from `since` or `timeoutMs` passes; returns DebugSeq() (debugger additions
    /// tdd §6: long-poll). NoteDebugChange wakes it
    uint64_t WaitDebugChange(uint64_t since, uint32_t timeoutMs);
    /// A run starts (resume, a direct step / run): the registers now become "the previous stop" (prev_regs), seq grows
    void NoteRunStart();
    /// The registers at the stop before the current one; false before the first run start
    bool PreviousStopRegisters(Z80State& out) const;
    /// Why it stopped last
    DebugStop LastStop() const;
    /// Run `work` on the emulation thread at the next frame boundary of a running machine (MainLoop::RunAtFrameBoundary);
    /// false when no frame boundary came within `timeoutMs` (paused, stopped) - `work` then never runs
    bool RunAtFrameBoundary(const std::function<void()>& work, uint32_t timeoutMs);
    /// Where RunAtCoherentMoment ran its work
    enum class CoherentMoment : uint8_t
    {
        Paused,   ///< on the caller's thread while the emulation stayed parked (RunWhileParked)
        Stopped,  ///< on the caller's thread: never started and nobody steps it
        Frame,    ///< on the emulation thread between two frames of a running machine
        Busy,     ///< nowhere: no such moment within the timeout (another client is stepping it)
    };
    /// Run `work` once where nothing else changes the machine meanwhile (the debugger snapshot, a tool's port
    /// write): paused, stopped or at a frame boundary, waiting up to `timeoutMs` for one of them
    CoherentMoment RunAtCoherentMoment(const std::function<void()>& work, uint32_t timeoutMs);
    /// "paused", "stopped", "frame" or "busy"
    static const char* CoherentMomentName(CoherentMoment moment);

    /// Every debugger breakpoint hit goes through here (the Z80's instruction start, memory reads and writes,
    /// port reads and writes). On the emulator's own run it pauses, notifies and parks the emulation thread
    /// until Resume(), as before. During a direct run (a control thread stepping a paused emulator: WebAPI,
    /// CLI, DeZog, Lua, Python) it must not park - nothing would resume the caller - so it records the stop
    /// (LastDirectStop), notifies, and the run ends after the current step. An execution breakpoint stops a
    /// direct run before its instruction: the return value true tells the Z80 not to execute it. The
    /// execution breakpoint the emulator is stopped at does not stop the run's first instruction (stepping
    /// on from a breakpoint)
    bool OnBreakpointHit(uint16_t breakpointId, uint16_t address, BreakpointHitKind kind);
    /// A breakpoint of another CPU (`breakpoints` that CPU's, gs-debugger design §4) at that CPU's instruction
    /// boundary: the machine pauses with both positions - the main CPU wherever it stands (inside a host port access
    /// or at the frame end), the other at `cpuPc` - and this thread parks until Resume(). A direct run records the
    /// stop and ends after its current instruction
    void OnTargetBreakpointHit(DebugCpuId cpu, BreakpointManager& breakpoints, uint16_t breakpointId, uint16_t address,
                               BreakpointHitKind kind, uint16_t cpuPc);
    /// Another CPU's step ended at its instruction boundary `cpuPc` (GSCardTarget::ArmStep, the emulation thread):
    /// the machine pauses with the reason step, the main CPU wherever it stands, and this thread parks until Resume().
    /// `parkHere` false (a step the host side ended, inside the main CPU's instruction): no park here, the loop parks
    /// at its next instruction boundary, and the stop has no `main` position
    void OnTargetStep(DebugCpuId cpu, uint16_t cpuPc, bool parkHere = true);
    /// WaitWhilePaused, marked as parked inside another CPU's run (IsParkedInsideCardRun)
    void ParkInsideCardRun();
    /// Where the main CPU stands as card `cpu` stops (the emulation thread, inside the card's run)
    MainPosition MainPositionAt(DebugCpuId cpu) const;
    /// Both lanes now: main's frame, T and PC, and each card CPU's time, clock and gap to main (design §7.2). The
    /// caller makes sure nothing runs the machine meanwhile (the emulation thread at a stop, a coherent moment)
    StopPositions StopPositionsNow() const;
    /// MainPositionAt's instruction progress: elapsed and total T, the machine cycle under way (design §5.4)
    void FillInstructionProgress(MainPosition& position) const;
    /// The stop goes to the script callbacks that wait for this breakpoint (on_breakpoint), before the pause
    void NoteBreakpointCallbacks(uint16_t breakpointId, uint16_t address, BreakpointHitKind kind);
    /// The breakpoint that ended the last direct run early; hit = false when the run did all it was asked
    const BreakpointStop& LastDirectStop() const { return _directStop; }
    bool IsDestroying();  // Thread-safe check for destruction state
    bool IsDebug();
    std::string GetStatistics();
    std::string GetInstanceInfo();

    // Counters method
    void ResetCountersAll();
    void ResetCounter();

    FeatureManager* GetFeatureManager() const
    {
        return _featureManager;
    }
};

#endif
