#include "mainloop.h"

#include <common/stringhelper.h>

#include <algorithm>

#include "3rdparty/message-center/eventqueue.h"
#include "common/modulelogger.h"
#include "common/threadhelper.h"
#include "common/timehelper.h"
#include "emulator/sound/soundmanager.h"
#include "debugger/analyzers/basic-lang/commandtyper.h"
#include "debugger/analyzers/analyzermanager.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/joystick/debugjoystickmanager.h"
#include "emulator/io/controllers/controllermanager.h"
#include "debugger/mouse/debugmousemanager.h"
#include "debugger/callbacks/scriptcallbacks.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/timeline/twintimeline.h"
#include "debugger/watch/framewatch.h"
#include "emulator.h"
#include "emulator/notifications.h"
#include "emulator/io/fdc/diskautostart.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/tape/tape.h"
#include "emulator/io/tape/tapeturbocontroller.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/media/mediamanager.h"
#include "stdafx.h"
#include "emulator/video/screen.h"
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#endif

#include <cmath>

MainLoop::MainLoop(EmulatorContext* context)
{
    _context = context;
    _logger = context->pModuleLogger;

    // Auto-register mainloop in the context
    _context->pMainLoop = this;

    _state = &_context->emulatorState;
    _cpu = _context->pCore;
    _screen = _context->pScreen;
    _soundManager = _context->pSoundManager;

    _isRunning = false;
}

MainLoop::~MainLoop()
{
    if (_isRunning)
        Stop();

    // De-register mainloop from the context (if context still exists)
    if (_context)
    {
        _context->pMainLoop = nullptr;
    }

    _screen = nullptr;
    _cpu = nullptr;
    _state = nullptr;
    _context = nullptr;

    MLOGDEBUG("MainLoop::~MainLoop()");
}

