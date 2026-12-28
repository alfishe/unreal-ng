#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "3rdparty/message-center/eventqueue.h"
#include "common/logger.h"
#include "emulator/cpu/core.h"
#include "emulator/emulationstats.h"
#include "emulator/emulatorcontext.h"
#include "stdafx.h"

class Emulator;
namespace execution
{
class ExecutionArbiter;
}

class MainLoop : public Observer
{
    /// region <ModuleLogger definitions for Module/Submodule>
public:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_CORE;
    const uint16_t _SUBMODULE = PlatformCoreSubmodulesEnum::SUBMODULE_CORE_MAINLOOP;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    EmulatorContext* _context = nullptr;
    ModuleLogger* _logger;

    EmulatorState* _state = nullptr;
    Core* _cpu = nullptr;
    Screen* _screen = nullptr;
    SoundManager* _soundManager = nullptr;

    std::atomic<bool> _isRunning{false};
    std::atomic<bool> _stopRequested{false};
    std::atomic<std::thread::id> _runThreadId{};   // Thread currently executing Run() (emulation thread)


    // Absolute deadline for the next frame (steady clock). Advanced by exactly
    // one frame duration per iteration so scheduler wake-up latency does not
    // accumulate into the effective frame period (that accumulation drains the
    // audio ring to its watermark and causes visible rubber-banding when the
    // catch-up frames arrive). Zero-initialized = resync on first frame.
    std::chrono::steady_clock::time_point _nextFrameTime{};

    std::function<void(bool rendered)> _frameEndHook;

    /// Work for the emulation thread at the next frame boundary (RunAtFrameBoundary): a reader that needs one
    /// coherent moment of a running machine without pausing it (the debugger snapshot)
    struct FrameTask
    {
        std::function<void()> work;
        bool started = false;
        bool done = false;
    };
    std::mutex _frameTaskMutex;
    std::condition_variable _frameTaskCV;
    std::vector<std::shared_ptr<FrameTask>> _frameTasks;
    std::atomic<bool> _hasFrameTasks{false};
    void RunFrameTasks();

    /// region <Realtime scheduling>
public:
    /// Real-time scheduling request for this instance's emulation thread.
    /// Maintained by EmulatorManager: true only while this instance is the
    /// ACTIVE one (the selected instance, or the sole instance when nothing
    /// is selected). The run thread samples it once per frame and applies
    /// the change to itself - thread priority APIs act on the calling thread
    /// only, so a live selection change is picked up on the next frame
    /// without any cross-thread signalling
    void SetRealtimeRequested(bool requested) { _realtimeRequested.store(requested, std::memory_order_release); }
    bool IsRealtimeRequested() const { return _realtimeRequested.load(std::memory_order_acquire); }

protected:
    std::atomic<bool> _realtimeRequested{false};

    /// Current scheduling state of the run thread - touched only by that
    /// thread (Run / UpdateRealtimeScheduling), no atomicity needed
    bool _realtimeApplied = false;

    /// Applies / drops real-time scheduling on the calling (run) thread when
    /// the requested state differs from the applied one. No-op otherwise
    /// (one relaxed atomic read per frame)
    void UpdateRealtimeScheduling();
    /// endregion </Realtime scheduling>

    /// region <Turbo render decimation>
public:
    /// While turbo mode is active (and no recording is in progress) only 1 of
    /// every N frames performs rendering work. N starts at this default and, when
    /// adaptive decimation is on, follows the measured turbo frame rate so the
    /// rendered cadence stays within [target, 2 x target) frames per second
    /// (5008 fps on a 50.08 Hz machine -> every 100th frame). Public so tests can
    /// align their expectations with the fixed cadence.
    /// The deadline the loop waits for before the next frame. `deadline` is the one the frame that just ran waited for
    /// (so it lags `now` by that frame's duration in steady state). Normally one frame later. Behind by more than two
    /// frames (a machine slower than real time, a stall): `now` - the next frame starts at once and the cadence restarts
    /// there; no burst of catch-up frames, and no sleep either (a full-frame sleep on every re-anchor cost a machine
    /// running at 140 % of its budget a fifth of its speed). Ahead by more than a frame (a clock step): one frame from now
    static std::chrono::steady_clock::time_point NextFrameDeadline(std::chrono::steady_clock::time_point deadline,
                                                                   std::chrono::steady_clock::time_point now,
                                                                   std::chrono::microseconds frame)
    {
        if (deadline < now - 2 * frame)
            return now;
        if (deadline > now + frame)
            return now + frame;
        return deadline + frame;
    }