//
// Main emulator loop. Processes all events and executes CPU and video cycles
//
void MainLoop::Run(const std::atomic<bool>& stopRequested)
{
    if (_cpu == nullptr || _context == nullptr)
    {
        MLOGERROR("MainLoop::Run - _cpu and _context shouldn't be nullptr");
        return;
    }

    _stopRequested = false;
    _isRunning = true;
    _runThreadId.store(std::this_thread::get_id(), std::memory_order_release);

    // The execution arbiter decides when this loop executes. It counted the loop as parked until now: the attach waits
    // for a command another thread was given meanwhile, then the first park check lets it run, or holds it (a pause
    // that landed during startup, a command being served)
    Emulator* const emulator = _context->pEmulator;
    execution::ExecutionArbiter* const arbiter = emulator ? &emulator->GetArbiter() : nullptr;
    if (arbiter)
    {
        if (arbiter->AttachMainLoop())
            Park(emulator, arbiter);
        else
            arbiter->LoopWait();  // stopping under a command another thread still runs: no park work beside it
    }

    // Real-time scheduling for the audio producer: only the ACTIVE instance's
    // thread is elevated (EmulatorManager maintains _realtimeRequested), so a
    // bank of headless instances never competes with the audible one. Windows
    // previously did this unconditionally with ABOVE_NORMAL - the same policy
    // now lives in ThreadHelper, applied to every platform and gated here
    UpdateRealtimeScheduling();
    _emulationStats.Restart();

    /// region <Info logging>
    uint64_t lastRun = 0;
    [[maybe_unused]] uint64_t betweenIterations = 0;
    /// endregion </Info logging>

    // TEMP DIAG (audio-underrun investigation): per-frame wake-lateness vs
    // frame-work split, summary every ~5s on stderr. Remove with the diag test.
    const bool audioDiag = getenv("UNREAL_AUDIO_DIAG") != nullptr;
    uint64_t diagFrames = 0, diagLate3 = 0, diagLate10 = 0, diagLate25 = 0;
    int64_t diagMaxLateUs = 0;
    unsigned diagMaxWorkUs = 0;

    while (!stopRequested)
    {
        uint64_t startTime = TimeHelper::GetTimestampUs();
        betweenIterations = startTime - lastRun;

        int64_t diagLateUs = 0;
        if (audioDiag && _nextFrameTime.time_since_epoch().count() > 0)
        {
            // Lateness vs the deadline the previous iteration waited for
            // (_nextFrameTime was already advanced past the wait). Negative
            // values (early, e.g. refill burst) are ignored below.
            diagLateUs = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - _nextFrameTime)
                             .count();
        }

        if (emulator)
            emulator->DriverEnter();
        const uint64_t frameStartUs = EmulationStatsMeter::NowUs();
        [[maybe_unused]] unsigned duration1 = measure_us(&MainLoop::RunFrame, this);
        if (emulator)
            emulator->DriverLeave();
        // The monitoring planes' pace (emulator.stats): a few integer operations, no lock
        _emulationStats.OnFrame(frameStartUs, duration1, _context->config.frame_duration_us,
                                _state->next_z80_frequency_multiplier,
                                {_cpu->GetZ80()->interruptsAccepted, _state->tstates_halted_total,
                                 _state->tstates_frame_total, _state->frame_counter, _state->t_states});

        if (audioDiag)
        {
            diagFrames++;
            if (duration1 > diagMaxWorkUs)
                diagMaxWorkUs = duration1;
            if (diagLateUs > diagMaxLateUs)
                diagMaxLateUs = diagLateUs;
            if (diagLateUs > 3000)
                diagLate3++;
            if (diagLateUs > 10000)
                diagLate10++;
            if (diagLateUs > 25000)
                diagLate25++;
            if ((diagFrames % 250) == 0)
            {
                const std::atomic<uint32_t>* occCellDiag =
                    _context->pAudioRingOccupancy.load(std::memory_order_acquire);
                fprintf(stderr, "[mainloop-diag] frames=%llu late>3ms=%llu >10ms=%llu >25ms=%llu maxLate=%lldus maxWork=%uu occ=%u\n",
                        (unsigned long long)diagFrames, (unsigned long long)diagLate3, (unsigned long long)diagLate10,
                        (unsigned long long)diagLate25, (long long)diagMaxLateUs, diagMaxWorkUs,
                        occCellDiag ? occCellDiag->load(std::memory_order_relaxed) : 0);
                fflush(stderr);
            }
        }

        // Readers waiting for one coherent moment of the running machine (RunAtFrameBoundary)
        if (_hasFrameTasks.load(std::memory_order_acquire))
            RunFrameTasks();

        /// region <Handle Pause>
        // The arbiter asks the loop to park: a pause, or a command (media, TTD work, a silent pause) that needs the
        // CPU still. The park serves posted commands and returns when the machine may run again (false: stop - the
        // loop head sees the stop request, which Stop() sets before it wakes the park).
        // The next frame keeps its deadline below: skipping the wait after a park ran one frame early per park - a
        // client holding the CPU a few times a second (a TTD read while recording) sped the machine up by as many
        // frames a second and upset the audio ring's balance. A long park (a pause) re-anchors there
        if (arbiter && arbiter->ShouldYield())
        {
            Park(emulator, arbiter);
            if (stopRequested)
                continue;
        }
        /// endregion </Handle Pause>

        /// region <Info logging>
        // MLOGINFO("Frame recalculation time: %d us", duration1);
        // std::cout << StringHelper::Format("Frame recalculation time: %d us", duration1) << std::endl;
        // std::cout << StringHelper::Format("Between iterations: %d us", betweenIterations) << std::endl;
        /// endregion </Info logging>

        // Selection may have moved to another instance while we run - sampled
        // here (one relaxed atomic read) so a live switch demotes this thread
        // and promotes the newly active one within a frame
        UpdateRealtimeScheduling();

        // Synchronization strategy depends on turbo mode setting
        // Recording should NEVER interfere with normal frame pacing - encoder
        // backpressure (blocking mode) handles non-realtime encoders separately
        const CONFIG& config = _context->config;

        if (!config.turbo_mode)
        {
            // Normal mode: absolute-deadline frame pacing.
            // The frame clock is the timing master: each frame is released at
            // exactly config.frame_duration_us intervals (Pentagon: 20480us =
            // 48.83 fps; see CalculateFrameDurationUs). wait_until against an
            // accumulated deadline self-corrects scheduler wake-up latency.
            // Fine rate matching against the audio DAC is the DRC controller's
            // job (SoundManager::updateDrcControl) - the deadline only has to
            // be approximately right; DRC absorbs the residual continuously.
            const std::chrono::microseconds frameDuration(config.frame_duration_us);
            const auto now = std::chrono::steady_clock::now();

            // Emergency refill (audio-sync design 5.3): if the ring is nearly
            // empty (cold start, debugger stall, disk hitch), skip the sleep
            // and produce frames back-to-back until occupancy recovers -
            // DRC's +-0.5% trim is far too slow for bulk refill.
            // Threshold is rate-aware and deliberately far below the DRC
            // target: the occupancy sawtooth dips ~1 frame below target every
            // cycle, and the refill must NEVER fire in steady state (see
            // SoundManager::EMERGENCY_REFILL_MS)
            const uint32_t devRate = _context->pAudioDeviceSampleRate.load(std::memory_order_relaxed);
            const uint32_t refillThresholdFrames = static_cast<uint32_t>(
                (devRate ? devRate : AUDIO_SAMPLING_RATE) * SoundManager::EMERGENCY_REFILL_MS / 1000.0);
            const std::atomic<uint32_t>* occCell =
                _context->pAudioRingOccupancy.load(std::memory_order_acquire);
            if (occCell && occCell->load(std::memory_order_relaxed) < refillThresholdFrames)
            {
                _nextFrameTime = now;  // Re-anchor: refill burst must not distort the cadence after
                continue;
            }

            // (Re)anchor after start, pause, debugger stall, or heavy lag -
            // never try to "catch up" more than one frame via a stale deadline.
            // _nextFrameTime is still the deadline of the frame that just ran,
            // so it lags 'now' by that frame's duration even in steady state.
            // The threshold must therefore be TWO frames: with one, any frame
            // that overran its budget by a few hundred us re-anchored and
            // scheduled the next frame a full frame after the late finish -
            // a ~2x period the audio ring cannot cover, heard as a dropout on
            // every overrun. Up to one frame of catch-up is allowed instead;
            // DRC absorbs the residual (audio-sync design).
            _nextFrameTime = NextFrameDeadline(_nextFrameTime, now, frameDuration);

            // Precise, interruptible sleep (polls the stop flag every few ms).
            // Must NOT be std::condition_variable::wait_until: on Windows it
            // wakes 1 ms (MSVC) to 10-17 ms (MinGW) late, which consumed the
            // whole audio ring trough (DRC_TARGET_MS - 1 frame ~ 19.5 ms)
            // against WASAPI's 10 ms pulls and caused steady underruns
            // ("ring errors ... dequeue=N" growing) - see
            // TimeHelper::WaitUntilPrecise and SoundAdaptivity.AVLatencyBudget
            // A park asked for meanwhile (a snapshot load, a command) is served at once, not after the wait and the
            // next frame; the wait then goes on to the same deadline
            const auto parkOrStop = [&stopRequested, arbiter] {
                return stopRequested.load() || (arbiter && arbiter->ShouldYield());
            };
            while (!TimeHelper::WaitUntilPrecise(_nextFrameTime, parkOrStop, arbiter ? &arbiter->LoopWake() : nullptr))
            {
                if (stopRequested || !arbiter || !Park(emulator, arbiter) || stopRequested)
                    break;
            }
        }
        else
        {
            // Turbo mode: Yield CPU time-slice to prevent 100% core usage
            std::this_thread::yield();
        }

        lastRun = startTime;
    }

    MLOGINFO("Stop requested, exiting main loop");

    // Return the thread to normal scheduling before it is joined - it may
    // also be restarted later via a fresh StartAsync
    if (_realtimeApplied)
    {
        ThreadHelper::setNormalPriority();
        _realtimeApplied = false;
    }

    if (arbiter)
        arbiter->DetachMainLoop();
    _isRunning = false;
}

bool MainLoop::Park(Emulator* emulator, execution::ExecutionArbiter* arbiter)
{
    // Status reads while parked take the published TTD summary: make it exact before anyone can see this thread
    // parked
    if (_context->pTimeTravelHooks)
        _context->pTimeTravelHooks->OnMachineParking();
    // Observers of a parked machine read the device cores in step with the CPU
    if (_soundManager)
        _soundManager->catchUpDeferredCores();
    // ... and the picture: a card that draws on a thread of its own finishes the frames it owes (the FT812 renderer
    // runs a machine frame behind while the machine runs)
    if (_context->pScreen)
        _context->pScreen->SettleExternalFrames();
    if (emulator->IsPaused())
    {
        // Nothing plays while paused: cleared here, on the thread that renders the sound (Emulator::OnIntentEdge)
        if (_soundManager)
            _soundManager->onEmulatorPaused();
        // Nothing to keep the picture in step with: the frames latched are due at once
        if (_context->pScreen)
            _context->pScreen->SettlePresentTiming();
        // A card's picture where the machine stopped: its frame in flight drawn up to here (the display rule)
        if (_context->pScreen)
            _context->pScreen->CatchUpExternalPicture();
    }
    return arbiter->LoopWait();
}

void MainLoop::UpdateRealtimeScheduling()
{
    // Turbo mode runs frames back-to-back with no cadence: a time-constraint
    // thread violating its declared compute budget gets force-demoted by the
    // OS watchdog (macOS), and an SCHED_FIFO producer spinning flat-out would
    // starve the audio stack it is supposed to feed. Real-time is reserved
    // for cadenced realtime playback only
    const bool requested = _realtimeRequested.load(std::memory_order_relaxed)
                               && !_context->config.turbo_mode;

    if (requested == _realtimeApplied)
        return;

    if (requested)
    {
        ThreadHelper::setRealtimePriority();
        MLOGINFO("Emulation thread elevated to realtime scheduling");
    }
    else
    {
        ThreadHelper::setNormalPriority();
        MLOGINFO("Emulation thread returned to normal scheduling");
    }

    _realtimeApplied = requested;
}

bool MainLoop::RunAtFrameBoundary(const std::function<void()>& work, uint32_t timeoutMs)
{
    if (IsRunThread())
    {
        work();
        return true;
    }
    auto task = std::make_shared<FrameTask>();
    task->work = work;
    std::unique_lock<std::mutex> lock(_frameTaskMutex);
    _frameTasks.push_back(task);
    _hasFrameTasks.store(true, std::memory_order_release);
    _frameTaskCV.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&task]() { return task->done; });
    if (task->done)
        return true;
    if (task->started)
    {
        _frameTaskCV.wait(lock, [&task]() { return task->done; });   // running now: it finishes soon
        return true;
    }
    _frameTasks.erase(std::remove(_frameTasks.begin(), _frameTasks.end(), task), _frameTasks.end());
    _hasFrameTasks.store(!_frameTasks.empty(), std::memory_order_release);
    return false;
}

void MainLoop::RunFrameTasks()
{
    std::vector<std::shared_ptr<FrameTask>> tasks;
    {
        std::lock_guard<std::mutex> lock(_frameTaskMutex);
        tasks.swap(_frameTasks);
        _hasFrameTasks.store(false, std::memory_order_release);
        for (auto& task : tasks)
            task->started = true;
    }
    for (auto& task : tasks)
        task->work();
    {
        std::lock_guard<std::mutex> lock(_frameTaskMutex);
        for (auto& task : tasks)
            task->done = true;
    }
    _frameTaskCV.notify_all();
}