    static constexpr uint64_t TURBO_RENDER_DECIMATION = 50;
    static constexpr uint64_t TURBO_RENDER_DECIMATION_MAX = 4096;
    static constexpr double TURBO_RATE_SAMPLE_SECONDS = 0.5;

    /// Decimation for a measured turbo rate, clamped to [1, TURBO_RENDER_DECIMATION_MAX].
    /// With a display bound (maxRenderFps > target): N = ceil(measured / maxRenderFps), so the
    /// rendered rate is <= the display rate and > half of it (5008 fps on a 120 Hz panel ->
    /// every 42nd frame, 119 rendered fps). Without one: N = floor(measured / target), so the
    /// rendered rate is in [target, 2 x target).
    static uint64_t ComputeTurboRenderDecimation(double measuredFps, double targetFps, double maxRenderFps = 0.0);

    /// Upper bound for the rendered rate in turbo mode - the display's refresh rate (or the
    /// top of its VRR range), supplied by the host UI. 0 = no display bound (2 x target rule).
    void SetTurboRenderMaxFps(double maxFps) { _turboRenderMaxFps = maxFps > 0.0 ? maxFps : 0.0; }
    double GetTurboRenderMaxFps() const { return _turboRenderMaxFps; }

    /// Frame-end hook, called once per completed frame on the emulation thread, after the
    /// frame was rendered and before it is latched for display and capture (`rendered` is
    /// false for a turbo-decimated frame). Not called during TTD replay. Used by a ZX-Poly
    /// group to run its slave instances and compose the picture into this framebuffer.
    /// Set before the loop starts or while it is stopped
    void SetFrameEndHook(std::function<void(bool rendered)> hook) { _frameEndHook = std::move(hook); }

    /// Adaptive decimation reads the wall clock, so it is on only for a real front end. The default of every loop
    /// created afterwards: on in the product, switched off once at the start of the test binary - a test must not
    /// depend on the host's speed or load
    static bool& AdaptiveDefault()
    {
        static bool value = true;
        return value;
    }

    /// Every frame drawn in turbo mode too, as while recording: for a client that reads the picture after any frame
    /// (unreal-runner's screenshots). Without it a turbo stretch (turbo tape warping a load) draws one frame in N, N
    /// from the host's measured speed, so the picture a run ends with would depend on the host's load
    void SetRenderEveryFrame(bool on) { _renderEveryFrame = on; }
    bool IsRenderEveryFrame() const { return _renderEveryFrame; }

    /// A direct run (Emulator::DirectStepScope) draws every frame from `frame` on, turbo or not: the frames it can end
    /// in, whose picture a screenshot or the debugger reads after it (run_frames N: its last two; a step or a run to
    /// a point: all). The frames before keep the decimation. The frame under way is drawn from here on when it is
    /// due and was skipped. Emulation thread, or the thread that holds the CPU; kNoDirectRun when the run ends
    static constexpr uint64_t kNoDirectRun = UINT64_MAX;
    void SetDirectRunDrawFrom(uint64_t frame);
    uint64_t GetDirectRunDrawFrom() const { return _directRunDrawFrom; }