bool MainLoop::WaitForPauseConfirmation(uint32_t timeoutMs)
{
    // Not running at all: no frame can be mid-flight
    if (!_isRunning)
        return true;
    Emulator* emulator = _context->pEmulator;
    return !emulator || emulator->WaitForPauseConfirmation(timeoutMs);
}

bool MainLoop::IsPauseConfirmed() const
{
    Emulator* emulator = _context->pEmulator;
    return !emulator || emulator->GetArbiter().IsParked();
}

void MainLoop::Stop()
{
    _stopRequested = true;  // Frame wait polls this flag (TimeHelper::WaitUntilPrecise, <= 4 ms)
}

void MainLoop::RunFrame()
{
    /// region <Sanity checks>
    // Check for null context - return early if context is destroyed (during shutdown)
    if (!_context)
        return;

    if (!_context->pScreen)
        return;

#ifdef _DEBUG
    // Additional debug-only validation
    if (!_context)
        throw std::logic_error("MainLoop::RunFrame - context undefined");

    if (!_context->pScreen)
        throw std::logic_error("MainLoop::RunFrame - screen not initialized");
#endif
    /// endregion <Sanity checks>

    // The frame was already started: by the previous frame's boundary
    // (CompleteFrame) or by RestartFrame after power-on / reset / snapshot
    // load. RunFrame only executes it and closes it - the same lifecycle
    // every Emulator::Run* path uses

    // Execute CPU cycles for single video frame

    // Turbo render decimation: suspend contingent rendering for the CPU cycle
    // of a skipped frame. The screen-side flag covers ALL DrawPeriod entries
    // in one place - including Screen::SetBorderColor's own UpdateScreen call,
    // which border-striping loaders reach thousands of times per frame. It is
    // cleared again before frame end, so batch render and framebuffer latch
    // are never affected; OnFrameStart sets it for every frame, so a direct
    // run after a pause inside this cycle skips at most the rest of the frame.
    _screen->SetTurboRenderSkip(!_renderThisFrame);

    ExecuteCPUFrameCycle();

    _screen->SetTurboRenderSkip(false);

    /// region <Frame boundary>

    CompleteFrame();

    /// endregion </Frame boundary>

    // Process external periphery devices

    // Flush all generated data and buffers

    // Render Video and Audio using host platform capabilities
    // RenderVideo();
    // RenderAudio();

    // Queue new frame data to Video/Audio encoding
    // Note: Recording is handled by RecordingManager via OnFrameEnd() callback
    // when the recording feature is enabled
}

void MainLoop::CompleteFrame()
{
    // Guard against null context during shutdown
    if (!_context)
        return;

    // The closed frame's end work runs against the geometry it executed
    // with: the queued multiplier is applied only afterwards (BeginFrame),
    // and device frame starts still see the old applied value (they read
    // next_z80_frequency_multiplier when they need the queued one)
    OnFrameEnd();
    OnFrameStart();
    _cpu->GetZ80()->BeginFrame();

    // The new frame renders from its own t=0 (InitFrame reset the raster
    // counters; the per-t-state tracker follows)
    _screen->ResetPrevTstate();

    // Everything below observes the machine ready to execute the first
    // instruction of the new frame: a TTD checkpoint labelled N holds the
    // state AFTER frame N's start (device frame bases, CPU frame geometry
    // included), so a restore never has to run any frame hook and every
    // pause point, capture and restore sees the same frame phase.
    //
    // Order vs automation input matters: host input injected below is
    // journaled at (N, t) and replayed from the journal after a restore of
    // checkpoint N, so it must NOT already be inside that checkpoint (a
    // replay would apply it twice - e.g. a mouse move is additive).
    // TTD per-frame checkpoint capture (parent TDD §7.1).
    // OnFrameBoundary is a no-op when the TTD manager is null, when the
    // session state is not Recording, or when the timetravel feature flag
    // is off (the cached bool in Memory gates the dirty hook). Cost when
    // idle: one predictable branch. Cost when recording: dirty pages get
    // a 16 KB Intern each, clean pages get a cheap AddRef.
    // Media inserts / ejects requested during the frame reach their slots here,
    // before the frame's checkpoint (technical design §3)
    if (_context->pMediaManager)
        _context->pMediaManager->ApplyPending();
    // Connector plugs made while TTD records land here too: the checkpoint holds them
    if (_context->pControllerManager)
        _context->pControllerManager->ApplyPending();

    // The network devices' own boundary work (timers, a serial peer's flush, a dialed link's connect) belongs to the
    // state the checkpoint holds; the host's answers to them are journaled input and come after it (below)
    if (_context->pCore)
        _context->pCore->OnNetworkFrameDevices();

    // Board devices on their own clock (the ATM Turbo 2+ and Profi keyboard controllers, a COM peer, flash timers)
    // catch up to the frame end here, before the checkpoint: it holds them caught up, so a restore at the frame
    // start equals the machine that ran into it (a lazy device behind its clock is the same machine, not the same
    // bytes)
    if (_context->pPortDecoder)
        _context->pPortDecoder->OnFrameEnd();

    if (_context->pTimeTravelHooks)
    {
        try
        {
            _context->pTimeTravelHooks->OnFrameBoundary();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("TimeTravelController::OnFrameBoundary failed: %s", e.what());
        }
    }

    // Process keyboard injection sequences (for automation)
    // This is called each frame to advance any queued key sequences (tap/release timing)
    if (_context->pDebugManager && _context->pDebugManager->GetKeyboardManager())
    {
        _context->pDebugManager->GetKeyboardManager()->OnFrame();
    }

    // Verified command input (after the keyboard queue: it holds keys itself)
    if (_context->pDebugManager && _context->pDebugManager->GetCommandTyper())
    {
        _context->pDebugManager->GetCommandTyper()->OnFrame();
    }

    // The MGT +D autostart's steps (they type through the command typer)
    if (_context->pDiskAutostart)
        _context->pDiskAutostart->OnFrame();

    // Release timed mouse clicks (automation) at frame boundaries
    if (_context->pDebugManager && _context->pDebugManager->GetMouseManager())
    {
        _context->pDebugManager->GetMouseManager()->OnFrame();
    }

    // Release timed joystick taps (automation) at frame boundaries
    if (_context->pDebugManager && _context->pDebugManager->GetJoystickManager())
    {
        _context->pDebugManager->GetJoystickManager()->OnFrame();
    }

    // The device access watch: the frame's counts into its window (nothing while it is off). A tape still playing
    // is the program still loading
    if (_context->pPortDecoder)
        _context->pPortDecoder->GetAccessWatch().OnFrameBoundary(_context->pTape != nullptr &&
                                                                 _context->pTape->IsPlaying());

    // Host controllers: the frame's sample of every connector the host drives (journaled input, after the checkpoint)
    if (_context->pControllerManager)
        _context->pControllerManager->OnFrame(_state->frame_counter);

    // Network adapters: the virtual network's own answers, then the host's
    // (journaled like the input above: after the checkpoint)
    if (_context->pCore)
    {
        _context->pCore->OnNetworkFrame();
    }

    // Armed frame watches (debugger/watch/framewatch.h), last: they see the frame as every hook above left it. Not in
    // a TTD silent replay (a seek re-runs frames that already happened). Off: one relaxed load
    if (_context->pDebugManager && !_context->ttdReplayActive)
    {
        framewatch::Manager* watches = _context->pDebugManager->GetFrameWatches();
        if (watches && watches->Armed())
            watches->OnFrameEnd(_state->frame_counter);
        // The twin timeline's density (debugger/timeline/twintimeline.h): each card's frame, while a client holds it
        timeline::Timeline* twin = _context->pDebugManager->GetTimeline();
        if (twin && twin->Armed()) [[unlikely]]
            twin->OnFrameEnd(_state->frame_counter);
    }
}

void MainLoop::RestartFrame()
{
    // Guard against null context during shutdown
    if (!_context)
        return;

    // Machine state was replaced from outside the frame flow (power-on,
    // reset, snapshot load): re-establish the frame start at the current
    // position so devices take their frame bases from the new state. No
    // frame end - the interrupted frame is not closed, it is abandoned
    OnFrameStart();
    _cpu->GetZ80()->BeginFrame();
}

void MainLoop::OnFrameStart()
{
    // Guard against null context during shutdown
    if (!_context)
        return;

    _context->pTape->handleFrameStart();
    _soundManager->handleFrameStart();
    // The cards' controllers as they are now (a card attached before this loop existed set no flag)
    if (_context->cardFdcCount != 0)
        _context->RefreshCardFdcWork();
    _context->pMemory->handleFrameStart();
    _screen->handleFrameStart();
    _screen->InitFrame();

    /// region <Turbo render decimation>
    // In turbo mode the GUI only needs a preview cadence: 49 of every 50
    // frames skip rendering entirely (per-t-state DrawPeriod work, batch
    // render, framebuffer latch, frame-refresh notification). The one
    // rendered frame keeps full ScreenHQ fidelity - border and multicolor
    // effects inside it are drawn per t-state exactly as at normal speed.
    // Machine timing is untouched: CPU, tape, FDC, TTD and analyzers still
    // process every frame (turbo tape design §3.1 invariance). Recording
    // forces a render every frame so captured video is never decimated.
    {
        const CONFIG& config = _context->config;
        bool recording = false;
#ifdef ENABLE_RECORDING
        recording = _context->pRecordingManager && _context->pRecordingManager->IsRecording();
#endif
        const bool decimate = config.turbo_mode && !_renderEveryFrame;
        UpdateTurboRenderDecimation(decimate, config);  // not in turbo or not decimating: no wall-clock sample
        // A direct run's frames it can end in are drawn (SetDirectRunDrawFrom); a throwaway TTD replay pass is not
        const bool directRunEnd = _state->frame_counter >= _directRunDrawFrom && !_context->ttdReplayActive;
        _renderThisFrame =
            !decimate || recording || directRunEnd || (_state->frame_counter % _turboRenderDecimation == 0);
        ApplyRenderDecision();
    }
    /// endregion </Turbo render decimation>

    // Dispatch frame start event to AnalyzerManager
    if (_context->pDebugManager && _context->pDebugManager->GetAnalyzerManager())
    {
        _context->pDebugManager->GetAnalyzerManager()->dispatchFrameStart();
    }
}