    /// Adaptive decimation (the default above). Tests that assert the fixed cadence get it off through the default.
    void SetTurboRenderAdaptive(bool adaptive) { _turboRenderAdaptive = adaptive; }
    bool IsTurboRenderAdaptive() const { return _turboRenderAdaptive; }
    uint64_t GetTurboRenderDecimation() const { return _turboRenderDecimation; }
    /// Emulated frames per second measured while in turbo mode (0 until the first sample)
    double GetTurboMeasuredFps() const { return _turboMeasuredFps; }
    /// The measured pace in every mode (fps, speed, frame work, interrupts per frame): any thread, never waits
    const EmulationStatsMeter& GetEmulationStats() const { return _emulationStats; }

protected:
    /// Computed once per frame in OnFrameStart; gates per-frame rendering work
    /// only (contingent UpdateScreen, batch render, framebuffer latch and the
    /// frame-refresh notification). Machine-time work (CPU, tape, FDC, TTD,
    /// analyzers, keyboard) always runs, keeping turbo timing invariant.
    bool _renderThisFrame = true;
    /// From _renderThisFrame and Screen::CatchesUpOnEvents at the frame start: the screen is drawn after every step
    /// (the classic screens by default), or only on the frame's last step (a screen that catches up on its own
    /// events; the other steps tell it where they ended, Screen::NoteStepEnd)
    bool _stepScreen = true;
    bool _tailScreen = false;
    /// An edge card's floppy controller (MGT +D) is awake: OnCPUStep steps the cards' controllers. Next to the screen
    /// flags OnCPUStep reads anyway, so a machine without the card pays one byte test (test-plan §7 of the +D)
    bool _stepCardFdcs = false;
    /// True while the previous frame rendered. A rendered frame that follows
    /// one or more skipped frames needs Screen::ResetPrevTstate() so DrawPeriod
    /// starts the beam at t=0 instead of a stale end-of-frame position.
    bool _lastFrameRendered = true;

    bool _turboRenderAdaptive = AdaptiveDefault();
    bool _renderEveryFrame = false;
    uint64_t _directRunDrawFrom = kNoDirectRun;
    double _turboRenderMaxFps = 0.0;
    uint64_t _turboRenderDecimation = TURBO_RENDER_DECIMATION;
    double _turboMeasuredFps = 0.0;
    bool _turboRateSampling = false;
    std::chrono::steady_clock::time_point _turboRateSampleTime{};
    uint32_t _turboRateSampleFrame = 0;
    /// Fed once per frame by Run (emulation thread), read by the monitoring planes
    EmulationStatsMeter _emulationStats;

    /// Sample the turbo frame rate (wall clock vs. frame counter) and refresh
    /// _turboRenderDecimation every TURBO_RATE_SAMPLE_SECONDS; resets when turbo ends
    void UpdateTurboRenderDecimation(bool turboMode, const CONFIG& config);
    /// The screen side of _renderThisFrame: the skip flag, the beam tracker after skipped frames, the step flags
    void ApplyRenderDecision();
    /// endregion </Turbo render decimation>
    /// endregion </Fields>

    /// region <Constructors / destructors>
public:
    MainLoop() = delete;  // Disable default constructor. C++ 11 or better feature
    MainLoop(EmulatorContext* context);
    virtual ~MainLoop();
    /// endregion </Constructors / destructors>

public:
    void Run(const std::atomic<bool>& exit);
    /// Park at a boundary until the execution arbiter lets the machine run (false: stop)
    bool Park(Emulator* emulator, execution::ExecutionArbiter* arbiter);
    void Stop();

    /// @brief CPU core access for debugger/automation port I/O.
    /// @note Callers from control threads must only use it while the
    ///       emulation thread is parked (paused) - same discipline as direct
    ///       memory access via Emulator::GetMemory().
    Core* GetCPU() const { return _cpu; }

    /// @brief Nothing executes the machine: the loop parked (a pause, or a command holding the CPU), or no loop
    bool IsPauseConfirmed() const;

    /// @brief Block until nothing executes the machine (Emulator::WaitForPauseConfirmation)
    /// @return true if parked within the timeout; true at once from the emulation thread itself
    bool WaitForPauseConfirmation(uint32_t timeoutMs);