void MainLoop::OnCPUStep()
{
    // Guard against null context during shutdown
    if (!_context)
        return;

    // Validate pointers before use
    if (!_context->pScreen || !_context->pBetaDisk || !_context->pSoundManager)
    {
        MLOGERROR("MainLoop::OnCPUStep - null peripheral pointer detected");
        return;
    }

    // Turbo render decimation: skipped frames bypass contingent rendering.
    // Everything below still runs on every CPU step in every mode.
    if (_stepScreen) [[likely]]
        _context->pScreen->UpdateScreen();  // Trigger screen update after each CPU command cycle
    else if (_tailScreen)
    {
        const Z80* cpu = _context->pCore->GetZ80();
        if (cpu->IsFrameComplete())
            _context->pScreen->UpdateScreen();  // the frame's tail (Screen::CatchesUpOnEvents)
        else
            _context->pScreen->NoteStepEnd(cpu->t);
    }

    _context->pBetaDisk->handleStep();
    if (_stepCardFdcs) [[unlikely]]
        StepCardFdcs();
    _context->pTape->handleStep();  // Process tape audio each step
    _context->pSoundManager->handleStep();
}

void MainLoop::StepCardFdcs()
{
    for (size_t i = 0; i < _context->cardFdcCount; i++)
        _context->cardFdcs[i]->handleStep();
}

void MainLoop::OnFrameEnd()
{
    // Guard against null context during shutdown
    if (!_context)
        return;

    // Additional safety checks - ensure context integrity
    if (!_context->pScreen || !_context->pSoundManager)
        return;

    // =========================================================================
    // SCREENHQ=OFF BATCH RENDERING
    // =========================================================================
    // When ScreenHQ feature is disabled, per-t-state Draw() calls are skipped
    // in Screen::DrawPeriod(). Instead, we render the entire screen here in
    // one batch using RenderScreen_Batch8() - approximately 25x faster.
    //
    // This MUST happen BEFORE we capture the frame for recording or display,
    // as the framebuffer would otherwise be empty (no per-t-state rendering).
    //
    // See: docs/inprogress/2026-01-11-performance-optimizations/phase-4-5-execution-log.md
    // =========================================================================
    // Turbo render decimation: skipped frames render nothing and keep the
    // previously latched framebuffer for display (decimated preview).
    if (_renderThisFrame)
    {
        // A caller that holds the drawing (a TTD replay check runs frames whose picture nobody looks at) holds the
        // batch too; on the loop's own frames the skip is clear here or follows _renderThisFrame
        if (!_context->pScreen->IsScreenHQEnabled() && !_context->pScreen->IsTurboRenderSkip())
        {
            _context->pScreen->RenderFrameBatch();
        }

        // Latch the completed frame into the presentation buffer (tear-free copy
        // for GUI display and capture). Must happen after rendering is finished
        // for both batch and per-t-state (ScreenHQ) modes.
        //
        // TTD silent-replay suppression (parent TDD §8.2 + Appendix C, same
        // contract as the NC_VIDEO_FRAME_REFRESH gate below): a throwaway
        // replay pass (ReplayWithinFrame / TimeTravelController::
        // ComposeDisplay) can cross a real frame boundary while
        // ttdReplayActive is set. Latching there advances the present-slot
        // ring (Screen::_presentLatchCounter) for a frame nobody asked to
        // see, desyncing GetDelayedFrame's slot math from the ring's actual
        // contents — after enough replay-only latches the delayed read lands
        // on a slot that was never written this session (garbled/blank
        // display at an arbitrary moment, not a frame boundary). The replay
        // engine restores the correct visible frame itself after
        // ExitReplayMode, so the real present-slot ring must not move here.
        if (_frameEndHook && !_context->ttdReplayActive)
            _frameEndHook(true);

        if (!_context->ttdReplayActive)
        {
            // A waiting screenshot of the live frame (source=live): this finished frame, before it is latched
            _context->pScreen->ServeLiveRequest();
            _context->pScreen->LatchFramebuffer();
        }
    }
    else if (_frameEndHook && !_context->ttdReplayActive)
    {
        _frameEndHook(false);
    }

    // A frame that was not rendered (turbo render decimation) leaves the last rendered, finished frame in the
    // buffer, which is what the window shows: a waiting live screenshot gets it now instead of waiting for the next
    // rendered frame (at unlimited speed that can be many frames). A throwaway TTD replay pass is not a frame
    if (!_renderThisFrame && !_context->ttdReplayActive)
        _context->pScreen->ServeLiveRequest();

    // Basic sanity check for context corruption
    if (_context->config.frame == 0 || _context->config.frame > 100000)
        return;  // Invalid frame timing suggests corruption

    // Update counters
    _context->emulatorState.t_states += _context->config.frame;

    // Trigger events for peripherals
    if (_context->pTape)
    {
        try
        {
            _context->pTape->handleFrameEnd();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("Tape::handleFrameEnd failed: %s", e.what());
        }
    }

    // Turbo tape loading (design 2026-09-04-turbo-tape-loading §6.1): tick
    // right after the tape's own frame end so watchdog freezes and natural
    // end-of-tape are observed in the same frame they happen
    if (_context->pTapeTurboController)
    {
        try
        {
            _context->pTapeTurboController->handleFrameEnd();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("TapeTurboController::handleFrameEnd failed: %s", e.what());
        }
    }
    if (_context->pBetaDisk)
    {
        try
        {
            _context->pBetaDisk->handleFrameEnd();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("BetaDisk::handleFrameEnd failed: %s", e.what());
        }
    }
    for (size_t i = 0; i < _context->cardFdcCount; i++)
    {
        try
        {
            _context->cardFdcs[i]->handleFrameEnd();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("Card FDC::handleFrameEnd failed: %s", e.what());
        }
    }

    // Sound frame end runs for every frame: device cores always reach the
    // frame end; SoundManager itself skips the host-audio work (rendering,
    // mixing, delivery) in turbo mode without audio
    if (_context->pSoundManager)
    {
        try
        {
            _context->pSoundManager->handleFrameEnd();  // Sound manager will call audio callback by itself
        }
        catch (const std::exception& e)
        {
            // Log error but don't crash - audio failure shouldn't stop emulation
            MLOGERROR("SoundManager::handleFrameEnd failed: %s", e.what());
        }
    }

    // The frame's times (frame presenter design, section 3): when its sound is heard, when it ends on the emulated
    // clock. The frames latched this frame get their target times from them
    {
        uint64_t audioEnd = 0;
        uint32_t audioFrames = 0;
        const bool haveAudio = _context->pSoundManager && _context->pSoundManager->takeFrameAudioEnd(&audioEnd, &audioFrames);
        if (!_context->ttdReplayActive)
        {
            const auto now = std::chrono::steady_clock::now();
            const std::chrono::microseconds frameDuration(_context->config.frame_duration_us);
            FrameStampInput stamp;
            stamp.nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            stamp.periodNs = std::chrono::duration_cast<std::chrono::nanoseconds>(frameDuration).count();
            stamp.haveAudio = haveAudio;
            stamp.audioEndStreamFrame = audioEnd;
            stamp.audioFramesPerFrame = audioFrames;
            // The deadline is the emulated clock only while it paces the frames: not in turbo, not in a run that
            // never waited on it (stepping, a test's frame loop)
            const auto frameEnd = _nextFrameTime + frameDuration;
            if (!_context->config.turbo_mode && _nextFrameTime.time_since_epoch().count() != 0 &&
                frameEnd > now - std::chrono::seconds(1) && frameEnd < now + std::chrono::seconds(1))
            {
                stamp.haveEmulated = true;
                stamp.emulatedEndNs =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(frameEnd.time_since_epoch()).count();
            }
            _context->pScreen->StampPresentTiming(stamp);
        }
    }

    // HUD notifications: emit once per frame (zero overhead when HUD disabled)
    _context->pMemory->handleFrameEnd();
    _screen->handleFrameEnd();

#ifdef ENABLE_RECORDING
    // Capture video frame for recording (if recording is active)
    // This is called AFTER UpdateScreen() has rendered the current frame
    // In turbo mode, this captures every emulated frame for correct timing
    if (_context->pRecordingManager && _context->pRecordingManager->IsRecording() && _context->pScreen)
    {
        try
        {
            _context->pRecordingManager->CaptureFrame(_context->pScreen->GetFramebufferDescriptor());
        }
        catch (const std::exception& e)
        {
            // Log error but don't crash - recording failure shouldn't stop emulation
            MLOGERROR("RecordingManager::CaptureFrame failed: %s", e.what());
        }
    }
#endif

    // Sync shared memory if enabled (for external viewers like screen-viewer, debuggers, memory dumpers, etc.)
    // This ensures the memory-mapped region is visible to other processes
    // Only sync when shared memory feature is actually enabled to avoid overhead
    if (_context->pMemory && _context->pMemory->IsSharedMemoryEnabled())
    {
        try
        {
            _context->pMemory->SyncToDisk();
        }
        catch (const std::exception& e)
        {
            MLOGERROR("Memory::SyncToDisk failed: %s", e.what());
        }
    }

    // Notify that video frame is composed and ready for rendering
    // Send per-instance frame refresh event with emulator ID for filtering
    //
    // TTD silent-replay suppression (parent TDD §8.2 + Appendix C):
    // during replay the UI must not redraw per-frame — replay may run
    // dozens of frames per seek and a redraw storm would dominate seek
    // latency. The replay engine restores the final frame visually via
    // Screen::InitFrame after ExitReplayMode.
    if (_renderThisFrame && !_context->ttdReplayActive)
    {
        try
        {
            MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
            std::string emulatorId = _context->pEmulator ? _context->pEmulator->GetId() : "";
            messageCenter.Post(NC_VIDEO_FRAME_REFRESH,
                               new EmulatorFramePayload(emulatorId, static_cast<uint32_t>(_context->emulatorState.frame_counter)));
        }
        catch (const std::exception& e)
        {
            // Log error but don't crash - message center failure shouldn't stop emulation
            MLOGERROR("MessageCenter post failed: %s", e.what());
        }
    }

    // Script hooks (frame callbacks, the hooks' time and the unpaced state): not in a throwaway TTD replay pass
    if (_context->pDebugManager && !_context->ttdReplayActive)
    {
        ScriptCallbackManager* callbacks = _context->pDebugManager->GetScriptCallbacks();
        if (callbacks != nullptr && callbacks->WantsFrameEnd())
        {
            const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch());
            callbacks->OnFrameEnd(static_cast<uint64_t>(now.count()), _context->config.frame_duration_us);
        }
    }

    // Dispatch frame end event to AnalyzerManager
    if (_context->pDebugManager && _context->pDebugManager->GetAnalyzerManager())
    {
        _context->pDebugManager->GetAnalyzerManager()->dispatchFrameEnd();
    }

    _lastFrameRendered = _renderThisFrame;
}