    /// @brief The caller is the emulator loop's own thread
    /// Run `work` on the emulation thread between two frames (from that thread itself: at once). True when it ran
    /// within `timeoutMs`; false when the loop did not reach a frame boundary in time (paused, stopped), and then the
    /// work never runs
    bool RunAtFrameBoundary(const std::function<void()>& work, uint32_t timeoutMs);

    /// @brief The loop's thread is inside Run(), a stop included: Emulator::IsRunning() turns false as a Stop() begins,
    /// while the loop still finishes its frame (and the input queued for it); this only once it has left
    bool IsInRun() const { return _isRunning.load(std::memory_order_acquire); }

    bool IsRunThread() const
    {
        return _runThreadId.load(std::memory_order_acquire) == std::this_thread::get_id();
    }


protected:
    void RunFrame();
    void ExecuteCPUFrameCycle();

    /// region <Frame lifecycle>
public:
    /// The frame boundary, identical in every run path (main loop RunFrame
    /// and all Emulator::Run*): after the CPU side closed the frame
    /// (Core::FinishCPUFrame), run the frame-end hooks, the next frame's
    /// start hooks and the CPU frame start. Outside this call the machine is
    /// always inside a started frame - pause points, TTD captures and
    /// restores never see a half-crossed boundary
    void CompleteFrame();

    /// Start the current frame again after its state was replaced from
    /// outside the frame flow (power-on, reset, snapshot load): frame-start
    /// hooks + CPU frame start at the current CPU position, no frame end
    void RestartFrame();
    /// endregion </Frame lifecycle>

    /// region <Event handlers>
public:
    void OnFrameStart();
    void OnCPUStep();
    void OnFrameEnd();
    /// endregion </Event handlers>

    /// EmulatorContext::RefreshCardFdcWork: one of the edge cards' floppy controllers is awake
    void SetCardFdcsAwake(bool awake)
    {
        _stepCardFdcs = awake;
    }
    bool StepsCardFdcs() const
    {
        return _stepCardFdcs;
    }

private:
    /// The edge cards' floppy controllers (MGT +D) at a step, out of line: an inline loop over them in OnCPUStep
    /// cost a 48K without the card 3 % per frame (docs/inprogress/2026-11-15-mgt-plus-d/test-plan.md §7)
    UNREAL_NOINLINE void StepCardFdcs();

public:

};

// Code Under Test (CUT) wrapper to allow access to protected and private methods
// for unit testing / benchmark purposes.
//
// Guarded like the other CUTs in the codebase (see screenzx.h): the wrapper only
// exists in translation units that ask for it, so a production build cannot reach
// RunFrame()/ExecuteCPUFrameCycle() around the run-loop's own pacing. Both macros
// are honoured - the tests target defines _CODE_UNDER_TEST, the benchmarks target
// defines _CODE_UNDER_BENCHMARK.

#if defined(_CODE_UNDER_TEST) || defined(_CODE_UNDER_BENCHMARK)

class MainLoop_CUT : public MainLoop
{
public:
    using MainLoop::MainLoop;  // Inherit constructors
    using MainLoop::RunFrame;
    using MainLoop::ExecuteCPUFrameCycle;

    /// Alias kept because the TTD frame-overhead benchmark calls it under this
    /// name. It is one frame of work with no sync and no frame limiting - which
    /// is the whole point of driving RunFrame() directly rather than Run().
    void RunFramePublic() { RunFrame(); }

    /// Same, for the CPU-only path the benchmark measures as its baseline.
    void ExecuteCPUFrameCyclePublic() { ExecuteCPUFrameCycle(); }
};

/// Underscore-free spelling. Both names are in use: the tests say MainLoop_CUT,
/// the TTD frame-overhead benchmark says MainLoopCUT.
using MainLoopCUT = MainLoop_CUT;

#endif  // _CODE_UNDER_TEST || _CODE_UNDER_BENCHMARK