//
// Proceed with single frame CPU operations
//
void MainLoop::ExecuteCPUFrameCycle()
{
    _cpu->CPUFrameCycle();
}

/// region <Turbo render decimation>

uint64_t MainLoop::ComputeTurboRenderDecimation(double measuredFps, double targetFps, double maxRenderFps)
{
    if (!(measuredFps > 0.0) || !(targetFps > 0.0))
        return TURBO_RENDER_DECIMATION;

    double n;
    if (maxRenderFps > targetFps)
        n = std::ceil(measuredFps / maxRenderFps);  // rendered <= display rate, > display rate / 2
    else
        n = std::floor(measuredFps / targetFps);    // rendered in [target, 2 x target)

    if (n < 1.0)
        return 1;
    if (n >= static_cast<double>(TURBO_RENDER_DECIMATION_MAX))
        return TURBO_RENDER_DECIMATION_MAX;
    return static_cast<uint64_t>(n);
}

void MainLoop::ApplyRenderDecision()
{
    // The screen-side skip follows this frame's decision on every frame start, not only around RunFrame's CPU
    // cycle: a pause parks the loop inside that cycle, so a skipped turbo frame left the flag set, and the direct
    // runs that follow (run_frames, steps) drew nothing at all - every later frame was latched with the old
    // pixels until the machine ran free again
    _screen->SetTurboRenderSkip(!_renderThisFrame);

    // A rendered frame after skipped ones starts with a stale _prevTstate
    // (InitFrame does not reset it). DrawPeriod would self-heal through
    // the wrap-adjust + bounds check but lose the frame's first t-states;
    // resetting the tracker makes the rendered frame complete from t=0.
    if (_renderThisFrame && !_lastFrameRendered)
        _screen->ResetPrevTstate();

    // A screen that catches up on its own events is not drawn after every step, only on the frame's last
    const bool onEvents = _screen->CatchesUpOnEvents();
    _stepScreen = _renderThisFrame && !onEvents;
    _tailScreen = _renderThisFrame && onEvents;
}

void MainLoop::SetDirectRunDrawFrom(uint64_t frame)
{
    _directRunDrawFrom = frame;
    if (frame == kNoDirectRun || _renderThisFrame || !_state || !_screen || _context->ttdReplayActive ||
        _state->frame_counter < frame)
        return;

    // The frame under way was skipped (a pause parked a running turbo machine inside it) and the run can end in it
    // (run_frames 1, a step): it is drawn from here on. Its part before the stop is drawn at once with what the
    // machine shows now (the beam tracker restarts at the frame's top); a frame of the decimation is drawn whole
    _renderThisFrame = true;
    _lastFrameRendered = false;  // ApplyRenderDecision: the beam tracker restarts
    ApplyRenderDecision();
}

void MainLoop::UpdateTurboRenderDecimation(bool turboMode, const CONFIG& config)
{
    if (!turboMode || !_turboRenderAdaptive)
    {
        // Leaving turbo (or adaptive off): back to the fixed default, drop the sample window
        _turboRateSampling = false;
        _turboMeasuredFps = 0.0;
        _turboRenderDecimation = TURBO_RENDER_DECIMATION;
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const uint32_t frame = static_cast<uint32_t>(_state->frame_counter);

    // (Re)start the sample window: first turbo frame, or the counter went backwards (reset)
    if (!_turboRateSampling || frame < _turboRateSampleFrame)
    {
        _turboRateSampling = true;
        _turboRateSampleTime = now;
        _turboRateSampleFrame = frame;
        return;
    }

    const double seconds = std::chrono::duration<double>(now - _turboRateSampleTime).count();
    if (seconds < TURBO_RATE_SAMPLE_SECONDS)
        return;

    const uint32_t frames = frame - _turboRateSampleFrame;
    _turboMeasuredFps = frames / seconds;

    const double targetFps = config.frame_duration_us > 0 ? 1000000.0 / config.frame_duration_us : 0.0;
    _turboRenderDecimation = ComputeTurboRenderDecimation(_turboMeasuredFps, targetFps, _turboRenderMaxFps);

    _turboRateSampleTime = now;
    _turboRateSampleFrame = frame;
}

/// endregion </Turbo render decimation>
