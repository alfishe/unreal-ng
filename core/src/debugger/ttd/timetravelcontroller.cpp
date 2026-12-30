/// @file timetravelcontroller.cpp
/// @brief TimeTravelController — the engine's playback controller (Phase 5, item 2).
/// Started as a copy of v1's manager (deleted in Phase 6); recording and restore
/// go to its own TimeTravelEngine (C1-C4,
/// docs/inprogress/2026-09-25-ttd-v2-migration/phase-5-switchover-tdd.md).
///
/// Per parent TDD §6.3, §7.1. The hot path is OnFrameBoundary: the frame's
/// dirty pieces, device states and CPU/chipset (field-copied via the helpers in
/// ttdcheckpoint.cpp) go to the engine's capture (FeedShadow).

#include "emulator/readoutschanged.h"

#include "emulator/jobs/jobregistry.h"
#include "sysdefs.h"
#include "timetravelcontroller.h"
#include "debugger/ttd/engine/ttdbytes.h"
#include "debugger/ttd/ttdsessionfacts.h"

#include <filesystem>
#include <optional>
#include "ttddisplayparticipant.h"

#include "timetravelengine.h"


#include <algorithm>
#include <array>
#include <deque>
#include <cassert>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ttdcheckpoint.h"
#include "ttdinputapply.h"
#include "ttddirtytracker.h"
#include "ttddumpformat.h"     // .ttd binary format constants
#include "ttdcodecpagestore.h"
#include "ttdcompression.h"    // codec::Compress / Decompress / Crc32C

#include "machinestatehash.h"  // CaptureSnapshot / HashSnapshot (self-test)
#include "ide/ttdatachannel.h"  // IDE board (implementation-plan.md D4)
#include <random>
#include <ctime>
#include "emulator/config.h"
#include "ttdmachineperipherals.h"  // RegisterMachinePeripherals (shared with MachineStateTransfer)
#include "emulator/io/rtc/ds12887.h"
#include "debugger/ttd/ttdconfigcapture.h"
#include "emulator/media/mediamanager.h"
#include "emulator/io/ide/idecontroller.h"
#include "emulator/io/controllers/controllermanager.h"

// Pull in the actual struct definitions for the capture call sites.
#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "common/filehelper.h"
#include "common/modulelogger.h"
#include "emulator/cpu/z80.h"            // Z80, Z80State
#include "emulator/emulator.h"           // Emulator::RunTStates (seek engine)
#include "emulator/mainloop.h"           // MainLoop::IsRunThread (live input gateway)
#include "emulator/emulatorcontext.h"    // EmulatorContext
#include "emulator/notifications.h"   // EmulatorFramePayload
#include "emulator/io/fdc/wd1793.h"      // WD1793 (peripheral, P1.5)
#include "emulator/io/tape/tape.h"        // Tape (peripheral, P1.5)
#include "emulator/io/mouse/mouse.h"      // Mouse (Kempston Mouse peripheral + input journal replay)
#include "emulator/memory/memory.h"      // Memory
#include "emulator/ports/portdecoder.h"  // PortDecoder::EmulatedMicroseconds
#include "emulator/platform.h"           // EmulatorState, CONFIG, PAGE_SIZE, MAX_RAM_PAGES
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "emulator/sound/chips/iturbosounddevice.h"  // ITurboSoundDevice (TurboSound-slot peripheral, design §3.3 / §8.2)
#include "emulator/video/screen.h"       // Screen, SpectrumScreenEnum (SetActiveScreen / SetBorderColor on restore)
#include "emulator/sound/covox.h"                        // Covox (peripheral, P1.5)
#ifdef UNREALNG_HAVE_OPL4
#include "emulator/sound/chips/soundchip_moonsound.h"   // SoundChip_Moonsound (peripheral, Tier A)
#endif
#include "emulator/sound/soundmanager.h"                 // SoundManager
#include "stdafx.h"
#include "debugger/ttd/ttdsessionport.h"
#include "debugger/debugmanager.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "emulator/io/controllers/hapticprobes.h"
#include "debugger/targets/gscardtarget.h"

// Static assertion: the .ttd format assumes a little-endian host. The CPU and
// chipset states are written in host order. If we ever port to a big-endian platform we must either add
// byte-swapping or bump the schema version and document the new convention.
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
              ".ttd format assumes little-endian host; add endian conversion if porting");
#elif defined(_MSC_VER)
// MSVC on Windows is always little-endian (x86/x64/ARM)
#else
#error "Unknown compiler - cannot verify endianness"
#endif

namespace
{
/// A restore puts the machine together piece by piece: a device's load writes its ports (a border colour, a video
/// mode) while the CPU clock already stands at the checkpoint and the draw cursor still where the caller left it, so
/// the screen would draw a period backwards or past the frame. Nothing is drawn until the restore resyncs the cursor
class ScreenDrawHold
{
public:
    explicit ScreenDrawHold(Screen* screen) : _screen(screen), _was(screen && screen->IsTurboRenderSkip())
    {
        if (_screen)
            _screen->SetTurboRenderSkip(true);
    }
    ~ScreenDrawHold()
    {
        if (_screen)
            _screen->SetTurboRenderSkip(_was);
    }
    ScreenDrawHold(const ScreenDrawHold&) = delete;
    ScreenDrawHold& operator=(const ScreenDrawHold&) = delete;

private:
    Screen* _screen;
    bool _was;
};
} // anonymous namespace

namespace ttd {


// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

TimeTravelController::TimeTravelController(EmulatorContext* context)
    : _context(context)
{
    // Every bookmark change reaches the ttd.bookmarks topic (a coalesced tick of the hub)
    _bookmarks.SetOnChange([this]() { NotifyReadoutsChanged(_context, "ttd.bookmarks"); });
    if (_context)
    {
        _memory = _context->pMemory;
        _logger = _context->pModuleLogger;
        if (_memory)
        {
            _dirtyTracker = _memory->GetTTDDirtyTracker();
        }
    }
    // Phase 5, C1: the engine is this controller's store - every capture goes to it and
    // every restore comes from it. Bound to the live machine as a recording starts
    _engine = std::make_unique<TimeTravelEngine>();
    _shadowEngine = _engine.get();
    _replayEngine = _engine.get();
    _engine->SetSegmentLoader(
        [this](uint32_t line, size_t segment, size_t upTo) { return LoadSegmentFromFile(line, segment, upTo); });
    ApplyHistoryPolicy();
}

TimeTravelController::~TimeTravelController()
{
    // A clean close of the instance: its unsaved recording goes with it
    DiscardShadowFiles();
    if (_context && _context->ttdCoverage == &_line->coverageIndex)
        _context->ttdCoverage = nullptr;
    if (_context && _context->ttdWriteSink == this)
        _context->ttdWriteSink = nullptr;
    if (_context && _context->ttdPortReads == &_engine->BusReadsMutable())
        _context->ttdPortReads = nullptr;
    if (_context && _context->ttdPortWrites == &_engine->BusWritesMutable())
        _context->ttdPortWrites = nullptr;
    // SyncMediaReadJournal bound these: the media manager and the CPU outlive this controller (Emulator::Release)
    if (_context && _context->pMediaManager && _context->pMediaManager->GetReadJournal() == &_mediaReads)
        _context->pMediaManager->SetReadJournal(nullptr);
    if (_context && _context->ttdVectors &&
        (_context->ttdVectors == &_engine->BusVectors() ||
         (_mediaReads.engine && _context->ttdVectors == &_mediaReads.engine->BusVectors())))
        _context->ttdVectors = nullptr;
}

// ---------------------------------------------------------------------------
// Session lifecycle
// ---------------------------------------------------------------------------

void TimeTravelController::SetUnavailableReason(const std::string& reason)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (!reason.empty() && _state != TTDSessionState::Idle)
        InvalidateSession(reason.c_str());
    _unavailableReason = reason;
}

bool TimeTravelController::StartRecording()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (_state == TTDSessionState::Recording)
        return true;  // Idempotent

    // The CPU held while the session changes (Emulator::CpuHold): invisible, the pause is left as it was. From the
    // first write: an idle session takes no hold in SessionOperation, and the machine's thread reads these fields
    // on every write and OUT. Paused is not idle - a direct run (run_frames on a paused machine) records too: the
    // hold waits for it; on the machine's own thread it is free (nested)
    Emulator* emu = _context ? _context->pEmulator : nullptr;
    std::optional<Emulator::CpuHold> cpuHold;
    if (emu)
        cpuHold.emplace(*emu, "ttd");
    _lastStartError.clear();

    if (!_unavailableReason.empty())
    {
        MLOGWARNING("TimeTravelController::StartRecording — refused: %s", _unavailableReason.c_str());
        _lastStartError = _unavailableReason;
        return false;
    }

    // The machine stands inside another CPU's run (a General Sound breakpoint at the frame end or in a host port
    // access): the main CPU is not at a moment a checkpoint can hold (at the frame end its counter has moved, the
    // frame's boundary work is not done; a baseline there is refused again by the first boundary). The recording
    // begins at the next frame boundary, on the machine's thread
    if (emu && emu->IsParkedInsideCardRun() && !OnMachineThread())
    {
        _startPending.store(true, std::memory_order_release);
        _lastStopReason.clear();
        PublishSessionInfo();
        MLOGINFO("TimeTravelController::StartRecording — the machine is inside a card's run: "
                 "the recording starts at the next frame boundary");
        return true;
    }
    _startPending.store(false, std::memory_order_release);

    // Leaving the replay/browse scope for live recording: free the decode cache.
    ClearFrameCache();
    _lastStopReason.clear();
    _recordingPaused = false;
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)
    _stoppedEndValid = false;
    // The machine's ROM set: the engine's configuration and restore checks compare with it
    _replayRomSignature = ComputeRomSignature();

    // A background session (the black box, a debugger's history) holds no lock and refuses nothing
    _backgroundSession = BackgroundWanted();
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)

    // The black box keeps its window (D29): the last N minutes of frames
    if (_blackBox)
    {
        const uint64_t frames = BlackBoxFrames();
        _historyLimitFrames.store(frames, std::memory_order_release);
        _historyLimitBytes.store(0, std::memory_order_release);
        ApplyHistoryPolicy();
    }

    // Fresh session — clear any stale auto-pause signal from a previous
    // Detached window.
    _autoPauseRequested.store(false, std::memory_order_release);
    // ...and a stale invalidation request from the previous session
    _pendingInvalidation.store(nullptr, std::memory_order_release);

    if (!_context || !_memory || !_dirtyTracker)
    {
        MLOGWARNING("TimeTravelController::StartRecording — missing dependencies (context=%p memory=%p tracker=%p)",
                    (void*)_context, (void*)_memory, (void*)_dirtyTracker);
        _lastStartError = "the machine is not ready (no context, memory or dirty tracker)";
        return false;
    }

    // Pause the emulator while we toggle features + capture the baseline.
    // The kDebugMode flip swaps Z80::MemIf (read on every memory access by
    // the CPU thread), so we must not race with emulation. Pause blocks
    // until the Z80 thread has parked.
    // On the machine's own thread (a black box around turbo tape's warp) it is not running a frame now; the CPU is
    // held from the top

    // One time base for the session: the host's wall time now, at the
    // machine's emulated time now. Every real-time clock anchors at it (their
    // TTDRecordingStarted below); a resume keeps the anchors the chips restored
    _context->ttdSessionWallMicros = Ds12887::HostCivilMicrosNow();
    _context->ttdSessionEmulatedMicros =
        _context->pPortDecoder ? _context->pPortDecoder->EmulatedMicroseconds() : 0;

    // --- Feature-flag stewardship (TDD §6.2/§6.3) ---------------------------
    // Capture requires:
    //   - Features::kDebugMode ON  -> Core routes writes through
    //     MemoryWriteDebug, which is the only path that calls
    //     TTDDirtyTracker::MarkDirty.
    //   - Features::kTimeTravel ON -> Memory's cached _feature_ttd_enabled
    //     flag is true, so the dirty-tracker call is not skipped.
    // If either is OFF, flip it ON and remember that we did so StopRecording
    // can restore the prior state. setFeature cascades through
    // FeatureManager::onFeatureChanged -> SelectMemoryInterface +
    // Memory::UpdateFeatureCache, so the gating cache is coherent before
    // we capture the baseline.
    FeatureManager* fm = _context->pFeatureManager;
    _toggledDebugModeOn = false;
    _toggledTimeTravelOn = false;
    EngageCaptureFeatures();

    // A refusal past this point leaves nothing behind: the flags this call
    // switched on go back off and the emulator resumes if it was running
    auto refuse = [&]() {
        if (fm)
        {
            if (_toggledDebugModeOn && !fm->debugCaptureOn())
                fm->setFeature(Features::kDebugMode, false);
            if (_toggledTimeTravelOn)
                fm->setFeature(Features::kTimeTravel, false);
        }
        _toggledDebugModeOn = false;
        _toggledTimeTravelOn = false;
        cpuHold.reset();
        return false;
    };

    // Model-specific serializers belong to the session: rebuild them here so a
    // model switch between sessions cannot leave a stale machine registered.
    //
    // Refusing here is deliberate. A model whose declared state has no
    // serializer would record happily and restore wrong - the failure would
    // surface later as a divergence with no trail back to this point.
    {
        std::string registrationError;
        if (!RegisterModelPeripherals(&registrationError))
        {
            MLOGERROR("TimeTravelController::StartRecording - refusing to record: %s",
                      registrationError.c_str());
            _lastStartError = registrationError;
            return refuse();
        }
    }

    // Clear any prior history (StartRecording always begins a fresh session).
    ResetShadow();
    if (!_line->timeline.empty())
    {
        _line->timeline.clear();
        NoteTimelineEnd();
        _blobBytes = 0;
        _dirtyTracker->ResetSession();
        _dirtyScratch.clear();
        _line->inputJournal.Clear();  // Phase 2 Item 3 — drop any prior input events
        DisarmInputPlayback();
        _line->externalEvents.Clear();  // Phase 2 Item 6 — drop any prior markers
        _line->toolEditPayloads.clear();
        _bookmarks.Clear();  // TD-4 — prior bookmarks point into wiped history
        if (_line->writeJournal)
            _line->writeJournal->Clear();  // Phase 4 — drop any prior write records
    }
    // A fresh session: coverage of an earlier one (live or loaded) describes a
    // different timeline, and a stale "never touched" would prune a hit
    _line->coverageIndex.Clear();
    _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;   // the folder's next coverage part whole

    // Lazy-allocate write journal on first recording if enabled.
    // Use async allocation to avoid blocking the emulator thread.
    if (_enableWriteJournal && !_line->writeJournal)
    {
        _line->writeJournal = std::make_unique<TTDWriteJournal>(_writeJournalBytes, true);
    }

    // Wait for journal allocation to complete before proceeding.
    // This synchronizes with the async allocation started above (or earlier).
    if (_line->writeJournal)
    {
        _line->writeJournal->WaitReady();
        if (!_line->writeJournal->IsEmpty())
            _line->writeJournal->Clear();  // it must hold this session's writes only
    }
    _line->journalSegments.clear();   // a fresh session: SetState(Recording) opens the first segment
    _journalLostUpTo = 0;

    _modelRamPages = ResolveModelRamPages();
    _pagesBeyondBound = 0;
    if (_modelRamPages == 0 || _modelRamPages > MAX_RAM_PAGES)
    {
        MLOGWARNING("TimeTravelController::StartRecording — implausible modelRamPages=%u, refusing to start",
                    static_cast<unsigned>(_modelRamPages));
        _modelRamPages = 0;
        _lastStartError = "the machine reports no RAM pages to record";
        return refuse();
    }

    ++_recordingNumber;   // past the last refusal: this is a new recording session

    // Engaged before the baseline (past the last refusal above), so the very
    // first checkpoint already holds the 1x machine; SetState below is then a no-op
    EngageRecordingLock();

    // Every IN and OUT from the baseline on, on every machine: the engine's
    // bus journals, recorded straight into once its session opens at the
    // baseline capture (FeedShadow; port-journals-on-engine.md)
    _portJournalRecorded = true;
    _portJournalValid = true;
    _portJournalOffReason.clear();

    // Capture the baseline checkpoint so the timeline always has at least
    // one entry. This is the only place we pay the full model-RAM copy cost
    // up front (see the header doc).
    TTDCheckpoint baseline;
    if (!CaptureNow(baseline))
    {
        // The engine holds the history: without its baseline there is none.
        // The stop releases what this call engaged
        MLOGWARNING("TimeTravelController::StartRecording — refused: the engine did not take the baseline");
        SetState(TTDSessionState::Recording);
        StopRecording();
        _lastStopReason = "capture-failed";
        cpuHold.reset();
        _lastStartError = "the engine did not take the baseline checkpoint";
        return false;
    }
    _blobBytes += BlobBytes(baseline);
    _line->timeline.push_back(std::move(baseline));
    NoteTimelineEnd();
    if (_shadowDiskStop)
    {
        // S-7: no recording starts on a full disk (the stop releases what this call engaged)
        _shadowDiskStop = false;
        SetState(TTDSessionState::Recording);
        StopRecording();
        _lastStopReason = "disk-full";
        cpuHold.reset();
        _lastStartError = "the disk is full: free some space for the recording's files";
        return false;
    }

    SetState(TTDSessionState::Recording);
    DisarmInputPlayback();  // live input again (journaled while recording)
    _context->ttdCoverageActive = _enableCoverageIndex;
    SyncPortJournalHook();

    // This is live capture now, not the file it may have replaced.
    _loadedFromFile   = false;
    _inputHistoryComplete = true;
    _sourcePath.clear();
    _metaFile.reset();
    _metaFolder.reset();
    _capturedAtUnixMs = 0;
    _loadedRomSignature = 0;
    _loadedNotRecorded.clear();
    _loadedRecordedBy.clear();
    _liveRomSignature = ComputeRomSignature();  // the ROM this session relies on

    MLOGINFO("TimeTravelController::StartRecording — baseline captured: modelRamPages=%u, timeline=1, debugMemIf=%s",
             static_cast<unsigned>(_modelRamPages), (_toggledDebugModeOn ? "switched-on" : "already-on"));

    // Sector reads from media go into the shadow engine (Phase 3)
    SyncMediaReadJournal();
    // Published while the machine is still parked: once it resumes it
    // records, and only its own thread may read the session then
    PublishSessionInfo();

    // Resume the emulator if we paused it. The recording OnFrameBoundary
    // hook will now see dirty bits being set correctly.
    cpuHold.reset();

    return true;
}

void TimeTravelController::StopRecording()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // A start still waiting for its frame boundary is cancelled
    if (_startPending.exchange(false, std::memory_order_acq_rel))
        PublishSessionInfo();
    if (_state != TTDSessionState::Recording)
    {
        // Compress whatever coverage is still accumulating, so size reporting
        // and any later serialization see the whole session rather than
        // all-but-the-last block. Not recording: the machine adds nothing
        _line->coverageIndex.FlushOpenBlocks();
        if (_recordingPaused)
        {
            // A paused recording ends here: what it recorded stays as history, its files whole on return
            WaitFinishingFiles();
            _recordingPaused = false;
            ttd::NoteSessionChange(_context);   // the mode may follow (M4)
            UpdateInputWorkFlag();
        }
        return;  // Idempotent
    }

    // Park the machine BEFORE touching the session: while it records, its
    // thread appends to the coverage index, the journals and the timeline, so
    // the flush, the state change and the journal stop below must not run
    // beside a frame (same pause discipline as StartRecording, TDD section
    // 7.2). From the machine's own thread the wait returns at once.
    Emulator* emu = _context ? _context->pEmulator : nullptr;
    // The CPU held while the session changes (Emulator::CpuHold): invisible, the pause is left as it was. Paused is
    // not idle - a direct run (run_frames on a paused machine) records too: the hold waits for it; on the machine's
    // own thread it is free (nested)
    std::optional<Emulator::CpuHold> cpuHold;
    if (emu)
        cpuHold.emplace(*emu, "ttd");

    // Compress whatever coverage is still accumulating (see above)
    _line->coverageIndex.FlushOpenBlocks();

    if (_context)
    {
        const TTDTimePoint stoppedAt = CurrentPosition();
        _recordingStoppedAtT = GlobalT(stoppedAt);
        _stoppedEnd = stoppedAt;
        _stoppedEndValid = !_line->timeline.empty() && _line->timeline.back().time < stoppedAt &&
                           stoppedAt.frame == _line->timeline.back().time.frame;
    }
    SetState(TTDSessionState::Idle);
    // The machine runs on unrecorded from here: I/O passes through
    StopBusRecording();
    SyncPortJournalHook();
    // The engine gets the last frame's events too (a replay from the last
    // checkpoint reads them); it otherwise gets them at the next boundary
    FlushToEngine();
    SyncMediaReadJournal();   // no more recording into the engine
    FinishShadowFiles();
    MLOGINFO("TimeTravelController::StopRecording — timeline retained with %zu checkpoints",
             _line->timeline.size());

    // Restore feature flags we toggled in StartRecording. Only flip back the
    // ones we actually turned ON — pre-existing user/debugger debug mode is
    // left intact. (The MemIf swap must not race with CPU execution either.)
    FeatureManager* fm = _context ? _context->pFeatureManager : nullptr;
    if (fm)
    {
        // A debug feature switched on during the recording (memory tracking of an analysis session) still needs
        // debug mode: it stays on, or that feature would lose its buffers
        if (_toggledDebugModeOn && !fm->debugCaptureOn())
        {
            fm->setFeature(Features::kDebugMode, false);
            MLOGINFO("TimeTravelController::StopRecording — restored feature '%s' to OFF (was auto-enabled by StartRecording)",
                     Features::kDebugMode);
        }
        _toggledDebugModeOn = false;
        // Note: kTimeTravel is left enabled. It only gates Memory's cached
        // _feature_ttd_enabled flag, which is harmless when not recording,
        // and leaving it on lets the next StartRecording skip the toggle.
        _toggledTimeTravelOn = false;
    }

    PublishSessionInfo();

    cpuHold.reset();
}

bool TimeTravelController::HoldBackgroundRecording()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _debuggerHold = true;
    if (_state == TTDSessionState::Recording || _recordingPaused)
        return true;   // the recording that runs, explicit or background, serves the debugger
    if (_state == TTDSessionState::Detached)
    {
        MLOGWARNING("TimeTravelController::HoldBackgroundRecording — refused: a stopped session is being browsed "
                    "(return to the present or ResumeRecordingFrom first)");
        return false;
    }
    // Go on after the retained history when it is continuable (ResumeRecordingLive refuses on an unrecorded gap),
    // else a fresh session: a gapped or empty timeline is unreachable from the present anyway
    _backgroundSession = true;
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)
    bool ok = !_line->timeline.empty() && ResumeRecordingLive();
    if (!ok)
        ok = StartRecording();
    MLOGINFO("TimeTravelController::HoldBackgroundRecording — background history %s (timeline: %zu checkpoints)",
             ok ? "active" : "unavailable", _line->timeline.size());
    return ok;
}

void TimeTravelController::ReleaseBackgroundRecording()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (!_debuggerHold)
        return;   // Idempotent
    _debuggerHold = false;
    // A background recording the black box does not keep stops; the timeline stays
    if (_backgroundSession && !_blackBox && (_state == TTDSessionState::Recording || _recordingPaused))
        StopRecording();
}

void TimeTravelController::InvalidateSession(const char* reason)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _startPending.store(false, std::memory_order_release);
    ClearFrameCache();

    if (_line->timeline.empty() && _state == TTDSessionState::Idle)
    {
        // Nothing to invalidate. The stopped end is read only with a history (PublishCursor), so clearing it here
        // races nothing
        _stoppedEndValid = false;
        return;
    }

    // A stopped session is idle but not empty: SessionOperation took no hold, and the machine's thread reads the
    // switches cleared below (coverage, port journal hooks) on every M1 and IN/OUT. Free when already held or nested
    std::optional<Emulator::CpuHold> cpuHold;
    if (_context && _context->pEmulator)
        cpuHold.emplace(*_context->pEmulator, "ttd invalidate");
    // The machine's thread reads it at each frame end while a stopped history stands (PublishCursor): held now
    _stoppedEndValid = false;

    MLOGINFO("TimeTravelController::InvalidateSession — reason='%s', dropping %zu checkpoints",
             reason ? reason : "(null)", _line->timeline.size());
    DiscardShadowFiles();
    ResetShadow();
    _lastDropReason = reason ? reason : "";
    _recordingPaused = false;
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)

    _line->timeline = {};   // its capacity too: without a session the session's memory is zero
    NoteTimelineEnd();
    _blobBytes = 0;
    _dirtyScratch.clear();
    ReleaseModelPeripherals();  // serializers are session-scoped, like the timeline
    _line->inputJournal.Clear();  // Phase 2 Item 3 — input history invalidates with the timeline
    DisarmInputPlayback();
    _line->externalEvents.Clear();  // Phase 2 Item 6 — markers invalidate with the timeline
    _line->toolEditPayloads.clear();
    _bookmarks.Clear();  // TD-4 — bookmarks invalidate with the timeline
    if (_line->writeJournal)
        _line->writeJournal->Clear();  // Phase 4 — write journal invalidates with the timeline
    _line->journalSegments.clear();
    _journalLostUpTo = 0;
    _modelRamPages = 0;
    _dirtyPageOverflowReported = false;
    _loadedFromFile = false;
    _inputHistoryComplete = true;
    _sourcePath.clear();
    _metaFile.reset();
    _metaFolder.reset();
    _capturedAtUnixMs = 0;
    _sessionModelId = 0;
    _loadedRomSignature = 0;
    _loadedNotRecorded.clear();
    _loadedRecordedBy.clear();
    _line->coverageIndex.Clear();
    _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;   // the folder's next coverage part whole
    if (_context)
        _context->ttdCoverageActive = false;
    _portJournalValid = false;
    _portJournalRecorded = false;
    _portJournalOffReason.clear();
    SyncPortJournalHook();
    SetState(TTDSessionState::Idle);

    // Reset Phase 5 codec state.
    _evictedCheckpoints = 0;


    // Reset the dirty tracker too — the session-scoped _everDirty set is part
    // of the captured history's validity contract.
    if (_dirtyTracker)
        _dirtyTracker->ResetSession();
}

void TimeTravelController::EngageCaptureFeatures()
{
    FeatureManager* fm = _context ? _context->pFeatureManager : nullptr;
    if (!fm)
    {
        MLOGWARNING("TimeTravelController — FeatureManager is null; cannot verify debug/ttd flags. Capture will be a "
                    "no-op if debug memory interface is inactive.");
        return;
    }

    // Both read up front: enabling 'timetravel' switches the master
    // 'debugmode' on by itself, which is still ours to switch back off
    const bool debugModeWasOn = fm->isEnabled(Features::kDebugMode);
    if (!fm->isEnabled(Features::kTimeTravel))
    {
        fm->setFeature(Features::kTimeTravel, true);
        _toggledTimeTravelOn = true;
        MLOGINFO("TimeTravelController — auto-enabled feature '%s' (required for TTD capture)", Features::kTimeTravel);
    }
    if (!debugModeWasOn)
    {
        if (!fm->isEnabled(Features::kDebugMode))
            fm->setFeature(Features::kDebugMode, true);
        _toggledDebugModeOn = true;
        MLOGINFO("TimeTravelController — auto-enabled feature '%s' (required to route writes through MemoryWriteDebug -> "
                 "MarkDirty)",
                 Features::kDebugMode);
    }
}

void TimeTravelController::StopHistoryPlayback()
{
    if (!_replayEngine)
        return;
    if (_replayEngine->MediaReads().GetMode() == TTDMediaJournal::Mode::Play)
        _replayEngine->MediaReads().Stop();
    if (_replayEngine->BusVectors().GetMode() == TTDPortJournal::Mode::Play)
        _replayEngine->BusVectors().Stop();
    if (_context && (_context->ttdPortReads == _replayEngine->BusReadsForPlayback() ||
                     _context->ttdPortWrites == _replayEngine->BusWritesForPlayback()))
        SyncPortJournalHook();   // the CPU's IN / OUT hooks back to recording (or to none)
}

void TimeTravelController::SetState(TTDSessionState next)
{
    const bool leavesHistory = _state == TTDSessionState::Detached && next != TTDSessionState::Detached;
    if (next == TTDSessionState::Recording)
        NoteTimelineEnd();   // read by other threads from now on (SessionEndPosition)
    _state = next;
    if (leavesHistory)
        LeaveCardStand();   // a card position is a place in the history: the card back as the boundary had it
    if (leavesHistory && !_inReplayMode)
    {
        // Off the recorded history: sectors, interrupt vectors and IN results are live again
        StopHistoryPlayback();
        SyncMediaReadJournal();
    }
    SyncCoverageSink();
    if (next == TTDSessionState::Recording)
        EngageRecordingLock();
    else if (next == TTDSessionState::Idle)
        ReleaseRecordingLock();
    SyncJournalSegment();   // a recording starts or ends a journal segment (D40)
    ttd::NoteSessionChange(_context);   // the coordinator publishes the mode and tells its listeners (M4)
    if (_context && _context->pControllerManager)
        _context->pControllerManager->UpdateHapticHold();   // into history or back to live: the haptics follow at once
    NotifyReadoutsChanged(_context, "ttd");   // recording / idle / in history: the surfaces' TTD keys, while paused too
}

bool TimeTravelController::JournalLive() const
{
    if (_state != TTDSessionState::Recording || !_enableWriteJournal || !_line->writeJournal || !_context)
        return false;
    FeatureManager* fm = _context->pFeatureManager;
    return !fm || (fm->isEnabled(Features::kTimeTravel) && fm->isEnabled(Features::kDebugMode));
}

void TimeTravelController::SyncJournalSegment()
{
    const bool open = !_line->journalSegments.empty() && _line->journalSegments.back().to == kSegmentOpen;
    const bool live = JournalLive();
    if (live == open || !_context)
        return;
    const uint64_t now = GlobalT(CurrentPosition());
    if (live)
    {
        // Switched back on at the instant it was switched off: one segment
        if (!_line->journalSegments.empty() && _line->journalSegments.back().to == now)
            _line->journalSegments.back().to = kSegmentOpen;
        else
            _line->journalSegments.push_back({now, kSegmentOpen});
        return;
    }
    TTDJournalSegment& last = _line->journalSegments.back();
    last.to = now;
    if (last.to <= last.from)
        _line->journalSegments.pop_back();
}

void TimeTravelController::ClipJournalSegments(uint64_t cutT)
{
    std::vector<TTDJournalSegment> kept;
    for (TTDJournalSegment s : _line->journalSegments)
    {
        if (s.from >= cutT)
            continue;
        s.to = std::min(s.to, cutT);
        kept.push_back(s);
    }
    _line->journalSegments = std::move(kept);
}

std::vector<TTDJournalSegment> TimeTravelController::JournalSegments() const
{
    std::vector<TTDJournalSegment> out;
    // Records the ring overwrote are no longer covered: only times after the
    // oldest record it still holds (records at that same time may be gone)
    const uint64_t evictedUpTo = std::max(
        _journalLostUpTo, _line->writeJournal && _line->writeJournal->HasEvictedRecords() ? _line->writeJournal->OldestGlobalT() : 0);
    const uint64_t now = _context ? GlobalT(CurrentPosition()) : 0;
    for (TTDJournalSegment s : _line->journalSegments)
    {
        if (s.to == kSegmentOpen)
            s.to = now;
        s.from = std::max(s.from, evictedUpTo);
        if (s.to > s.from)
            out.push_back(s);
    }
    return out;
}

void TimeTravelController::EngageRecordingLock()
{
    if (_recordingLockEngaged || !_context)
        return;
    _recordingLockEngaged = true;

    // Devices with a host-time dependence (the RTC) switch to emulated time
    // here, before StartRecording captures its baseline - a black box too
    _accelerationLocked = !_backgroundSession;
    if (!_accelerationLocked)
    {
        _peripherals.NotifyRecording(true);
        return;
    }

    // Host speed control back to 1x, applied now rather than at the next frame
    // boundary so no recorded T-state runs dilated. Callers have the CPU parked
    Core* core = _context->pCore;
    _savedHostSpeedMultiplier = core ? core->GetHostSpeedMultiplier() : 1;
    if (core && _savedHostSpeedMultiplier != 1)
    {
        core->SetSpeedMultiplier(1);
        // Applies the composed multiplier (host << hardware turbo) mid-frame,
        // rescaling the raster position; not specific to the hardware strobe
        core->GetZ80()->ApplyHardwareTurboNow();
        MLOGINFO("TimeTravelController — recording lock: host speed %ux -> 1x (restored when the session returns to Idle)",
                 static_cast<unsigned>(_savedHostSpeedMultiplier));
    }

    // The FeatureManager gate: fast disk held; the engine keeps turbo mode and the tape shortcuts (RecordsShortcuts)
    if (_context->pFeatureManager)
        _context->pFeatureManager->onTtdRecordingStarted();

    // Devices with a host-time dependence (the RTC) switch to emulated time
    // here, before StartRecording captures its baseline
    _peripherals.NotifyRecording(true);
}

void TimeTravelController::ReleaseRecordingLock()
{
    if (!_recordingLockEngaged || !_context)
        return;
    _recordingLockEngaged = false;

    _peripherals.NotifyRecording(false);
    if (!_accelerationLocked)
        return;   // a black box held nothing else
    _accelerationLocked = false;

    // Lifts the FeatureManager gate first: the speed restore below is checked by it
    if (_context->pFeatureManager)
        _context->pFeatureManager->onTtdRecordingStopped();

    if (_context->pCore && _savedHostSpeedMultiplier != 1)
    {
        if (!HasHistory())
        {
            _context->pCore->SetSpeedMultiplier(_savedHostSpeedMultiplier);
            MLOGINFO("TimeTravelController — recording lock released: host speed back to %ux",
                     static_cast<unsigned>(_savedHostSpeedMultiplier));
        }
        else
            MLOGINFO("TimeTravelController — recording lock released: host speed stays 1x while the history is kept "
                     "(%ux before the recording)",
                     static_cast<unsigned>(_savedHostSpeedMultiplier));
    }
    _savedHostSpeedMultiplier = 1;
}

void TimeTravelController::StopForFeatureChange(const char* feature)
{
    if (!IsRecording())
        return;
    // StopRecording parks the machine first, so no write slips between the stop and the
    // flag; the history and the stop position stay valid and browsable
    StopRecording();
    _lastStopReason = std::string("feature-off:") + (feature ? feature : "");
    MLOGINFO("TimeTravelController - recording stopped: %s", _lastStopReason.c_str());
}

void TimeTravelController::UpdateFeatureCache()
{
    FeatureManager* fm = _context ? _context->pFeatureManager : nullptr;
    if (!fm)
        return;

    const bool ttdEnabled = fm->isEnabled(Features::kTimeTravel);

    // Writes stop reaching the journal when TTD or debug mode goes off during
    // a recording, so it no longer holds the whole session. Only while
    // Recording: nothing is journaled when Idle or Detached, and StopRecording
    // and step-over switch debug mode back in exactly those states.
    SyncJournalSegment();

    // Pre-allocate write journal when TTD is enabled (async, non-blocking).
    // This way allocation completes before StartRecording() is called.
    if (ttdEnabled && _enableWriteJournal && !_line->writeJournal)
    {
        MLOGINFO("TimeTravelController::UpdateFeatureCache — TTD enabled, pre-allocating write journal (async)");
        _line->writeJournal = std::make_unique<TTDWriteJournal>(_writeJournalBytes, true);
    }

    // When TimeTravel feature is disabled and we're not recording,
    // deallocate the write journal to free memory (~64MB). A history that
    // stays (FR-17's clean stop) loses only this accelerator: reverse queries
    // replay a frame instead, and status reports the journal absent
    if (!ttdEnabled && _state == TTDSessionState::Idle && _line->writeJournal)
    {
        MLOGINFO("TimeTravelController::UpdateFeatureCache — TTD disabled, deallocating write journal");
        _line->writeJournal.reset();
    }
}

TTDSessionInfo TimeTravelController::GetSessionInfo() const
{
    TTDSessionInfo info;
    info.state = _state;
    info.lastCheck = _lastEngineCheck;
    info.checkSeeks = GetCheckSeeks();
    info.seekChecks = _seekChecks;
    info.seekCheckDivergences = _seekCheckDivergences;
    info.lastSeekDivergence = _lastSeekDivergence;
    info.checkpointCount    = GetCheckpointCount();   // the active lineage's
    // The engine's piece store (Phase 5, C4a): its arena, the compressed
    // pieces in it, and the distinct 4 KB versions it holds - the most direct
    // measure of how much unique state has been captured
    const TTDPieceStore& store = _engine->PieceStore();
    info.pageStoreBytes     = store.ArenaBytes();
    info.pageStoreUsedBytes = store.PayloadBytes();
    info.baselineFramesCaptured = store.LiveVersions();

    // Real heap footprint — the actual number to display for "session
    // size". Distinct from pageStore* above: this includes checkpoint
    // metadata, journal backing, and counts allocated (not just live)
    // page-store bytes because that's what the process is actually
    // consuming.
    info.sessionHeapBytes = EstimateSessionHeapBytes();

    // Provenance. A loaded session and a live one are otherwise
    // indistinguishable from the numbers, which is the first thing anyone
    // handed a session needs to know.
    info.loadedFromFile    = _loadedFromFile;
    info.sourcePath        = _sourcePath;
    info.capturedAtUnixMs  = _capturedAtUnixMs;
    info.modelId           = _loadedFromFile
                                 ? _sessionModelId
                                 : static_cast<uint8_t>(_context ? _context->config.mem_model : 0);
    info.modelRamPages     = _modelRamPages;

    // The recorded machine, as a file would state it (ttdfileinfo.h)
    if (!_line->timeline.empty())
    {
        info.machine.modelId = info.modelId;
        info.machine.ramPageBound = _modelRamPages;
        info.machine.romSignature = _loadedFromFile ? _loadedRomSignature : _liveRomSignature;
        for (const TTDDeviceEntry& device : _engine->Devices().Entries())
            info.machine.devices.push_back({device.descriptor.Key(), device.descriptor.legacyId});
        for (const TTDDeviceKey& key : NotRecorded())
            info.machine.notRecordedDevices.push_back({key, PeripheralId::None});
        ttd::DescribeRecordedMachine(info.machine);
    }
    info.recordedBy = _loadedFromFile ? _loadedRecordedBy : std::string();

    // Sections. The write journal is normally the largest part of a session,
    // and the coverage index decides whether reverse queries run in
    // milliseconds or replay frames.
    // The engine's index, and the current frame's writes still in the ring
    info.writeJournalRecords = static_cast<size_t>(_engine->Writes().Size()) + (_line->writeJournal ? _line->writeJournal->Size() : 0);
    info.writeJournalBytes   = info.writeJournalRecords * sizeof(TTDWriteRecord);

    info.coverageIndexFrames = _line->coverageIndex.SealedFrameCount(TTDCoverageKind::Executed);
    info.coverageIndexBytes  = _line->coverageIndex.EncodedBytes(TTDCoverageKind::Executed) +
                               _line->coverageIndex.EncodedBytes(TTDCoverageKind::Written) +
                               _line->coverageIndex.EncodedBytes(TTDCoverageKind::Read);

    info.bookmarkCount = _bookmarks.Size();
    info.inputEventCount = _line->inputJournal.Size();
    info.externalEventCount = _line->externalEvents.Size();
    info.inputHistoryComplete = _inputHistoryComplete;
    info.portJournalActive = _portJournalValid;
    info.portJournalOffReason = _portJournalOffReason;
    if (_portJournalValid)
    {
        info.portReadCount = _engine->BusReads().Size();
        info.portWriteCount = _engine->BusWrites().Size();
        info.portJournalBytes = _engine->BusReads().SerializedBytes() + _engine->BusWrites().SerializedBytes();
    }
    // The journals a replay plays (the controller's own copy, before 2026-10-09, never played: these read 0)
    if (_replayEngine)
    {
        info.portReplayValueMismatches = _replayEngine->BusReads().ValueMismatches();
        info.portReplayDivergences = _replayEngine->BusReads().Divergences() + _replayEngine->BusWrites().Divergences();
    }
    info.lastDropReason = _lastDropReason;
    info.lastStopReason = _lastStopReason;
    info.recordingPaused = _recordingPaused;
    info.startPending = _startPending.load(std::memory_order_acquire);
    info.unavailableReason = _unavailableReason;

    // Phase 5 codec telemetry — useful for the UI / WebAPI status surface
    // to show compression effectiveness at a glance.
    // Key frames: where a segment starts, every piece stored whole (D41)
    info.livePayloadBytes = store.PayloadBytes();
    info.compressionRatio = info.livePayloadBytes
                                ? static_cast<double>(store.LiveVersions()) * kTTDPieceSize / static_cast<double>(info.livePayloadBytes)
                                : 0.0;
    info.keyFrameCount    = _line->timeline.empty() ? 0 : _engine->Segments().size();
    info.deltaFrameCount  = _line->timeline.size() - info.keyFrameCount;

    // The active lineage: the trunk's first checkpoint, the active branch's last
    if (!_line->timeline.empty())
    {
        const auto& first = _lines.front()->timeline.empty() ? _line->timeline.front() : _lines.front()->timeline.front();
        const auto& last  = _lines[_tip]->timeline.empty() ? _line->timeline.back() : _lines[_tip]->timeline.back();
        info.sessionStartFrame = first.time.frame;
        info.currentEndFrame   = last.time.frame;
    }
    info.historyLimitFrames = _historyLimitFrames;
    info.historyLimitBytes = _historyLimitBytes;
    info.evictedCheckpoints = _evictedCheckpoints;
    info.historyBytes = HistoryBytes();
    info.diskTierActive = DiskTierActive();
    info.evictedToDiskSegments = _engine->EvictedSegments();
    info.evictedToDiskCheckpoints = _engine->EvictedCheckpoints();
    info.readBackSegments = _engine->ReadBackSegments();
    info.readBackBytes = _engine->ReadBackBytes();
    info.readBackCapacity = _readBackCapacity;
    info.readBackLoads = _readBackLoads;
    info.readBackHits = _engine->ReadBackHits();
    info.readBackFailures = _readBackFailures;

    info.writeJournalEnabled = _enableWriteJournal && _line->writeJournal != nullptr;
    info.writeJournalSegments = JournalSegments();
    for (const TTDJournalSegment& s : info.writeJournalSegments)
        info.writeJournalSpans.emplace_back(TimePointAt(s.from), TimePointAt(s.to));
    info.writeJournalComplete = JournalCoversSession(info.writeJournalSegments);

    info.activeBranch = _tip;
    info.viewedBranch = _viewId;
    if (!_branches.HasBranches())
    {
        _branchesView.reset();
        // The trunk alone: its record, copied again only when the table changed (an edit bumps the revision)
        // (a new session resets the table: its GUID changes even when the revision count starts over)
        if (!_trunkAloneView || _trunkAloneRevision != _branches.Revision() ||
            _trunkAloneView->guid != _branches.Trunk().guid)
        {
            _trunkAloneView = std::make_shared<TTDBranchInfo>(_branches.Trunk());
            _trunkAloneRevision = _branches.Revision();
        }
        info.trunkAlone = _trunkAloneView;
    }
    else
    {
        if (!_branchesView || _branchesView->revision != _branches.Revision() || _branchesViewTip != _tip)
        {
            auto view = std::make_shared<TTDBranchesView>();
            view->revision = _branches.Revision();
            for (uint32_t id = 0; id < _branches.Ids(); ++id)
                if (const TTDBranchInfo* b = _branches.Get(id))
                    view->branches.push_back(*b);
            view->lineage = _branches.Lineage(_tip);
            _branchesView = std::move(view);
            _branchesViewTip = _tip;
        }
        info.branches = _branchesView;
    }
    info.branchEvent = _branchEvent;
    info.previousBranch = PreviousOnTrail();

    PublishCursor();
    PublishSessionInfo(info);
    return info;
}

bool TimeTravelController::SetWriteJournalCapacity(size_t bytes)
{
    // Only without a session: the ring holds the session's writes
    if (_state != TTDSessionState::Idle || !_line->timeline.empty())
        return false;
    const size_t wanted = bytes ? bytes : kDefaultWriteJournalBytes;
    if (wanted != _writeJournalBytes)
    {
        _writeJournalBytes = wanted;
        _line->writeJournal.reset();   // allocated again, at this size, when a recording starts
    }
    return true;
}

bool TimeTravelController::SwitchWriteJournal(bool enable)
{
    Emulator* emu = _context ? _context->pEmulator : nullptr;
    // The CPU held while the session changes (Emulator::CpuHold): invisible, the pause is left as it was. Paused is
    // not idle - a direct run (run_frames on a paused machine) records too: the hold waits for it; on the machine's
    // own thread it is free (nested). The control lock first, the order of every session operation (a search that
    // holds the lock and steps a frame waits for the CPU: held first, this would wait for the lock meanwhile)
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    std::optional<Emulator::CpuHold> cpuHold;
    if (emu)
        cpuHold.emplace(*emu, "ttd");
    const bool ok = SetEnableWriteJournal(enable);
    cpuHold.reset();
    return ok;
}

void TimeTravelController::SetSessionSourcePath(const std::string& path)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _sourcePath = path;
    if (_loadedFromFile)
        BindBranchMetaStore(path);
}

bool TimeTravelController::OnMachineThread() const
{
    return _context && _context->pMainLoop && _context->pMainLoop->IsRunThread();
}

TimeTravelController::SessionOperation::SessionOperation(const TimeTravelController& manager, Kind kind)
    : _manager(manager), _kind(kind)
{
    if (_manager.OnMachineThread())
        return;  // the owner: nothing runs beside it
    // A direct run on this thread (RunNFrames, a step) holds the CPU as the loop's thread does: a control operation
    // of another thread waits for the CPU before it touches the session. Its frame boundaries reach here under the
    // devices' locks (the media manager's: a tape that starts records its marker), and another thread's operation
    // holds the control lock while it reads the media versions (StartRecording): waiting for the lock here is the
    // reverse order, a deadlock. The lock is taken only when free or already this thread's (a seek's replay)
    Emulator* driven = _manager._context ? _manager._context->pEmulator : nullptr;
    if (driven && driven->DrivesOnThisThread())
    {
        if (!_manager._controlMutex.try_lock())
            return;
    }
    else
        _manager._controlMutex.lock();
    _locked = true;
    ++_manager._operationDepth;

    // An active session is read (Detached replay) or written (Recording) by a
    // running machine: park it for the operation. Already paused - by the
    // caller, an outer operation or a breakpoint - nothing to do
    Emulator* emu = _manager._context ? _manager._context->pEmulator : nullptr;
    const bool touched = _kind == Kind::Configure || _manager._state.load() != TTDSessionState::Idle;
    if (emu && touched && emu->IsRunning())
    {
        _hold = emu->GetArbiter().BeginHold(execution::Requester{execution::Origin::Ttd, {}}, "ttd session operation",
                                               execution::Clock::now() + std::chrono::seconds(5));
    }
}

TimeTravelController::SessionOperation::~SessionOperation()
{
    if (_kind != Kind::Read)
    {
        // The outermost operation publishes, and only where reading the live
        // session is safe: on the machine's thread, or with no machine
        // executing a recording (an operation that resumed a recording
        // machine itself - StartRecording - published before it did)
        Emulator* emu = _manager._context ? _manager._context->pEmulator : nullptr;
        if (!_locked)
            _manager.PublishSessionInfo();
        else if (_manager._operationDepth == 1)
        {
            // The publish reads the live session (position, journals, coverage): with the CPU held. A hold the
            // operation did not take (an idle session at its start, or one a function's own CpuHold already gave
            // back) is taken for the publish: "parked" checked without one lets the loop resume while it reads
            execution::HoldToken publishHold;
            if (!_hold.Valid() && emu && emu->IsRunning())
                publishHold = emu->GetArbiter().BeginHold(execution::Requester{execution::Origin::Ttd, {}},
                                                          "ttd session publish",
                                                          execution::Clock::now() + std::chrono::seconds(5));
            const bool held = _hold.Valid() || publishHold.Valid();
            const bool recordingMachineRuns = emu && emu->IsRunning() && !emu->IsEmulationParked() &&
                                              _manager._state.load() == TTDSessionState::Recording;
            if (held || !recordingMachineRuns)
                _manager.PublishSessionInfo();
            if (publishHold.Valid())
                emu->GetArbiter().EndHold(publishHold);
        }
    }
    if (_hold.Valid())
    {
        if (Emulator* emu = _manager._context ? _manager._context->pEmulator : nullptr)
            emu->GetArbiter().EndHold(_hold);
    }
    if (_locked)
    {
        --_manager._operationDepth;
        _manager._controlMutex.unlock();
    }
}

TTDSessionInfo TimeTravelController::ReadSessionInfo() const
{
    if (OnMachineThread())
        return GetSessionInfo();

    // Another control operation in progress: it publishes when it ends
    std::unique_lock<std::recursive_mutex> lock(_controlMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return GetPublishedSessionInfo();

    Emulator* emu = _context ? _context->pEmulator : nullptr;
    if (emu)
    {
        // Something drives the machine (its loop, or a control thread stepping it)
        if (emu->IsDirectStepping() || (emu->IsRunning() && !emu->IsEmulationParked()))
        {
            lock.unlock();   // the machine's thread may need the control lock to reach its boundary
            // Only a session the running machine changes is refreshed (it publishes at its boundaries then)
            return _state.load() == TTDSessionState::Idle ? GetPublishedSessionInfo() : FreshPublishedSessionInfo();
        }
        // Parked, but a Resume from any thread would let a recording run beside
        // the read: the snapshot the machine published as it parked is exact
        if (emu->IsRunning() && _state.load() == TTDSessionState::Recording)
            return GetPublishedSessionInfo();
    }
    return GetSessionInfo();
}

void TimeTravelController::OnMachineParking()
{
    if (_state.load() == TTDSessionState::Recording && !_inReplayMode)
        PublishSessionInfo();
}

TTDSessionInfo TimeTravelController::GetPublishedSessionInfo() const
{
    // An observer is looking: the machine's thread publishes again at its next
    // frame boundary once the interval has passed
    _publishRequested.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(_publishedMutex);
    return _published;
}

void TimeTravelController::PublishSessionInfo(const TTDSessionInfo& info) const
{
    bool branchesChanged = false;
    {
        std::lock_guard<std::mutex> lock(_publishedMutex);
        // The branch topics (ttd.branches, ttd.position's branch) read the published copy: told once it changed
        branchesChanged = _published.branches != info.branches || _published.activeBranch != info.activeBranch ||
                          _published.branchEvent.seq != info.branchEvent.seq ||
                          _published.previousBranch != info.previousBranch;
        _published = info;
        _publishedAt = std::chrono::steady_clock::now();
    }
    _publishedCv.notify_all();
    if (branchesChanged)
        NotifyReadoutsChanged(_context, "ttd.branches");
}

TTDSessionInfo TimeTravelController::FreshPublishedSessionInfo() const
{
    std::unique_lock<std::mutex> lock(_publishedMutex);
    const auto stale = std::chrono::steady_clock::now() - std::chrono::milliseconds(kPublishIntervalMs);
    if (_publishedAt < stale)
    {
        // The machine publishes at its next frame boundary once asked
        const auto asked = _publishedAt;
        _publishRequested.store(true, std::memory_order_release);
        _publishedCv.wait_for(lock, std::chrono::milliseconds(kFreshPublishWaitMs),
                              [&] { return _publishedAt != asked; });
    }
    _publishRequested.store(true, std::memory_order_release);
    return _published;
}

void TimeTravelController::MaybePublishAtFrameBoundary()
{
    // Throwaway replays (display composition, frame-cache builds) cross frame
    // boundaries on a restored machine: nothing to report from there
    if (_inReplayMode || !_publishRequested.load(std::memory_order_acquire))
        return;
    const auto now = std::chrono::steady_clock::now();
    if (now - _lastPublish < std::chrono::milliseconds(kPublishIntervalMs))
        return;
    _lastPublish = now;
    _publishRequested.store(false, std::memory_order_release);
    PublishSessionInfo();
}

bool TimeTravelController::SetEnableWriteJournal(bool enable)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (enable == _enableWriteJournal)
        return true;
    // Any moment, also during a recording and inside a frame (D40): the switch
    // starts or ends a journal segment at the current instruction
    _enableWriteJournal = enable;
    if (enable && _state == TTDSessionState::Recording && !_line->writeJournal)
        _line->writeJournal = std::make_unique<TTDWriteJournal>(_writeJournalBytes, false);
    SyncJournalSegment();

    // Nothing to answer for and nothing to record into: give back the 64 MB
    // the feature pre-allocated. A retained session keeps its journal.
    if (!enable && _state == TTDSessionState::Idle && _line->timeline.empty() && _line->writeJournal)
    {
        _line->writeJournal->WaitReady();
        _line->writeJournal.reset();
    }
    return true;
}

uint64_t TimeTravelController::CheckpointStartT(const TTDCheckpoint& cp) const
{
    // The CPU stands past the frame boundary by the last instruction's overshoot
    const uint64_t units = _context && _context->config.frame ? std::max<uint64_t>(1, FrameSpan() / _context->config.frame) : 1;
    return GlobalT(cp.time) + uint64_t(GetChipsetCpuTInFrame(cp.chipset)) * units;
}

bool TimeTravelController::JournalCoversSession(const std::vector<TTDJournalSegment>& segments) const
{
    if (segments.size() != 1 || _line->timeline.empty())
        return false;
    return segments[0].from <= CheckpointStartT(_line->timeline.front()) && segments[0].to >= GlobalT(_line->timeline.back().time);
}

size_t TimeTravelController::EstimateSessionHeapBytes() const
{
    return GetHeapBreakdown().Total();
}

TTDHeapBreakdown TimeTravelController::GetHeapBreakdown() const
{
    TTDHeapBreakdown h;
    // No session: nothing is held for one (the engine object's fixed tables are not session memory)
    if (_line->timeline.empty() && !_engine->IsSessionOpen())
        return h;

    // The engine (Phase 5, C4a): its piece store, reference tables and
    // capture state; checkpoints with the frame table; device state is in its
    // pieces. Its copies of the journals are counted with the controller's below
    const TTDEngineHeapBreakdown e = _engine->HeapBreakdown();
    h.pageStoreTable = e.pieceVersions + e.referenceTables + e.deltaBase + e.bookkeeping;
    h.ramPayload = e.piecePayload;
    h.ramPayloadSlack = e.arenaSlack;
    // Every branch's own parts, not just the active one's: a file with 50 branches held most of its memory in the
    // others, and the status showed none of it
    size_t timelines = 0;
    size_t journals = 0;
    for (const std::unique_ptr<ControllerLine>& line : _lines)
    {
        if (!line)
            continue;   // a deleted branch keeps its slot, empty
        timelines += line->timeline.capacity() * sizeof(TTDCheckpoint);
        journals += line->inputJournal.Events().capacity() * sizeof(TTDInputEvent) +
                    line->externalEvents.Events().capacity() * sizeof(TTDExternalEvent);
    }
    h.checkpoints = e.checkpoints + e.frameTable + timelines;
    // The checkpoints' own device blobs are kept summed (_blobBytes): a walk over the timeline here ran at every
    // published seek and grew with the session (P1.S10 soak)
    h.deviceBlobs = e.deviceBlobs + e.frameStreams + static_cast<size_t>(_blobBytes);

    // Input journal + external-event journal — same pattern: capacity is
    // what's allocated, size is what's logically used. Plus the session-scope
    // dirty-page scratch buffer (reused every frame, counted once).
    h.inputJournals = journals + _dirtyScratch.capacity() * sizeof(uint16_t) + e.eventLog;

    // Write journal (committed ring chunks, not the nominal 64 MB), coverage
    // index and the decoded-frame cache hold the session's data; without a
    // session what they keep reserved is not the session's (zero, as before)
    if (!_line->timeline.empty())
    {
        for (const std::unique_ptr<ControllerLine>& line : _lines)
        {
            if (!line)
                continue;
            if (line->writeJournal)
            {
                const size_t held = line->writeJournal->HeapBytes();
                const size_t used = line->writeJournal->Size() * sizeof(TTDWriteRecord);
                h.writeJournal += held;
                h.writeJournalSlack += held > used ? held - used : 0;
            }
            h.coverage += line->coverageIndex.HeapBytes();
            h.coverageSlack += line->coverageIndex.CompressedSlackBytes();
        }
        h.writeJournal += e.writeJournal;
        h.portReads = e.portReads + e.busVectors + e.mediaReads;
        h.portWrites = e.portWrites;
        h.portJournalSlack = e.portJournalSlack;
        if (_frameCache)
            h.frameCache = _frameCache->Bytes();
    }

    return h;
}

// ---------------------------------------------------------------------------
// Capture (emulator thread)
// ---------------------------------------------------------------------------

std::string TimeTravelController::RecordingGuard(TTDGuardedAction action) const
{
    // Only a recording the user started is protected - also while it is paused
    // for browsing (D8): it goes on from where it paused. A background one (the
    // black box, a debugger's history) refuses nothing: the change ends its
    // session and the next one starts at once (EndSessionFor, owner 2026-10-07)
    if (!(IsRecording() || _recordingPaused) || _backgroundSession)
        return {};

    switch (action)
    {
        case TTDGuardedAction::LoadRom:
        case TTDGuardedAction::SwitchGsCard:
        case TTDGuardedAction::SwitchModel:
        case TTDGuardedAction::ChangeSlots:
            // A change of the machine itself ends the session (owner rule 2026-10-05):
            // EndSessionForMachineChange, then a black box starts a new one
            return {};
        case TTDGuardedAction::LoadTape:
            return "Cannot insert a tape while TTD is recording: a new medium would drop the recorded history. Insert "
                   "it before starting the recording, or stop the recording first.";
        case TTDGuardedAction::LoadDisk:
            return "Cannot insert a disk while TTD is recording: a new medium would drop the recorded history. Insert "
                   "it before starting the recording, or stop the recording first.";
        case TTDGuardedAction::CreateDisk:
            return "Cannot create a disk while TTD is recording: a new medium would drop the recorded history. Create "
                   "it before starting the recording, or stop the recording first.";
        case TTDGuardedAction::Invalidate:
            return "Cannot discard the TTD session while it is recording. Stop the recording first, then discard it.";
        case TTDGuardedAction::CdFrontPanel:
            return "Cannot play, pause, stop or change the volume of a CD drive from outside the guest while TTD is "
                   "recording: a replay would not repeat it. Let the guest's CD player do it, or stop the recording first.";
    }
    return "This action is not allowed while TTD is recording. Stop the recording first.";
}

void TimeTravelController::RequestInvalidation(const char* reason)
{
    if (_state != TTDSessionState::Recording)
        return;
    const char* expected = nullptr;
    if (_pendingInvalidation.compare_exchange_strong(expected, reason ? reason : "(unspecified)",
                                                     std::memory_order_acq_rel))
        MLOGINFO("TimeTravelController::RequestInvalidation — '%s' (applied at the frame boundary)",
                 reason ? reason : "(unspecified)");
}

void TimeTravelController::OnFrameBoundary()
{
    if (!_context)
        return;

    // The published cursor follows the machine: written as the boundary is left, whichever way this function ends.
    // A control thread's throwaway replays (a seek, a frame-cache build) cross boundaries of a restored machine:
    // those are not published, the operation's end publishes where it left the machine
    struct CursorAtExit
    {
        const TimeTravelController& self;
        ~CursorAtExit()
        {
            if (!self._inReplayMode || self.OnMachineThread())
                self.PublishCursor();
        }
    } cursorAtExit{*this};

    // A device TTD cannot follow was used during the frame that just ended:
    // its checkpoint would not be restorable, so the session ends here
    if (const char* reason = _pendingInvalidation.exchange(nullptr, std::memory_order_acq_rel))
    {
        if (_state == TTDSessionState::Recording)
        {
            InvalidateSession(reason);
            return;
        }
    }

    // A start asked inside a card's run (StartRecording): the frame's start is the baseline. Not a throwaway replay's
    // boundary (a query while the machine still stands there)
    if (!_inReplayMode && _startPending.load(std::memory_order_acquire))
    {
        _startPending.store(false, std::memory_order_release);
        if (_state != TTDSessionState::Recording && !StartRecording())
            MLOGWARNING("TimeTravelController: the recording asked inside a card's run did not start: %s",
                        _lastStartError.c_str());
        return;
    }

    // The session ended (a reset, a snapshot load, a machine change) and a new one is due (a black box, or the
    // `ttdrestart` feature): it starts here, on the machine as it now is
    if (_restartPending && _state == TTDSessionState::Idle)
    {
        _restartPending = false;
        if ((BackgroundWanted() || RestartFeatureOn()) && StartRecording())
            MLOGINFO("TimeTravelController: a new session started after the previous one ended");
        return;
    }

    // ------------------------------------------------------------------
    // Recording: append a checkpoint for the just-completed frame.
    // ------------------------------------------------------------------
    if (_state == TTDSessionState::Recording)
    {
        // A paused-browse build (a debugger browsing while recording) is invalidated the moment
        // execution advances past the frame it decoded — entries for the
        // cached frame would be incomplete. In Session mode this is a
        // harmless no-op: browse scopes never cross a live boundary (the
        // cache only exists while not Recording).
        ClearFrameCache();

        if (!_memory || !_dirtyTracker)
            return;  // Defensive — should not happen if StartRecording succeeded

        // Close the coverage sets for the frame that just ended.
        //
        // The frame counter has ALREADY advanced by the time this runs, so the
        // execution being sealed belongs to frame_counter - 1: a checkpoint
        // labelled N holds the state at the START of frame N, and the M1
        // records for frame N carry globalT in [N*frameT, (N+1)*frameT).
        // Sealing under frame_counter shifted every coverage set one frame into
        // the future, which made reverse search look in the wrong frame and
        // report no match for a PC that had plainly executed.
        const auto captureStart = std::chrono::steady_clock::now();
        const uint64_t endedFrame = _context->emulatorState.frame_counter;
        if (_enableCoverageIndex && endedFrame > 0)
            _line->coverageIndex.SealFrame(endedFrame - 1);

        TTDCheckpoint cp;
        if (!CaptureNow(cp))
        {
            // The engine holds the history: a frame it did not take ends the
            // recording, everything before it stays browsable
            StopRecording();
            _lastStopReason = "capture-failed";
            MLOGWARNING("TimeTravelController - recording stopped: the engine did not take frame %llu",
                        static_cast<unsigned long long>(endedFrame));
            return;
        }
        _blobBytes += BlobBytes(cp);
        _line->timeline.push_back(std::move(cp));
        NoteTimelineEnd();
        if (_shadowDiskStop)
        {
            // The disk is full (S-7): the files are finished, the recording pauses with this frame
            _shadowDiskStop = false;
            StopRecording();
            _lastStopReason = "disk-full";
            return;
        }
        EnforceHistoryLimit();
        _perf.lastCaptureNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - captureStart).count());
        MaybePublishAtFrameBoundary();
        return;
    }

    // ------------------------------------------------------------------
    // Detached: the user seeked to a historical point and then resumed.
    // Auto-pause once execution reaches the end of the recorded session
    // so the emulator doesn't silently run past the timeline's known
    // state into unrecorded territory. The user can explicitly
    // ResumeRecordingFrom() to continue capturing new frames beyond the
    // original session end, or StartRecording() to begin a fresh session.
    //
    // This runs on the thread driving the frame (called from
    // MainLoop::CompleteFrame, the boundary of every run path). Emulator::Pause() is
    // safe to call here: it submits the pause to the execution arbiter without waiting (on the loop's thread the
    // priority lane; on a direct run's thread it applies after the run), and the loop parks at its next check.
    // ------------------------------------------------------------------
    // A throwaway replay (ComposeDisplay, frame-cache builds) crossing the
    // session end is not execution running into unrecorded territory; it
    // must leave no auto-pause behind.
    //
    // D10: execution on the recorded timeline (a replay, or the machine playing
    // the history forward) that reaches a snapshot load takes the loaded state
    // there, as the recording did
    if ((_state == TTDSessionState::Detached || _inReplayMode) && !_line->timeline.empty())
    {
        const uint64_t frame = _context->emulatorState.frame_counter;
        // Running through an ancestor's part of the active lineage: at the next branch's fork it goes on there.
        // Not inside a replay: a query walks one line's frames (WalkLineageBack chooses the line), a seek replays
        // on the line that owns its target
        if (_viewId != _tip && !_inReplayMode)
            FollowLineageAtBoundary(frame);
        if (CutAtFrameStart(frame))
        {
            const int64_t i = TimelineIndexAtOrBefore(TTDTimePoint{frame, 0});
            if (i >= 0 && _line->timeline[static_cast<size_t>(i)].time.frame == frame)
                RestoreCheckpointForReplay(_line->timeline[static_cast<size_t>(i)]);
        }
    }
    if (_state == TTDSessionState::Detached && !_line->timeline.empty() && !_inReplayMode)
    {
        const uint64_t sessionEnd = _lines[_tip]->timeline.back().time.frame;
        const uint64_t currentFrame = _context->emulatorState.frame_counter;
        if (currentFrame > sessionEnd)
        {
            MLOGINFO("TimeTravelController: auto-pause at frame %llu "
                     "(reached session end %llu, state=Detached)",
                     static_cast<unsigned long long>(currentFrame),
                     static_cast<unsigned long long>(sessionEnd));
            // Set the flag first so synchronous-test callers can observe
            // the request even when Emulator::Pause() is a no-op (the
            // async main loop isn't running in test mode).
            _autoPauseRequested.store(true, std::memory_order_release);
            if (_context->pEmulator)
                _context->pEmulator->Pause(execution::Requester{execution::Origin::Ttd, {}}, "ttd session end");
        }
        MaybePublishAtFrameBoundary();
    }
}

std::string TimeTravelController::RecordingSessionLabel() const
{
    if (!IsRecording())
        return {};
    std::string label = "#" + std::to_string(_recordingNumber);
    if (!_line->timeline.empty())
        label += ", started at frame " + std::to_string(_line->timeline.front().time.frame);
    return label;
}

void TimeTravelController::CaptureBankOverrides(TTDBankOverrides& out) const
{
    out = TTDBankOverrides{};
    if (!_memory)
        return;
    for (uint8_t bank = 1; bank <= 2; ++bank)
        out.page[bank - 1] = _memory->GetDebuggerBankOverride(bank);  // MEMORY_UNMAPPABLE (0xFFFF) = none
}

void TimeTravelController::ApplyBankOverrides(const TTDBankOverrides& in)
{
    if (!_memory)
        return;
    for (uint8_t bank = 1; bank <= 2; ++bank)
    {
        const uint16_t page = in.page[bank - 1];
        if (page < MAX_RAM_PAGES)
            _memory->SetDebuggerRAMPageToBank(bank, page);
        else
            _memory->RevertDebuggerBankOverride(bank);  // the checkpoint had none
    }
}

uint64_t TimeTravelController::BlackBoxFrames() const
{
    const unsigned frameMicros = _context && _context->config.frame_duration_us ? _context->config.frame_duration_us : 20000;
    return uint64_t(_blackBoxMinutes) * 60 * 1000000 / frameMicros;
}

void TimeTravelController::SetBlackBoxMinutes(uint32_t minutes)
{
    // The UI's thread: the machine reads the window at its boundaries
    const SessionOperation op{*this, SessionOperation::Kind::Configure};
    _blackBoxMinutes = minutes ? minutes : 5;
    if (_blackBox && _state == TTDSessionState::Recording)
        SetHistoryLimit(BlackBoxFrames(), 0);
}

void TimeTravelController::SetBlackBox(bool on, uint32_t minutes)
{
    // The UI's thread: the machine reads these at every frame boundary (a restart due, an acceleration's end)
    const SessionOperation op{*this, SessionOperation::Kind::Configure};
    _blackBox = on;
    _blackBoxMinutes = minutes ? minutes : 5;
    _blackBoxSuspended = false;
    _restartPending = false;
}

std::string TimeTravelController::SpeedLock() const
{
    if (_backgroundSession)
        return {};  // the black box stops before an acceleration and starts again after it (D29)
    if (IsRecording() || _recordingPaused)
        return "TTD records at 1x: the speed stays until the recording stops";
    if (HasHistory())
        return "TTD holds a history recorded at 1x: discard it to change the speed";
    return {};
}

bool TimeTravelController::AccelerationActive() const
{
    if (!_context)
        return false;
    // The fast loaders are not among them: their traps are recorded edits
    return _context->pCore && (_context->pCore->GetHostSpeedMultiplier() != 1 || _context->pCore->IsTurboMode());
}

void TimeTravelController::OnAccelerationChanging(bool accelerating)
{
    if (!_backgroundSession)
        return;
    if (accelerating)
    {
        // Before the acceleration takes effect: nothing accelerated is recorded
        if (_state == TTDSessionState::Recording)
        {
            StopRecording();
            _lastStopReason = "acceleration";
            _blackBoxSuspended = true;
            MLOGINFO("TimeTravelController: the black box stops while an acceleration runs (history kept)");
        }
        return;
    }
    if (_blackBoxSuspended && !AccelerationActive() && _state != TTDSessionState::Recording)
    {
        _blackBoxSuspended = false;
        KeepShadowFiles();   // what led up to the acceleration stays loadable
        if (StartRecording())
            MLOGINFO("TimeTravelController: the black box records again (a new session)");
    }
}

void TimeTravelController::EndSessionForMachineChange(const char* reason)
{
    EndSessionImpl(reason, /*keepHistory=*/false);   // another machine: the history belongs to the old one
}

void TimeTravelController::EndSession(const char* reason)
{
    EndSessionImpl(reason, /*keepHistory=*/true);   // the same machine: its history stays browsable
}

bool TimeTravelController::RestartFeatureOn() const
{
    FeatureManager* fm = _context ? _context->pFeatureManager : nullptr;
    return fm && fm->isEnabled(Features::kTTDRestart);
}

// The one rule (D42, owner 2026-10-06): a reset, an autostart, a snapshot load and a change of the machine itself END the
// recording session. Nothing is refused and nothing continues "inside" the recording; the recording stops cleanly (the
// features it switched on go back off), the history of the same machine stays browsable, and a new session starts only by
// setting: the `ttdrestart` feature, or the black box which always records
void TimeTravelController::EndSessionImpl(const char* reason, bool keepHistory)
{
    const bool wasRecording = _state == TTDSessionState::Recording || _recordingPaused;
    const bool blackBoxRecorded = _backgroundSession && (wasRecording || _blackBoxSuspended);
    if (wasRecording)
        StopRecording();   // cleanly: the machine parked, the features it switched on back off
    if (blackBoxRecorded)
        KeepShadowFiles();   // what led up to the end stays loadable
    if (keepHistory)
        OnMachineReset();   // the machine leaves the recorded timeline (kept)
    else
        InvalidateSession(reason);
    _lastStopReason = keepHistory ? reason : "machine-change";
    _blackBoxSuspended = false;
    _startPending.store(false, std::memory_order_release);   // the start asked before the end ends with it (D42)
    // A second end before the restart (a disk autostart: the disk load, then its reset) keeps it due
    _restartPending = _restartPending || (blackBoxRecorded && BackgroundWanted()) || (wasRecording && RestartFeatureOn());
    if (_restartPending)
        MLOGINFO("TimeTravelController: '%s' ended the session; a new one starts at the next frame", reason);
}

bool TimeTravelController::CutAtFrameStart(uint64_t frame) const
{
    return _engine && _engine->IsSessionOpen() && _engine->Events().HasCutAt(GlobalT(TTDTimePoint{frame, 0}));
}

void TimeTravelController::EndSessionFor(TTDChange change, const char* reason)
{
    const bool background = _backgroundSession;
    const bool live = _state == TTDSessionState::Recording || _recordingPaused || _blackBoxSuspended;
    if (_line->timeline.empty() && !live)
        return;   // nothing to end
    switch (change)
    {
        case TTDChange::Media:
            // A background recording (the black box, a debugger's history) is not protected (owner 2026-10-07): the
            // medium ends its session - the recording up to here stays in its folder - and the next one starts at
            // the next frame
            if (background && live)
            {
                EndSessionForMachineChange(reason);
                _lastStopReason = reason;
                return;
            }
            InvalidateSession(reason);
            return;
        case TTDChange::Machine:
            EndSessionForMachineChange(reason);   // the ROM set, the General Sound card, a state transfer
            return;
        case TTDChange::Timing:
            // The black box's history was recorded at 1x and stays valid when the host speed changes afterwards (the
            // speed is pacing; OnAccelerationChanging handles the recording)
            if (!background)
                InvalidateSession(reason);
            return;
    }
}

bool TimeTravelController::ConsumeAutoPauseRequest()
{
    return _autoPauseRequested.exchange(false, std::memory_order_acq_rel);
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

bool TimeTravelController::CaptureNow(TTDCheckpoint& out)
{
    assert(_context && _memory && _dirtyTracker);

    _captureWork = TTDCaptureWork{};

    // --- Time coordinate: checkpoints sit at frame boundaries (TDD §4.1) ---
    const EmulatorState& st = _context->emulatorState;
    out.time.frame     = st.frame_counter;
    out.time.tInFrame  = 0;
    out.globalT        = st.frame_counter;

    // --- CPU + chipset (the chipset holds the frame-end overshoot) ---
    Z80* cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (cpu)
    {
        out.cpu     = CaptureCpuState(*static_cast<Z80State*>(cpu));
        out.cpu.nmi_pending = cpu->IsNmiPending() ? 1 : 0;
    }
    out.chipset = CaptureChipsetState(st, cpu ? static_cast<uint32_t>(cpu->t) : 0u, cpu ? static_cast<uint8_t>(cpu->t_l) : 0);
    CaptureBankOverrides(out.bankOverrides);
    out.cpuWindows.valid = _memory->GetWindowMap(out.cpuWindows.offset, out.cpuWindows.mode);

    // --- Device state, through the registry (TDD §6.4): raw, as the engine takes it. A
    // device whose state also carries the memory it offers as regions (General Sound)
    // gives its state without that memory; the registry does not serialize it whole.
    // A region source first learns whether this capture offers every piece (a rescan) ---
    {
        const bool rescan = _shadowRescan || ShadowSessionDue(_line->timeline.empty());
        for (ITTDRegionSource* source : _peripherals.RegionSources())
            source->TTDCaptureBegins(rescan);
    }
    _peripherals.CaptureStates();
    _captureWork.deviceStateBytes += _peripherals.LastCaptureStateBytes();

    // (The port journals' positions are the engine checkpoint's bus cursors)

    // --- Memory: the pieces written since the last capture go to the engine (all of them
    // on the first capture of a session, a rescan) ---
    const bool baseline = _line->timeline.empty();
    out.frameKind = baseline ? TTDFrameKind::KeyFrame : TTDFrameKind::DeltaFrame;
    out.keyFrameAnchor = baseline ? out.time.frame : _line->timeline.back().keyFrameAnchor;
    _dirtyScratch.clear();
    _dirtyTracker->CollectAndClear(_dirtyScratch);

    const bool taken = FeedShadow(out, baseline);
    _perf.lastCaptureWork = _captureWork;
    return taken;
}

uint16_t TimeTravelController::ResolveModelRamPages() const
{
    if (!_context)
        return 0;

    const CONFIG& cfg = _context->config;

    // The result is an EXCLUSIVE PAGE-INDEX BOUND, not a page count. Capture
    // walks [0, bound), so the bound must cover the highest page number the
    // configuration can address — which is not ramsize/16 whenever a model maps
    // its RAM at non-contiguous page numbers.
    //
    // The 48K machine is exactly that case: three pages of RAM, but Memory maps
    // them as pages 5 (screen), 2 and 0 (Memory::Reset). A ramsize/16 bound of 3
    // walks pages 0..2 and silently drops the screen, so a 48K recording
    // restores correct registers into a blank display.
    //
    // TODO(models): this per-model knowledge belongs in the model/config layer
    // next to the port decoders, not here. When TSConf/ZX-Evo/Profi/Scorpion
    // extended paging lands, replace this with a page set published by the
    // configuration itself — see the TDD section "Per-configuration RAM pages".
    if (cfg.mem_model == MM_SPECTRUM48)
        return 6;  // pages {0, 2, 5} in use → highest index 5

    // The Next addresses 2 MB whatever its board holds (a 4 MB Issue 3 is the same to the core): the pages above 128 are not reachable
    if (cfg.mem_model == MM_NEXT)
        return static_cast<uint16_t>(std::min<uint32_t>(cfg.ramsize / (PAGE_SIZE / 1024), 128));

    // config.ramsize is in KB; each page is PAGE_SIZE = 16 KB.
    if (cfg.ramsize == 0 || cfg.ramsize > MAX_RAM_PAGES * (PAGE_SIZE / 1024))
    {
        MLOGWARNING("TimeTravelController::ResolveModelRamPages — implausible ramsize=%u KB, falling back to MAX_RAM_PAGES",
                    cfg.ramsize);
        return MAX_RAM_PAGES;
    }
    return static_cast<uint16_t>(cfg.ramsize / (PAGE_SIZE / 1024));
}

const TTDCheckpoint* TimeTravelController::GetCheckpoint(size_t idx) const
{
    if (_tip != kTTDTrunk)
    {
        // An index into the active lineage: the line holding it is the deepest one starting at or before it
        const size_t index = _engine->LineFirstCheckpoint(kTTDTrunk) + idx;
        uint32_t id = _tip;
        while (id != kTTDTrunk && index < _engine->LineFirstCheckpoint(id))
            id = _engine->LineParent(id);
        const std::vector<TTDCheckpoint>& timeline = _lines[id]->timeline;
        const size_t i = index - _engine->LineFirstCheckpoint(id);
        return i < timeline.size() ? &timeline[i] : nullptr;
    }
    const std::vector<TTDCheckpoint>& timeline = _lines.front()->timeline;
    return idx < timeline.size() ? &timeline[idx] : nullptr;
}

// ---------------------------------------------------------------------------
// Restore path (Phase 2 Item 1; parent TDD §8.1 step 2)
// ---------------------------------------------------------------------------

bool TimeTravelController::RestoreCheckpointForTesting(size_t idx)
{
    if (idx >= _line->timeline.size())
    {
        MLOGWARNING("TimeTravelController::RestoreCheckpointForTesting — idx %zu out of range (timeline size=%zu)",
                    idx, _line->timeline.size());
        return false;
    }

    // Allow any non-empty state: Recording, Detached, and Idle-with-history
    // are all valid for direct checkpoint inspection. The timeline-empty
    // check above already handles the truly-empty case.
    // Note: this test-only API is intended to be permissive so tests can
    // inspect history without first transitioning to Detached.

    if (!_context || !_memory)
    {
        MLOGWARNING("TimeTravelController::RestoreCheckpointForTesting — missing dependencies");
        return false;
    }

    RestoreCheckpointForReplay(_line->timeline[idx]);
    return true;
}

uint64_t TimeTravelController::ComputeRomSignature() const
{
    if (!_memory || !_memory->ROMBase())
        return ttd::dump::kRomSignatureUnknown;

    // Hash the whole ROM region rather than just the pages the current paging
    // happens to expose: on ProfROM machines the quadrants outside the active
    // plane are exactly what a later seek will page in, so a session recorded
    // against a different image must not compare equal.
    // The pages that are machine state (the Next's system area: the firmware loads it, TTD records it) are not the
    // ROM set: a session recorded after the boot must load into a machine that has not booted yet. Machines without
    // such pages hash the whole region as before, so their saved sessions keep their signature
    const size_t statePages = std::min<size_t>(_memory->RomStatePages(), MAX_ROM_PAGES);
    const size_t romBytes = (static_cast<size_t>(MAX_ROM_PAGES) - statePages) * PAGE_SIZE;
    const uint64_t signature = ttd::HashBytes(_memory->ROMBase() + statePages * PAGE_SIZE, romBytes);

    // Never collide with the "unknown" sentinel.
    return signature == ttd::dump::kRomSignatureUnknown ? 1u : signature;
}

bool TimeTravelController::RegisterModelPeripherals(std::string* err)
{
    // The device set is enumerated in one place (ttdmachineperipherals.cpp),
    // shared with MachineStateTransfer. On failure the registry is left empty.
    return RegisterMachinePeripherals(_context, _peripherals, _ownedPeripherals, err);
}

void TimeTravelController::ReleaseModelPeripherals()
{
    // Clear wholesale rather than unregistering piecemeal: most registered
    // devices are owned by the emulator, so there is no local list of them to
    // walk, and this manager is the only thing that ever registers anything.
    _peripherals.Clear();
    _ownedPeripherals.clear();
}

void TimeTravelController::RestoreCheckpoint(const TTDCheckpoint& cp)
{
    assert(_context && _memory);
    using PerfClock = std::chrono::steady_clock;
    auto elapsedNs = [](PerfClock::time_point from, PerfClock::time_point to) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count());
    };
    const PerfClock::time_point restoreStart = PerfClock::now();

    // The engine is the store (Phase 5, C1c): its checkpoint of this frame holds the
    // CPU, the chipset, every memory region and every device
    const int64_t engineIndex = _engine->CheckpointIndexOf({0, cp.time.frame, 0});
    const TTDEngineCheckpoint* engineCp = engineIndex >= 0 ? _engine->Checkpoint(size_t(engineIndex)) : nullptr;
    if (!engineCp)
    {
        MLOGWARNING("TimeTravelController::RestoreCheckpoint — the engine has no checkpoint of frame %llu",
                    static_cast<unsigned long long>(cp.time.frame));
        return;
    }

    const ScreenDrawHold drawHold(_context->pScreen);

    // --- CPU registers (TDD §8.1 step 2a). Host-side fields (MemIf pointers,
    // trace cursors, isDebugMode, prev_pc/m1_pc/last_branch/nextpc) are kept ---
    Z80* cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (cpu)
    {
        RestoreCpuState(engineCp->cpu, static_cast<Z80State*>(cpu));
        cpu->SetNmiPending(engineCp->cpu.nmi_pending != 0);
    }

    // --- Chipset port latches + counters (a pure field copy into emulatorState) ---
    RestoreChipsetState(engineCp->chipset, &_context->emulatorState);
    // The audio timeline jumps: the host-side post-processing (voicing, character chains) restarts
    if (_context->pSoundManager)
        _context->pSoundManager->onStateRestored();

    // The CPU's in-frame position (the frame-end overshoot), then the frame geometry
    // (frame limit, INT window) from the restored multiplier
    if (cpu)
    {
        cpu->t = GetChipsetCpuTInFrame(engineCp->chipset);
        cpu->t_l = engineCp->chipset.cpu_t_fraction;
        static_cast<Z80*>(cpu)->RecomputeFrameTiming();
    }

    // --- Every region (machine RAM, device memories), then the devices, then the
    // banks the restored latches select ---
    const PerfClock::time_point memoryStart = PerfClock::now();
    // Inside a run of replays the engine knows what its last restore left in memory: only the pieces written
    // since and those whose version differs are decoded. Anything else starts from nothing known
    const bool memoryKnown = _engineMemoryKnown && _knownMemoryDepth > 0;
    const TTDWrittenFn written = memoryKnown ? TakeWrittenSinceRestore() : TTDWrittenFn{};
    if (!memoryKnown)
    {
        _engine->ForgetMemory();
        (void)TakeWrittenSinceRestore();   // the marks so far are covered by forgetting: start counting here
    }
    _replayIssues.clear();   // this restore's own, below
    CheckEngineCheckpoint(size_t(engineIndex), false);
    SetMediaToCheckpoint(size_t(engineIndex));
    const std::vector<uint8_t>* leave = RegionsTheirDevicesRestore(size_t(engineIndex));
    const TTDRestoreResult memory = _engine->RestoreToMemory(size_t(engineIndex), written, &_lastMemoryRestore, leave);
    _engineMemoryKnown = _knownMemoryDepth > 0 && memory.Ok();
    const PerfClock::time_point devicesStart = PerfClock::now();
    const TTDRestoreResult devices =
        _engine->RestoreDevices(size_t(engineIndex), TTDRestoreContext{engineCp->position.frame, 0, true});
    if (_engineMemoryKnown)
        (void)TakeWrittenSinceRestore();   // marks the restore itself made (a device loading its state) hold the checkpoint
    // A device computed again on load that missed its recorded state (the VDAC4 ESP's replay) makes the position
    // not bit-exact: the seek's check says so (the replay path's check takes them again)
    for (const TTDRestoreIssue& issue : devices.issues)
        if (issue.kind == TTDRestoreIssueKind::ReplayDiverged)
        {
            _replayIssues.push_back(issue);
            _lastEngineCheck.Add(issue);
        }
    if (!memory.Ok() || devices.status != TTDRestoreStatus::Exact)
        MLOGWARNING("TimeTravelController::RestoreCheckpoint — engine restore of frame %llu: %s%s%s",
                    static_cast<unsigned long long>(cp.time.frame), memory.message.c_str(),
                    memory.message.empty() ? "" : "; ", devices.message.c_str());
    _memory->RestorePaging();
    ApplyBankOverrides(cp.bankOverrides);
    _shadowRescan = true;   // live memory now differs from the engine's delta base
    const PerfClock::time_point devicesEnd = PerfClock::now();

    // --- Screen: the renderer's derived state (active screen bank, border) ---
    ResyncScreenState();

    // The histories that follow time travel (the GS command log's decoder) go back to this frame's start
    _context->histories.TimeRestored();

    _perf.lastRestoreCpuChipsetNs = elapsedNs(restoreStart, memoryStart);
    _perf.lastRestoreMemoryNs = elapsedNs(memoryStart, devicesStart);
    _perf.lastRestoreDevicesNs = elapsedNs(devicesStart, devicesEnd);
    _perf.lastRestoreScreenNs = elapsedNs(devicesEnd, PerfClock::now());
}

const std::vector<uint8_t>* TimeTravelController::RegionsTheirDevicesRestore(size_t engineIndex)
{
    // A device whose load at this checkpoint writes its regions itself (the VDAC4 ESP going on from a replay
    // point, 8.4 MB) keeps the engine from decoding them first only to be overwritten
    const std::vector<TTDDeviceEntry>& entries = _engine->Devices().Entries();
    bool any = false;
    for (uint32_t i = 0; i < entries.size(); ++i)
    {
        ITTDRegionSource* source = entries[i].withoutRegions;
        if (!source || !source->TTDLoadMayRestoreRegions())
            continue;
        if (!_engine->DeviceStateForRestore(engineIndex, i, _leaveState) ||
            !source->TTDLoadRestoresRegions(_leaveState.data(), _leaveState.size()))
            continue;
        if (!any)
            _leaveRegions.assign(_engine->Regions().size(), 0);
        any = true;
        _leaveSourceRegions.clear();
        source->TTDRegions(_leaveSourceRegions);
        const std::vector<TTDRegionDesc>& regions = _engine->Regions();
        for (size_t r = 0; r < regions.size(); ++r)
            for (const TTDDeviceRegion& d : _leaveSourceRegions)
                if (regions[r].memory && d.desc.memory == regions[r].memory)
                    _leaveRegions[r] = 1;
    }
    return any ? &_leaveRegions : nullptr;
}

TTDWrittenFn TimeTravelController::TakeWrittenSinceRestore()
{
    // A device whose memory moved on without marks marks it now (the VDAC4 ESP between keyframes)
    for (ITTDRegionSource* source : _peripherals.RegionSources())
        source->TTDBeforeRestore();
    // A device that tracks writes its own way (MoonSound's wave memory) moves them into its trackers first
    for (ITTDRegionSource* source : _peripherals.RegionSources())
        source->TTDBeforeCapture();

    // Marks a peek kept are still unrestored writes: added to, not replaced
    const bool merge = _writtenHeld;
    _writtenHeld = false;
    _writtenPages.clear();
    if (_dirtyTracker)
        _dirtyTracker->CollectAndClear(_writtenPages);
    if (!merge || _writtenRamPages.size() != _modelRamPages)
        _writtenRamPages.assign(_modelRamPages, 0);
    for (const uint16_t page : _writtenPages)
        if (page < _writtenRamPages.size())
            _writtenRamPages[page] = 1;

    // Per engine region: its tracker (matched by the live memory it watches); a region no armed tracker watches
    // counts as written whole
    const std::vector<TTDRegionDesc>& regions = _engine->Regions();
    const uint8_t* ram = _memory ? _memory->RAMPageAddress(0) : nullptr;
    _writtenPieces.resize(regions.size());
    for (size_t r = 0; r < regions.size(); ++r)
    {
        std::vector<uint8_t>& marks = _writtenPieces[r];
        const TTDRegionDesc& desc = regions[r];
        if (desc.memory && desc.memory == ram)
        {
            marks.clear();   // machine RAM: by page
            continue;
        }
        const TTDDeviceRegion* watched = nullptr;
        for (const TTDDeviceRegion& d : _shadowDeviceRegions)
            if (_shadowArmed && desc.memory && d.desc.memory == desc.memory && d.tracker && !d.compareEachCapture)
                watched = &d;
        if (!watched || !merge || marks.size() != desc.pieces)
            marks.assign(desc.pieces, watched ? 0 : 1);
        if (!watched)
            continue;
        _writtenScratch.clear();
        watched->tracker->CollectAndClear(_writtenScratch);
        for (const uint32_t p : _writtenScratch)
            if (p < marks.size())
                marks[p] = 1;
    }
    return [this](uint32_t region, uint32_t piece) {
        if (region >= _writtenPieces.size())
            return true;
        const std::vector<uint8_t>& marks = _writtenPieces[region];
        if (marks.empty())
        {
            const size_t page = piece / 4;   // machine RAM: 16 KB pages of four pieces
            return page >= _writtenRamPages.size() || _writtenRamPages[page] != 0;
        }
        return piece >= marks.size() || marks[piece] != 0;
    };
}

TTDWrittenFn TimeTravelController::PeekWrittenSinceRestore()
{
    TTDWrittenFn written = TakeWrittenSinceRestore();
    _writtenHeld = true;
    return written;
}

void TimeTravelController::ResyncScreenState()
{
    if (!_context || !_context->pScreen)
        return;
    // A restore, not the machine: the mode it re-detects is no video_mode event (breakpoints never fire on a tool's
    // access)
    const bool wasToolAccess = _context->toolAccessActive;
    _context->toolAccessActive = true;

    // 1. Re-detect video mode from restored port values. InitRaster()
    //    handles all machine models: standard ZX (p7FFD), ATM (pFF77),
    //    Pentagon AlCo (pEFF7), etc. Without this, a seek to a frame with
    //    a different video mode would render with the wrong geometry.
    _context->pScreen->InitRaster();

    // 2. Sync the active screen bank from p7FFD bit 3 (bank 7 shadow vs
    //    bank 5 normal). Without this the renderer reads pixels from
    //    whichever bank was active when the previous frame ran — typically
    //    garbage after a restore that changed the paging latch.
    const uint8_t p7FFD = _context->emulatorState.p7FFD;
    const SpectrumScreenEnum screen = (p7FFD & 0b0000'1000)
                                        ? SCREEN_SHADOW   // bit 3 set → bank 7
                                        : SCREEN_NORMAL;  // bit 3 clear → bank 5
    _context->pScreen->SetActiveScreen(screen);

    // 3. Sync the border color from pFE bits 0-2.
    const uint8_t borderColor = _context->emulatorState.pFE & 0b0000'0111;
    _context->pScreen->SetBorderColor(borderColor);

    // 4. A checkpoint sits at its frame's start: the beam has drawn nothing of
    //    this frame yet, so the draw cursor restarts at 0. A stale cursor from
    //    the previous position makes the first DrawPeriod see from > to and
    //    skip the start of the frame.
    _context->pScreen->ResetPrevTstate();

    // 5. InitFrame resets the renderer's frame-local counters. No pixel
    //    decode here: a static memory decode is wrong for any frame that
    //    changes the border, attributes or screen bank mid-frame, and
    //    ComposeDisplay renders the real picture for user-facing positions.
    _context->pScreen->InitFrame();
    _context->toolAccessActive = wasToolAccess;
}

// ---------------------------------------------------------------------------
// Silent replay mode (Phase 2 Item 2; parent TDD §8.2 + Appendix C)
// ---------------------------------------------------------------------------

void TimeTravelController::FlushToEngine()
{
    if (!_engine->IsSessionOpen())
        return;
    FeedV1Events(*_engine, _line->inputJournal, _line->externalEvents, _shadowEvents, UINT64_MAX, nullptr, &_line->toolEditPayloads,
                 &_shadowFacts);
    _shadowFacts.clear();
    _shadowEvents.facts = 0;
    DrainWritesToEngine();
}

void TimeTravelController::DrainWritesToEngine()
{
    if (!_line->writeJournal || !_engine->IsSessionOpen())
        return;
    TTDWriteIndex& writes = _engine->Writes();
    for (uint64_t seq = _line->writeJournal->SeqTail(); seq < _line->writeJournal->SeqHead(); ++seq)
        writes.Append(_line->writeJournal->RecordAt(seq));
    // A frame that wrote more than the ring holds lost its oldest records:
    // the journal covers only what came after them
    if (_line->writeJournal->HasEvictedRecords())
        _journalLostUpTo = std::max(_journalLostUpTo, _line->writeJournal->OldestGlobalT());
    _line->writeJournal->Clear();   // the ring holds one frame's writes at most
    writes.SetSegments(JournalSegments());
}

std::optional<TTDExternalEvent> TimeTravelController::FirstBarrierBetween(const TTDTimePoint& from,
                                                                          const TTDTimePoint& to) const
{
    const TTDEvent* ev = nullptr;
    if (_lines.size() <= 1)
        ev = _engine->Events().FirstBarrierIn(GlobalT(from), GlobalT(to));
    else
    {
        // Branches: each lineage line's part of (from, to], oldest first. A branch holds its events from its
        // first checkpoint's start on (TimeTravelEngine::ForkAt copies the fork frame's)
        const uint64_t a = GlobalT(from), b = GlobalT(to);
        std::vector<uint32_t> chain;
        for (uint32_t id = _tip;; id = _engine->LineParent(id))
        {
            chain.push_back(id);
            if (id == kTTDTrunk || !_engine->HasLine(id))
                break;
        }
        std::reverse(chain.begin(), chain.end());
        auto startOf = [&](uint32_t id) -> uint64_t {
            const std::vector<TTDCheckpoint>& t = _lines[id]->timeline;
            return t.empty() ? 0 : GlobalT(t.front().time);
        };
        for (size_t k = 0; k < chain.size() && !ev; ++k)
        {
            const TTDEventLog* events = _engine->LineEvents(chain[k]);
            if (!events)
                continue;
            const uint64_t lo = k == 0 ? a : std::max(a, startOf(chain[k]) > 0 ? startOf(chain[k]) - 1 : 0);
            const uint64_t hi = k + 1 < chain.size() ? std::min(b, startOf(chain[k + 1]) > 0 ? startOf(chain[k + 1]) - 1 : 0) : b;
            if (lo < hi)
                ev = events->FirstBarrierIn(lo, hi);
        }
    }
    if (!ev)
        return std::nullopt;
    // As a marker (TTDExternalEvent): kind 0x0100 + TTDExternalEventKind, the reason as payload
    TTDExternalEvent out;
    out.time = TimePointAt(ev->machineTime);
    const uint16_t kind = static_cast<uint16_t>(ev->kind);
    out.kind = kind >= 0x0100 && kind < 0x0200 ? static_cast<TTDExternalEventKind>(kind - 0x0100)
                                               : TTDExternalEventKind::Other;
    if (ev->payload)
    {
        const std::vector<uint8_t>& reason = _engine->Payloads().Bytes(ev->payload);
        std::memcpy(out.reason, reason.data(), std::min(reason.size(), sizeof(out.reason) - 1));
    }
    return out;
}

void TimeTravelController::EnterReplayMode()
{
    if (_inReplayMode)
        return;  // Idempotent + nest-safe: no second hold
    // A replay while recording (a resume from the past) reads the current frame's input from the engine
    if (_state == TTDSessionState::Recording)
        FlushToEngine();

    if (!_context)
    {
        MLOGWARNING("TimeTravelController::EnterReplayMode — null _context, cannot engage replay mode");
        return;
    }

    _context->ttdReplayActive = true;
    _inReplayMode = true;
    // Nothing the replayed machine writes reaches a host file (FR-20)
    if (_context->pMediaManager)
        _context->pMediaManager->HoldHostWrites(true);
    SyncMediaReadJournal();

    // Replay runs as fast as the host goes: nothing reaches the host audio callback at all (TDD §8.2: device
    // ticks keep running, only the host boundary is held). Taken after the flag is set, so a resume reconcile
    // never sees the hold without its replay; the user's master mute is not touched
    if (_context->pSoundManager)
    {
        _replayHostHold = SoundManager::HostOutputHold(_context->pSoundManager, SoundManager::HostHoldReason::TtdReplay);
        _context->pSoundManager->beginReplayTelemetry();   // replayed spans do not count again
    }

    // The replay observers - the access probe, the frame-cache capture, the
    // dirty marks a mid-frame resume needs - live on the debug memory path.
    // The user's debug mode may have that path switched off (a recording
    // switches it back off on stop): the feature manager, the one writer of
    // debug mode, holds it on while the machine replays (the coordinator's
    // mode broadcast, M4); the feature settings stay untouched
    ttd::NoteSessionChange(_context);
    // The game's rumble stops now, not at the host's next gate poll (haptics.md §8)
    if (_context->pControllerManager)
        _context->pControllerManager->UpdateHapticHold();

    MLOGINFO("TimeTravelController::EnterReplayMode — replay mode engaged (host audio output held)");
}

void TimeTravelController::ExitReplayMode()
{
    if (!_inReplayMode)
        return;  // Idempotent

    if (!_context)
    {
        MLOGWARNING("TimeTravelController::ExitReplayMode — null _context, cannot disengage replay mode");
        return;
    }

    // The hold goes first, then the flag (see EnterReplayMode)
    _replayHostHold.Release();
    if (_context->pSoundManager)
        _context->pSoundManager->endReplayTelemetry();
    _context->ttdReplayActive = false;
    _inReplayMode = false;
    if (_context->pMediaManager)
        _context->pMediaManager->HoldHostWrites(false);
    if (_replayEngine && _replayEngine->MediaReads().GetMode() == TTDMediaJournal::Mode::Play)
        _replayEngine->MediaReads().Stop();
    if (_replayEngine && _replayEngine->BusVectors().GetMode() == TTDPortJournal::Mode::Play)
        _replayEngine->BusVectors().Stop();
    SyncMediaReadJournal();

    ttd::NoteSessionChange(_context);   // debug mode back to the feature's
    if (_context->pControllerManager)
        _context->pControllerManager->UpdateHapticHold();

    MLOGINFO("TimeTravelController::ExitReplayMode — replay mode disengaged (host audio output released)");
}

bool TimeTravelController::IsReplayActive() const
{
    return _context && _context->ttdReplayActive;
}

// ---------------------------------------------------------------------------
// Input journal (Phase 2 Item 3; parent TDD §5 row #1)
// ---------------------------------------------------------------------------

void TimeTravelController::RecordInputEvent(uint8_t key, bool pressed)
{
    // Caller (DebugKeyboardManager::PressKey/ReleaseKey) already gates on
    // IsRecording() and !IsReplayActive(). We don't double-check here.
    //
    // Derive the current TTDTimePoint. frame_counter is the frame index;
    // the intra-frame position is z80.t (the per-frame t-state counter that
    // AdjustFrameCounters resets at each boundary). Note: emulatorState.
    // t_states is only updated at frame boundaries (MainLoop::OnFrameEnd
    // does `t_states += config.frame`), so its modulo is always 0.
    if (!_context)
        return;

    const EmulatorState& st = _context->emulatorState;
    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;

    TTDInputEvent ev;
    ev.time.frame    = st.frame_counter;
    ev.time.tInFrame = z80 ? st.TtdTInFrame(z80->t) : 0;
    ev.kind          = TTDInputKind::Key;
    ev.key           = key;
    ev.pressed       = pressed;
    _line->inputJournal.Record(ev);
}

/// Current TTDTimePoint for an input mutation happening now (see RecordInputEvent)
static TTDTimePoint InputEventTimeNow(EmulatorContext* context)
{
    TTDTimePoint time;
    const EmulatorState& st = context->emulatorState;
    Z80* z80 = context->pCore ? context->pCore->GetZ80() : nullptr;
    time.frame    = st.frame_counter;
    time.tInFrame = z80 ? st.TtdTInFrame(z80->t) : 0;
    return time;
}

void TimeTravelController::RecordMouseMove(int dx, int dy)
{
    if (!_context)
        return;
    TTDInputEvent ev;
    ev.time = InputEventTimeNow(_context);
    ev.kind = TTDInputKind::MouseMove;
    ev.dx   = static_cast<int16_t>(dx);
    ev.dy   = static_cast<int16_t>(dy);
    _line->inputJournal.Record(ev);
}

void TimeTravelController::RecordMouseButtons(uint8_t activeLowMask)
{
    if (!_context)
        return;
    TTDInputEvent ev;
    ev.time       = InputEventTimeNow(_context);
    ev.kind       = TTDInputKind::MouseButtons;
    ev.buttonMask = activeLowMask;
    _line->inputJournal.Record(ev);
}

void TimeTravelController::RecordMouseWheel(int steps)
{
    if (!_context)
        return;
    TTDInputEvent ev;
    ev.time       = InputEventTimeNow(_context);
    ev.kind       = TTDInputKind::MouseWheel;
    ev.wheelSteps = static_cast<int8_t>(steps);
    _line->inputJournal.Record(ev);
}

void TimeTravelController::RecordKeyboardReset()
{
    if (!_context)
        return;
    TTDInputEvent ev;
    ev.time = InputEventTimeNow(_context);
    ev.kind = TTDInputKind::KeyboardReset;
    _line->inputJournal.Record(ev);
}

void TimeTravelController::RecordMouseCounters(uint8_t x, uint8_t y)
{
    if (!_context)
        return;
    TTDInputEvent ev;
    ev.time = InputEventTimeNow(_context);
    ev.kind = TTDInputKind::MouseCounters;
    ev.dx   = x;
    ev.dy   = y;
    _line->inputJournal.Record(ev);
}

// ---------------------------------------------------------------------------
// Input ownership (live input vs the recorded journal)
// ---------------------------------------------------------------------------

bool TimeTravelController::OwnsInput() const
{
    if (!_context)
        return false;

    // Seek / reverse-query replay: always journal-driven
    if (_context->ttdReplayActive)
        return true;

    // Seeked into the past and (possibly) running forward through it: the
    // recorded session is still being re-executed until its end
    if (_state != TTDSessionState::Detached || _line->timeline.empty())
        return false;
    return _context->emulatorState.frame_counter <= _line->timeline.back().time.frame;
}

void TimeTravelController::SetLiveInputInterceptor(std::function<bool(const TTDInputEvent&)> interceptor)
{
    std::lock_guard<std::mutex> lock(_liveInputInterceptorMutex);
    _liveInputInterceptor = std::move(interceptor);
}

bool TimeTravelController::SubmitLiveInput(const TTDInputEvent& ev)
{
    return SubmitLiveInputImpl(ev, nullptr, nullptr, 0);
}

bool TimeTravelController::SubmitLiveInput(const TTDInputEvent& ev, const TTDNetInput& net, const uint8_t* payload,
                                        uint32_t length)
{
    return SubmitLiveInputImpl(ev, &net, payload, length);
}

bool TimeTravelController::SubmitLiveInputImpl(const TTDInputEvent& ev, const TTDNetInput* net, const uint8_t* payload,
                                            uint32_t length)
{
    if (!_context || OwnsInput())
        return false;

    // A lockstep group takes plain input; network events are not shared
    // across a group and take the normal path
    if (!net)
    {
        std::lock_guard<std::mutex> lock(_liveInputInterceptorMutex);
        if (_liveInputInterceptor && _liveInputInterceptor(ev))
            return true;
    }

    // The machine lives on the emulator loop's thread: while the loop runs,
    // only that thread mutates input state - queue for its next instruction
    // boundary. Applied at once when the caller IS that thread (automation
    // sequences advanced at the frame boundary) or in synchronous mode (loop
    // not running: the caller is the only thread driving the machine).
    // A stop clears IsRunning() before the loop leaves its frame, which may still drain this queue: until it has
    // left, the input goes through the queue too (applied here, it raced the drain: TSan, a key release beside the
    // loop's press of the same key, 2026-12)
    const bool emulatorRunning = _context->pEmulator && _context->pEmulator->IsRunning();
    const bool loopRunning = emulatorRunning || (_context->pMainLoop && _context->pMainLoop->IsInRun());
    const bool onLoopThread = _context->pMainLoop && _context->pMainLoop->IsRunThread();
    if (loopRunning && !onLoopThread)
    {
        // Paused and parked: nobody else drives the machine until Resume (which waits for this), so the input is
        // applied - and journaled - now, after whatever was queued before it. The API's "applied before the
        // response" then holds on a paused machine too (pause -> mouse/keyboard -> read state)
        const auto applyParked = [&]() {
            return _context->pEmulator->RunWhileParked([&]() {
                DrainPendingLiveInput();
                ApplyLiveInput(ev, net, payload, payload ? length : 0);
                UpdateInputWorkFlag();
            });
        };
        if (applyParked())
            return true;
        // Paused, but another thread's command holds the CPU for a moment (a TTD read, a status snapshot): wait for
        // it, as RunAtCoherentMoment does. Queued, the input would wait for the resume: the machine stays paused, the
        // caller sees nothing change (host mouse buttons lost on a paused machine, 1 in thousands under load)
        if (emulatorRunning && _context->pEmulator->IsPaused())
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kParkedInputWaitMs);
            while (_context->pEmulator->IsPaused() && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (applyParked())
                    return true;
            }
        }

        {
            std::lock_guard<std::mutex> lock(_pendingInputMutex);
            PendingInput pending;
            pending.ev = ev;
            if (net)
            {
                pending.hasNet = true;
                pending.net = *net;
            }
            if (payload && length)
                pending.payload.assign(payload, payload + length);
            _pendingInput.push_back(std::move(pending));
            _pendingQueued.store(true);
        }
        _context->SetStepWork(EmulatorContext::kStepWorkTtdInput, true);
        return true;
    }

    // What a stopping loop left queued goes first, in order
    if (_pendingQueued.load())
    {
        DrainPendingLiveInput();
        UpdateInputWorkFlag();
    }
    ApplyLiveInput(ev, net, payload, payload ? length : 0);
    return true;
}

TimeTravelController::MachineTaskResult TimeTravelController::SubmitMachineTask(std::function<void()> task)
{
    if (!_context || !task || OwnsInput())
        return MachineTaskResult::Refused;

    // The same hand-off as SubmitLiveInput
    const bool loopRunning = (_context->pEmulator && _context->pEmulator->IsRunning()) ||
                             (_context->pMainLoop && _context->pMainLoop->IsInRun());
    const bool onLoopThread = _context->pMainLoop && _context->pMainLoop->IsRunThread();
    if (loopRunning && !onLoopThread)
    {
        {
            std::lock_guard<std::mutex> lock(_pendingInputMutex);
            _pendingTasks.push_back(std::move(task));
            _pendingQueued.store(true);
        }
        _context->SetStepWork(EmulatorContext::kStepWorkTtdInput, true);
        return MachineTaskResult::Queued;
    }

    task();
    return MachineTaskResult::RanNow;
}

void TimeTravelController::ApplyLiveInput(TTDInputEvent ev, const TTDNetInput* net, const uint8_t* payload,
                                       uint32_t length)
{
    // Journal BEFORE applying: the entry's time point is the moment of mutation
    TTDNetInput applied;
    if (net)
    {
        applied = *net;
        applied.payloadLength = payload ? length : 0;
    }
    if (_state == TTDSessionState::Recording)
    {
        ev.time = InputEventTimeNow(_context);
        if (net)
        {
            _line->inputJournal.Record(ev, applied, payload, applied.payloadLength);
            applied.journalIndex = static_cast<uint32_t>(_line->inputJournal.NetInputs().size());
            applied.payloadOffset = _line->inputJournal.NetInputs().back().payloadOffset;
        }
        else
        {
            _line->inputJournal.Record(ev);
        }
    }
    ApplyInputEvent(ev, InputDevicesOf(_context), net ? &applied : nullptr, payload);
}

// The records of a tool edit's payload (BeginToolEdit / EndToolEdit, RecordScriptEdit, RecordCardEdits)
namespace
{
enum : uint8_t
{
    kEditRamPage = 1,
    kEditRegionPiece = 2,
    kEditDeviceState = 3,
    kEditCpu = 4,
    kEditChipset = 5,
    kEditClock = 6,
    kEditBanks = 7,
    kEditDeviceStateAt = 8,   ///< a device state by its index in the session's device table (D23; kind 3: by legacy id)
    kEditCpuBytes = 9,        ///< bytes through the CPU's view (RecordScriptEdit)
    kEditCardEdit = 10,       ///< a card hook's write (RecordCardEdits): id cpu | kind << 8, index the address,
                              ///< bytes the frame (8), the card time (8), the edit's bytes
};
void PutEditRecord(std::vector<uint8_t>& out, uint8_t kind, uint16_t id, uint32_t index, const uint8_t* bytes,
                   uint32_t length)
{
    const size_t at = out.size();
    out.resize(at + 11 + length);
    out[at] = kind;
    std::memcpy(out.data() + at + 1, &id, 2);
    std::memcpy(out.data() + at + 3, &index, 4);
    std::memcpy(out.data() + at + 7, &length, 4);
    std::memcpy(out.data() + at + 11, bytes, length);
}
}  // namespace

void TimeTravelController::ServiceInput()
{
    if (!_context)
        return;

    // The machine runs from a card position: the card back as the main CPU's boundary had it (gs-debugger design
    // §8), so the main CPU finishes its instruction with the card behind it, as recorded
    if (_cardStand && !_inReplayMode)
        LeaveCardStand();

    // 0. Running forward through a paused recording: at the paused end, the
    // recording goes on (D8). Not inside a seek's own replay
    if (_recordingPaused && _state == TTDSessionState::Detached && !_inReplayMode &&
        !(CurrentPosition() < _pausedEnd))
    {
        ContinueRecordingAt(_pausedEnd);
        return;
    }

    // 1. Journal playback: every event due at or before the current machine time
    if (_inputPlaybackArmed && _replayEngine)
    {
        // Phase 3 A/B: the engine's event log (input kinds; network bytes from its payloads)
        const TTDTimePoint now = InputEventTimeNow(_context);
        if (now.frame != _inputStartFrame)
        {
            _inputStartFrame = now.frame;
            _inputFrameKnown = _replayEngine->Frames().Start(now.frame, _inputFrameStart);
        }
        const TTDMachineTime start = _inputFrameStart;
        const TTDEventLog& log = _replayEngine->Events();
        if (now.frame != _cardEditFrame)
            DeliverCardEdits(now.frame);
        if (_inputFrameKnown)
            while (_engineEventCursor < log.Count() && log.At(_engineEventCursor).machineTime <= start + now.tInFrame)
            {
                const TTDEvent& ev = log.At(_engineEventCursor++);
                if (ev.kind == TTDEventKind::DebuggerEdit && TTDEventLog::RoleOf(ev) == TTDEventRole::Input)
                {
                    // A card's edits went to its target at the frame's start (DeliverCardEdits)
                    const std::vector<uint8_t>& payload = _replayEngine->Payloads().Bytes(ev.payload);
                    if (payload.empty() || payload[0] != kEditCardEdit)
                        ApplyToolEdit(payload);
                    continue;
                }
                if (!IsInputKind(ev.kind))
                    continue;
                TTDInputEvent in;
                TTDEventLog::ToInput(ev, in);
                TTDNetInput net;
                const bool isNet = HasNetRecord(in.kind);
                if (isNet)
                {
                    TTDEventLog::UnpackNet(ev, net);
                    net.payloadLength = static_cast<uint32_t>(_replayEngine->Payloads().Bytes(ev.payload).size());
                    // The input journal's record of the same bytes (both hold the session's inputs in
                    // order): a device keeps its number, not the bytes, and a restore reads them there
                    const auto& journalEvents = _line->inputJournal.Events();
                    while (_line->inputCursor < journalEvents.size() && !HasNetRecord(journalEvents[_line->inputCursor].kind))
                        ++_line->inputCursor;
                    if (_line->inputCursor < journalEvents.size())
                    {
                        if (const TTDNetInput* recorded = _line->inputJournal.NetOf(journalEvents[_line->inputCursor]))
                        {
                            net.journalIndex = journalEvents[_line->inputCursor].netIndex;
                            net.payloadOffset = recorded->payloadOffset;
                        }
                        ++_line->inputCursor;
                    }
                }
                ApplyInputEvent(in, InputDevicesOf(_context), isNet ? &net : nullptr,
                                isNet && net.payloadLength ? _replayEngine->Payloads().Bytes(ev.payload).data() : nullptr);
            }
        if (_engineEventCursor >= log.Count())
            _inputPlaybackArmed = false;
    }
    else if (_inputPlaybackArmed)
    {
        const TTDTimePoint now = InputEventTimeNow(_context);
        const auto& events = _line->inputJournal.Events();
        while (_line->inputCursor < events.size() && !(now < events[_line->inputCursor].time))
        {
            const TTDInputEvent& ev = events[_line->inputCursor];
            const TTDNetInput* net = _line->inputJournal.NetOf(ev);
            ApplyInputEvent(ev, InputDevicesOf(_context), net, net ? _line->inputJournal.PayloadOf(*net) : nullptr);
            ++_line->inputCursor;
        }
        if (_line->inputCursor >= events.size())
            _inputPlaybackArmed = false;
    }

    // Nothing queued (the common case while a journal plays): no mutex on this instruction
    if (_pendingQueued.load())
    {
        // 2. Live input queued by other threads: applied (and journaled) here, or
        //    dropped when the journal took over input while it waited
        DrainPendingLiveInput();

        // 3. Machine tasks queued by other threads (SubmitMachineTask), dropped
        //    like live input when the journal took over while they waited
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard<std::mutex> lock(_pendingInputMutex);
            tasks.swap(_pendingTasks);
            _pendingQueued.store(!_pendingInput.empty());
        }
        if (!tasks.empty() && !OwnsInput())
        {
            for (auto& task : tasks)
                task();
        }
    }

    UpdateInputWorkFlag();
}

void TimeTravelController::DrainPendingLiveInput()
{
    std::vector<PendingInput> pending;
    {
        std::lock_guard<std::mutex> lock(_pendingInputMutex);
        pending.swap(_pendingInput);
        _pendingQueued.store(!_pendingTasks.empty());
    }
    if (!pending.empty() && !OwnsInput())
    {
        for (const PendingInput& p : pending)
            ApplyLiveInput(p.ev, p.hasNet ? &p.net : nullptr, p.payload.empty() ? nullptr : p.payload.data(),
                           static_cast<uint32_t>(p.payload.size()));
    }
}

uint32_t TimeTravelController::InputIdleLimit() const
{
    // Journal playback only: live input and the watch for a paused recording's end act at every boundary
    if (!_context || _pendingQueued.load() || (_recordingPaused && _state == TTDSessionState::Detached) || _cardStand)
        return 0;
    if (!_inputPlaybackArmed || !_replayEngine)
        return UINT32_MAX;
    // ServiceInput looked this frame up (its start, the card edits) at the frame's first instruction
    const TTDTimePoint now = InputEventTimeNow(_context);
    if (now.frame != _inputStartFrame || now.frame != _cardEditFrame || !_inputFrameKnown)
        return 0;
    // The next event of any kind: ServiceInput takes it at the first boundary at or past its time
    const TTDEventLog& log = _replayEngine->Events();
    if (_engineEventCursor >= log.Count())
        return UINT32_MAX;
    const TTDMachineTime due = log.At(_engineEventCursor).machineTime;
    if (due <= _inputFrameStart + now.tInFrame)
        return 0;
    const uint64_t perT = std::max<uint32_t>(1, _context->emulatorState.TtdUnitsPerTState());
    const uint64_t dueT = (due - _inputFrameStart + perT - 1) / perT;
    return dueT < UINT32_MAX ? static_cast<uint32_t>(dueT) : UINT32_MAX;
}

void TimeTravelController::UpdateInputWorkFlag()
{
    if (!_context)
        return;

    // A paused recording is watched for the moment execution reaches where it paused
    const bool watchPausedEnd = _recordingPaused && _state == TTDSessionState::Detached;
    // A card position is left at the first instruction the machine runs from it (ServiceInput)
    const bool work = _inputPlaybackArmed || _pendingQueued.load() || watchPausedEnd || _cardStand != nullptr;
    _context->SetStepWork(EmulatorContext::kStepWorkTtdInput, work);
    // A producer that queued between the load and the clear set the flag before it: set it again
    if (!work && _pendingQueued.load())
        _context->SetStepWork(EmulatorContext::kStepWorkTtdInput, true);
}

void TimeTravelController::ArmInputPlayback()
{
    if (!_context)
        return;

    // Events stamped with exactly the restored time were applied after the
    // checkpoint was captured, before the next instruction: the cursor starts
    // at them and the first step applies them (Z80::StepInstruction)
    _line->inputCursor = _line->inputJournal.FirstIndexAtOrAfter(InputEventTimeNow(_context));
    _inputPlaybackArmed = _line->inputCursor < _line->inputJournal.Size();
    _inputStartFrame = UINT64_MAX;   // the engine (or its frame table) may be another one now
    if (_replayEngine)
    {
        const TTDTimePoint now = InputEventTimeNow(_context);
        TTDMachineTime start = 0;
        _replayEngine->Frames().Start(now.frame, start);
        _engineEventCursor = _replayEngine->Events().CursorAt(start + now.tInFrame);
        _inputPlaybackArmed = _engineEventCursor < _replayEngine->Events().Count();
    }
    _cardEditFrame = UINT64_MAX;
    UpdateInputWorkFlag();
}

void TimeTravelController::DisarmInputPlayback()
{
    _inputPlaybackArmed = false;
    _line->inputCursor = 0;
    _inputStartFrame = UINT64_MAX;
    if (_cardEditFrame != UINT64_MAX)
        DeliverCardEdits(UINT64_MAX);
    UpdateInputWorkFlag();
}

void TimeTravelController::OnMachineReset()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _cardStand.reset();   // the reset replaced the card's state
    DisarmInputPlayback();
    if (_replayEngine && (_replayEngine->BusReads().GetMode() == TTDPortJournal::Mode::Play ||
                          _replayEngine->BusWrites().GetMode() == TTDPortJournal::Mode::Play))
    {
        // Off the recorded history: I/O is live again
        _replayEngine->BusReadsMutable().Stop();
        _replayEngine->BusWritesMutable().Stop();
        SyncPortJournalHook();
    }
    if (_state == TTDSessionState::Detached)
    {
        // The machine no longer sits on the recorded timeline (which is
        // kept): back to Idle-with-history, live input allowed
        SetState(TTDSessionState::Idle);
    }
}

void TimeTravelController::RestoreCheckpointForReplay(const TTDCheckpoint& cp)
{
    // A replay reads the journals of the line that holds the checkpoint (a query walking the lineage)
    if (_lines.size() > 1)
    {
        auto holds = [&](const ControllerLine& line) {
            return !line.timeline.empty() && &cp >= line.timeline.data() && &cp < line.timeline.data() + line.timeline.size();
        };
        if (!holds(*_line))
            for (uint32_t id = 0; id < _lines.size(); ++id)
                if (_lines[id] && holds(*_lines[id]))
                {
                    ViewBranch(id);
                    break;
                }
    }
    RestoreCheckpoint(cp);
    ArmInputPlayback();
    // A medium that came in after this checkpoint is not there for its device until the replay reaches it (M3)
    if (_context && _context->pMediaManager)
        _context->pMediaManager->FollowReplay();

    // The CPU replays the recorded IN results from the engine's bus journals,
    // from its checkpoint's cursors; the live devices still answer, and a
    // differing answer is counted, not used
    const int64_t index = _replayEngine->CheckpointIndexOf({0, cp.time.frame, 0});
    if (index >= 0 && _portJournalRecorded)
    {
        const TTDEngineCheckpoint* ecp = _replayEngine->Checkpoint(size_t(index));
        _replayEngine->PlayBus(ecp->busReadCursor, ecp->busWriteCursor, ecp->busVectorCursor);
        _replayEngine->MediaReads().StartPlayback(ecp->mediaReadCursor);
        _context->ttdPortReads = _replayEngine->BusReadsForPlayback();
        _context->ttdPortWrites = _replayEngine->BusWritesForPlayback();
    }
    else
        SyncPortJournalHook();
    // In a replay the media take their sector reads from the journal just started: EnterReplayMode bound the media
    // manager before any playback ran, so a replay read the live images (a session loaded with another card, or the
    // same folder card with other file dates, replayed different sectors; a ZX Next boot from its folder card).
    // Outside a replay the binding stays as the session state set it
    if (_inReplayMode)
        SyncMediaReadJournal();
}

void TimeTravelController::DropPortJournal(const char* reason)
{
    if (!_portJournalValid && !_portJournalRecorded)
        return;
    _portJournalRecorded = false;
    MLOGWARNING("TimeTravelController — port journals dropped: %s; replay reads the live devices again", reason);
    // The records before the gap stay in the engine (a replay does not play them: _portJournalRecorded)
    StopBusRecording();
    _portJournalValid = false;
    _portJournalOffReason = reason;
    SyncPortJournalHook();
}

void TimeTravelController::SyncPortJournalHook()
{
    if (!_context)
        return;
    // Recording: into the recording engine's bus journals (as sector reads and vectors: SyncMediaReadJournal)
    TimeTravelEngine* engine = _state == TTDSessionState::Recording && _portJournalRecorded && _shadowEngine &&
                                       _shadowEngine->IsSessionOpen()
                                   ? _shadowEngine
                                   : nullptr;
    TTDPortJournal* reads = engine ? &engine->BusReadsMutable() : nullptr;
    TTDPortJournal* writes = engine ? &engine->BusWritesMutable() : nullptr;
    _context->ttdPortReads = reads && reads->GetMode() == TTDPortJournal::Mode::Record ? reads : nullptr;
    _context->ttdPortWrites = writes && writes->GetMode() == TTDPortJournal::Mode::Record ? writes : nullptr;
}

void TimeTravelController::ResumeBusRecording()
{
    if (!_portJournalRecorded || !_shadowEngine || !_shadowEngine->IsSessionOpen())
        return;
    // Appended at the journals' ends: a replay may have left them playing or off
    _shadowEngine->BusReadsMutable().StartRecording();
    _shadowEngine->BusWritesMutable().StartRecording();
}

void TimeTravelController::StopBusRecording()
{
    if (!_shadowEngine)
        return;
    for (TTDPortJournal* j : {&_shadowEngine->BusReadsMutable(), &_shadowEngine->BusWritesMutable()})
        if (j->GetMode() == TTDPortJournal::Mode::Record)
            j->Stop();
}

TTDPortSearchResult TimeTravelController::SearchPortEvents(const TTDPortQuery& q) const
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    if (!_portJournalValid)
    {
        TTDPortSearchResult result;
        result.error = "the session has no port journal" +
                       (_portJournalOffReason.empty() ? std::string() : " (" + _portJournalOffReason + ")");
        return result;
    }
    // A recording that is running appends to the journals from the emulation
    // thread; paused (or replaying) they only grow on that thread's next step
    Emulator* emu = _context ? _context->pEmulator : nullptr;
    // Recording, the journals grow on whichever thread runs the machine (its loop or a direct run): read them with
    // the CPU held
    std::optional<Emulator::CpuHold> cpuHold;
    if (_state == TTDSessionState::Recording && emu)
    {
        cpuHold.emplace(*emu, "ttd port search");
        if (!cpuHold->Held())
        {
            TTDPortSearchResult result;
            result.error = "the recording is busy writing the journals (a long run): pause the emulator, or try again when the run ends";
            return result;
        }
    }
    // The engine's bus journals: recorded straight into (the current frame
    // too), or the loaded session's
    return ttd::SearchPortEvents(_engine->BusReads(), _engine->BusWrites(), q);
}

std::vector<TTDPortContext> TimeTravelController::PortAccessContexts(const std::vector<TTDPortHit>& hits)
{
    std::vector<TTDPortContext> contexts(hits.size());
    if (hits.empty())
        return contexts;
    // Replays and puts the machine back: an operation that changes it
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    Memory* memory = _context ? _context->pMemory : nullptr;
    Z80* z80 = _context && _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (_line->timeline.empty() || !memory || !z80 || !_context->pEmulator)
    {
        for (TTDPortContext& c : contexts)
            c.error = "no recorded history";
        return contexts;
    }

    // For each access its instruction's M1: the last one at its PC among those just before it (an IN / OUT
    // instruction is far shorter than the window). The enumeration replays under its own replay mode, so the
    // seeks and reads follow in one replay of their own; the machine is put back verbatim at the end
    const TTDSessionState stateBefore = _state;
    SaveLiveState(_liveSnapshot);
    const uint64_t window = std::max<uint64_t>(256, FrameSpan() / 16);
    std::vector<TTDM1Record> m1s;
    TTDExternalEvent barrier;
    std::vector<std::optional<uint64_t>> m1At(hits.size());
    for (size_t i = 0; i < hits.size(); ++i)
    {
        const TTDPortRecord& record = hits[i].record;
        const uint64_t accessT = GlobalT(TTDTimePoint{record.frame, record.tInFrame});
        const EnumerateResult found =
            EnumerateM1InRange(accessT > window ? accessT - window : 0, accessT + 1, m1s, &barrier);
        for (const TTDM1Record& m1 : m1s)
            if (m1.pc == record.pc && m1.globalT <= accessT)
                m1At[i] = m1.globalT;
        if (!m1At[i])
            contexts[i].error = found.barrier ? "a replay barrier (" + std::string(barrier.reason) + ") at frame " +
                                                    std::to_string(barrier.time.frame) + " stands before the access"
                                              : "the instruction's M1 was not found before the access";
    }
    ReplayModeScope replay(*this);
    for (size_t i = 0; i < hits.size(); ++i)
    {
        if (!m1At[i])
            continue;
        TTDPortContext& c = contexts[i];
        const TTDTimePoint at = TimePointAt(*m1At[i]);
        TTDSeekResult seek;
        if (!SeekToInternal(at, &seek) || !seek.reached || !(seek.arrivedAt == at))
        {
            c.error = "the replay could not reach the instruction";
            continue;
        }
        c.at = at;
        c.cpu = CaptureCpuState(*static_cast<const Z80State*>(z80));
        c.stackTop = static_cast<uint16_t>(memory->DirectReadFromZ80Memory(c.cpu.sp) |
                                           memory->DirectReadFromZ80Memory(static_cast<uint16_t>(c.cpu.sp + 1)) << 8);
        c.ok = true;
    }
    RestoreLiveState(_liveSnapshot);
    replay.Exit();
    SetState(stateBefore);
    return contexts;
}

// ---------------------------------------------------------------------------
// External-event markers (Phase 2 Item 6; parent TDD §5.1)
// ---------------------------------------------------------------------------

// A tool edit's bytes, as records: kind u8, id u16, index u32, length u32, bytes.
// Kinds: 1 a machine RAM page (index = page), 2 a device-memory piece (id =
// TTDRegionId, index = piece), 3 a device's whole state (id = legacy id), 4 the
// CPU (TTDCpuState), 5 the chipset latches (TTDChipsetState; its counters are
// the machine time and stay as they are, the paging is decoded from it), 6 the
// CPU time the edit spent (a fast loader's trap: u32, Z80::tt units), 7 the
// debugger-forced RAM windows 1/2 (TTDBankOverrides; applied after the banks),
// 8 a device state by its table index, 9 bytes written through the CPU's view
// (a logic callback: index = the first address, written in order as a tool's
// poke writes them; the replay reaches the same paging, so they land alike)

void TimeTravelController::BeginToolEdit()
{
    // In the recorded past (a paused or a stopped recording, the machine at a
    // point of it or replaying it): the recording goes on from here and records
    // the edit. At the active branch's end that continues it (D8: an edit at the
    // paused point is the next thing in it); before the end a branch forks here,
    // the old future stays (TTD branches §4.5)
    if (_state == TTDSessionState::Detached && !_line->timeline.empty() && !_inReplayMode)
    {
        if (!_nextBranchMetaSet)
        {
            TTDBranchMeta meta;
            meta.reason = "edit";
            SetNextBranchMeta(std::move(meta));
        }
        const TTDTimePoint here = CurrentPosition();
        ContinueRecordingAt(_recordingPaused && here == _pausedEnd ? _pausedEnd : here);
        _nextBranchMetaSet = false;   // not taken when it continued at the end
    }
    _toolEditBefore.clear();
    _toolEditOpen = _state == TTDSessionState::Recording;
    if (!_toolEditOpen)
        return;
    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    _toolEditAt = {_context->emulatorState.frame_counter, TInFrameNow()};
    _toolEditTt = z80 ? z80->tt : 0;
    const std::vector<TTDRegistryEntry>& entries = _peripherals.Entries();
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].device && entries[i].device->TTDStateSize() != 0)
            entries[i].device->TTDSaveStateTo(_toolEditBefore[i]);
}

void TimeTravelController::EndToolEdit(const char* source)
{
    // No source: the edit did not happen (a fast loader's trap declined)
    if (!_toolEditOpen || _state != TTDSessionState::Recording || !source)
    {
        _toolEditOpen = false;
        _toolEditBefore.clear();
        return;
    }
    _toolEditOpen = false;

    // Everything written since the last checkpoint, whole: the RAM pages and
    // device-memory pieces marked dirty (the edit's among them) and every
    // device state the edit changed. A replay reaches the edit with the same
    // contents as when recording, so writing these is the state after it
    std::vector<uint8_t> payload;
    if (_dirtyTracker && _memory)
        for (uint16_t page = 0; page < _modelRamPages; ++page)
            if (_dirtyTracker->IsDirty(page))
                PutEditRecord(payload, kEditRamPage, 0, page, _memory->RAMPageAddress(page), 0x4000);
    std::vector<TTDDeviceRegion> regions;
    _peripherals.CollectRegions(regions);
    for (const TTDDeviceRegion& r : regions)
    {
        if (!r.desc.memory)
            continue;
        for (uint32_t p = 0; p < r.desc.pieces; ++p)
        {
            if (r.tracker && !r.compareEachCapture && !r.tracker->IsDirty(p))
                continue;
            const size_t offset = size_t(p) * kTTDPieceSize;
            const uint32_t length = static_cast<uint32_t>(std::min<size_t>(kTTDPieceSize, r.desc.bytes - offset));
            PutEditRecord(payload, kEditRegionPiece, static_cast<uint16_t>(r.desc.id), p, r.desc.memory + offset, length);
        }
    }
    std::vector<uint8_t> after;
    const std::vector<TTDRegistryEntry>& entries = _peripherals.Entries();
    MapShadowEntries();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        TTDSerializable* device = entries[i].device;
        if (!device || device->TTDStateSize() == 0 || _shadowEntryDevice[i] < 0)
            continue;
        device->TTDSaveStateTo(after);
        const auto it = _toolEditBefore.find(i);
        if (it == _toolEditBefore.end() || it->second != after)
            PutEditRecord(payload, kEditDeviceStateAt, static_cast<uint16_t>(_shadowEntryDevice[i]), 0, after.data(),
                          static_cast<uint32_t>(after.size()));
    }
    _toolEditBefore.clear();
    // The CPU and the chipset latches as the edit left them (a debugger sets registers and paging)
    if (Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr)
    {
        const TTDCpuState cpu = CaptureCpuState(*static_cast<const Z80State*>(z80));
        PutEditRecord(payload, kEditCpu, 0, 0, reinterpret_cast<const uint8_t*>(&cpu), sizeof(cpu));
        const TTDChipsetState chipset =
            CaptureChipsetState(_context->emulatorState, static_cast<uint32_t>(z80->t));
        PutEditRecord(payload, kEditChipset, 0, 0, reinterpret_cast<const uint8_t*>(&chipset), sizeof(chipset));
        TTDBankOverrides banks;
        CaptureBankOverrides(banks);
        PutEditRecord(payload, kEditBanks, 0, 0, reinterpret_cast<const uint8_t*>(&banks), sizeof(banks));
        // A trap runs its effect in no time steps: the replay advances the clock as it did, last
        if (const uint32_t spent = z80->tt - _toolEditTt)
            PutEditRecord(payload, kEditClock, 0, 0, reinterpret_cast<const uint8_t*>(&spent), sizeof(spent));
    }

    // The event sits where the edit began: a replay applies it before the
    // instruction that starts there, as the trap stood in for it
    const size_t before = _line->externalEvents.Size();
    RecordExternalEventAt(TTDExternalEventKind::DebuggerEdit, source, _toolEditAt);
    if (_line->externalEvents.Size() > before)
        _line->toolEditPayloads[_line->externalEvents.Size() - 1] = std::move(payload);
}

void TimeTravelController::RecordScriptEdit(const char* source, const std::vector<std::pair<uint16_t, uint8_t>>& pokes,
                                            bool cpu)
{
    if (_state != TTDSessionState::Recording || !_context)
        return;
    // Only what the callback wrote: the replay reaches this boundary with the machine as it was, so the same writes
    // leave it as the callback did. Runs of consecutive addresses go as one record
    std::vector<uint8_t> payload;
    std::vector<uint8_t> run;
    uint16_t runStart = 0;
    auto flush = [&]() {
        if (!run.empty())
            PutEditRecord(payload, kEditCpuBytes, 0, runStart, run.data(), static_cast<uint32_t>(run.size()));
        run.clear();
    };
    for (const auto& [address, value] : pokes)
    {
        if (run.empty() || address != static_cast<uint16_t>(runStart + run.size()) || address == 0)
        {
            flush();
            runStart = address;
        }
        run.push_back(value);
    }
    flush();
    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (cpu && z80)
    {
        const TTDCpuState state = CaptureCpuState(*static_cast<const Z80State*>(z80));
        PutEditRecord(payload, kEditCpu, 0, 0, reinterpret_cast<const uint8_t*>(&state), sizeof(state));
    }
    if (payload.empty())
        return;
    const size_t before = _line->externalEvents.Size();
    RecordExternalEventAt(TTDExternalEventKind::DebuggerEdit, source,
                          {_context->emulatorState.frame_counter, TInFrameNow()});
    if (_line->externalEvents.Size() > before)
        _line->toolEditPayloads[_line->externalEvents.Size() - 1] = std::move(payload);
}

void TimeTravelController::RecordCardEdits(const char* source, const std::vector<TTDCardEdit>& edits)
{
    if (_state != TTDSessionState::Recording || !_context || edits.empty())
        return;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> bytes;
    for (const TTDCardEdit& edit : edits)
    {
        bytes.resize(16 + edit.bytes.size());
        std::memcpy(bytes.data(), &edit.frame, 8);
        std::memcpy(bytes.data() + 8, &edit.at, 8);
        if (!edit.bytes.empty())
            std::memcpy(bytes.data() + 16, edit.bytes.data(), edit.bytes.size());
        PutEditRecord(payload, kEditCardEdit, static_cast<uint16_t>(edit.cpu | (edit.kind << 8)), edit.address,
                      bytes.data(), static_cast<uint32_t>(bytes.size()));
    }
    const size_t before = _line->externalEvents.Size();
    RecordExternalEventAt(TTDExternalEventKind::DebuggerEdit, source,
                          {_context->emulatorState.frame_counter, TInFrameNow()});
    if (_line->externalEvents.Size() > before)
        _line->toolEditPayloads[_line->externalEvents.Size() - 1] = std::move(payload);
}

void TimeTravelController::DeliverCardEdits(uint64_t frame, bool fromFrameStart)
{
    _cardEditFrame = frame;
    DebugManager* debug = _context ? _context->pDebugManager : nullptr;
    if (!debug)
        return;
    GSCardTarget* targets[] = {debug->GetCardTarget(DebugCpuId::GS), debug->GetCardTarget(DebugCpuId::MultiSoundGS)};
    for (GSCardTarget* target : targets)
        if (target)
            target->ClearReplayEdits();
    // The frame's edits sit at the main CPU's positions in it, the frame-end catch-up's just past its end: two
    // frames of events from the cursor on hold them all
    TTDMachineTime start = 0;
    if (frame != UINT64_MAX && _replayEngine && _replayEngine->Frames().Start(frame, start))
    {
        const TTDEventLog& log = _replayEngine->Events();
        const TTDMachineTime end = start + 2 * static_cast<TTDMachineTime>(FrameSpan());
        const size_t from = fromFrameStart ? log.CursorAt(start) : _engineEventCursor;
        for (size_t i = from; i < log.Count() && log.At(i).machineTime < end; ++i)
        {
            const TTDEvent& ev = log.At(i);
            if (ev.kind != TTDEventKind::DebuggerEdit || TTDEventLog::RoleOf(ev) != TTDEventRole::Input)
                continue;
            const std::vector<uint8_t>& payload = _replayEngine->Payloads().Bytes(ev.payload);
            size_t at = 0;
            while (at + 11 + 16 <= payload.size() && payload[at] == kEditCardEdit)
            {
                uint16_t id = 0;
                uint32_t index = 0, length = 0;
                std::memcpy(&id, payload.data() + at + 1, 2);
                std::memcpy(&index, payload.data() + at + 3, 4);
                std::memcpy(&length, payload.data() + at + 7, 4);
                const uint8_t* bytes = payload.data() + at + 11;
                at += 11 + length;
                if (at > payload.size() || length < 16)
                    break;
                TTDCardEdit edit;
                edit.cpu = static_cast<uint8_t>(id & 0xFF);
                edit.kind = static_cast<TTDCardEdit::Kind>(id >> 8);
                std::memcpy(&edit.frame, bytes, 8);
                std::memcpy(&edit.at, bytes + 8, 8);
                edit.address = static_cast<uint16_t>(index);
                edit.bytes.assign(bytes + 16, bytes + length);
                if (edit.frame != frame)
                    continue;
                if (GSCardTarget* target = debug->GetCardTarget(static_cast<DebugCpuId>(edit.cpu)))
                {
                    _engineMemoryKnown = false;   // the target writes the card's memory past the trackers
                    target->AddReplayEdit(std::move(edit));
                }
            }
        }
    }
    for (GSCardTarget* target : targets)
        if (target)
            target->CommitReplayEdits();
}

void TimeTravelController::ApplyToolEdit(const std::vector<uint8_t>& payload)
{
    _engineMemoryKnown = false;   // the edit writes memory past the trackers
    std::vector<TTDRegionDesc> regions = LiveRegions();
    TTDBankOverrides banks;
    bool haveBanks = false;
    // The page images' changed bytes, reported once the edit's own paging is in place (its banks record follows
    // the pages): the observer sees them where the CPU sees them after the edit
    struct PageWrite
    {
        uint16_t page;
        uint16_t offset;
        uint8_t value;
    };
    std::vector<PageWrite> pageWrites;
    size_t at = 0;
    while (at + 11 <= payload.size())
    {
        const uint8_t kind = payload[at];
        uint16_t id = 0;
        uint32_t index = 0, length = 0;
        std::memcpy(&id, payload.data() + at + 1, 2);
        std::memcpy(&index, payload.data() + at + 3, 4);
        std::memcpy(&length, payload.data() + at + 7, 4);
        const uint8_t* bytes = payload.data() + at + 11;
        at += 11 + length;
        if (at > payload.size())
            break;
        if (kind == kEditRamPage && _memory && index < _modelRamPages && length == 0x4000)
        {
            uint8_t* page = _memory->RAMPageAddress(static_cast<uint16_t>(index));
            if (_editWriteObserver)
                for (uint32_t k = 0; k < length; ++k)
                    if (page[k] != bytes[k])
                        pageWrites.push_back({static_cast<uint16_t>(index), static_cast<uint16_t>(k), bytes[k]});
            std::memcpy(page, bytes, length);
        }
        else if (kind == kEditRegionPiece)
        {
            for (const TTDRegionDesc& r : regions)
                if (static_cast<uint16_t>(r.id) == id && r.memory && size_t(index) * kTTDPieceSize + length <= r.bytes)
                    std::memcpy(r.memory + size_t(index) * kTTDPieceSize, bytes, length);
        }
        else if (kind == kEditDeviceState || kind == kEditDeviceStateAt)
        {
            // Kind 3 (sessions before D23) names the device by its legacy id; kind 8 by its index in the session's
            // device table, bound to this machine's device
            TTDSerializable* device = nullptr;
            if (kind == kEditDeviceState)
                device = id <= 0xFF ? _peripherals.FindLegacy(static_cast<uint8_t>(id)) : nullptr;
            else if (_replayEngine && id < _replayEngine->Devices().Entries().size())
                device = _replayEngine->Devices().Entries()[id].device;
            if (device && (device->TTDStateSize() == length || device->TTDVariableSize()))
                device->TTDLoadState(bytes);
        }
        else if (kind == kEditCpu && length == sizeof(TTDCpuState) && _context && _context->pCore)
        {
            TTDCpuState cpu;
            std::memcpy(&cpu, bytes, sizeof(cpu));
            RestoreCpuState(cpu, static_cast<Z80State*>(_context->pCore->GetZ80()));
        }
        else if (kind == kEditChipset && length == sizeof(TTDChipsetState) && _context)
        {
            TTDChipsetState chipset;
            std::memcpy(&chipset, bytes, sizeof(chipset));
            EmulatorState& st = _context->emulatorState;
            chipset.t_states = st.t_states;           // the machine time is not part of an edit
            chipset.frame_counter = st.frame_counter;
            RestoreChipsetState(chipset, &st);
        }
        else if (kind == kEditCpuBytes && _memory)
        {
            for (uint32_t k = 0; k < length; ++k)
            {
                if (_editWriteObserver)
                    _editWriteObserver(static_cast<uint16_t>(index + k), bytes[k]);
                _memory->ToolWriteToZ80Memory(static_cast<uint16_t>(index + k), bytes[k]);
            }
        }
        else if (kind == kEditBanks && length == sizeof(TTDBankOverrides))
        {
            std::memcpy(&banks, bytes, sizeof(banks));
            haveBanks = true;
        }
        else if (kind == kEditClock && length == sizeof(uint32_t) && _context && _context->pCore)
        {
            uint32_t spent = 0;
            std::memcpy(&spent, bytes, sizeof(spent));
            _context->pCore->GetZ80()->tt += spent;
        }
    }
    if (_memory)
    {
        _memory->RestorePaging();
        if (haveBanks)
            ApplyBankOverrides(banks);
    }
    if (_editWriteObserver && _memory && !pageWrites.empty())
    {
        // Once per physical page: a page mapped in two banks is reported at the lowest one; an unmapped page is not
        // seen by the CPU
        uint16_t lastPage = UINT16_MAX;
        int bankOfPage = -1;
        for (const PageWrite& w : pageWrites)
        {
            if (w.page != lastPage)
            {
                lastPage = w.page;
                bankOfPage = -1;
                uint8_t* page = _memory->RAMPageAddress(w.page);
                for (uint8_t bank = 0; bank < 4 && bankOfPage < 0; ++bank)
                    if (_memory->GetPhysicalAddressForZ80Page(bank) == page)
                        bankOfPage = bank;
            }
            if (bankOfPage >= 0)
                _editWriteObserver(static_cast<uint16_t>((bankOfPage << 14) | w.offset), w.value);
        }
    }
}

void TimeTravelController::RecordExternalEvent(TTDExternalEventKind kind, const char* reason)
{
    if (!_context)
        return;
    RecordExternalEventAt(kind, reason, {_context->emulatorState.frame_counter, TInFrameNow()});
}

void TimeTravelController::RecordExternalEventAt(TTDExternalEventKind kind, const char* reason, const TTDTimePoint& at)
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    if (!_context)
        return;

    // Same defensive guard as RecordInputEvent: callers (Tape, BetaDisk,
    // debugger edit paths) are expected to check IsRecording() first, but a
    // stray call when not recording is a no-op rather than a journal
    // corruption.
    if (_state != TTDSessionState::Recording)
        return;

    TTDExternalEvent ev;
    ev.time = at;
    ev.kind = kind;

    // Truncate-and-copy the reason string into the inline buffer. strncpy
    // returns `dest` and zero-pads the remainder when src is shorter than
    // the count; the explicit NUL at the last byte guards against the
    // `src longer than count` case (no NUL terminator written).
    if (reason)
    {
        std::strncpy(ev.reason, reason, sizeof(ev.reason) - 1);
        ev.reason[sizeof(ev.reason) - 1] = '\0';
    }
    else
    {
        ev.reason[0] = '\0';
    }

    _line->externalEvents.Record(ev);

    MLOGINFO("TimeTravelController::RecordExternalEvent — recorded marker at "
             "(frame=%llu,tInFrame=%u) kind=%s reason='%.63s'",
             static_cast<unsigned long long>(ev.time.frame),
             static_cast<unsigned>(ev.time.tInFrame),
             TTDExternalEventKindToString(kind),
             ev.reason);
}

// ---------------------------------------------------------------------------
// Seek engine (Phase 2 Item 4; parent TTD §8.1)
// ---------------------------------------------------------------------------

TTDTimePoint TimeTravelController::CurrentPosition() const
{
    TTDTimePoint pos;
    if (!_context)
        return pos;

    // A live poll by contract (status reads, an open segment's end): a running machine's position is read as it
    // stands (LiveRead), never parking it
    const EmulatorState& st = _context->emulatorState;
    pos.frame    = LiveRead(st.frame_counter);
    // Intra-frame position comes from the Z80 accumulator, NOT
    // emulatorState.t_states. t_states is only updated at frame boundaries
    // (MainLoop::OnFrameEnd does `t_states += config.frame`), so its modulo
    // is always 0. z80.t is the per-frame counter that AdjustFrameCounters
    // resets at each boundary.
    pos.tInFrame = TInFrameNow();
    return pos;
}

uint32_t TimeTravelController::TInFrameNow() const
{
    if (!_context)
        return 0;
    const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (!z80)
        return 0;
    // Read live (a status poll of a running machine): t is the upper 24 bits of tt, a bit-field LiveRead cannot
    // take; the clock fields change at a frame start
    const EmulatorState& st = _context->emulatorState;
    const uint32_t t = LiveRead(z80->tt) >> 8;
    return t * EmulatorState::TtdUnitsPerTState(LiveRead(st.ttd_clock_units), LiveRead(st.hw_turbo_ratio_applied),
                                                LiveRead(st.hw_clock_den_applied));
}

uint32_t TimeTravelController::FrameSpan() const
{
    if (!_context)
        return 69888;
    const uint8_t units = _context->emulatorState.ttd_clock_units;
    return _context->config.frame * (units ? units : 1);
}

uint64_t TimeTravelController::GlobalT(const TTDTimePoint& at) const
{
    // The engine's frame table (Phase 5, C3): a frame starts where the one
    // before it ended, whatever its length. Frames after the table continue
    // with the current span, frames before it count back from its first.
    // On a branch: the table of the lineage line that holds the frame
    const TTDFrameTable& frames = LineageFrames(at.frame);
    TTDMachineTime start = 0;
    if (!_engine->IsSessionOpen() || frames.Empty())
        return at.frame * FrameSpan() + at.tInFrame;
    if (frames.Start(at.frame, start))
        return start + at.tInFrame;
    const uint64_t span = FrameSpan();
    if (at.frame > frames.LastFrame())
    {
        frames.Start(frames.LastFrame(), start);
        return start + (at.frame - frames.LastFrame()) * span + at.tInFrame;
    }
    frames.Start(frames.FirstFrame(), start);
    const uint64_t back = (frames.FirstFrame() - at.frame) * span;
    return (start > back ? start - back : 0) + at.tInFrame;
}

uint64_t TimeTravelController::GlobalTInFrame(uint64_t frame, uint32_t tInFrame) const
{
    const TTDFrameTable& frames = LineageFrames(frame);
    FrameStartCache& c = _frameStartCache;
    const bool open = _engine->IsSessionOpen();
    const uint32_t span = FrameSpan();
    if (c.frame != frame || c.open != open || c.span != span || c.generation != frames.Generation() ||
        c.table != &frames)
    {
        // Every branch of GlobalT adds the moment's T to its frame's start
        c = FrameStartCache{frame, frames.Generation(), span, open, GlobalT(TTDTimePoint{frame, 0}), &frames};
    }
    return c.start + tInFrame;
}

TTDTimePoint TimeTravelController::TimePointAt(uint64_t globalT) const
{
    const uint64_t span = FrameSpan();
    const TTDFrameTable& frames = LineageFramesAtT(globalT);   // on a branch: the lineage line holding the time
    TTDMachineTime first = 0;
    if (!_engine->IsSessionOpen() || frames.Empty() || !frames.Start(frames.FirstFrame(), first))
        return TTDTimePoint{globalT / span, static_cast<uint32_t>(globalT % span)};
    if (globalT < first)
    {
        // Before the held history: frames of the current span counted back from it
        const uint64_t back = (first - globalT + span - 1) / span;
        if (back > frames.FirstFrame() || back * span > first)
            return TTDTimePoint{globalT / span, static_cast<uint32_t>(globalT % span)};
        return TTDTimePoint{frames.FirstFrame() - back, static_cast<uint32_t>(globalT - (first - back * span))};
    }
    TTDPosition p;
    uint64_t atFrame = 0;
    TTDMachineTime atStart = 0;
    if (frames.FrameAt(globalT, atFrame) && frames.Start(atFrame, atStart))
        p = TTDPosition{0, atFrame, globalT - atStart};
    // Past the last recorded frame's span: the frames after it
    if (p.frame == frames.LastFrame() && p.tInFrame >= span)
        return TTDTimePoint{p.frame + p.tInFrame / span, static_cast<uint32_t>(p.tInFrame % span)};
    return TTDTimePoint{p.frame, static_cast<uint32_t>(p.tInFrame)};
}

void TimeTravelController::RunToTInFrame(uint32_t targetTInFrame)
{
    if (!_context || !_context->pEmulator)
        return;
    const uint64_t frame = _context->emulatorState.frame_counter;
    for (uint32_t now = TInFrameNow(); _context->emulatorState.frame_counter == frame && now < targetTInFrame;)
    {
        const uint32_t perT = _context->emulatorState.TtdUnitsPerTState();
        _context->pEmulator->RunTStates((targetTInFrame - now + perT - 1) / perT, /*skipBreakpoints=*/!_replayTaps);
        const uint32_t next = TInFrameNow();
        if (_context->emulatorState.frame_counter == frame && next <= now)
            break;  // no progress - never spin
        now = next;
    }
}

TTDTimePoint TimeTravelController::FrameEndPosition(uint64_t frame) const
{
    const TTDTimePoint next{frame + 1, 0};
    if (_line->timeline.empty())
        return next;
    const TTDTimePoint end = _state == TTDSessionState::Recording ? CurrentPosition() : SessionEndPosition();
    return end < next && end.frame >= frame ? end : next;
}

uint32_t TimeTravelController::FrameLength(uint64_t frame) const
{
    // With branches the frame may be the parent's, before the viewed line's fork: the lineage starts at the trunk
    const auto& first = _lines.front()->timeline.empty() ? _line->timeline : _lines.front()->timeline;
    if (first.empty() || frame < first.front().time.frame)
        return FrameSpan();
    return static_cast<uint32_t>(GlobalT({frame + 1, 0}) - GlobalT({frame, 0}));
}

void TimeTravelController::NoteTimelineEnd()
{
    const TTDTimePoint end = _line->timeline.empty() ? TTDTimePoint{} : _line->timeline.back().time;
    std::lock_guard<std::mutex> lock(_liveEndMutex);
    _liveEnd = end;
}

TTDTimePoint TimeTravelController::SessionEndPosition() const
{
    // A running recording ends at its last checkpoint, which the machine's thread noted when it appended it: another
    // thread reads that instead of parking the machine (a paused or stopped recording is not Recording)
    if (_state.load() == TTDSessionState::Recording && !OnMachineThread())
    {
        std::lock_guard<std::mutex> lock(_liveEndMutex);
        return _liveEnd;
    }
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    return TimelineEnd();
}

TTDTimePoint TimeTravelController::TimelineEnd() const
{
    // The active branch's end, wherever on its lineage the machine stands
    const std::vector<TTDCheckpoint>& timeline = _lines[_tip]->timeline;
    if (timeline.empty())
        return TTDTimePoint{};
    // A paused recording reaches to where it paused, inside its last frame;
    // a stopped one to where it stopped
    if (_recordingPaused)
        return _pausedEnd;
    if (_state != TTDSessionState::Recording && _stoppedEndValid && timeline.back().time < _stoppedEnd &&
        _stoppedEnd.frame == timeline.back().time.frame)
        return _stoppedEnd;
    return timeline.back().time;
}

void TimeTravelController::PublishCursor() const
{
    TTDCursor cursor;
    const TTDTimePoint position = CurrentPosition();
    cursor.frame = position.frame;
    cursor.tinframe = position.tInFrame;
    cursor.state = _state.load();
    cursor.history = !_line->timeline.empty();
    if (cursor.history)
    {
        const TTDTimePoint end = TimelineEnd();
        cursor.first = _lines.front()->timeline.empty() ? _line->timeline.front().time.frame
                                                         : _lines.front()->timeline.front().time.frame;
        cursor.end = end.frame;
        cursor.endTinframe = end.tInFrame;
    }
    bool changed = false;
    if (_cursor.Publish(cursor, &changed))
        NoteHistoryChange(_context, cursor.history);
    if (changed)
        NotifyFramePublished(_context);  // after NC_VIDEO_FRAME_REFRESH: a deck's timecode reads this cursor, not the last
}

TTDCursor TimeTravelController::PublishedCursor() const
{
    TTDCursor cursor = _cursor.Read();
    Emulator* emulator = _context ? _context->pEmulator : nullptr;
    cursor.paused = emulator != nullptr && emulator->IsPaused();
    return cursor;
}

void TimeTravelController::PauseRecordingForBrowsing()
{
    if (_state != TTDSessionState::Recording)
        return;
    const TTDTimePoint here = CurrentPosition();
    _finishFilesInBackground = true;   // the folder's open file is written behind the pause
    StopRecording();   // everything up to here is in the engine; the machine stays parked
    _finishFilesInBackground = false;
    _recordingPaused = true;
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)
    _pausedEnd = here;
    // The machine is in the history now, at its end: browsing moves it from
    // here, and running from here goes on recording (ServiceInput)
    SetState(TTDSessionState::Detached);
    UpdateInputWorkFlag();
    MLOGINFO("TimeTravelController - recording paused at (frame=%llu, tInFrame=%u) for browsing",
             static_cast<unsigned long long>(here.frame), static_cast<unsigned>(here.tInFrame));
}

bool TimeTravelController::SeekTo(const TTDTimePoint& target, TTDSeekResult* outResult)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // The picture's restore (the frame before) follows the seek's: it decodes only what differs
    const KnownMemoryScope knownMemory{*this};
    // Each new Detached window starts with a clean auto-pause signal.
    // The flag is set by OnFrameBoundary when execution runs past
    // SessionEndPosition(); clearing here means callers can poll
    // ConsumeAutoPauseRequest() after resuming from this seek and get a
    // meaningful result.
    _autoPauseRequested.store(false, std::memory_order_release);

    // ------------------------------------------------------------------
    // Public SeekTo guards against Recording state — scrubbing during
    // recording would trash live emulator state (RestoreCheckpoint
    // overwrites it) and corrupt the timeline's sorted invariant (the
    // next OnFrameBoundary would capture at the restored frame, potentially
    // before existing checkpoints). Callers MUST StopRecording first.
    //
    // ResumeRecordingFrom legitimately needs to seek during Recording —
    // it uses SeekToInternal directly because it owns the timeline
    // truncation that keeps the invariant intact.
    // ------------------------------------------------------------------
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    else
        PollFinishingFiles();   // an earlier pause's file, once written: its segment may go to the disk tier
    // A branch that recorded nothing since its fork goes when the user seeks elsewhere (§4.6)
    DropEmptyTip(target);

    TTDSeekResult localResult;
    TTDSeekResult& result = outResult ? *outResult : localResult;
    const bool ok = SeekToInternal(target, &result);
    // Before the picture: the check replays over the framebuffer, the composition below repaints it
    if (ok && GetCheckSeeks())
        CheckSeekLanding(result);

    // A marker halt still moved the machine, so it is shown too. Every
    // position shows what the beam drew up to it, as a live machine has it
    // there: at a frame's start that is the previous frame's final picture.
    // "Frame N" asks for frame N's end (D13), which shows frame N's picture
    // with the machine state that goes with it. At a frame boundary that is
    // the finished frame, also for a device drawing on its own clock (the
    // FT812 composes it from its lead-in frames), as a live machine shows it
    // The target decides, not the landing: a seek lands on the first
    // instruction boundary at or after it, a few T-states into the frame
    if (ok || result.haltReason == TTDSeekHaltReason::ExternalEvent)
        PresentPosition(ok && target.tInFrame == 0);

    return ok;
}

// ---------------------------------------------------------------------------
// Agent bookmarks (TD-4)
// ---------------------------------------------------------------------------

bool TimeTravelController::AddBookmark(const TTDTimePoint& time, const std::string& label,
                                    std::string* err)
{
    TTDBookmark bookmark;
    bookmark.time  = time;
    bookmark.label = label;
    return AddAgentBookmark(std::move(bookmark), false, err);
}

std::vector<TTDBookmark> TimeTravelController::GetBookmarks() const
{
    std::vector<TTDBookmark> all = GetAllBookmarks();
    all.erase(std::remove_if(all.begin(), all.end(), [&](const TTDBookmark& b) { return !OnActiveLineage(b); }),
              all.end());
    return all;
}

std::vector<TTDBookmark> TimeTravelController::GetAllBookmarks() const
{
    // The bookmark store locks itself: a running recording is not parked for a read of it (the machine's thread only
    // drops the bookmarks an eviction leaves behind, under that lock)
    if (_state.load() == TTDSessionState::Recording && !OnMachineThread())
        return _bookmarks.Snapshot();
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    return _bookmarks.Snapshot();
}

bool TimeTravelController::FindBookmark(const std::string& label, TTDBookmark& out) const
{
    if (_state.load() == TTDSessionState::Recording && !OnMachineThread())
        return _bookmarks.Find(label, out);   // the store locks itself (GetBookmarks)
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    return _bookmarks.Find(label, out);
}

bool TimeTravelController::RemoveBookmark(const std::string& label)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    const bool removed = _bookmarks.Remove(label);
    if (removed)
        NotifyReadoutsChanged(_context, "ttd.bookmarks");
    return removed;
}

bool TimeTravelController::SeekToBookmark(const std::string& label, TTDSeekResult* outResult,
                                       std::string* err)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDBookmark bookmark;
    if (!_bookmarks.Find(label, bookmark))
    {
        if (outResult)
        {
            outResult->reached        = false;
            outResult->arrivedAt      = TTDTimePoint{};
            outResult->haltReason     = TTDSeekHaltReason::OutOfRange;
            outResult->blockingMarker = TTDExternalEvent{};
        }
        if (err)
            *err = "unknown bookmark '" + label + "'";
        MLOGWARNING("TimeTravelController::SeekToBookmark — unknown label '%s'", label.c_str());
        return false;
    }

    // A bookmark on another branch: that branch becomes active, standing at the bookmark (TTD branches §5.1)
    if (!OnActiveLineage(bookmark))
    {
        std::string error;
        const bool switched = SwitchBranch(bookmark.branch, bookmark.time, error);
        if (outResult)
        {
            *outResult = TTDSeekResult{};
            outResult->reached = switched;
            outResult->arrivedAt = switched ? CurrentPosition() : TTDTimePoint{};
            if (!switched)
                outResult->haltReason = TTDSeekHaltReason::OutOfRange;
        }
        if (!switched && err)
            *err = error;
        return switched;
    }

    // Nothing bookmark-specific from here on — a bookmark seek IS a seek.
    // halt_reason semantics are exactly the plain SeekTo's, so a real barrier
    // between the restore checkpoint and the target still surfaces as
    // "external_event" and the bookmark itself can never be one.
    return SeekTo(bookmark.time, outResult);
}

void TimeTravelController::PublishSeekedFrame()
{
    // Deliberately here and not in RestoreCheckpoint. Restores also happen deep
    // inside FindLastAccess and ReverseContinue, which walk hundreds of
    // checkpoints looking for a match; publishing each one would add a full
    // framebuffer copy per restore and flicker the display through frames the
    // user never asked to see. This is the user-initiated path — an explicit
    // scrub, a frame step — and the only one whose result should reach the
    // screen. Normal emulation does not come through here at all.
    if (!_context)
        return;

    // 1. Flush the video delay line and publish the restored frame.
    //
    // The UI reads through Screen::CopyPresentedFramebuffer, which serves the
    // present QUEUE rather than the live framebuffer, so a repaint alone leaves
    // the pre-seek image on screen with the correct one sitting in memory
    // behind it. On a paused machine no later frame arrives to push it through.
    // The queue refills by itself once playback resumes.
    if (_context->pScreen)
        _context->pScreen->FlushAndPresentFramebuffer();

    // 2. Tell observers a new final frame exists. NC_VIDEO_FRAME_REFRESH is
    // otherwise posted only by MainLoop::OnFrameEnd, which does not run while
    // paused.
    try
    {
        MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
        const std::string emulatorId = _context->pEmulator ? _context->pEmulator->GetId() : "";
        messageCenter.Post(NC_VIDEO_FRAME_REFRESH,
                           new EmulatorFramePayload(emulatorId,
                                                    static_cast<uint32_t>(_context->emulatorState.frame_counter)));
    }
    catch (const std::exception& e)
    {
        // A refresh that fails to be announced is cosmetic; it must not take
        // the seek down with it.
        MLOGERROR("TimeTravelController::PublishSeekedFrame — MessageCenter post failed: %s",
                  e.what());
    }

    // 3. The audio activity indicators (telemetry): the machine stands paused at the target, so nothing plays -
    // the LEDs and HUD nudges the replay or the run before the seek lit go dark, as on a pause
    if (_context->pSoundManager)
        _context->pSoundManager->onEmulatorPaused();
}



bool TimeTravelController::SeekToInternal(const TTDTimePoint& target, TTDSeekResult* outResult)
{
    _perf.lastReplayNs = 0;
    _perf.lastPresentNs = 0;
    _cardStand.reset();   // the restore below replaces the card's state too

    // ------------------------------------------------------------------
    // Default the out-result to a failure state. Every return path below
    // either leaves this default (false / OutOfRange) or overwrites it
    // before returning true.
    // ------------------------------------------------------------------
    if (outResult)
    {
        outResult->reached     = false;
        outResult->arrivedAt   = TTDTimePoint{};
        outResult->haltReason  = TTDSeekHaltReason::OutOfRange;
        outResult->blockingMarker = TTDExternalEvent{};
    }

    // ------------------------------------------------------------------
    // Validate preconditions.
    // ------------------------------------------------------------------
    if (!_context)
    {
        MLOGWARNING("TimeTravelController::SeekToInternal — null _context");
        return false;
    }
    // The machine reads the branch of the active lineage that holds the target
    if (_lines.size() > 1)
        ViewBranch(OwnerOnLineage(target.frame));

    // Idle-with-history is allowed (typical after StopRecording); Detached
    // is the other valid state. Recording is also allowed for internal
    // callers (ResumeRecordingFrom) — they manage the invariant themselves.
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::SeekToInternal — timeline is empty "
                    "(state=%s)",
                    TTDSessionStateToString(_state.load()));
        return false;
    }

    const TTDTimePoint sessionEnd = _line->timeline.back().time;
    // Reject only if the target frame is beyond the session. Intra-frame
    // replay at the session-end frame IS allowed: checkpoints sit at frame
    // boundaries (tInFrame == 0), so {lastFrame, T>0} is a valid target
    // that ReplayWithinFrame handles by running T t-states forward from
    // the lastFrame checkpoint. The old `sessionEnd < target` comparison
    // wrongly rejected this case because {lastFrame, 0} < {lastFrame, T}
    // for any T > 0.
    if (target.frame > sessionEnd.frame)
    {
        MLOGWARNING("TimeTravelController::SeekTo — target frame %llu "
                    "is beyond session end frame %llu",
                    static_cast<unsigned long long>(target.frame),
                    static_cast<unsigned long long>(sessionEnd.frame));
        // outResult already defaults to OutOfRange / reached=false.
        return false;
    }

    // ------------------------------------------------------------------
    // Step 1: binary search for the latest checkpoint with cp.time <= target.
    //
    // Timeline is sorted ascending by `time`. We want the rightmost cp whose
    // time is <= target. std::upper_bound finds the first cp > target; the
    // one we want is the iterator before it. Reverse-iterator trick gives us
    // the rightmost cp <= target directly when combined with a less-than
    // comparator on (cp.time < target) — but for clarity we use forward
    // iteration and walk back from upper_bound.
    // ------------------------------------------------------------------
    const int64_t atOrBefore = TimelineIndexAtOrBefore(target);
    if (atOrBefore < 0)
    {
        // Before the earliest kept position (a history limit released the
        // older frames, or the target precedes the recording): the machine
        // stays where it is, and the answer names where history starts (D12)
        if (outResult)
        {
            outResult->arrivedAt = CurrentPosition();
            outResult->earliest = _line->timeline.front().time;
            outResult->beforeEarliest = true;
        }
        MLOGWARNING("TimeTravelController::SeekTo — target frame %llu is before the earliest kept frame %llu",
                    static_cast<unsigned long long>(target.frame),
                    static_cast<unsigned long long>(_line->timeline.front().time.frame));
        return false;
    }

    const size_t cpIdx = static_cast<size_t>(atOrBefore);
    const TTDCheckpoint& cp = _line->timeline[cpIdx];

    MLOGINFO("TimeTravelController::SeekTo — target=(frame=%llu,tInFrame=%u) "
             "restoring from checkpoint idx=%zu (frame=%llu)",
             static_cast<unsigned long long>(target.frame),
             static_cast<unsigned>(target.tInFrame),
             cpIdx,
             static_cast<unsigned long long>(cp.time.frame));

    // ------------------------------------------------------------------
    // Step 2: RestoreCheckpoint(cp). Leaves emulatorState.t_states /
    // frame_counter set to the checkpoint's frame boundary and z80.t at the
    // CPU's in-frame position there - the last instruction's overshoot past
    // the boundary (TTDChipsetState::cpu_t_in_frame), not 0.
    // ------------------------------------------------------------------
    RestoreCheckpointForReplay(cp);
    _perf.lastSeekRestoreNs = _perf.lastRestoreTotalNs();
    _perf.lastSeekMemoryNs = _perf.lastRestoreMemoryNs;
    _perf.lastSeekPiecesDecoded = _lastMemoryRestore.piecesDecoded;
    _perf.lastSeekLinksDecoded = _lastMemoryRestore.linksDecoded;

    // The checkpoint restore leaves z80.t at this frame's overshoot (the
    // last instruction's spill past the boundary — a handful of T-states,
    // not 0). StepForwardFrame/StepBackFrame carry that same overshoot
    // forward as their target's tInFrame (CurrentPosition() reports z80.t),
    // so "target.tInFrame > 0" is true for every ordinary frame step and
    // says nothing about whether there's an actual interval left to
    // replay — compare against the checkpoint's own restored position
    // instead.
    const Z80* restoredZ80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    const uint32_t restoredTInFrame = restoredZ80 ? static_cast<uint32_t>(restoredZ80->t) : 0;
    // The seek ends on the checkpoint itself unless it replays past it
    _seekLandedOnCheckpoint = !(target.tInFrame > restoredTInFrame);

    // ------------------------------------------------------------------
    // Step 3: intra-frame silent replay if target.tInFrame is past where
    // the restore already left the CPU.
    //
    // Phase 2 Item 6 (parent TDD §5.1): check for external-event markers in
    // the replay interval (cp.time, target]. If any marker falls there, the
    // seek must stop at the earliest such marker — replay cannot reproduce
    // the marker's nondeterministic effect, so crossing it silently would
    // produce a misleading "this is the state at target" claim.
    //
    // Frame-aligned targets never trigger this check: with nothing left to
    // replay, the chosen checkpoint already reflects any markers at or
    // before that frame boundary.
    // ------------------------------------------------------------------
    // The engine's data: a sealed replay has no barrier but a record without its data (converted from a v1 file)
    if (target.tInFrame > restoredTInFrame)
    {
        // A replay: every setting and medium counts (Phase 3, Step 4); after
        // the replay, which restores the checkpoint again
        const int64_t engineIndex = _replayEngine->CheckpointIndexOf({0, cp.time.frame, 0});
        auto checkForReplay = [&]() {
            if (engineIndex >= 0)
                CheckEngineCheckpoint(size_t(engineIndex), true);
        };
        TTDMachineTime start = 0;
        _replayEngine->Frames().Start(cp.time.frame, start);
        if (const TTDEvent* barrier = _replayEngine->Events().FirstBarrierIn(start, start + target.tInFrame))
        {
            const uint32_t at = static_cast<uint32_t>(barrier->machineTime - start);
            if (at > 0)
                ReplayWithinFrame(cp.time.frame, at);
            checkForReplay();
            SetState(TTDSessionState::Detached);
            if (outResult)
            {
                outResult->reached = false;
                outResult->arrivedAt = TTDTimePoint{cp.time.frame, at};
                outResult->haltReason = TTDSeekHaltReason::ExternalEvent;
                // The marker the replay stops at, as recorded: its kind and reason (a loaded session's too)
                for (const TTDExternalEvent& m : _line->externalEvents.SnapshotEvents())
                    if (m.time == outResult->arrivedAt)
                    {
                        outResult->blockingMarker = m;
                        break;
                    }
            }
            return false;
        }
        ReplayWithinFrame(cp.time.frame, target.tInFrame);
        checkForReplay();
    }

    // ------------------------------------------------------------------
    // Step 4: transition to Detached (TDD §4.2).
    // ------------------------------------------------------------------
    SetState(TTDSessionState::Detached);

    MLOGINFO("TimeTravelController::SeekTo — arrived at (frame=%llu,tInFrame=%u), state=Detached",
             static_cast<unsigned long long>(target.frame),
             static_cast<unsigned>(target.tInFrame));

    if (outResult)
    {
        outResult->reached    = true;
        outResult->arrivedAt  = target;
        outResult->haltReason = TTDSeekHaltReason::Target;
    }
    return true;
}

void TimeTravelController::ReplayWithinFrame(uint64_t targetFrame, uint32_t targetTInFrame)
{
    const auto replayStart = std::chrono::steady_clock::now();
    struct ReplayTimer
    {
        std::chrono::steady_clock::time_point start;
        uint64_t& sink;
        ~ReplayTimer()
        {
            sink = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
        }
    } replayTimer{replayStart, _perf.lastReplayNs};

    // Emulator must be available. The PageStore/Capture path doesn't need
    // it, but RunTStates does.
    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::ReplayWithinFrame — null _context or pEmulator, "
                    "skipping replay (frame=%llu, targetTInFrame=%u)",
                    static_cast<unsigned long long>(targetFrame),
                    static_cast<unsigned>(targetTInFrame));
        return;
    }

    // Defensive: clamp targetTInFrame to the frame (in TTD time units: the
    // frame at the model's top clock, whatever turbo runs now - B4).
    const uint32_t frameSpan = FrameSpan();
    if (targetTInFrame > frameSpan)
    {
        MLOGWARNING("TimeTravelController::ReplayWithinFrame — targetTInFrame=%u > "
                    "frame span=%u, clamping",
                    static_cast<unsigned>(targetTInFrame),
                    static_cast<unsigned>(frameSpan));
        targetTInFrame = frameSpan;
    }

    // ------------------------------------------------------------------
    // Engage silent-replay mode for the duration of the loop. EnterReplayMode
    // is idempotent and saves the host audio mute state so we can restore
    // it on exit (TDD §8.2).
    // ------------------------------------------------------------------
    ReplayModeScope replay(*this);

    // ------------------------------------------------------------------
    // Run to the target. Recorded input is applied by the stepping engine
    // itself (ServiceInput after every instruction, armed by the restore
    // that positioned the machine), at exactly the instruction boundaries it
    // was recorded at - the same path a Detached forward run uses.
    // ------------------------------------------------------------------
    // The CPU resumes at the checkpoint's overshoot, not at 0
    RunToTInFrame(targetTInFrame);

    replay.Exit();
}

void TimeTravelController::RunToFrameEnd()
{
    Z80* z80 = _context->pCore->GetZ80();
    // A checkpoint restores the CPU at the frame's overshoot past the
    // boundary, so the remainder is one frame's worth of T-states (scaled by
    // the restored CPU frequency multiplier). Crossing the limit runs the
    // frame-end processing, which completes the frame's picture.
    // A hardware turbo switch inside the frame (GMX, ATM3, Next) rescales the
    // CPU's position and the frame's length at once, so the remainder counted
    // before the run falls short (a faster clock): run again on the new
    // geometry until the frame has ended, as the live machine did; or it is
    // too long (a slower clock): the run stops at the frame's end
    const uint64_t frameBefore = _context->emulatorState.frame_counter;
    for (int pass = 0; pass < 8 && _context->emulatorState.frame_counter == frameBefore; ++pass)
    {
        const uint32_t frameTStates = _context->emulatorState.BaseToCpuT(_context->config.frame);
        const uint32_t startT = static_cast<uint32_t>(z80->t);
        if (startT >= frameTStates)
            break;
        // Never past the frame's end: a clock slowed inside the frame (an ATM3 boot leaves 14 MHz) makes the
        // remainder longer than what is left of it
        _context->pEmulator->RunTStates(frameTStates - startT, /*skipBreakpoints=*/true, /*onTimeline=*/false,
                                        /*stopAtFrameEnd=*/true);
        if (static_cast<uint32_t>(z80->t) == startT && _context->emulatorState.frame_counter == frameBefore)
            break;  // no progress (a halted run) - never spin
    }
}

void TimeTravelController::ComposeDisplay(bool frameTarget, uint64_t targetFrame)
{
    if (!_context || !_context->pEmulator || !_context->pCore || !_context->pScreen || _line->timeline.empty())
        return;

    Z80* z80 = _context->pCore->GetZ80();
    if (!z80)
        return;

    const uint64_t frame = _context->emulatorState.frame_counter;
    const uint32_t tInFrame = TInFrameNow();

    // A picture that is state (latched at frame ends) is the restored one, inside the frame and for the frame that
    // ended here alike: nothing to replay. The frame's own end, or another frame, still needs the run
    ITTDDisplayParticipant* const pictureOwner = _context->pTtdDisplayParticipant;
    if (pictureOwner && pictureOwner->TTDPictureIsState() &&
        (!frameTarget || (targetFrame == kEndedFrame && frame > 0) || (frame > 0 && targetFrame == frame - 1)))
        return;

    // Last checkpoint at or before `f`; nullptr when `f` precedes the session.
    auto checkpointAtOrBefore = [this](uint64_t f) -> const TTDCheckpoint* {
        const int64_t i = TimelineIndexAtOrBefore(TTDTimePoint{f, 0});
        return i < 0 ? nullptr : &_line->timeline[static_cast<size_t>(i)];
    };

    // Deliberately not the shared _liveSnapshot member: RunTStates pumps
    // MessageCenter (NC_EXECUTION_CPU_STEP) and a synchronous subscriber
    // (debugger views) can reenter GetFrameCache, which saves and restores
    // through _liveSnapshot. One snapshot per nesting depth, kept from one
    // compose to the next: a fresh one handed its RAM and framebuffer copies
    // back to the system each time (madvise, 5 % of a seek, P1.S10 seek tails)
    if (_composeScratch.size() <= _composeDepth)
        _composeScratch.push_back(std::make_unique<ComposeScratch>());
    ComposeScratch& scratch = *_composeScratch[_composeDepth];
    ++_composeDepth;
    struct DepthGuard
    {
        size_t& depth;
        ~DepthGuard() { --depth; }
    } depthGuard{_composeDepth};
    LiveStateSnapshot& local = scratch.live;
    SaveLiveState(local);
    ReplayModeScope replay(*this);

    // Replay whole frames from `cp` until frame `f` is the current frame.
    auto runUntilFrame = [this](uint64_t f) {
        while (_context->emulatorState.frame_counter < f)
        {
            const uint64_t before = _context->emulatorState.frame_counter;
            RunToFrameEnd();
            if (_context->emulatorState.frame_counter == before)
                break;  // no progress - never spin
        }
    };

    // Static decode of the restored checkpoint as the base under the beam.
    // The beam repaints everything from the checkpoint's position onward; the
    // base only shows where the recording holds no beam history - the part of
    // the session's first frame before recording started (its baseline is
    // captured mid-frame). Painting it makes the picture independent of
    // whatever the framebuffer held before.
    auto paintStaticBase = [this]() {
        _context->pScreen->RenderOnlyMainScreen();
        _context->pScreen->FillBorderWithColor(_context->emulatorState.pFE & 0b0000'0111);
        // The static decode carries no beam history: plane B says "not drawn"
        size_t planeBCount = 0;
        if (uint16_t* planeB = _context->pScreen->GetPlaneB(&planeBCount))
            std::fill(planeB, planeB + planeBCount, uint16_t{0});
    };

    // The recorded port writes only check a replay (a differing OUT is counted): the picture's frame needs none of
    // them, and checking it decoded a write journal block per seek (15 % of a seek, P1.S10 seek tails). The seek's
    // own replay and the seek check still compare them; RestoreLiveState puts the hook back
    auto restoreForPicture = [this](const TTDCheckpoint& cp) {
        RestoreCheckpointForReplay(cp);
        _context->ttdPortWrites = nullptr;
    };

    // A device picture (VDAC2 / VDAC4: the FT812) runs on its own frame clock: the device frame shown and the
    // one under it (inside a frame: the one in flight drawn over its previous one) may have started before the
    // target frame's checkpoint, and what was drawn before a checkpoint is not in the replay (the device draws its
    // frame in flight again from line 0 with the checkpoint's inputs). So the replay starts the device's lead-in
    // frames earlier, and further back while the device says a line it shows was not drawn by the replay. Where
    // the session holds nothing earlier the picture is not the live one: the seek's check says so
    ITTDDisplayParticipant* participant = _context->pTtdDisplayParticipant;
    const uint64_t ended = !frameTarget                    ? 0
                           : targetFrame == kCurrentFrame ? frame
                           : targetFrame == kEndedFrame   ? (frame > 0 ? frame - 1 : 0)
                                                          : targetFrame;
    // The frame whose final picture is the base: the target frame (a frame target), the one before it (inside)
    const bool haveBase = frameTarget || frame > 0;
    const uint64_t base = frameTarget ? ended : (frame > 0 ? frame - 1 : 0);
    const uint64_t leadIn = participant ? participant->TTDLeadInFrames() : 0;
    uint64_t from = haveBase ? (base > leadIn ? base - leadIn : 0) : frame;
    const TTDCheckpoint* first = &_line->timeline.front();
    for (unsigned attempt = 0;; ++attempt)
    {
        // Before the session: its first checkpoint (its baseline is captured mid-frame)
        const TTDCheckpoint* cp = checkpointAtOrBefore(from);
        if (!cp && first->time.frame <= (frameTarget ? ended : frame))
            cp = first;
        if (frameTarget)
        {
            // At a frame boundary (D13): the final picture of the frame that ended here, its own T-states start
            // to end
            if (cp)
            {
                restoreForPicture(*cp);
                paintStaticBase();
                runUntilFrame(ended);
                RunToFrameEnd();
            }
        }
        else
        {
            // Base: frame f-1's final picture, as a live machine has it when f starts. The first frame of the
            // session has no predecessor; its base is the static decode of its checkpoint. Then what the beam
            // draws in frame f up to the position
            if (cp)
            {
                restoreForPicture(*cp);
                paintStaticBase();
                runUntilFrame(frame);
            }
            if (_context->emulatorState.frame_counter == frame)
                RunToTInFrame(tInFrame);
            _context->pScreen->UpdateScreen();
        }

        // A device picture gets ready for the target kind before the copy
        if (!participant)
            break;
        participant->TTDPrepareComposedPicture(frameTarget);
        if (participant->TTDComposedPictureComplete())
            break;
        if (!cp || cp == first || cp->time.frame == 0 || attempt >= kComposeMoreLeadIns)
        {
            if (_composeDepth == 1)
                _composedPictureIncomplete = true;
            break;
        }
        from = cp->time.frame - 1;  // the checkpoint before this one
    }

    std::vector<uint8_t>& composed = scratch.composed;
    composed.clear();
    uint32_t* fb = nullptr;
    size_t fbSize = 0;
    _context->pScreen->GetFramebufferData(&fb, &fbSize);
    if (fb && fbSize)
        composed.assign(reinterpret_cast<const uint8_t*>(fb), reinterpret_cast<const uint8_t*>(fb) + fbSize);

    // Plane B was rendered by the same replay (ZX DLSS), so it is composed too
    std::vector<uint16_t>& composedPlaneB = scratch.planeB;
    composedPlaneB.clear();
    size_t planeBCount = 0;
    if (const uint16_t* planeB = _context->pScreen->GetPlaneB(&planeBCount))
        composedPlaneB.assign(planeB, planeB + planeBCount);

    replay.Exit();
    RestoreLiveState(local);

    // Machine state is exactly the caller's again; only the pixels change.
    _context->pScreen->GetFramebufferData(&fb, &fbSize);
    if (fb && fbSize == composed.size())
        std::memcpy(fb, composed.data(), fbSize);
    if (uint16_t* planeB = _context->pScreen->GetPlaneB(&planeBCount))
    {
        if (planeBCount == composedPlaneB.size())
            std::memcpy(planeB, composedPlaneB.data(), planeBCount * sizeof(uint16_t));
    }
}

void TimeTravelController::PresentPosition(bool frameTarget)
{
    const auto start = std::chrono::steady_clock::now();
    // The histories that follow time travel show the line up to here (the GS command log, D3)
    if (_context)
        _context->histories.TimeLanded(nullptr);
    // Composing the picture restores neighboring checkpoints; the position's
    // own settings and media check stays the seek's
    const TTDRestoreResult seekCheck = _lastEngineCheck;
    _composedPictureIncomplete = false;
    ComposeDisplay(frameTarget);
    _lastEngineCheck = seekCheck;
    // The state is exact, the picture is not the live one: lines of the device picture were drawn before the
    // earliest checkpoint the compose may replay from, and no replay draws them again
    if (_composedPictureIncomplete)
    {
        TTDRestoreIssue issue;
        issue.kind = TTDRestoreIssueKind::PictureIncomplete;
        issue.severity = TTDRestoreStatus::NotBitExact;
        issue.detail = "the device picture shows lines drawn before the earliest checkpoint a replay starts from";
        issue.firstFrame = issue.lastFrame = _context ? _context->emulatorState.frame_counter : 0;
        _lastEngineCheck.Add(std::move(issue));
    }
    PublishSeekedFrame();
    PublishCardReadouts();
    _perf.lastPresentNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
}

bool TimeTravelController::StepBackFrame()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();

    // Idle-with-history is allowed; only the timeline-empty case fails.
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::StepBackFrame — no recorded history");
        return false;
    }

    const TTDTimePoint current = CurrentPosition();
    if (current.frame == 0)
    {
        MLOGINFO("TimeTravelController::StepBackFrame — already at frame 0, cannot step back");
        return false;
    }

    // Frame steps are positioning by frame number: land on the frame boundary
    // and show that frame's final picture. Carrying current.tInFrame (the
    // previous checkpoint's instruction overshoot) turned a frame step into
    // an intra-frame seek whose overshoot grew with every step.
    return SeekTo(TTDTimePoint{current.frame - 1, 0});
}

bool TimeTravelController::StepForwardFrame()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();

    // Idle-with-history is allowed; only the timeline-empty case fails.
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::StepForwardFrame — no recorded history");
        return false;
    }

    const TTDTimePoint current   = CurrentPosition();
    const TTDTimePoint sessionEnd = SessionEndPosition();

    if (current.frame >= sessionEnd.frame)
    {
        MLOGINFO("TimeTravelController::StepForwardFrame — already at or past the "
                 "last captured frame (%llu), cannot step forward",
                 static_cast<unsigned long long>(current.frame));
        return false;
    }

    // See StepBackFrame: a frame step lands on the frame boundary.
    return SeekTo(TTDTimePoint{current.frame + 1, 0});
}

// ---------------------------------------------------------------------------
// Resume-from-past (Phase 2 Item 5; parent TDD §8.3)
// ---------------------------------------------------------------------------

bool TimeTravelController::ResumeRecordingFrom(const TTDTimePoint& from)
{
    WaitFinishingFiles();   // the folder's files whole before they are cut, forked or released
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Returning to live recording ends the browse scope: free the decode cache.
    ClearFrameCache();

    // ------------------------------------------------------------------
    // Validate preconditions. Same shape as SeekTo — the truncation rule
    // is meaningless without a recorded timeline to truncate.
    // ------------------------------------------------------------------
    if (!_context)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — null _context");
        return false;
    }

    if (_state == TTDSessionState::Idle)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — session is Idle "
                    "(no history to resume from)");
        return false;
    }

    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — timeline is empty");
        return false;
    }

    // S-7: a recording that writes files does not go on on a full disk
    if (_shadowFolder && !_shadowFilesStopped && !CheckShadowDiskSpace())
    {
        _shadowDiskStop = false;
        _lastStartError = "the disk is full: free some space for the recording's files";
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — refused: %s", _lastStartError.c_str());
        return false;
    }

    // A paused recording reaches to where it paused, inside the last frame; a stopped one to where it stopped
    // (TimelineEnd: the history goes on past the last checkpoint, and a seek to the end lands there)
    const TTDTimePoint sessionEnd = _recordingPaused              ? _pausedEnd
                                    : _line == _lines[_tip].get() ? TimelineEnd()
                                                                  : _line->timeline.back().time;
    // The machine ran on past the end of a stopped history it browsed (a step or a run from the end) and stands
    // there, off the history: the recording goes on from where it stands, as from the present
    // (ResumeRecordingLive, inside the last recorded frame: no unrecorded gap). Nothing to seek to
    if (sessionEnd < from && !_recordingPaused && _state == TTDSessionState::Detached && _line == _lines[_tip].get() &&
        from == CurrentPosition() && from.frame == _line->timeline.back().time.frame)
    {
        DisarmInputPlayback();
        SetState(TTDSessionState::Idle);
        return ResumeRecordingLive();
    }
    if (sessionEnd < from)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — target "
                    "(frame=%llu, tInFrame=%u) is beyond session end "
                    "(frame=%llu, tInFrame=%u)",
                    static_cast<unsigned long long>(from.frame),
                    static_cast<unsigned>(from.tInFrame),
                    static_cast<unsigned long long>(sessionEnd.frame),
                    static_cast<unsigned>(sessionEnd.tInFrame));
        return false;
    }

    // ------------------------------------------------------------------
    // Step 1: ensure the emulator is positioned at `from`. SeekToInternal
    // handles binary search, RestoreCheckpoint, intra-frame silent replay,
    // and the Detached transition. If the caller already SeekTo'd to `from`
    // this is a re-restore (deterministic — same machine state results).
    //
    // We use SeekToInternal (NOT public SeekTo) because we legitimately
    // need to seek during Recording — the truncation in Step 2 keeps the
    // timeline's sorted invariant intact.
    // ------------------------------------------------------------------
    if (!SeekToInternal(from, nullptr))
    {
        // SeekToInternal already logged the specific failure.
        return false;
    }
    return ContinueRecordingAt(from);

}

bool TimeTravelController::ContinueRecordingAt(const TTDTimePoint& from)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    LeaveCardStand();   // the recording goes on from the main CPU's boundary, the card as it had it
    const size_t preTimelineSize  = _line->timeline.size();
    const size_t preJournalSize   = _line->inputJournal.Size();
    const size_t preMarkerCount   = _line->externalEvents.Size();

    // ------------------------------------------------------------------
    // Step 2: history after `from` forks a branch (below), the old future stays; at the active branch's end the
    // line is cut at the resume point. Page refs held by checkpoints a cut drops are released back to the page store
    // (TDD §6.3).
    // ------------------------------------------------------------------
    // The resume point is where the machine actually stands: a frame-aligned
    // `from` restores the checkpoint's CPU at its overshoot past the frame
    // boundary (TTDChipsetState::cpu_t_in_frame), so events recorded there
    // after the seek sit at (from.frame, overshoot), not at tInFrame 0.
    const TTDTimePoint here = CurrentPosition();
    const TTDTimePoint cut = (from < here) ? here : from;

    // History after the resume point (the active branch's own past, or an ancestor's part of the lineage) stays:
    // a new branch forks there and records (§4.5). At the active branch's end the recording just goes on
    // branch-create forks at the end too (PrepareBranchCreate)
    const bool forceFork = std::exchange(_forceFork, false);
    const bool historyAfter = HasHistoryAfter(cut);
    const bool forked = (forceFork || historyAfter) && ForkBranchAt(from, cut);
    if (!forked && historyAfter)
    {
        // The history after the resume point stays whatever happens: a fork that fails refuses the resume (it used to
        // cut that history away instead; P1.S10 soak, 2026-11-21)
        _lastStartError = "the recording cannot branch here: see the log";
        MLOGWARNING("TimeTravelController::ResumeRecordingFrom — refused: no branch forks at (frame=%llu, "
                    "tInFrame=%u), the history after it stays",
                    static_cast<unsigned long long>(cut.frame), static_cast<unsigned>(cut.tInFrame));
        return false;
    }
    if (forked)
    {
        EngageCaptureFeatures();
        SetState(TTDSessionState::Recording);
        _recordingPaused = false;
        ttd::NoteSessionChange(_context);
        DisarmInputPlayback();
        _context->ttdCoverageActive = _enableCoverageIndex;
        ResumeBusRecording();
        SyncPortJournalHook();
        MLOGINFO("TimeTravelController::ResumeRecordingFrom — resumed at (frame=%llu, tInFrame=%u) on branch %u, "
                 "the old future stays on branch %u",
                 static_cast<unsigned long long>(cut.frame), static_cast<unsigned>(cut.tInFrame), _tip,
                 _engine->LineParent(_tip));
        return true;
    }

    // ------------------------------------------------------------------
    // Step 3: truncate input journal after the resume point. Events exactly
    // at it are kept (they happened at the resume point, not after it).
    // ------------------------------------------------------------------
    _line->inputJournal.DropAfter(cut);
    _line->externalEvents.DropAfter(cut);  // Phase 2 Item 6 — markers past the resume point are dead future
    for (auto it = _line->toolEditPayloads.begin(); it != _line->toolEditPayloads.end();)
        it = it->first >= _line->externalEvents.Size() ? _line->toolEditPayloads.erase(it) : std::next(it);
    _bookmarks.DropAfter(cut);  // TD-4 — bookmarks past the resume point are dead future

    // Coverage of the discarded future must go too, or reverse search prunes
    // frames of the new history by the old one. Frames before the resume
    // frame stay indexed; the resume frame itself is re-collected only from
    // the resume point on, so unless the machine stands exactly at that
    // frame's checkpoint it becomes a hole (queries replay it)
    const bool atCheckpoint = _seekLandedOnCheckpoint && !_line->timeline.empty() &&
                              _line->timeline.back().time.frame == cut.frame;
    _line->coverageIndex.DropFramesFrom(cut.frame, !atCheckpoint);
    if (_line == _lines.front().get())
        _shadowCoverageFrom = std::min(_shadowCoverageFrom, cut.frame);   // the folder's next part replaces the cut

    // Port records past the resume point are dead future: the engine cuts
    // its bus journals at the cut with the rest (TruncateTimelineAfter)

    // Phase 4 — write journal: convert the resume point to a globalT and
    // drop records strictly past it. Records exactly at it are kept.
    if (_line->writeJournal)
    {
        _line->writeJournal->DropAfter(GlobalT(cut));
    }
    ClipJournalSegments(GlobalT(cut));

    // The checkpoints after `from` and the engine's records after `cut` go
    // last: the engine's cursors into the controller's journals follow their new ends
    TruncateTimelineAfter(from, cut);

    // ------------------------------------------------------------------
    // Step 4: return to Recording. Next OnFrameBoundary will append a fresh
    // checkpoint at frame `from.frame + 1` (the live emulator's frame
    // counter is set by SeekTo). A stop may have switched the capture flags
    // back off; the machine is parked at `from` after the seek.
    // ------------------------------------------------------------------
    EngageCaptureFeatures();
    SetState(TTDSessionState::Recording);   // the journal, if on, opens a segment at the resume point
    _recordingPaused = false;               // a paused recording goes on from here
    ttd::NoteSessionChange(_context);   // the mode may follow (M4)
    DisarmInputPlayback();  // live input again (journaled while recording)
    // A loaded session had collection switched off; the new history is live
    _context->ttdCoverageActive = _enableCoverageIndex;
    ResumeBusRecording();
    SyncPortJournalHook();

    MLOGINFO("TimeTravelController::ResumeRecordingFrom — resumed at "
             "(frame=%llu, tInFrame=%u); timeline %zu→%zu checkpoints, "
             "journal %zu→%zu events, markers %zu→%zu, state=Recording",
             static_cast<unsigned long long>(from.frame),
             static_cast<unsigned>(from.tInFrame),
             preTimelineSize, _line->timeline.size(),
             preJournalSize, _line->inputJournal.Size(),
             preMarkerCount, _line->externalEvents.Size());

    return true;
}

bool TimeTravelController::ResumeRecordingLive()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Leaving the browse scope: free the decode cache.
    ClearFrameCache();

    if (!_context)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingLive — null _context");
        return false;
    }

    if (_state == TTDSessionState::Recording)
        return true;  // Idempotent

    if (_state == TTDSessionState::Detached && _recordingPaused)
        return ResumeRecordingFrom(_pausedEnd);   // the paused recording goes on where it paused
    if (_state == TTDSessionState::Detached)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingLive — refused: session is Detached "
                    "(use ResumeRecordingFrom to continue from a historical point)");
        return false;
    }

    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingLive — timeline is empty "
                    "(StartRecording begins a fresh session)");
        return false;
    }

    // No-unrecorded-gap guard: the present must still be inside the frame
    // the recording ended in. If the emulator ran while recording was
    // stopped, those frames have no checkpoints and no journaled writes —
    // replaying across the gap from the older checkpoint would silently
    // produce wrong state, so the caller must wipe and StartRecording
    // instead (a fresh session).
    const TTDTimePoint present = CurrentPosition();
    const TTDTimePoint recordedEnd = _line->timeline.back().time;
    if (present.frame != recordedEnd.frame)
    {
        MLOGWARNING("TimeTravelController::ResumeRecordingLive — refused: present frame %llu is %s "
                    "the recorded end frame %llu (unrecorded gap; StartRecording instead)",
                    static_cast<unsigned long long>(present.frame),
                    present.frame < recordedEnd.frame ? "before" : "past",
                    static_cast<unsigned long long>(recordedEnd.frame));
        return false;
    }

    // Feature stewardship as in StartRecording: re-enable capture flags if
    // another surface released them while recording was stopped. Flipping
    // kDebugMode swaps the memory interface, so pause if running
    // (defensive; the debugger browse/leave flow calls this while paused).
    Emulator* emu = _context->pEmulator;
    // The CPU held while the session changes (Emulator::CpuHold): invisible, the pause is left as it was. Paused is
    // not idle - a direct run (run_frames on a paused machine) records too: the hold waits for it; on the machine's
    // own thread it is free (nested)
    std::optional<Emulator::CpuHold> cpuHold;
    if (emu)
        cpuHold.emplace(*emu, "ttd");

    EngageCaptureFeatures();

    // Instructions executed since the stop wrote nothing to the journal: the
    // segment closed at the stop, a new one opens here (SetState below)

    // The port-read journal has no room for a gap: a replay across the reads
    // made while stopped would hand out every later record one read early
    if (GlobalT(present) != _recordingStoppedAtT)
        DropPortJournal("the machine ran unrecorded between the stop and the resume");

    SetState(TTDSessionState::Recording);
    DisarmInputPlayback();  // live input again (journaled while recording)
    _context->ttdCoverageActive = _enableCoverageIndex;
    ResumeBusRecording();
    SyncPortJournalHook();

    MLOGINFO("TimeTravelController::ResumeRecordingLive — resumed at (frame=%llu, tInFrame=%u); "
             "timeline keeps %zu checkpoints, appending after (frame=%llu, tInFrame=%u)",
             static_cast<unsigned long long>(present.frame),
             static_cast<unsigned>(present.tInFrame),
             _line->timeline.size(),
             static_cast<unsigned long long>(recordedEnd.frame),
             static_cast<unsigned>(recordedEnd.tInFrame));

    // Published while the machine is still parked (it records once resumed)
    PublishSessionInfo();

    cpuHold.reset();

    return true;
}

void TimeTravelController::SetHistoryLimit(uint64_t maxFrames, uint64_t maxBytes)
{
    // A recording machine is parked by the operation (the Qt history combo
    // calls this from the UI thread while it records): the eviction never
    // runs beside its capture
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _historyLimitFrames.store(maxFrames, std::memory_order_release);
    _historyLimitBytes.store(maxBytes, std::memory_order_release);
    ApplyHistoryPolicy();
    _tierCheckedFiles = UINT64_MAX;   // the window changed: checked in full
    // With the disk tier the limit moves segments out of memory whatever the state (nothing is lost); without it a
    // limit drops history only while recording
    if (_state == TTDSessionState::Recording || DiskTierActive())
        EnforceHistoryLimit();
    NotifyReadoutsChanged(_context, "ttd.limit");
}

void TimeTravelController::SetReadBackCapacity(size_t segments)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _readBackCapacity = std::max<size_t>(segments, 1);
    TrimReadBackCache({TimeTravelEngine::kNoLine, SIZE_MAX});
}

void TimeTravelController::HoldSegmentFilesForTesting(bool hold)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    _holdSegmentFiles = hold;
    if (hold)
        return;
    for (auto& [key, path] : _heldSegmentFiles)
        _segmentFiles[key] = std::move(path);
    _heldSegmentFiles.clear();
    ++_segmentFilesSerial;
    EnforceHistoryLimit();
}

uint64_t TimeTravelController::BlobBytes(const TTDCheckpoint& cp)
{
    uint64_t bytes = 0;
    for (const auto& blob : cp.peripheralBlobs)
        bytes += blob.second.size();
    return bytes;
}

uint64_t TimeTravelController::HistoryBytes() const
{
    return _engine->PieceStore().ArenaBytes() + _blobBytes;
}

void TimeTravelController::ApplyHistoryPolicy()
{
    // The engine keeps every segment; the limits drop them here
    // (EnforceHistoryLimit). With a frame limit a segment is an eighth of the
    // window (the history holds up to that much more), otherwise a baseline
    // every minute
    constexpr uint64_t kSegmentFrames = 60 * 50;
    const uint64_t frames = _historyLimitFrames.load(std::memory_order_acquire);
    TTDHistoryPolicy policy;
    policy.mode = TTDHistoryMode::Growable;
    policy.segmentFrames = static_cast<uint32_t>(frames ? std::clamp<uint64_t>(frames / 8, 1, kSegmentFrames) : kSegmentFrames);
    _engine->SetHistoryPolicy(policy);
}

void TimeTravelController::EnforceHistoryLimit()
{
    // Whole segments, oldest first: while the next one alone covers the frame
    // window (what the engine's ring does), and while the store is over budget
    const uint64_t frames = _historyLimitFrames.load(std::memory_order_acquire);
    const uint64_t bytes = _historyLimitBytes.load(std::memory_order_acquire);
    // Two tiers: with a recording folder nothing is dropped, segments leave memory for their files
    if (DiskTierActive())
    {
        if (frames != 0 || bytes != 0)
            EnforceDiskTier(frames, bytes);
        return;
    }
    const auto& segments = _engine->Segments();
    while (frames != 0 && segments.size() >= 2 && _engine->Frames().LastFrame() - segments[1].firstFrame >= frames &&
           _engine->DropOldestHeldSegment())
    {
    }
    while (bytes != 0 && HistoryBytes() > bytes && _engine->DropOldestHeldSegment())
    {
    }
    SyncTimelineFront();
}

bool TimeTravelController::DiskTierActive() const
{
    return _shadowFolder && !_shadowFilesStopped && !_shadowDiskStop && _shadowEngine == _engine.get() &&
           _engine->IsSessionOpen() && !_engine->IsReadOnly();
}

void TimeTravelController::NoteSegmentFile(uint32_t line, const std::string& path, size_t firstCheckpoint)
{
    if (_holdSegmentFiles)
    {
        _heldSegmentFiles.push_back({{line, firstCheckpoint}, path});
        return;
    }
    _segmentFiles[{line, firstCheckpoint}] = path;
    ++_segmentFilesSerial;
}

void TimeTravelController::EnforceDiskTier(uint64_t frames, uint64_t bytes)
{
    TimeTravelEngine& engine = *_engine;
    // Cheap per frame: the window moves only when a segment starts or a file completes; the budget only when over
    const bool over = bytes != 0 && HistoryBytes() > bytes;
    if (!over && _tierCheckedFiles == _segmentFilesSerial && _tierCheckedSegment == engine.SegmentSerial())
        return;
    _tierCheckedFiles = _segmentFilesSerial;
    _tierCheckedSegment = engine.SegmentSerial();

    using Key = std::pair<uint32_t, size_t>;
    struct Entry
    {
        Key key;
        uint64_t seq = 0;
        uint64_t span = 0;
    };
    std::vector<Entry> all;
    for (uint32_t line = 0; line < engine.LineIds(); ++line)
        if (const std::deque<TTDSegmentInfo>* segments = engine.LineSegments(line))
            for (size_t k = 0; k < segments->size(); ++k)
                all.push_back({{line, k}, (*segments)[k].captureSeq, engine.SegmentFrameSpan(line, k)});
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.seq < b.seq; });

    // The memory window: the most recent frames over all branches in capture order, and the active lineage's last
    // frames (a branch's segments, then its parent's up to the fork, and so on)
    std::set<Key> window;
    if (frames != 0)
    {
        uint64_t covered = 0;
        for (auto it = all.rbegin(); it != all.rend() && covered < frames; ++it)
        {
            window.insert(it->key);
            covered += it->span;
        }
        covered = 0;
        size_t bound = SIZE_MAX;
        for (uint32_t line = engine.ActiveLine(); engine.HasLine(line) && covered < frames;
             line = engine.LineParent(line))
        {
            const std::deque<TTDSegmentInfo>& segments = *engine.LineSegments(line);
            for (size_t k = segments.size(); k-- > 0 && covered < frames;)
            {
                if (segments[k].firstCheckpoint > bound)
                    continue;
                window.insert({line, k});
                covered += engine.SegmentFrameSpan(line, k);
            }
            bound = engine.LineForkCheckpoint(line);
        }
    }
    auto info = [&](const Key& key) -> const TTDSegmentInfo& { return (*engine.LineSegments(key.first))[key.second]; };
    auto evictable = [&](const Key& key) {
        const TTDSegmentInfo& s = info(key);
        return s.resident && !engine.SegmentHeldByHead(key.first, key.second) &&
               _segmentFiles.count({key.first, s.firstCheckpoint}) != 0;
    };
    auto evict = [&](const Key& key) {
        std::string why;
        if (!engine.EvictSegment(key.first, key.second, why))
        {
            MLOGWARNING("TimeTravelController: segment %zu of branch %u stays in memory: %s", key.second, key.first,
                        why.c_str());
            return false;
        }
        return true;
    };

    // Read-back segments the window now holds (or the head reads) are window segments, not the cache's
    for (const Entry& e : all)
    {
        const TTDSegmentInfo& s = info(e.key);
        if (s.resident && s.readBack && (window.count(e.key) || engine.SegmentHeldByHead(e.key.first, e.key.second)))
        {
            // A window segment is whole: one read back in part is read again whole first
            if (!s.Whole() && !LoadSegmentFromFile(e.key.first, e.key.second, SIZE_MAX))
                continue;
            engine.SetSegmentReadBack(e.key.first, e.key.second, false);
        }
    }
    // The frame window: what lies outside it leaves memory once its file is complete (T-C10); the cache keeps its own
    if (frames != 0)
        for (const Entry& e : all)
            if (!window.count(e.key) && !info(e.key).readBack && evictable(e.key))
                evict(e.key);
    // The budget: the cache first (least recently used), then outside the window, then the window, oldest first
    if (bytes != 0 && HistoryBytes() > bytes)
    {
        std::vector<Entry> cache;
        for (const Entry& e : all)
            if (info(e.key).readBack && evictable(e.key))
                cache.push_back(e);
        std::sort(cache.begin(), cache.end(),
                  [&](const Entry& a, const Entry& b) { return info(a.key).lastUse < info(b.key).lastUse; });
        for (const Entry& e : cache)
            if (HistoryBytes() > bytes)
                evict(e.key);
        for (const int pass : {0, 1})
            for (const Entry& e : all)
                if (HistoryBytes() > bytes && (window.count(e.key) != 0) == (pass == 1) && evictable(e.key))
                    evict(e.key);
    }
}

bool TimeTravelController::LoadSegmentFromFile(uint32_t line, size_t segment, size_t upTo)
{
    TimeTravelEngine& engine = *_engine;
    const std::deque<TTDSegmentInfo>* segments = engine.LineSegments(line);
    if (!segments || segment >= segments->size())
        return false;
    const TTDSegmentInfo& s = (*segments)[segment];
    if (upTo == SIZE_MAX ? s.Whole() : s.Holds(upTo))
        return true;
    struct ReadBackTimer
    {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        uint64_t& sink;
        ~ReadBackTimer()
        {
            sink += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
        }
    } readBackTimer{std::chrono::steady_clock::now(), _perf.readBackNs};
    const auto it = _segmentFiles.find({line, s.firstCheckpoint});
    std::string why = "its file is not known";
    bool ok = false;
    if (it != _segmentFiles.end())
    {
        TTDFileSource file(it->second);
        if (!file.Valid())
            why = it->second + ": " + file.Error();
        // One checkpoint: through the file's seek index, the stretch between two full tables that holds it (a few
        // reads of the parts it needs). It joins the stretches of the segment in memory, whose versions stay (a
        // query may hold them). A file without the index (unfinished, joined) is read from its start, below
        else if (upTo != SIZE_MAX && _segmentWindowReads && engine.ReadBackSegmentWindow(line, segment, file, why, upTo))
        {
            ok = true;
            ++_readBackWindowLoads;
        }
        else
        {
            // The whole segment, or (no seek index) its start up to the checkpoint: in place of the part in memory,
            // and whole when a part was there already (the second restore in it)
            if (s.resident)
            {
                std::string held;
                if (!engine.EvictSegment(line, segment, held))
                {
                    MLOGWARNING("TimeTravelController: segment %zu of branch %u cannot be read whole: %s", segment, line,
                                held.c_str());
                    return false;
                }
                upTo = SIZE_MAX;
            }
            // The file in one read: the container's index checks every record header of every part, a read each
            // (hundreds a file, 7 % of a seek into it, P1.S10 seek tails). The buffer is kept for the next one
            TTDMemorySource source(std::move(_readBackFileBytes));
            source.bytes.resize(static_cast<size_t>(file.Size()));
            if (!file.ReadAt(0, source.bytes.data(), source.bytes.size()))
                why = it->second + ": the file cannot be read";
            else
                ok = engine.ReadBackSegmentFrom(line, segment, source, why, upTo);
            _readBackFileBytes = std::move(source.bytes);
        }
    }
    if (!ok)
    {
        ++_readBackFailures;
        MLOGWARNING("TimeTravelController: segment %zu of branch %u cannot be read back: %s", segment, line,
                    why.c_str());
        return false;
    }
    ++_readBackLoads;
    TrimReadBackCache({line, segment});
    return true;
}

void TimeTravelController::TrimReadBackCache(std::pair<uint32_t, size_t> keep)
{
    if (_readBackUnbounded)
        return;
    TimeTravelEngine& engine = *_engine;
    while (engine.ReadBackSegments() > _readBackCapacity)
    {
        // The least recently used one goes (never the one just read: its restore runs now)
        std::pair<uint32_t, size_t> oldest{TimeTravelEngine::kNoLine, 0};
        uint64_t oldestUse = UINT64_MAX;
        for (uint32_t line = 0; line < engine.LineIds(); ++line)
            if (const std::deque<TTDSegmentInfo>* segments = engine.LineSegments(line))
                for (size_t k = 0; k < segments->size(); ++k)
                {
                    const TTDSegmentInfo& s = (*segments)[k];
                    if (s.readBack && s.lastUse < oldestUse && std::make_pair(line, k) != keep &&
                        !engine.SegmentHeldByHead(line, k))
                    {
                        oldest = {line, k};
                        oldestUse = s.lastUse;
                    }
                }
        std::string why;
        if (oldest.first == TimeTravelEngine::kNoLine || !engine.EvictSegment(oldest.first, oldest.second, why))
            break;
    }
}

bool TimeTravelController::ReadBackAll(std::string& error)
{
    TimeTravelEngine& engine = *_engine;
    // Nothing on disk only, and no segment in memory in part (a seek's read back)
    if (engine.EvictedSegments() == 0 && engine.ReadBackSegments() == 0)
        return true;
    _readBackUnbounded = true;
    for (uint32_t line = 0; line < engine.LineIds(); ++line)
        if (const std::deque<TTDSegmentInfo>* segments = engine.LineSegments(line))
            for (size_t k = 0; k < segments->size(); ++k)
                if (!(*segments)[k].Whole() && !LoadSegmentFromFile(line, k, SIZE_MAX))
                {
                    error = "segment " + std::to_string(k) + " of branch " + std::to_string(line) +
                            " cannot be read back from its file";
                    return false;
                }
    return true;
}

void TimeTravelController::ReleaseAllReadBack()
{
    _readBackUnbounded = false;
    TrimReadBackCache({TimeTravelEngine::kNoLine, SIZE_MAX});
}

void TimeTravelController::SyncTimelineFront()
{
    // An engine without a session holds no history to follow: a test's shadow engine (SetShadowEngine) takes the
    // captures, this one stays closed, and "nothing held" erased the whole timeline, then read its front
    if (!_engine->IsSessionOpen())
        return;
    const size_t held = _engine->CheckpointCount() - _engine->FirstCheckpoint();
    if (_line->timeline.size() <= held)
        return;
    const size_t count = _line->timeline.size() - held;
    for (size_t i = 0; i < count; ++i)
    {
        _blobBytes -= BlobBytes(_line->timeline[i]);
    }
    _line->timeline.erase(_line->timeline.begin(), _line->timeline.begin() + static_cast<std::ptrdiff_t>(count));
    NoteTimelineEnd();
    _evictedCheckpoints += count;

    // The journals start where the history now starts
    const TTDCheckpoint& front = _line->timeline.front();
    _engine->Writes().DropBefore(CheckpointStartT(front));
    _line->inputJournal.DropBefore(front.time);
    _line->externalEvents.DropBefore(front.time);
    _bookmarks.DropBefore(front.time);
    // (the engine dropped the bus journals with its segments)
    if (_inputPlaybackArmed)
        _line->inputCursor = _line->inputJournal.FirstIndexAtOrAfter(InputEventTimeNow(_context));
    ClearFrameCache();
}

std::vector<TTDRestoreIssue> TimeTravelController::PlanCut(const TTDTimePoint& from) const
{
    std::vector<TTDRestoreIssue> issues;
    IMediaHistory* media = _context ? _context->pMediaManager : nullptr;
    const int64_t at = TimelineIndexAtOrBefore(from);
    if (!media || at < 0)
        return issues;
    const int64_t index = _engine->CheckpointIndexOf({0, _line->timeline[static_cast<size_t>(at)].time.frame, 0});
    if (index < 0)
        return issues;
    std::vector<MediaVersionInfo> live;
    media->CurrentVersions(live);
    const std::vector<TTDMediaSlot>& slots = _engine->MediaSlots();
    for (size_t s = 0; s < slots.size(); ++s)
    {
        TTDMediaVersion recorded;
        if (!_engine->MediaVersionAt(size_t(index), s, recorded))
            continue;
        const auto it = std::find_if(live.begin(), live.end(),
                                     [&](const MediaVersionInfo& v) { return v.slot == slots[s].slot; });
        const uint64_t now = it == live.end() ? 0 : it->contentId;
        std::string why;
        if (now == 0)
            continue;   // an empty slot is empty whatever is decided
        if (now != recorded.contentId)
            why = recorded.contentId == 0 ? "a medium is in the slot that was empty there"
                                          : "another medium than the recording's is in the slot";
        else if (recorded.contentId != 0 && !media->Reaches(slots[s].slot, recorded.version))
            why = "written since that point beyond what its undo log keeps";
        if (why.empty())
            continue;
        TTDRestoreIssue issue;
        issue.kind = TTDRestoreIssueKind::MediaVersionDiffers;
        issue.severity = TTDRestoreStatus::NotBitExact;
        issue.detail = slots[s].slot + ": " + why;
        issues.push_back(std::move(issue));
    }
    return issues;
}

int64_t TimeTravelController::TimelineIndexAtOrBefore(const TTDTimePoint& t) const
{
    // Checkpoints sit at frame boundaries (tInFrame 0): the one at or before
    // t is the last whose frame is at or before t's
    const int64_t index = _engine->CheckpointAtOrBefore(t.frame);
    if (index < 0)
        return -1;
    const size_t i = static_cast<size_t>(index) - _engine->FirstCheckpoint();
    return i < _line->timeline.size() ? static_cast<int64_t>(i) : -1;
}

void TimeTravelController::SetShadowEngine(TimeTravelEngine* engine)
{
    // Detaching keeps what the engine recorded (a benchmark reads it after the run)
    if (!engine)
        ArmShadowRegions(false);
    _shadowEngine = engine;
    _shadowRescan = true;
}

void TimeTravelController::RegisterScreenshotStream(TimeTravelEngine& engine)
{
    // Frame-boundary stream 0 (D19, phase-4 TDD §5.4): the final picture of
    // the frame that just ended, the one a seek to this frame shows. Off
    // until switched on: a frame with it off costs one mask check
    if (engine.Streams().IsRegistered(kScreenshotStream))
        return;
    engine.Streams().Register(kScreenshotStream, "screenshot", [this, &engine](const TTDPosition& at) {
        Screen* screen = _context ? _context->pScreen : nullptr;
        if (!screen)
            return;
        const FramebufferDescriptor& fb = screen->GetFramebufferDescriptor();
        if (!fb.memoryBuffer || fb.memoryBufferSize == 0)
            return;
        // Width, height and video mode first: a mode change needs no special case
        std::vector<uint8_t>& copy = _screenshotScratch;
        copy.resize(5 + fb.memoryBufferSize);
        std::memcpy(copy.data(), &fb.width, 2);
        std::memcpy(copy.data() + 2, &fb.height, 2);
        copy[4] = static_cast<uint8_t>(fb.videoMode);
        std::memcpy(copy.data() + 5, fb.memoryBuffer, fb.memoryBufferSize);
        engine.AddFrameStreamCopy(kScreenshotStream, at.frame, copy.data(), copy.size());
    });
}

void TimeTravelController::NoteFact(const TTDEvent& ev)
{
    if (_state != TTDSessionState::Recording || _inReplayMode || !_shadowEngine)
        return;
    TTDPendingFact fact;
    fact.at = {_context->emulatorState.frame_counter, TInFrameNow()};
    // The step crossed the frame's end, which the frame loop handles after it
    if (const uint32_t span = FrameSpan(); span && fact.at.tInFrame >= span)
    {
        fact.at.frame += fact.at.tInFrame / span;
        fact.at.tInFrame %= span;
    }
    fact.ev = ev;
    _shadowFacts.push_back(fact);
}

void TimeTravelController::NoteMediaChange(const char* slot, const char* what)
{
    // M3 (Q4, owner 2026-10-10): the history keeps that the medium changed and what came in, then ports and sectors
    // only. A cut at this boundary: the change landed before the boundary's checkpoint, so the checkpoint holds the
    // devices after it, and a replay or a run on the history that reaches the boundary restores it
    if (_state != TTDSessionState::Recording || _inReplayMode || !_shadowEngine || !_context)
        return;
    const std::string text = std::string(slot ? slot : "") + " " + (what ? what : "");
    TTDPendingFact fact;
    fact.at = {_context->emulatorState.frame_counter, 0};
    fact.ev.kind = TTDEventKind::MediaChange;
    fact.ev.payload = _shadowEngine->Payloads().Store(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    _shadowFacts.push_back(fact);
}

void TimeTravelController::NoteRzxFrameEnd(uint64_t rzxFrame, bool interrupt)
{
    TTDEvent ev;
    ev.kind = TTDEventKind::InterruptFrame;
    std::memcpy(ev.args, &rzxFrame, sizeof(rzxFrame));
    ev.args[kInterruptFrameInterruptArg] = interrupt ? 1 : 0;
    NoteFact(ev);
}

void TimeTravelController::NoteReplaySource(TTDReplaySource source)
{
    TTDEvent ev;
    ev.kind = TTDEventKind::ReplaySourceChange;
    ev.args[0] = static_cast<uint8_t>(source);
    NoteFact(ev);
}

std::string TimeTravelController::ShadowRecordingFolder() const
{
    return _shadowFolder ? _shadowFolder->Path() : std::string();
}

void TimeTravelController::FinishShadowFiles()
{
    // The facts, the coverage and the bookmarks as they are at the end: a
    // finished recording's folder loads like a saved session
    if (_shadowWriter && _shadowEngine)
    {
        // The trunk's coverage as a part: from where the last part's open blocks started (a pause wrote the whole
        // index before 2026-11-21: 180 ms and 90 MB at 240,000 frames)
        _shadowWriter->SetHolderStreams(SessionHolderStreams(/*declareAll=*/true, _shadowCoverageFrom));
        _shadowLastCoveragePartFrom = _shadowCoverageFrom;
        _shadowCoverageFrom = _lines.front()->coverageIndex.RepeatFrom();
    }
    FinishLineFiles();   // the folder stays the session's until a new one starts or it is invalidated
}

bool TimeTravelController::CheckShadowDiskSpace()
{
    _shadowSinceSpaceCheck = 0;
    if (!_shadowFolder)
        return false;
    uint64_t free = UINT64_MAX;
    if (_freeSpaceProbe)
        free = _freeSpaceProbe(_shadowFolder->Path());
    else
    {
        std::error_code ec;
        const std::filesystem::space_info space =
            std::filesystem::space(FileHelper::ToFsPath(_shadowFolder->Path()), ec);
        if (!ec)
            free = space.available;
    }
    // Ten minutes at the rate the folder grew so far (50 frames a second)
    const uint64_t perFrame = _shadowFramesWritten ? _shadowClosedBytes / _shadowFramesWritten : 0;
    const uint64_t warn = std::max<uint64_t>(kTTDDiskWarnBytes, perFrame * 50 * 600);
    const TTDDiskSpace before = _shadowDiskSpace;
    _shadowDiskSpace = free < kTTDDiskStopBytes ? TTDDiskSpace::Full : free < warn ? TTDDiskSpace::Low : TTDDiskSpace::Ok;
    if (_shadowDiskSpace == TTDDiskSpace::Low && before != TTDDiskSpace::Low)
        MLOGWARNING("TimeTravelController: %llu MB free for the recording's files in %s; they stop under %llu MB",
                    static_cast<unsigned long long>(free >> 20), _shadowFolder->Path().c_str(),
                    static_cast<unsigned long long>(kTTDDiskStopBytes >> 20));
    if (_shadowDiskSpace != TTDDiskSpace::Full)
        return true;
    if (before != TTDDiskSpace::Full)
        MLOGWARNING("TimeTravelController: the disk is full (%llu MB free): the recording pauses, its files are "
                    "finished whole",
                    static_cast<unsigned long long>(free >> 20));
    // S-7: the open file is finished whole and the recording stops at this frame's end (OnFrameBoundary); a new
    // recording checks again and writes files when the space is back
    FinishLineFiles();
    _shadowDiskStop = true;
    return false;
}

bool TimeTravelController::StartLineFiles(TimeTravelEngine& engine)
{
    WaitFinishingFiles();   // the paused file's end decides where the next starts (_shadowJournalEnds)
    if (!_shadowFolder || _shadowWriter || engine.Segments().empty() || !CheckShadowDiskSpace())
        return false;
    const uint32_t line = engine.ActiveLine();
    // A branch without files is written from its fork only (its first file holds the fork's copy whole); one
    // loaded or forked before the folder's files covered it stays in memory (storage.md §5.2)
    // A branch forked while this folder is written starts from its fork copy, even when a capture began another
    // segment before this first chance (segments of one frame)
    const bool firstFile = line != 0 && !_shadowLinesWithFiles.count(line);
    if (firstFile && engine.Segments().back().firstCheckpoint != engine.FirstCheckpoint() &&
        engine.Segments().front().captureSeq <= _shadowFolderSerial)
        return false;
    TTDSessionSaveParams params = _shadowParams;
    params.fileLine = line;
    params.seekIndex = _segmentSeekIndex;
    // After a pause the line's new file starts at the baseline after the resume: it takes the records between
    // the paused file's end and that baseline (before 2026-11-21 that frame was in no file)
    const ShadowJournalEnds ends = std::exchange(_shadowJournalEnds, {});
    if (!firstFile && ends.line == line && ends.ends.set && engine.Segments().back().firstCheckpoint == ends.checkpoints &&
        engine.BusReads().Size() >= ends.ends.cursors[0] && engine.BusWrites().Size() >= ends.ends.cursors[1] &&
        engine.MediaReads().Size() >= ends.ends.cursors[2])
        params.journalsFrom = ends.ends;
    if (line != 0 && !params.lineMeta.count(line))
        params.lineMeta[line] = BranchRecordBytes(line);
    TTDRecordingFolder* folder = _shadowFolder.get();
    _shadowWriter = std::make_unique<TTDRecordingWriter>(folder->LinePaths(line), params);
    _shadowWriter->SetOnFileClosed([this, folder, line](const std::string& path, size_t firstCheckpoint) {
        folder->NoteSegmentClosed(path);
        NoteSegmentFile(line, path, firstCheckpoint);
        std::error_code ec;
        const uint64_t size = std::filesystem::file_size(FileHelper::ToFsPath(path), ec);
        _shadowClosedBytes += ec ? 0 : size;
    });
    // The trunk's files closed at the next baseline carry the coverage index's part since the last one: a pause
    // writes only what came after (0.4-0.5 s for a pause after 240,000 frames without one, P1.S10 seek tails)
    _shadowCoverageParts.clear();
    if (line == kTTDTrunk)
        _shadowWriter->SetFileEndStreams([this](uint32_t file) {
            std::vector<TTDHolderStream> streams;
            std::vector<uint8_t> coverage = CoverageBytes(*_lines.front(), _shadowCoverageFrom);
            if (coverage.empty())
                return streams;
            TTDByteWriter from;
            from.U64(_shadowCoverageFrom);
            streams.push_back({holderstream::kCoverageFrom, "coverage-from", std::move(from.bytes)});
            streams.push_back({holderstream::kCoverage, "coverage", std::move(coverage)});
            _shadowCoverageParts[file] = _shadowCoverageFrom;
            _shadowCoverageFrom = _lines.front()->coverageIndex.RepeatFrom();
            return streams;
        });
    std::string why;
    if (!(firstFile ? _shadowWriter->BeginAt(engine, 0, why) : _shadowWriter->Begin(engine, why)))
    {
        MLOGWARNING("TimeTravelController: the recording's files of branch %u: %s", line, why.c_str());
        _shadowWriter.reset();
        return false;
    }
    _shadowWriterLine = line;
    _shadowLinesWithFiles.insert(line);
    return true;
}

void TimeTravelController::FinishLineFiles()
{
    WaitFinishingFiles();   // an earlier pause's file first: one file finishes at a time
    if (!_shadowWriter)
        return;
    // Finished on the line it writes (the view may be on an ancestor)
    TimeTravelEngine& engine = _shadowEngine ? *_shadowEngine : *_engine;
    const uint32_t viewed = engine.ActiveLine();
    if (viewed != _shadowWriterLine && engine.HasLine(_shadowWriterLine))
        engine.ViewLine(_shadowWriterLine);
    // A pause lays the rest out and goes on; the writer thread writes it and the index behind it (the parts
    // hold their bytes: the thread reads no engine data). A stop waits, its folder is whole when it returns
    const bool background = _finishFilesInBackground;
    bool finished = background ? _shadowWriter->FinishQueue(engine) : _shadowWriter->Finish(engine);
    if (background && !finished)
        finished = _shadowWriter->FinishWait() && finished;   // a failed layout: closed now, as a stop does
    if (!finished)
        MLOGWARNING("TimeTravelController: the shadow session's files: %s", _shadowWriter->Error().c_str());
    // A pause: the file ends where the machine stands, the line's next file starts at a new baseline
    _shadowJournalEnds = {};
    if (!finished)
        _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;   // the part may not be on disk: the next one whole
    if (finished && _shadowWriterLine == _tip && engine.ActiveLine() == _shadowWriterLine)
        _shadowJournalEnds = {_shadowWriterLine, engine.CheckpointCount(),
                              TTDSessionWriter::JournalEnds(engine, GlobalT(CurrentPosition()))};
    if (engine.HasLine(_shadowWriterLine))
        engine.RequestBaseline(_shadowWriterLine);
    if (viewed != engine.ActiveLine() && engine.HasLine(viewed))
        engine.ViewLine(viewed);
    if (background && finished)
        _finishingWriter = std::move(_shadowWriter);
    _shadowWriter.reset();
}

void TimeTravelController::WaitFinishingFiles()
{
    if (!_finishingWriter)
        return;
    if (!_finishingWriter->FinishWait())
    {
        // As a stop's failed finish (FinishLineFiles): the next file starts at a baseline of its own and holds the
        // whole coverage index
        MLOGWARNING("TimeTravelController: the shadow session's files: %s", _finishingWriter->Error().c_str());
        _shadowJournalEnds = {};
        _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;
    }
    _finishingWriter.reset();
}

void TimeTravelController::WaitShadowFiles()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    WaitFinishingFiles();
}

void TimeTravelController::PollFinishingFiles()
{
    if (_finishingWriter && _finishingWriter->FinishWritten())
        WaitFinishingFiles();
}

void TimeTravelController::DiscardShadowFiles()
{
    _finishingWriter.reset();   // its thread writes what it holds and stops; the files go with the folder
    _shadowWriter.reset();   // its thread stops; the files go with the folder
    if (_shadowFolder)
        _shadowFolder->Discard();
    _shadowFolder.reset();
    _shadowLinesWithFiles.clear();
    _shadowJournalEnds = {};
    _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;
    _segmentFiles.clear();   // the files are gone (the session goes with them: ResetShadow)
    _heldSegmentFiles.clear();
    _shadowFilesStopped = false;
    _shadowDiskStop = false;
    _shadowDiskSpace = TTDDiskSpace::Ok;
    _shadowClosedBytes = 0;
    _shadowFramesWritten = 0;
}

void TimeTravelController::KeepShadowFiles()
{
    FinishShadowFiles();
    if (_shadowFolder && _shadowFolder->Segments().empty())
        _shadowFolder->Discard();
    else if (_shadowFolder)
        MLOGINFO("TimeTravelController: the black box's previous recording stays in %s", _shadowFolder->Path().c_str());
    _shadowFolder.reset();
    _shadowLinesWithFiles.clear();
    _shadowJournalEnds = {};
    _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;
    _shadowFilesStopped = false;
    _shadowDiskStop = false;
    _shadowDiskSpace = TTDDiskSpace::Ok;
    _shadowClosedBytes = 0;
    _shadowFramesWritten = 0;
}

void TimeTravelController::ResetShadow()
{
    // The session in memory goes, and its files with it: a recording's folder
    // lives as long as its session (a saved session is a file of its own; a
    // crash leaves the folder, which the startup cleanup removes after 7 days)
    DiscardShadowFiles();
    ArmShadowRegions(false);
    _shadowDeviceRegions.clear();
    if (_shadowEngine)
        _shadowEngine->EndSession();
    _segmentFiles.clear();
    _heldSegmentFiles.clear();
    _tierCheckedFiles = UINT64_MAX;
    // The engine holds the trunk alone now: so do the controller's lines
    ResetBranches();
}

void TimeTravelController::ArmShadowRegions(bool on)
{
    if (_shadowArmed == on)
        return;
    for (ITTDRegionSource* source : _peripherals.RegionSources())
        source->TTDArmRegions(on);
    _shadowArmed = on;
}

bool TimeTravelController::MediaReadAdapter::Playing() const
{
    return engine && engine->MediaReads().GetMode() == TTDMediaJournal::Mode::Play;
}

bool TimeTravelController::MediaReadAdapter::Play(const std::string& slot, uint64_t lba, uint8_t* out, size_t size)
{
    return engine && engine->MediaReads().PlayNext(slot, lba, out, size);
}

void TimeTravelController::MediaReadAdapter::Record(const std::string& slot, uint64_t lba, const uint8_t* bytes,
                                                 size_t size)
{
    if (!engine || engine->MediaReads().GetMode() != TTDMediaJournal::Mode::Record || !_owner._context)
        return;
    const EmulatorState& st = _owner._context->emulatorState;
    const Z80* z80 = _owner._context->pCore ? _owner._context->pCore->GetZ80() : nullptr;
    engine->MediaReads().Append(st.frame_counter, z80 ? st.TtdTInFrame(z80->t) : 0, slot, lba, bytes, size);
}

void TimeTravelController::SyncMediaReadJournal()
{
    if (!_context || !_context->pMediaManager)
        return;
    if (_inReplayMode && _replayEngine && _replayEngine->MediaReads().GetMode() == TTDMediaJournal::Mode::Play)
        _mediaReads.engine = _replayEngine;
    else if (_state == TTDSessionState::Recording && _shadowEngine && _shadowEngine->IsSessionOpen())
        _mediaReads.engine = _shadowEngine;
    else
        _mediaReads.engine = nullptr;
    _context->pMediaManager->SetReadJournal(_mediaReads.engine ? &_mediaReads : nullptr);
    // The interrupt-vector journal follows the same engine (recorded or played)
    TTDPortJournal* vectors = _mediaReads.engine ? &_mediaReads.engine->BusVectors() : nullptr;
    _context->ttdVectors = vectors && vectors->GetMode() != TTDPortJournal::Mode::Off ? vectors : nullptr;
}

std::vector<TTDRegionDesc> TimeTravelController::LiveRegions() const
{
    std::vector<TTDRegionDesc> regions;
    TTDRegionDesc ram;
    ram.id = TTDRegionId::MachineRam;
    ram.name = "ram";
    ram.pieces = static_cast<uint32_t>(_modelRamPages) * 4;
    ram.bytes = ram.pieces * kTTDPieceSize;
    ram.memory = _memory ? _memory->RAMPageAddress(0) : nullptr;
    regions.push_back(ram);
    std::vector<TTDDeviceRegion> device;
    _peripherals.CollectRegions(device);
    for (const TTDDeviceRegion& r : device)
        regions.push_back(r.desc);
    return regions;
}

void TimeTravelController::CheckEngineCheckpoint(size_t index, bool forReplay)
{
    _lastEngineCheck = _replayEngine->CheckConfiguration(
        index, CaptureConfigFingerprint(*_context, _replayRomSignature), forReplay);
    for (const TTDRestoreIssue& issue : _replayIssues)
        _lastEngineCheck.Add(issue);
    if (!forReplay)
        return;
    // The media the restore could not set to their recorded versions (SetMediaToCheckpoint)
    for (const TTDRestoreIssue& issue : _mediaIssues)
        _lastEngineCheck.Add(issue);
}

void TimeTravelController::SetMediaToCheckpoint(size_t index)
{
    // Every medium to its version at this checkpoint (its undo log: written sectors and tracks, the write-protect
    // switch), before the devices load: a controller's transfer position points into its medium, and a replay from
    // here reads what the recording read
    _mediaIssues.clear();
    IMediaHistory* media = _context->pMediaManager;
    if (!media)
        return;
    std::vector<MediaVersionInfo> live;
    media->CurrentVersions(live);
    const std::vector<TTDMediaSlot>& slots = _replayEngine->MediaSlots();
    for (size_t s = 0; s < slots.size(); ++s)
    {
        TTDMediaVersion recorded;
        if (!_replayEngine->MediaVersionAt(index, s, recorded))
            continue;
        const auto it = std::find_if(live.begin(), live.end(),
                                     [&](const MediaVersionInfo& v) { return v.slot == slots[s].slot; });
        const TTDMediaVersion now = it == live.end() ? TTDMediaVersion{} : TTDMediaVersion{it->contentId, it->version};
        if (now.contentId == recorded.contentId && (recorded.contentId == 0 || media->SetHead(slots[s].slot, recorded.version)))
            continue;
        TTDRestoreIssue issue;
        issue.kind = TTDRestoreIssueKind::MediaVersionDiffers;
        issue.severity = TTDRestoreStatus::NotBitExact;
        issue.detail = slots[s].slot +
                       (now.contentId != recorded.contentId ? ": another medium than the recording's"
                                                            : ": written since this point beyond what its undo log keeps") +
                       " (the replay reads the recorded sectors; the controller's state where it stops may differ)";
        _mediaIssues.push_back(std::move(issue));
    }
}

void TimeTravelController::SetReplaySource(TimeTravelEngine* engine)
{
    // Null: the session's own engine (a seek always has one to restore from)
    if (!engine)
        engine = _engine.get();
    _replayEngine = engine;
    _inputStartFrame = UINT64_MAX;
    _lastEngineCheck = {};
    _replayIssues.clear();
    _replayRomSignature = ComputeRomSignature();
    if (engine == _engine.get())
        return;   // the session's own engine is this machine's
    // A session fed from a file holds no live pointers: bind it to this machine
    std::string unbound;
    if (engine->BindLive(LiveRegions(), _peripherals.DeviceEntries(), &unbound) != 0)
        MLOGWARNING("TimeTravelController::SetReplaySource — not bound to this machine: %s", unbound.c_str());
}

bool TimeTravelController::ShadowSessionDue(bool baseline) const
{
    if (!_shadowEngine)
        return false;
    const TimeTravelEngine& engine = *_shadowEngine;
    const uint32_t pieces = static_cast<uint32_t>(_modelRamPages) * 4;
    return baseline || !engine.IsSessionOpen() || engine.Regions().empty() || engine.Regions()[0].pieces != pieces;
}

bool TimeTravelController::FeedShadow(const TTDCheckpoint& out, bool baseline)
{
    TimeTravelEngine& engine = *_shadowEngine;
    std::string error;
    const uint32_t pieces = static_cast<uint32_t>(_modelRamPages) * 4;
    if (ShadowSessionDue(baseline))
    {
        TTDRegionDesc ram;
        ram.id = TTDRegionId::MachineRam;
        ram.name = "ram";
        ram.pieces = pieces;
        ram.bytes = pieces * kTTDPieceSize;
        ram.dirtyGranularity = kTTDPieceSize * 4;
        ram.memory = _memory->RAMPageAddress(0);   // machine RAM is one contiguous block

        // Device memory as further regions (NeoGS RAM and flash, ...)
        ArmShadowRegions(false);
        _shadowDeviceRegions.clear();
        _peripherals.CollectRegions(_shadowDeviceRegions);
        std::vector<TTDRegionDesc> regions = {ram};
        for (const TTDDeviceRegion& r : _shadowDeviceRegions)
            regions.push_back(r.desc);

        // The device table, from the peripheral registry (checked
        // when recording started: CheckDeviceTable)
        if (!engine.BeginSession(regions, _peripherals.DeviceEntries(), error))
        {
            MLOGWARNING("TimeTravelController: shadow engine refused the session: %s", error.c_str());
            _shadowDeviceRegions.clear();
            return false;
        }
        ArmShadowRegions(true);
        _shadowRescan = true;
        // Events and bus data the engine gets from here on: what the controller journals after this point
        _shadowEvents.input = _line->inputJournal.Size();
        _shadowEvents.external = _line->externalEvents.Size();
        _shadowEvents.facts = 0;
        _shadowFacts.clear();
        RegisterScreenshotStream(engine);
        if (_context->rzxPlayer)
        {
            // The session starts inside an RZX playback
            TTDPendingFact source;
            source.at = {out.time.frame, 0};
            source.ev.kind = TTDEventKind::ReplaySourceChange;
            source.ev.args[0] = static_cast<uint8_t>(TTDReplaySource::RzxPlayback);
            _shadowFacts.push_back(source);
        }
        _shadowLastLength = 0;
        _shadowRomSignature = ComputeRomSignature();   // the ROM set does not change within a session (D39)
        _shadowMediaKnown = false;
        SyncMediaReadJournal();   // sector reads go into the engine from here
    }

    // Media versions before the capture: a version that changed goes with
    // this frame's checkpoint (Phase 3, Step 4). Read only when the media
    // layer's stamp moved (an insert, an eject, a frame that wrote)
    if (IMediaHistory* media = _context->pMediaManager)
    {
        const uint64_t stamp = media->VersionStamp();
        if (!_shadowMediaKnown || stamp != _shadowMediaStamp)
        {
            std::vector<MediaVersionInfo> versions;
            media->CurrentVersions(versions);
            for (const MediaVersionInfo& v : versions)
                engine.NoteMediaVersion(v.slot, v.format, v.hasVersions, {v.contentId, v.version});
            _shadowMediaStamp = stamp;
            _shadowMediaKnown = true;
        }
    }

    TTDFrameInput in;
    in.position.frame = out.time.frame;
    // Machine time from the frame table (Phase 3, Step 3): a frame starts where
    // the last captured one started plus its measured length - the base
    // T-states the machine ran since (emulatorState.t_states grows by each
    // closed frame) in TTD units. frame x the current length (v1's time base)
    // goes backwards when a frame's length changes (Sprinter 320 / 312 lines)
    const bool freshShadow = engine.CheckpointCount() == 0;
    const uint64_t baseNow = _context->emulatorState.t_states;
    const uint8_t clockUnits = _context->emulatorState.ttd_clock_units ? _context->emulatorState.ttd_clock_units : 1;
    const TTDMachineTime closedLength = freshShadow ? 0 : (baseNow - _shadowLastBase) * clockUnits;
    in.start = freshShadow ? GlobalT(out.time) : _shadowLastStart + closedLength;
    in.cpu = out.cpu;
    in.chipset = out.chipset;
    if (const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr)
    {
        in.haltedInterrupts = z80->interruptsAcceptedHalted;
        in.haltKnown = true;
    }
    // The memory the picture is read from at this boundary (the timeline's `screen` tag)
    if (const Screen* screen = _context->pScreen)
    {
        screen->DescribeDisplayedMemory(_shadowScreenSpans);
        _shadowScreenRanges.clear();
        const std::vector<TTDRegionDesc>& regions = engine.Regions();
        for (const ScreenMemorySpan& span : _shadowScreenSpans)
        {
            uint32_t region = 0;
            while (region < regions.size() &&
                   !(span.region ? regions[region].name == span.region
                                 : regions[region].id < TTDRegionId::DeviceStateFirst && regions[region].name == "ram"))
                ++region;
            if (region == regions.size() || span.offset >= regions[region].bytes)
                continue;   // memory this session does not record
            const uint32_t bytes = std::min(span.bytes, regions[region].bytes - span.offset);
            _shadowScreenRanges.push_back({region, span.offset, span.offset + bytes});
        }
        std::sort(_shadowScreenRanges.begin(), _shadowScreenRanges.end(),
                  [](const TTDScreenRange& a, const TTDScreenRange& b) {
                      return a.region != b.region ? a.region < b.region : a.begin < b.begin;
                  });
        // Overlapping or touching ranges merge: a layout compares and searches as few ranges as it has
        size_t kept = 0;
        for (size_t k = 0; k < _shadowScreenRanges.size(); ++k)
        {
            const TTDScreenRange r = _shadowScreenRanges[k];
            if (kept > 0 && _shadowScreenRanges[kept - 1].region == r.region && r.begin <= _shadowScreenRanges[kept - 1].end)
                _shadowScreenRanges[kept - 1].end = std::max(_shadowScreenRanges[kept - 1].end, r.end);
            else
                _shadowScreenRanges[kept++] = r;
        }
        _shadowScreenRanges.resize(kept);
        in.screen = &_shadowScreenRanges;
    }
    // Device states, raw, as the capture serialized them; a device whose
    // state also carries its region memory (General Sound) gives the engine
    // its state without that memory (CaptureNow took both)
    in.deviceStateBytes = _captureWork.deviceStateBytes;
    MapShadowEntries();
    for (size_t i = 0; i < _shadowEntryDevice.size(); ++i)
    {
        const std::vector<uint8_t>& raw = _peripherals.LastCaptureState(i);
        if (!raw.empty() && _shadowEntryDevice[i] >= 0)
            in.deviceStates.push_back({static_cast<uint32_t>(_shadowEntryDevice[i]), raw.data(), raw.size()});
    }
    auto addPage = [&](uint16_t page) {
        if (page >= _modelRamPages)
        {
            // A write to a page the model's bound (ResolveModelRamPages) leaves out: the bound is wrong for this
            // configuration. Said once per session and counted, never handed to the engine (no such piece)
            if (_pagesBeyondBound++ == 0)
                MLOGWARNING("TimeTravelController: RAM page %u written, but the model's TTD page bound is %u: that "
                            "page is not recorded (ResolveModelRamPages is wrong for this configuration)",
                            static_cast<unsigned>(page), static_cast<unsigned>(_modelRamPages));
            return;
        }
        const uint8_t* bytes = _memory->RAMPageAddress(page);
        if (!bytes)
            return;
        for (uint32_t sub = 0; sub < 4; ++sub)
            in.changed.push_back({0, uint32_t(page) * 4 + sub, bytes + sub * kTTDPieceSize});
    };
    // Device regions: the pieces their devices marked (all of them on a rescan).
    // A partial last piece is handed over padded to 4 KB
    std::deque<std::vector<uint8_t>> padded;   // stable addresses while it grows
    std::vector<uint32_t> written;
    auto addDevicePieces = [&](uint32_t region, const TTDDeviceRegion& r, bool all) {
        written.clear();
        r.tracker->CollectAndClear(written);
        if (all)
        {
            written.clear();
            for (uint32_t p = 0; p < r.tracker->Pieces(); ++p)
                written.push_back(p);
        }
        for (const uint32_t p : written)
        {
            const size_t offset = size_t(p) * kTTDPieceSize;
            const uint8_t* bytes = r.tracker->Memory() + offset;
            if (offset + kTTDPieceSize > r.tracker->Bytes())
            {
                padded.emplace_back(kTTDPieceSize, 0);
                std::memcpy(padded.back().data(), bytes, r.tracker->Bytes() - offset);
                bytes = padded.back().data();
            }
            in.changed.push_back({region, p, bytes});
        }
    };

    for (ITTDRegionSource* source : _peripherals.RegionSources())
        source->TTDBeforeCapture();

    if (_shadowRescan)
    {
        in.changed.reserve(pieces);
        for (uint16_t p = 0; p < _modelRamPages; ++p)
            addPage(p);
    }
    else
        for (const uint16_t p : _dirtyScratch)
            addPage(p);
    for (size_t i = 0; i < _shadowDeviceRegions.size(); ++i)
        addDevicePieces(static_cast<uint32_t>(i + 1), _shadowDeviceRegions[i],
                        _shadowRescan || _shadowDeviceRegions[i].compareEachCapture);
    _shadowRescan = false;

    if (!engine.CaptureFrame(in, error))
    {
        MLOGWARNING("TimeTravelController: shadow engine capture failed: %s", error.c_str());
        return false;
    }
    // The write journal's new records and its spans (D40)
    DrainWritesToEngine();
    // What the controller journaled up to this boundary: input, network, markers (Phase 3, Step 1)
    FeedV1Events(engine, _line->inputJournal, _line->externalEvents, _shadowEvents, out.time.frame, nullptr, &_line->toolEditPayloads,
                 &_shadowFacts);
    _shadowFacts.erase(_shadowFacts.begin(), _shadowFacts.begin() + static_cast<std::ptrdiff_t>(_shadowEvents.facts));
    _shadowEvents.facts = 0;
    // A frame of another length than the one before it: a fact at this
    // boundary, the closed frame's length in TTD units (args, u32)
    if (!freshShadow && _shadowLastLength != 0 && closedLength != _shadowLastLength)
    {
        TTDEvent change;
        change.kind = TTDEventKind::FrameLengthChange;
        const uint32_t length = static_cast<uint32_t>(closedLength);
        std::memcpy(change.args, &length, sizeof(length));
        engine.AppendEvent(out.time.frame, 0, change);
    }
    if (!freshShadow)
        _shadowLastLength = closedLength;
    // The settings this frame runs with: the session's first, or a
    // ConfigChange cut at this boundary when they changed (Phase 3, Step 4)
    engine.SetConfiguration(out.time.frame, CaptureConfigFingerprint(*_context, _shadowRomSignature));
    _shadowLastStart = in.start;
    _shadowLastBase = baseNow;

    // Written as it records, a file per segment (Phase 4)
    if (!_shadowRecordingRoot.empty())
    {
        if (!_shadowFolder && !_shadowFilesStopped)
        {
            const TMemModel* model = Config::FindModelByEnum(_context->config.mem_model);
            std::string why;
            _shadowFolderSerial = engine.SegmentSerial();
            _shadowFolder = TTDRecordingFolder::Create(_shadowRecordingRoot, model ? model->ShortName : "session",
                                                       std::time(nullptr), why);
            if (_shadowFolder)
            {
                _shadowParams = {};
                _shadowParams.createdMicros = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count());
                std::random_device random;
                for (uint8_t& b : _shadowParams.uuid)
                    b = static_cast<uint8_t>(random());
                _shadowParams.holderStreams = SessionHolderStreams(/*declareAll=*/true);
                _shadowLinesWithFiles.clear();
                _shadowJournalEnds = {};
                _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;
                // A loaded session's folder holds what is recorded after the load: the loaded file comes first
                // when the folder is joined (Q-11)
                std::string sourceWhy;
                if (_loadedFromFile && !_sourcePath.empty() && !_shadowFolder->NoteSource(_sourcePath, &sourceWhy))
                    MLOGWARNING("TimeTravelController: the recording folder does not name the loaded session %s: %s",
                                _sourcePath.c_str(), sourceWhy.c_str());
                if (!StartLineFiles(engine))
                    why = _shadowWriter ? std::string() : "the first file cannot be written";
            }
            if (!_shadowWriter && !_shadowDiskStop)
            {
                _shadowFilesStopped = true;
                MLOGWARNING("TimeTravelController: the shadow session is not written: %s", why.c_str());
            }
        }
        else if (_shadowFolder && !_shadowWriter && !_shadowFilesStopped)
            StartLineFiles(engine);   // the active branch records again (after a switch or a fork)
        else if (_shadowWriter && !_shadowWriter->Collect(engine))
        {
            MLOGWARNING("TimeTravelController: writing the shadow session stopped: %s", _shadowWriter->Error().c_str());
            _shadowFilesStopped = true;
        }
        if (_shadowWriter)
        {
            ++_shadowFramesWritten;
            if (++_shadowSinceSpaceCheck >= 25)
                CheckShadowDiskSpace();
        }
    }
    return true;
}

void TimeTravelController::TruncateTimelineAfter(const TTDTimePoint& from, const TTDTimePoint& cut)
{
    WaitFinishingFiles();   // the folder's files whole before they are cut, forked or released
    // The last checkpoint at or before `from` stays (the one the seek restored)
    const int64_t keep = TimelineIndexAtOrBefore(from);
    if (keep < 0)
        return;
    const size_t dropCount = _line->timeline.size() - static_cast<size_t>(keep) - 1;
    const size_t keepEngine = _engine->FirstCheckpoint() + static_cast<size_t>(keep);
    const TTDCheckpoint& kept = _line->timeline[static_cast<size_t>(keep)];

    // The files written as it recorded: those before the cut's segment stay,
    // the rest hold the old future and are written again from the cut's
    // segment after the truncate (F-1). The writer reads the engine: it stops first
    if (_shadowWriter)
        _shadowWriter->StopWriting();

    // The cut's segment is written again from memory and its file is forgotten below: with the disk tier it may have
    // left memory (the head was on a branch) or sit in the read-back cache, which would drop it once its file is
    // unknown - the history after it then could not be read back (P1.S10 soak, 2026-11-21). It comes back and stays
    if (_engine->EvictedSegments() != 0 || _engine->ReadBackSegments() != 0)
    {
        const uint32_t activeLine = _engine->ActiveLine();
        const size_t cutSegment = _engine->SegmentOf(activeLine, keepEngine);
        if (cutSegment != SIZE_MAX)
        {
            if (!_engine->EnsureWhole(keepEngine))
                MLOGWARNING("TimeTravelController::TruncateTimelineAfter — the cut's segment cannot be read back: "
                            "its file is written again without it");
            _engine->SetSegmentReadBack(activeLine, cutSegment, false);
        }
    }

    std::string error;
    const TTDPosition engineCut{0, cut.frame, cut.frame == kept.time.frame ? cut.tInFrame : 0};
    if (!_engine->TruncateAfter(keepEngine, engineCut, error))
    {
        // A session the engine cannot continue (one loaded from a file): it
        // ends, the recording starts a new one at the next capture
        MLOGWARNING("TimeTravelController::TruncateTimelineAfter — the engine cannot continue: %s", error.c_str());
        ResetShadow();
    }
    else
    {
        // The files from the cut's segment on are written again: not complete until the writer closes them anew
        if (!_engine->Segments().empty())
        {
            const uint32_t line = _engine->ActiveLine();
            const size_t from = _engine->Segments().back().firstCheckpoint;
            for (auto it = _segmentFiles.lower_bound({line, from});
                 it != _segmentFiles.end() && it->first.first == line;)
                it = _segmentFiles.erase(it);
        }
        // A live writer writes its last file again: a coverage part it held goes with it, the next part starts where
        // that one did. After a pause there is none (the paused file stays, the next file starts at a new baseline)
        if (_shadowWriter)
            _shadowCoverageFrom = std::min(_shadowCoverageFrom, _shadowLastCoveragePartFrom);
        if (_shadowWriter && !_shadowWriter->RewindToLastSegment(*_engine, error))
        {
            MLOGWARNING("TimeTravelController::TruncateTimelineAfter — the recording's files stop: %s", error.c_str());
            _shadowWriter.reset();   // the folder keeps the files before the cut
        }
        // The files it deleted took their coverage parts along: the next part starts where the first of them did
        for (auto it = _shadowCoverageParts.lower_bound(_shadowWriter ? _shadowWriter->ClosedFiles() : 0);
             it != _shadowCoverageParts.end();)
        {
            _shadowCoverageFrom = std::min(_shadowCoverageFrom, it->second);
            it = _shadowCoverageParts.erase(it);
        }
        // The engine's cursors into the controller's journals, at their new ends
        _shadowEvents.input = std::min(_shadowEvents.input, _line->inputJournal.Size());
        _shadowEvents.external = std::min(_shadowEvents.external, _line->externalEvents.Size());
        for (auto it = _shadowFacts.begin(); it != _shadowFacts.end();)
        {
            if (cut < it->at)
            {
                _engine->Payloads().Release(it->ev.payload);
                it = _shadowFacts.erase(it);
            }
            else
                ++it;
        }
        _shadowEvents.facts = 0;
        // The writes after the resume point go with the future they belonged to
        _engine->Writes().DropAfter(GlobalT(cut));
        _engine->Writes().SetSegments(JournalSegments());
        // The next capture continues from the kept checkpoint's time
        const TTDEngineCheckpoint* cp = _engine->Checkpoint(keepEngine);
        const TTDEngineCheckpoint* before = keepEngine > _engine->FirstCheckpoint() ? _engine->Checkpoint(keepEngine - 1) : nullptr;
        _shadowLastStart = cp->start;
        _shadowLastBase = cp->chipset.t_states;
        _shadowLastLength = before ? cp->start - before->start : 0;
        _shadowMediaKnown = false;   // media versions are noted again
        // A session that was loaded, not recorded here, has no device regions
        // armed and no ROM signature for its settings: as a new session gets them
        if (!_shadowArmed)
        {
            _shadowDeviceRegions.clear();
            _peripherals.CollectRegions(_shadowDeviceRegions);
            ArmShadowRegions(true);
            _shadowRescan = true;
            _shadowRomSignature = ComputeRomSignature();
        }
    }

    if (dropCount == 0)
        return;
    for (size_t i = static_cast<size_t>(keep) + 1; i < _line->timeline.size(); ++i)
    {
        _blobBytes -= BlobBytes(_line->timeline[i]);
    }
    _line->timeline.resize(static_cast<size_t>(keep) + 1);
    NoteTimelineEnd();

    MLOGINFO("TimeTravelController::TruncateTimelineAfter — dropped %zu checkpoints "
             "after (frame=%llu, tInFrame=%u); timeline now has %zu entries",
             dropCount,
             static_cast<unsigned long long>(from.frame),
             static_cast<unsigned>(from.tInFrame),
             _line->timeline.size());
}

// ---------------------------------------------------------------------------
// Session files: ttdcontrollersessionfile.cpp (the engine's format, Phase 5 C4b)
// ---------------------------------------------------------------------------

bool TimeTravelController::TurboSoundSessionKindMatches(
    const std::unordered_map<uint8_t, std::vector<uint8_t>>& sessionBlobs,
    const TTDSerializable& liveSlotDevice)
{
    const uint8_t legacyId = static_cast<uint8_t>(PeripheralId::TurboSound);
    const uint8_t fmId = static_cast<uint8_t>(PeripheralId::TSFM);
    const uint8_t liveId = static_cast<uint8_t>(liveSlotDevice.TTDPeripheralId());

    const bool sessionHasLegacy = sessionBlobs.find(legacyId) != sessionBlobs.end();
    const bool sessionHasFm = sessionBlobs.find(fmId) != sessionBlobs.end();

    // No slot blob in the session: the recording machine had no slot device -
    // nothing to mismatch against (RestoreAll's missingBlobs path covers it).
    if (!sessionHasLegacy && !sessionHasFm)
        return true;

    // Defensive: one device occupies the slot, so a session carrying both ids
    // cannot come from a healthy writer - refuse rather than guess which
    // blob to trust.
    if (sessionHasLegacy && sessionHasFm)
        return false;

    return sessionHasLegacy ? liveId == legacyId : liveId == fmId;
}

TimeTravelController::SelfTestResult TimeTravelController::CaptureRestoreSelfTest()
{
    SelfTestResult result;

    if (!_context || !_memory)
    {
        result.notes = "missing dependencies (context or memory)";
        return result;
    }

    Z80* cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (!cpu)
    {
        result.notes = "missing CPU";
        return result;
    }
    // The capture goes into the engine, the history's store: with a session
    // there it would land in the middle of it
    if (!_line->timeline.empty())
    {
        result.notes = "a session holds history: the self-test runs without one";
        return result;
    }
    // The machine's RAM size and serializers, as a recording sets them up:
    // the engine begins the capture's session with them
    _modelRamPages = ResolveModelRamPages();
    std::string registrationError;
    if (_modelRamPages == 0 || _modelRamPages > MAX_RAM_PAGES || !RegisterModelPeripherals(&registrationError))
    {
        result.notes = "cannot set up the machine's capture: " +
                       (registrationError.empty() ? std::string("no RAM size") : registrationError);
        _modelRamPages = 0;
        return result;
    }

    // Hash the live architectural state before capture. The RAM digest is
    // included so any missed page restoration shows up here.
    const uint32_t ramBytes = static_cast<uint32_t>(_context->config.ramsize) * 1024u;
    const uint64_t preRamDigest = ttd::HashBytes(_memory->RAMBase(), ramBytes);
    const auto preSnap = ttd::CaptureSnapshot(*static_cast<Z80State*>(cpu),
                                              _context->emulatorState,
                                              preRamDigest,
                                              &_peripherals);
    result.pre_hash = ttd::HashSnapshot(preSnap);

    // Capture a fresh checkpoint at the current live state, then immediately
    // restore it. This isolates capture/restore correctness from timeline
    // evolution — if a single-frame round-trip diverges, RestoreCheckpoint
    // or CaptureNow is broken.
    TTDCheckpoint cp;
    if (!CaptureNow(cp))
    {
        result.notes = "the engine did not take the capture";
        ResetShadow();
        return result;
    }
    RestoreCheckpoint(cp);
    ResetShadow();              // ...nor the engine session it opened

    // Hash the post-restore state. Identical to pre_hash iff capture and
    // restore are mutually inverse on every architectural field.
    const uint64_t postRamDigest = ttd::HashBytes(_memory->RAMBase(), ramBytes);
    const auto postSnap = ttd::CaptureSnapshot(*static_cast<Z80State*>(cpu),
                                               _context->emulatorState,
                                               postRamDigest,
                                               &_peripherals);
    result.post_hash = ttd::HashSnapshot(postSnap);

    result.pre_post_match = (result.pre_hash == result.post_hash);
    if (result.pre_post_match)
    {
        result.notes = "OK — single-frame capture/restore round-trip is byte-identical";
    }
    else
    {
        result.notes = "MISMATCH — pre=" + ttd::HashToString(result.pre_hash) +
                       " post=" + ttd::HashToString(result.post_hash) +
                       "; RestoreCheckpoint lost or corrupted some architectural field";
    }

    return result;
}

// ---------------------------------------------------------------------------
// Phase 4: Reverse-search engine (parent TDD §9 + §10.4)
// ---------------------------------------------------------------------------

void TimeTravelController::SetEnableCoverageIndex(bool enable)
{
    _enableCoverageIndex = enable;

    if (!enable)
    {
        _line->coverageIndex.Clear();
        _shadowCoverageFrom = _shadowLastCoveragePartFrom = 0;   // the folder's next coverage part whole
    }

    // Only mirror into the hot-path flag while a session is live; StartRecording
    // sets it otherwise.
    if (_context && _state == TTDSessionState::Recording)
        _context->ttdCoverageActive = enable;
    SyncCoverageSink();
}

void TimeTravelController::SyncCoverageSink()
{
    if (!_context)
        return;
    if (_state == TTDSessionState::Recording && _enableCoverageIndex)
        _context->ttdCoverage = &_line->coverageIndex;
    else if (_context->ttdCoverage == &_line->coverageIndex)
        _context->ttdCoverage = nullptr;
    // Off the recording, no index takes keys: their membership bitmaps (3 MB each) go until the next recording
    if (_state != TTDSessionState::Recording)
        for (const std::unique_ptr<ControllerLine>& line : _lines)
            if (line)   // a deleted branch keeps its slot, empty
                line->coverageIndex.ReleaseRecordBuffers();
}

void TimeTravelController::CoverageOffsets(const TTDSearchQuery& q, TTDCoverageOffsetSet& out) const
{
    out.hasPage = q.hasPhysPageFilter;
    out.pageField = q.hasPhysPageFilter ? CoveragePageField(q.physPage) : 0;
    const bool slots8k = _memory && _memory->HasTtdSlots8k();
    auto add = [&](uint16_t low, uint16_t high) {
        if (!slots8k)
            out.AddRange(low, high);
        else if ((low ^ high) & 0x2000)
            out.AddRange(0, 0x3FFF);   // both halves of the page
        else if (q.hasPhysPageFilter && q.flip >= 0)
            out.AddRange(static_cast<uint16_t>(low ^ (q.flip << 13)), static_cast<uint16_t>(high ^ (q.flip << 13)));
        else
        {
            out.AddRange(low, high);
            out.AddRange(static_cast<uint16_t>(low ^ 0x2000), static_cast<uint16_t>(high ^ 0x2000));
        }
    };
    if (q.addrTo < q.addrFrom || static_cast<uint32_t>(q.addrTo - q.addrFrom) >= 0x3FFFu)
    {
        out.AddRange(0, 0x3FFF);   // 16 KB or more: every offset of a page
        return;
    }
    const uint16_t low = static_cast<uint16_t>(q.addrFrom & 0x3FFF);
    const uint16_t high = static_cast<uint16_t>(q.addrTo & 0x3FFF);
    if (low <= high)
        add(low, high);
    else
    {
        add(low, 0x3FFF);   // wraps a page boundary: the end of one window and the start of the next
        add(0, high);
    }
}

bool TimeTravelController::CoverageMayContain(TTDCoverageKind kind, uint64_t frame, const TTDSearchQuery& q) const
{
    TTDCoverageOffsetSet set;
    CoverageOffsets(q, set);
    return CoverageMayContain(kind, frame, set);
}

bool TimeTravelController::CoverageMayContain(TTDCoverageKind kind, uint64_t frame,
                                              const TTDCoverageOffsetSet& set) const
{
    return CoverageOfFrame(frame).FrameMayContain(kind, frame, set);   // the lineage line holding the frame
}

void TimeTravelController::RecordMemoryWrite(uint16_t addr, uint8_t oldVal, uint8_t newVal,
                                          uint16_t m1pc, PhysPage physPage, uint8_t flip)
{
    // Per-frame decode-cache capture (during a build replay only): attach the
    // write to the instruction currently being captured. Cheap — a couple of
    // stores, and only while the cache is being filled.
    if (_frameCaptureActive && _capturingCache && !_capturingCache->entries.empty())
    {
        _capturingCache->accesses.push_back({addr, newVal, TTDAccessKind::MemWrite});
        _capturingCache->entries.back().accessCount++;
    }

    // Only journal during active recording. During replay (seek / probe),
    // writes are reproducing recorded state — re-journaling would corrupt
    // the ring with duplicate records (TDD §9.3).
    if (_state != TTDSessionState::Recording)
        return;
    if (!_context)
        return;

    // Coverage is recorded independently of the write journal: the journal
    // answers "what was written", the coverage set answers "which frames are
    // worth replaying at all", and a user may want the second without paying
    // for the first.
    if (_enableCoverageIndex)
        _line->coverageIndex.Record(TTDCoverageKind::Written, MakeCoverageKey(physPage, static_cast<uint16_t>(addr ^ (flip << 13))));

    if (!_enableWriteJournal)
        return;

    TTDWriteRecord rec{};
    rec.globalT  = GlobalTInFrame(_context->emulatorState.frame_counter, TInFrameNow());
    rec.addr     = addr;
    rec.isIo     = 0;
    rec.flip     = flip & 1u;
    rec.m1pc     = m1pc;
    rec.value    = newVal;
    // Journaled writes always have a RAM page (Memory gates on kPhysPageNone),
    // and RAM pages are 0..255, so the record's byte holds it exactly.
    SetRecordPage(rec, physPage);
    (void)oldVal;  // Not stored in the compact 12-byte record (TDD §9.3)

    if (_line->writeJournal)
        _line->writeJournal->Append(rec);
}

void TimeTravelController::RecordIoWrite(uint16_t port, uint8_t value, uint16_t m1pc)
{
    // Per-frame decode-cache capture (build replay only).
    if (_frameCaptureActive && _capturingCache && !_capturingCache->entries.empty())
    {
        _capturingCache->accesses.push_back({port, value, TTDAccessKind::PortWrite});
        _capturingCache->entries.back().accessCount++;
    }
    // Not in the write journal (D40): the port journal, recorded in every
    // session, has every OUT with its time and PC
    (void)m1pc;
}

bool TimeTravelController::RegenerateFrameWrites(uint64_t frame, std::vector<TTDSearchResult>& out)
{
    out.clear();
    if (!_context || _state == TTDSessionState::Recording)
        return false;
    const int64_t index = TimelineIndexAtOrBefore(TTDTimePoint{frame, 0});
    if (index < 0 || _line->timeline[static_cast<size_t>(index)].time.frame != frame ||
        static_cast<size_t>(index) + 1 == _line->timeline.size())
        return false;
    const auto it = _line->timeline.begin() + static_cast<std::ptrdiff_t>(index);
    const uint32_t frameT = FrameSpan();
    if (FirstBarrierBetween(it->time, TTDTimePoint{frame, frameT}))
        return false;

    RestoreCheckpointForReplay(*it);
    TTDSearchQuery all;
    all.access = TTDAccessType::Write;
    all.addrFrom = 0;
    all.addrTo = 0xFFFF;
    _context->ttdProbe.Reset();
    _context->ttdProbe.Arm(all);
    EnterReplayMode();
    ReplayWithinFrame(frame, frameT);
    ExitReplayMode();
    out = _context->ttdProbe.ExtractHits();
    _context->ttdProbe.Disarm();
    return true;
}

TTDJournalBuildResult TimeTravelController::BuildWriteJournal(uint64_t fromT, uint64_t toT,
                                                          const TTDJournalBuildProgress& progress)
{
    TTDJournalBuildResult r;
    const KnownMemoryScope knownMemory{*this};   // the frame loop restores checkpoints incrementally
    if (!_context)
    {
        r.error = "no machine";
        return r;
    }
    if (_state == TTDSessionState::Recording)
    {
        r.error = "stop the recording first: the journal is built by replaying recorded history";
        return r;
    }
    if (_line->timeline.size() < 2)
    {
        r.error = "the session has no complete frame to replay";
        return r;
    }
    if (toT <= fromT)
    {
        r.error = "the span is empty";
        return r;
    }
    const TTDTimePoint home = CurrentPosition();

    // The spans covered now (the ring's evicted part already left out): the
    // journal is rebuilt below and must not claim them back
    _line->journalSegments = JournalSegments();

    // Progress and cancel for other threads (GetJournalBuildState, CancelJournalBuild)
    _journalBuildCancel.store(false);
    _journalBuildDone.store(0);
    _journalBuildActive.store(true);
    struct ActiveFlag
    {
        std::atomic<bool>& flag;
        ~ActiveFlag() { flag.store(false); }
    } activeFlag{_journalBuildActive};

    // The frames to build: those overlapping (fromT, toT] that a segment does
    // not cover yet
    std::vector<size_t> frames;
    for (size_t i = 0; i + 1 < _line->timeline.size(); ++i)
    {
        const uint64_t a = CheckpointStartT(_line->timeline[i]);
        const uint64_t b = CheckpointStartT(_line->timeline[i + 1]);
        if (b <= fromT || a >= toT)
            continue;
        bool inside = false;
        for (const TTDJournalSegment& s : _line->journalSegments)
            inside = inside || (s.from <= a && b <= s.to);
        if (inside)
            ++r.framesCovered;
        else
            frames.push_back(i);
    }

    struct BuiltFrame
    {
        TTDJournalSegment span;
        std::vector<TTDWriteRecord> records;
    };
    std::vector<BuiltFrame> built;
    std::vector<TTDSearchResult> hits;
    _journalBuildTotal.store(frames.size());
    for (size_t k = 0; k < frames.size(); ++k)
    {
        _journalBuildDone.store(k);
        if ((progress && !progress(k, frames.size())) || _journalBuildCancel.load())
        {
            r.cancelled = true;
            break;
        }
        const size_t i = frames[k];
        if (!RegenerateFrameWrites(_line->timeline[i].time.frame, hits))
        {
            ++r.framesRefused;
            continue;
        }
        BuiltFrame f{{CheckpointStartT(_line->timeline[i]), CheckpointStartT(_line->timeline[i + 1])}, {}};
        f.records.reserve(hits.size());
        for (const TTDSearchResult& h : hits)
        {
            const uint64_t t = GlobalT(h.time);
            if (t <= f.span.from || t > f.span.to)
                continue;
            TTDWriteRecord rec{};
            rec.globalT = t;
            rec.addr = h.addr;
            rec.isIo = 0;
            rec.flip = h.flip & 1u;
            rec.m1pc = h.pc;
            rec.value = h.value;
            SetRecordPage(rec, h.physPage);   // as the live journal stores it
            f.records.push_back(rec);
        }
        r.records += f.records.size();
        built.push_back(std::move(f));
        ++r.framesBuilt;
    }
    if (!r.cancelled)
    {
        _journalBuildDone.store(frames.size());
        if (progress)
            progress(frames.size(), frames.size());
    }

    if (!built.empty())
    {
        // The index again, in time order: its records outside the built
        // frames, and the built frames' records (they replace any partial
        // ones a frame already had)
        TTDWriteIndex& index = _engine->Writes();
        std::vector<TTDWriteRecord> existing;
        existing.reserve(static_cast<size_t>(index.Size()));
        index.ForEach([&existing](const TTDWriteRecord& rec) { existing.push_back(rec); });
        std::vector<TTDWriteRecord> merged;
        merged.reserve(existing.size() + r.records);
        size_t k = 0;
        for (const BuiltFrame& f : built)
        {
            for (; k < existing.size() && existing[k].globalT <= f.span.from; ++k)
                merged.push_back(existing[k]);
            while (k < existing.size() && existing[k].globalT <= f.span.to)
                ++k;
            merged.insert(merged.end(), f.records.begin(), f.records.end());
        }
        merged.insert(merged.end(), existing.begin() + static_cast<std::ptrdiff_t>(k), existing.end());
        index.Rebuild(merged);

        // The built frames join the segments; touching or overlapping spans merge
        for (const BuiltFrame& f : built)
            _line->journalSegments.push_back(f.span);
        std::sort(_line->journalSegments.begin(), _line->journalSegments.end(),
                  [](const TTDJournalSegment& a, const TTDJournalSegment& b) { return a.from < b.from; });
        std::vector<TTDJournalSegment> joined;
        for (const TTDJournalSegment& s : _line->journalSegments)
        {
            if (!joined.empty() && s.from <= joined.back().to)
                joined.back().to = std::max(joined.back().to, s.to);
            else
                joined.push_back(s);
        }
        _line->journalSegments = std::move(joined);
        index.SetSegments(JournalSegments());
    }

    // Back where the machine stood
    if (r.framesBuilt || r.framesRefused)
    {
        const TTDTimePoint end = SessionEndPosition();
        SeekTo(end < home ? end : home);
    }
    r.ok = true;
    return r;
}

TTDJournalBuildResult TimeTravelController::BuildWriteJournalFrames(uint64_t fromFrame, uint64_t toFrame,
                                                                const TTDJournalBuildProgress& progress)
{
    // A frame runs from where its checkpoint's CPU stands to where the next
    // one's does: the span is (start of fromFrame, start of toFrame + 1]
    auto startOf = [this](uint64_t frame) -> uint64_t {
        // The first checkpoint at or after `frame`
        const int64_t before = TimelineIndexAtOrBefore(TTDTimePoint{frame, 0});
        size_t i = before < 0 ? 0 : static_cast<size_t>(before);
        if (i < _line->timeline.size() && _line->timeline[i].time.frame < frame)
            ++i;
        return i >= _line->timeline.size() ? UINT64_MAX : CheckpointStartT(_line->timeline[i]);
    };
    const uint64_t fromT = startOf(fromFrame);
    const uint64_t toT = toFrame == UINT64_MAX ? UINT64_MAX : startOf(toFrame + 1);
    if (fromT == UINT64_MAX)
    {
        TTDJournalBuildResult r;
        r.error = "frame " + std::to_string(fromFrame) + " is past the session's last frame";
        return r;
    }
    return BuildWriteJournal(fromT, toT, progress);
}

// ===========================================================================
// A backward window search as a job (RQ-1)
// ===========================================================================

TimeTravelController::WindowWalkScope::WindowWalkScope(TimeTravelController& controller, jobs::Context* job,
                                                       uint64_t floorFrame)
    : _controller(controller)
{
    // A search inside another one (a lineage walk calls the per-line search) reports to the outer one's walk
    if (job == nullptr || controller._walk.job != nullptr)
        return;
    _owner = true;
    controller._walk = WindowWalk{};
    controller._walk.job = job;
    controller._walk.floorFrame = floorFrame;
}

TimeTravelController::WindowWalkScope::~WindowWalkScope()
{
    if (!_owner)
        return;
    const WindowWalk walk = _controller._walk;
    _controller._walk = WindowWalk{};
    // The last progress: the whole window, or the frames walked when a hit, the limit or a barrier ended it. A
    // cancelled walk said where it stood
    if (walk.started && !walk.cancelled)
        walk.job->Progress(walk.whole ? walk.total : std::min(walk.done + 1, walk.total), walk.total, "frames",
                           walk.hits);
}

bool TimeTravelController::WindowWalkStep(uint64_t frame)
{
    WindowWalk& walk = _walk;
    if (walk.cancelled)
        return true;
    if (!walk.started)
    {
        walk.started = true;
        walk.top = frame;
        walk.total = frame >= walk.floorFrame ? frame - walk.floorFrame + 1 : 1;
    }
    walk.done = std::min(walk.top >= frame ? walk.top - frame : 0, walk.total);
    walk.job->Progress(walk.done, walk.total, "frames", walk.hits);
    if (walk.done > 0 && walk.job->CancelRequested())
    {
        walk.cancelled = true;
        walk.stoppedFrame = frame;
        return true;
    }
    return false;
}

uint64_t TimeTravelController::LineageStartFrame() const
{
    const std::vector<TTDCheckpoint>& trunk = _lines.front()->timeline;
    if (!trunk.empty())
        return trunk.front().time.frame;
    return _line->timeline.empty() ? 0 : _line->timeline.front().time.frame;
}

std::optional<TTDSearchResult>
TimeTravelController::FindLastAccess(const TTDSearchQuery& q,
                                  TTDExternalEvent* outBlockingMarker,
                                  TTDSearchWindow* outWindow,
                                  jobs::Context* job)
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    const KnownMemoryScope knownMemory{*this};   // the frame loop restores checkpoints incrementally
    // ------------------------------------------------------------------
    // Guards — same shape as SeekTo.
    // ------------------------------------------------------------------
    if (outBlockingMarker)
        *outBlockingMarker = TTDExternalEvent{};

    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::FindLastAccess — no recorded history");
        return std::nullopt;
    }
    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::FindLastAccess — null context or emulator");
        return std::nullopt;
    }

    // ------------------------------------------------------------------
    // Step 1: resolve beforeGlobalT → absolute t-state coordinate.
    // Default beforeGlobalT == UINT64_MAX means "current position".
    // ------------------------------------------------------------------
    uint64_t beforeGlobalT = q.beforeGlobalT;
    if (beforeGlobalT == UINT64_MAX)
    {
        const TTDTimePoint now = CurrentPosition();
        beforeGlobalT = GlobalT(now);
    }

    // Run as a job (RQ-1): the frames walked are its progress. A cancel ends the walk at a frame boundary and the
    // machine goes back where it stood (a walk without a job leaves it where its last replay ended, as before)
    const WindowWalkScope walk{*this, job, LineageStartFrame()};
    const TTDSessionState stateBefore = _state;
    LiveStateSnapshot home;
    if (_walk.job != nullptr)
        SaveLiveState(home);
    auto finish = [&](std::optional<TTDSearchResult> hit) {
        _walk.hits = hit ? 1 : 0;
        if (!_walk.cancelled)
            return hit;
        ReplayModeScope restore(*this);
        RestoreLiveState(home);
        restore.Exit();
        SetState(stateBefore);
        return std::optional<TTDSearchResult>{};
    };

    if (_lines.size() <= 1)
        return finish(FindLastAccessOnLine(q, beforeGlobalT, outBlockingMarker, outWindow, nullptr));

    // Branches (§4.4): the line that owns the moment first, then each parent before its child's history starts, up
    // to the trunk's start. The window reports the whole span asked about
    const TTDTimePoint askedTo = std::min(TimePointAt(beforeGlobalT), SessionEndPosition());
    std::optional<TTDSearchResult> hit;
    WalkLineageBack(beforeGlobalT, [&](uint64_t, uint64_t upTo) {
        bool blocked = false;
        hit = FindLastAccessOnLine(q, upTo, outBlockingMarker, outWindow, &blocked);
        return !hit && !blocked && !_walk.cancelled;
    });
    if (outWindow && outWindow->searched)
        outWindow->to = askedTo;
    return finish(hit);
}

/// FindLastAccess on the line being viewed: back from @p beforeGlobalT to that line's first checkpoint
std::optional<TTDSearchResult> TimeTravelController::FindLastAccessOnLine(const TTDSearchQuery& q,
                                                                          uint64_t beforeGlobalT,
                                                                          TTDExternalEvent* outBlockingMarker,
                                                                          TTDSearchWindow* outWindow,
                                                                          bool* outBlocked)
{
    const uint32_t frameT = FrameSpan();  // TTD time units per frame (B4)

    // TD-8: every answer below also says which part of history it covered -
    // the search walks back from `to` and ends at the match, at a barrier it
    // cannot replay across, or at the session start.
    const TTDTimePoint sessionStart = _line->timeline.front().time;
    auto reportWindow = [outWindow](const TTDTimePoint& from, const TTDTimePoint& to)
    {
        if (outWindow)
        {
            outWindow->searched = true;
            outWindow->from = from;
            outWindow->to = to;
        }
    };

    // ------------------------------------------------------------------
    // Step 2: port writes come from the port journal (D40): every session
    // records each OUT with its time and PC, so no replay is needed
    // ------------------------------------------------------------------
    if (q.access == TTDAccessType::Io && _portJournalRecorded)
    {
        const TTDTimePoint before = TimePointAt(beforeGlobalT);
        const TTDPortJournal& writes = _engine->BusWrites();
        TTDPortJournal::ReadCache cache;
        TTDPortRecord rec;
        for (uint64_t k = writes.LowerBound({before.frame, before.tInFrame + 1}, cache); k > 0; --k)
        {
            if (k - 1 < writes.FirstIndex() || !writes.Get(k - 1, rec, cache))
                break;
            if (rec.Time() < sessionStart)
                break;
            if (rec.port < q.addrFrom || rec.port > q.addrTo) continue;
            if (q.hasValueFilter && rec.value != q.value) continue;
            if (q.hasPcFilter && (rec.pc < q.pcFrom || rec.pc > q.pcTo)) continue;
            TTDSearchResult result;
            result.time = rec.Time();
            result.pc = rec.pc;
            result.value = rec.value;
            result.physPage = kPhysPageNone;
            result.access = TTDAccessType::Io;
            result.addr = rec.port;
            reportWindow(result.time, std::min(before, SessionEndPosition()));
            return result;
        }
        reportWindow(sessionStart, std::min(before, SessionEndPosition()));
        return std::nullopt;
    }

    // ------------------------------------------------------------------
    // Step 3: walk the checkpoint intervals backward from the target.
    //   - A run of frames inside one write journal segment (D40) answers
    //     from the journal at once.
    //   - Any other frame: check external-event markers (stop if blocked),
    //     skip it when the coverage index proves the access absent, else
    //     restore its checkpoint, replay it with the probe armed and take
    //     the last hit.
    // ------------------------------------------------------------------

    // Convert beforeGlobalT to a TTDTimePoint for checkpoint lookup.
    TTDTimePoint targetTime;
    targetTime = TimePointAt(beforeGlobalT);

    // Clamp target frame to session bounds.
    const uint64_t sessionEndFrame = _line->timeline.back().time.frame;
    if (targetTime.frame > sessionEndFrame)
    {
        targetTime.frame    = sessionEndFrame;
        targetTime.tInFrame = 0;
    }

    // Binary-search for the checkpoint at-or-before the target frame.
    // Same upper_bound trick as SeekToInternal.
    const int64_t atOrBefore = TimelineIndexAtOrBefore(targetTime);
    if (atOrBefore < 0)
    {
        // Target precedes the first checkpoint — nothing to scan.
        reportWindow(targetTime, targetTime);
        return std::nullopt;
    }
    const size_t targetCpIdx = static_cast<size_t>(atOrBefore);

    TTDSearchResult answer;
    bool found = false;
    bool blocked = false;

    // Write journal segments (D40). A frame runs from where its checkpoint's
    // CPU stood (the frame before ended past its boundary) to where the next
    // one's stands: (startT(i), startT(i + 1)]
    const TTDWriteIndex& writes = _engine->Writes();
    const std::vector<TTDJournalSegment> segments =
        q.access == TTDAccessType::Write ? writes.Segments() : std::vector<TTDJournalSegment>{};
    auto startT = [&](size_t index) { return CheckpointStartT(_line->timeline[index]); };
    auto segmentOf = [&](uint64_t after, uint64_t upTo) -> int {
        for (size_t k = 0; k < segments.size(); ++k)
            if (segments[k].from <= after && upTo <= segments[k].to)
                return static_cast<int>(k);
        return -1;
    };
    auto journalPred = [&](const TTDWriteRecord& rec) -> bool {
        if (rec.isIo) return false;
        if (rec.addr < q.addrFrom || rec.addr > q.addrTo) return false;
        if (q.hasValueFilter && rec.value != q.value) return false;
        if (q.hasPcFilter && (rec.m1pc < q.pcFrom || rec.m1pc > q.pcTo)) return false;
        if (q.hasPhysPageFilter && RecordPage(rec) != q.physPage) return false;   // bank-aware (TDD §9.4)
        if (q.hasPhysPageFilter && q.flip >= 0 && rec.flip != static_cast<unsigned>(q.flip)) return false;
        return true;
    };

    // Walk backward from the target checkpoint to the beginning.
    TTDCoverageOffsetSet pruneOffsets;   // the query's offsets, built at the first frame the index may prune
    bool pruneOffsetsBuilt = false;
    bool cancelled = false;
    for (size_t i = targetCpIdx + 1; i-- > 0; )
    {
        const TTDCheckpoint& cp = _line->timeline[i];

        // Run as a job and cancelled: the walk ends before this frame, the frames after it were searched (a target
        // at a frame's very start has nothing of that frame to walk)
        if (!(i == targetCpIdx && targetTime.tInFrame == 0) && WindowWalkStops(cp.time.frame))
        {
            const bool none = i == targetCpIdx;   // nothing of this line was walked (an older line of the lineage)
            reportWindow(none ? TimePointAt(beforeGlobalT) : _line->timeline[i + 1].time, targetTime);
            if (outWindow)
            {
                outWindow->cancelled = true;
                outWindow->nextBefore = none ? beforeGlobalT : startT(i + 1) - 1;
            }
            cancelled = true;
            break;
        }

        // Inside a journal segment: the whole run of covered frames at once
        if (!segments.empty())
        {
            const uint64_t upTo = i == targetCpIdx ? beforeGlobalT : startT(i + 1);
            const int seg = segmentOf(startT(i), upTo);
            if (seg >= 0)
            {
                size_t first = i;
                while (first > 0 && segmentOf(startT(first - 1), startT(first)) == seg)
                    --first;
                if (auto rec = writes.FindLastInRange(startT(first), upTo, journalPred))
                {
                    answer.time = TimePointAt(rec->globalT);
                    answer.pc = rec->m1pc;
                    answer.value = rec->value;
                    answer.physPage = RecordPage(*rec);
                    answer.access = TTDAccessType::Write;
                    answer.addr = rec->addr;
                    answer.flip = static_cast<uint8_t>(rec->flip);
                    reportWindow(answer.time, std::min(TimePointAt(beforeGlobalT), SessionEndPosition()));
                    return answer;   // from the journal: the machine stays where it is
                }
                i = first;   // the loop steps to the frame before the run
                continue;
            }
        }

        // Interval end: for the target checkpoint, it's the target position;
        // for earlier checkpoints, it's the full frame.
        uint32_t replayEndT;
        if (i == targetCpIdx)
            replayEndT = targetTime.tInFrame;
        else
            replayEndT = frameT;

        // Skip zero-length interval (target exactly at frame boundary).
        if (replayEndT == 0 && i == targetCpIdx)
            continue;

        // Check external-event markers in this interval.
        TTDTimePoint intervalEnd;
        intervalEnd.frame    = cp.time.frame;
        intervalEnd.tInFrame = replayEndT;

        if (const std::optional<TTDExternalEvent> barrier = FirstBarrierBetween(cp.time, intervalEnd))
        {
            MLOGINFO("TimeTravelController::FindLastAccess — marker barrier at "
                     "(frame=%llu, tInFrame=%u) blocks interval %zu",
                     static_cast<unsigned long long>(barrier->time.frame),
                     static_cast<unsigned>(barrier->time.tInFrame),
                     i);
            if (outBlockingMarker)
                *outBlockingMarker = *barrier;
            reportWindow(barrier->time, targetTime);
            blocked = true;
            break;  // Can't replay past a marker — stop searching.
        }

        // Coverage-index prune. Restoring a checkpoint and replaying a frame is
        // the expensive part of this loop (~1.3 ms), and most frames cannot
        // possibly contain the access being searched for — measured densities
        // are 7.3% for execution and 1.2% for writes. Asking the index first
        // turns "replay everything backwards" into "replay only candidates".
        //
        // The check is conservative in both directions that matter: it prunes
        // only frames the index actually watched, and only when the query's
        // address range maps onto a single non-wrapping offset interval. Any
        // uncertainty answers "maybe" and the frame gets replayed as before.
        if (CanPruneByCoverage(q))
        {
            const TTDCoverageKind coverageKind = q.access == TTDAccessType::Execute ? TTDCoverageKind::Executed
                                                 : q.access == TTDAccessType::Write ? TTDCoverageKind::Written
                                                                                    : TTDCoverageKind::Read;
            if (!pruneOffsetsBuilt)
            {
                CoverageOffsets(q, pruneOffsets);   // once per search: one decode per frame, whatever the range
                pruneOffsetsBuilt = true;
            }
            if (!CoverageMayContain(coverageKind, cp.time.frame, pruneOffsets))
            {
                continue;  // Proven absent — no restore, no replay.
            }
        }

        // Restore checkpoint silently (z80.t = its overshoot, see RestoreCheckpoint)
        RestoreCheckpointForReplay(cp);

        // Arm probe, replay, extract hits.
        _context->ttdProbe.Reset();
        _context->ttdProbe.Arm(q);

        ReplayModeScope replay(*this);
        ReplayWithinFrame(cp.time.frame, replayEndT);
        replay.Exit();

        auto hits = _context->ttdProbe.ExtractHits();
        _context->ttdProbe.Disarm();
        // The replay finishes the instruction that crosses the target: its
        // accesses after the target are not "before" it
        while (!hits.empty() && GlobalT(hits.back().time) > beforeGlobalT)
            hits.pop_back();

        if (!hits.empty())
        {
            answer = hits.back();  // Last hit in the interval = closest to target.
            found = true;
            break;  // First interval (walking backward) with a hit is the answer.
        }
    }

    _walk.whole = !found && !blocked && !cancelled;
    if (!found)
    {
        if (outBlocked)
            *outBlocked = blocked;
        if (!blocked && !cancelled)
            reportWindow(sessionStart, targetTime);  // examined everything back to the start
        return std::nullopt;
    }

    reportWindow(answer.time, targetTime);

    // Position the emulator at the answer.
    SeekTo(answer.time);

    MLOGINFO("TimeTravelController::FindLastAccess — match at (frame=%llu, tInFrame=%u) "
             "pc=0x%04X value=0x%02X access=%s",
             static_cast<unsigned long long>(answer.time.frame),
             static_cast<unsigned>(answer.time.tInFrame),
             answer.pc, answer.value,
             TTDAccessTypeToString(answer.access));

    return answer;
}

TTDFindResult TimeTravelController::FindAccesses(const TTDSearchQuery& q, const TTDFindOptions& options)
{
    if (_lines.size() <= 1)
        return FindAccessesOnLine(q, options);

    // Branches: the active lineage, newest line first. Each line's walk ends at its first checkpoint and settles the
    // old bytes of changes_only candidates there, so the lines' hit lists join as they come
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    const size_t limit = options.all ? std::clamp(options.limit, size_t{1}, kReverseHitLimitMax) : 1;
    const uint64_t beforeT = q.beforeGlobalT == UINT64_MAX ? GlobalT(CurrentPosition()) : q.beforeGlobalT;
    const uint64_t floorT = options.fromFrame > 0 ? GlobalT(TTDTimePoint{options.fromFrame, 0}) : 0;
    const TTDTimePoint windowTo = std::min(TimePointAt(beforeT), SessionEndPosition());
    const WindowWalkScope walk{*this, options.job, std::max(options.fromFrame, LineageStartFrame())};   // RQ-1
    TTDFindResult result;
    TTDTimePoint reached{};
    bool walked = false;
    WalkLineageBack(beforeT, [&](uint64_t lineStart, uint64_t upTo) {
        TTDSearchQuery lineQuery = q;
        lineQuery.beforeGlobalT = upTo;
        TTDFindOptions lineOptions = options;
        const size_t room = limit > result.hits.size() ? limit - result.hits.size() : 0;
        lineOptions.limit = std::max<size_t>(room, 1);
        TTDFindResult part = FindAccessesOnLine(lineQuery, lineOptions);
        walked = walked || part.window.searched;
        if (room == 0)
        {
            // The list is full: any older hit only says it was cut
            result.truncated = !part.hits.empty();
            return false;
        }
        for (TTDFoundAccess& h : part.hits)
            result.hits.push_back(std::move(h));
        _walk.hits = result.hits.size();
        reached = part.window.from;
        if (part.cancelled)
        {
            result.cancelled = true;
            result.nextBefore = part.nextBefore;
            return false;
        }
        if (part.blockingMarker.reason[0] != '\0')
        {
            result.blockingMarker = part.blockingMarker;
            return false;
        }
        if (part.truncated)
        {
            result.truncated = true;
            return false;
        }
        if (!options.all && !result.hits.empty())
            return false;
        return lineStart > floorT;
    });
    if (walked)
    {
        result.window.searched = true;
        result.window.from = reached;
        result.window.to = windowTo;
    }
    return result;
}

/// FindAccesses on the line being viewed: back from the query's time to that line's first checkpoint
TTDFindResult TimeTravelController::FindAccessesOnLine(const TTDSearchQuery& q, const TTDFindOptions& options)
{
    // Replays checkpoints and puts the machine back: an operation that changes it
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDFindResult result;
    const KnownMemoryScope knownMemory{*this};   // the frame loop restores checkpoints incrementally

    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty() || !_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::FindAccesses — no recorded history");
        return result;
    }

    const size_t limit = options.all ? std::clamp(options.limit, size_t{1}, kReverseHitLimitMax) : 1;
    const bool changes = options.changesOnly && q.access == TTDAccessType::Write;
    const uint64_t beforeT = q.beforeGlobalT == UINT64_MAX ? GlobalT(CurrentPosition()) : q.beforeGlobalT;
    const uint64_t floorT = options.fromFrame > 0 ? GlobalT(TTDTimePoint{options.fromFrame, 0}) : 0;
    const TTDTimePoint sessionStart = _line->timeline.front().time;
    const TTDTimePoint windowTo = std::min(TimePointAt(beforeT), SessionEndPosition());
    const WindowWalkScope walk{*this, options.job, std::max(options.fromFrame, LineageStartFrame())};   // RQ-1
    const uint64_t hitsBefore = _walk.hits;   // a lineage walk: the newer lines' hits
    TTDTimePoint cancelledAt{};               // run as a job and cancelled: where the walk stopped
    auto reportWindow = [&](const TTDTimePoint& from) {
        result.window.searched = true;
        result.window.from = from;
        result.window.to = windowTo;
    };
    auto passes = [&](const TTDSearchResult& a) {
        return (!q.hasValueFilter || a.value == q.value) && (!q.hasPcFilter || (a.pc >= q.pcFrom && a.pc <= q.pcTo));
    };

    // Candidates arrive newest first. With changes_only each waits for the byte it replaced: the next older write
    // to its page and offset, or the byte at the checkpoint its stretch starts from. The list is final once the
    // resolved prefix holds enough kept hits: the newest one, or limit + 1 (the extra one says older hits exist)
    const size_t want = options.all ? limit + 1 : 1;
    struct Candidate
    {
        TTDFoundAccess hit;
        bool resolved = false;
        bool keep = true;
    };
    std::vector<Candidate> candidates;
    std::unordered_map<uint32_t, size_t> pending;   // (page, offset) -> candidate waiting for its old byte
    size_t prefix = 0;
    size_t kept = 0;
    auto enough = [&] {
        while (prefix < candidates.size() && candidates[prefix].resolved)
            kept += candidates[prefix++].keep ? 1 : 0;
        return kept >= want;
    };
    auto keyOf = [](const TTDSearchResult& a) { return (uint32_t(a.physPage) << 14) | ((a.addr & 0x3FFFu) ^ (uint32_t(a.flip) << 13)); };
    auto resolve = [&](Candidate& c, uint8_t old) {
        c.hit.hasOldValue = true;
        c.hit.oldValue = old;
        c.keep = old != c.hit.access.value;
        c.resolved = true;
    };
    // One access in the query's range, newest first: it settles the older byte of a waiting candidate, and becomes
    // a candidate when it matches
    auto offer = [&](const TTDSearchResult& a, uint64_t globalT, bool candidate) {
        if (changes)
        {
            if (auto it = pending.find(keyOf(a)); it != pending.end())
            {
                resolve(candidates[it->second], a.value);
                pending.erase(it);
            }
        }
        if (!candidate || globalT < floorT)
            return;
        Candidate c;
        c.hit.access = a;
        c.hit.globalT = globalT;
        c.resolved = !changes;
        candidates.push_back(c);
        if (changes)
            pending[keyOf(a)] = candidates.size() - 1;
    };
    // The waiting candidates' old bytes as the checkpoint at timeline index @p i holds them (its stretch starts there)
    auto resolveAtCheckpoint = [&](size_t i) {
        if (pending.empty())
            return;
        const int64_t engineIndex = _engine->CheckpointIndexOf({0, _line->timeline[i].time.frame, 0});
        std::map<std::string, std::vector<uint8_t>> regions;
        std::map<std::string, std::vector<uint8_t>> present;
        auto byteAt = [&](const std::string& name, uint64_t offset, uint8_t& out) {
            if (engineIndex < 0)
                return false;
            auto it = regions.find(name);
            if (it == regions.end())
            {
                const std::vector<TTDRegionDesc>& descs = _engine->Regions();
                uint32_t region = 0;
                while (region < descs.size() && descs[region].name != name)
                    ++region;
                std::vector<uint8_t> bytes;
                std::vector<uint8_t> seen;
                if (region < descs.size())
                {
                    bytes.resize(size_t(descs[region].pieces) * kTTDPieceSize);
                    if (!_engine->RestoreRegion(size_t(engineIndex), region, bytes.data(), &seen).Ok())
                        bytes.clear();
                }
                present[name] = std::move(seen);
                it = regions.emplace(name, std::move(bytes)).first;
            }
            const std::vector<uint8_t>& seen = present[name];
            if (offset >= it->second.size() || offset / kTTDPieceSize >= seen.size() || !seen[offset / kTTDPieceSize])
                return false;
            out = it->second[offset];
            return true;
        };
        for (const auto& [key, index] : pending)
        {
            Candidate& c = candidates[index];
            const PhysPage page = c.hit.access.physPage;
            const TTDMemorySpace space = SpaceOfPage(page);
            uint8_t old = 0;
            const bool known = space == TTDMemorySpace::Ram
                                   ? byteAt("ram", uint64_t(page) * 0x4000 + ((c.hit.access.addr & 0x3FFF) ^ (c.hit.access.flip << 13)), old)
                               : space == TTDMemorySpace::Vram  ? byteAt("sprinter.vram", SpaceOffset(page, c.hit.access.addr), old)
                               : space == TTDMemorySpace::Cache ? byteAt("sprinter.fastram", SpaceOffset(page, c.hit.access.addr), old)
                                                                : false;
            if (known)
                resolve(c, old);
            else
                c.resolved = true;   // the byte before is unknown: keep the write (a change cannot be ruled out)
        }
        pending.clear();
    };

    bool stopped = false;   // the limit, a barrier or the floor ended the walk
    bool replayed = false;  // the live machine was saved before the first replay
    const TTDSessionState stateBefore = _state;

    if (q.access == TTDAccessType::Io)
    {
        // Port writes come from the port journal (D40): every session records each OUT with its time and PC
        if (_portJournalRecorded)
        {
            const TTDTimePoint before = TimePointAt(beforeT);
            const TTDPortJournal& writes = _engine->BusWrites();
            TTDPortJournal::ReadCache cache;
            TTDPortRecord rec;
            for (uint64_t k = writes.LowerBound({before.frame, before.tInFrame + 1}, cache); k > 0 && !stopped; --k)
            {
                if (k - 1 < writes.FirstIndex() || !writes.Get(k - 1, rec, cache) || rec.Time() < sessionStart)
                    break;
                const uint64_t t = GlobalT(rec.Time());
                if (t < floorT)
                {
                    stopped = true;
                    break;
                }
                if (rec.port < q.addrFrom || rec.port > q.addrTo)
                    continue;
                TTDSearchResult a;
                a.time = rec.Time();
                a.pc = rec.pc;
                a.value = rec.value;
                a.physPage = kPhysPageNone;
                a.access = TTDAccessType::Io;
                a.addr = rec.port;
                if (passes(a))
                    offer(a, t, true);
                stopped = enough();
            }
        }
    }
    else
    {
        TTDTimePoint targetTime = TimePointAt(beforeT);
        const uint64_t sessionEndFrame = _line->timeline.back().time.frame;
        if (targetTime.frame > sessionEndFrame)
            targetTime = TTDTimePoint{sessionEndFrame, 0};
        const int64_t atOrBefore = TimelineIndexAtOrBefore(targetTime);
        const size_t targetCpIdx = atOrBefore < 0 ? 0 : static_cast<size_t>(atOrBefore);

        // Write journal segments (D40): a frame runs (startT(i), startT(i + 1)]
        const TTDWriteIndex& writes = _engine->Writes();
        const std::vector<TTDJournalSegment> segments =
            q.access == TTDAccessType::Write ? writes.Segments() : std::vector<TTDJournalSegment>{};
        auto startT = [&](size_t index) { return CheckpointStartT(_line->timeline[index]); };
        auto segmentOf = [&](uint64_t after, uint64_t upTo) -> int {
            for (size_t k = 0; k < segments.size(); ++k)
                if (segments[k].from <= after && upTo <= segments[k].to)
                    return static_cast<int>(k);
            return -1;
        };
        auto inRange = [&](uint16_t addr, PhysPage page, uint8_t flip) {
            return addr >= q.addrFrom && addr <= q.addrTo &&
                   (!q.hasPhysPageFilter || (page == q.physPage && (q.flip < 0 || flip == q.flip)));
        };
        // With changes_only the probe sees every write in the range: a write the value / pc filter drops still
        // tells the byte an older matching one left
        TTDSearchQuery probeQuery = q;
        if (changes)
        {
            probeQuery.hasValueFilter = false;
            probeQuery.hasPcFilter = false;
        }

        TTDCoverageOffsetSet pruneOffsets;   // the query's offsets, built at the first frame the index may prune
        bool pruneOffsetsBuilt = false;
        for (size_t i = targetCpIdx + 1; atOrBefore >= 0 && !stopped && i-- > 0;)
        {
            const TTDCheckpoint& cp = _line->timeline[i];
            const uint64_t intervalEndT = i == targetCpIdx ? beforeT : startT(i + 1);
            if (intervalEndT < floorT)
            {
                stopped = true;
                break;
            }

            // Run as a job and cancelled: the walk ends before this frame. Every candidate has its old byte by now
            // (each replayed frame and journal run settles them at its checkpoint), so the hits so far are final
            _walk.hits = hitsBefore + kept;
            if (!(i == targetCpIdx && targetTime.tInFrame == 0) && WindowWalkStops(cp.time.frame))
            {
                const bool none = i == targetCpIdx;   // nothing of this line was walked (an older lineage line)
                result.cancelled = true;
                result.nextBefore = none ? beforeT : startT(i + 1) - 1;
                cancelledAt = none ? TimePointAt(beforeT) : _line->timeline[i + 1].time;
                stopped = true;
                break;
            }

            // Inside a journal segment: the whole run of covered frames at once, the machine stays
            if (!segments.empty())
            {
                const int seg = segmentOf(startT(i), intervalEndT);
                if (seg >= 0)
                {
                    size_t first = i;
                    while (first > 0 && segmentOf(startT(first - 1), startT(first)) == seg)
                        --first;
                    writes.ForEachBackward(startT(first), intervalEndT, [&](const TTDWriteRecord& rec) {
                        const PhysPage page = RecordPage(rec);
                        if (rec.isIo || !inRange(rec.addr, page, static_cast<uint8_t>(rec.flip)))
                            return true;
                        if (rec.globalT < floorT && pending.empty())
                        {
                            stopped = true;
                            return false;
                        }
                        TTDSearchResult a;
                        a.time = TimePointAt(rec.globalT);
                        a.pc = rec.m1pc;
                        a.value = rec.value;
                        a.physPage = page;
                        a.access = TTDAccessType::Write;
                        a.addr = rec.addr;
                        a.flip = static_cast<uint8_t>(rec.flip);
                        offer(a, rec.globalT, passes(a));
                        if (enough())
                        {
                            stopped = true;
                            return false;
                        }
                        return true;
                    });
                    if (!stopped)
                    {
                        resolveAtCheckpoint(first);
                        stopped = enough();
                    }
                    i = first;   // the loop steps to the frame before the run
                    continue;
                }
            }

            const uint32_t replayEndT = i == targetCpIdx ? targetTime.tInFrame : FrameSpan();
            if (replayEndT == 0 && i == targetCpIdx)
                continue;   // the target stands exactly at the frame boundary

            if (const std::optional<TTDExternalEvent> barrier =
                    FirstBarrierBetween(cp.time, TTDTimePoint{cp.time.frame, replayEndT}))
            {
                result.blockingMarker = *barrier;
                stopped = true;
                break;   // can't replay past a marker
            }

            // Coverage-index prune (see FindLastAccess): no restore, no replay for a frame proven absent
            if (CanPruneByCoverage(q))
            {
                const TTDCoverageKind coverageKind = q.access == TTDAccessType::Execute ? TTDCoverageKind::Executed
                                                     : q.access == TTDAccessType::Write ? TTDCoverageKind::Written
                                                                                        : TTDCoverageKind::Read;
                if (!pruneOffsetsBuilt)
                {
                    CoverageOffsets(q, pruneOffsets);
                    pruneOffsetsBuilt = true;
                }
                if (!CoverageMayContain(coverageKind, cp.time.frame, pruneOffsets))
                    continue;
            }

            if (!replayed)
            {
                SaveLiveState(_liveSnapshot);
                replayed = true;
            }
            RestoreCheckpointForReplay(cp);
            _context->ttdProbe.Reset();
            _context->ttdProbe.Arm(probeQuery);
            ReplayModeScope replay(*this);
            ReplayWithinFrame(cp.time.frame, replayEndT);
            replay.Exit();
            std::vector<TTDSearchResult> hits = _context->ttdProbe.ExtractHits();
            _context->ttdProbe.Disarm();

            for (size_t k = hits.size(); k > 0 && !stopped; --k)
            {
                const TTDSearchResult& h = hits[k - 1];
                const uint64_t t = GlobalT(h.time);
                if (t > beforeT)
                    continue;   // the replay finishes the instruction that crosses the target
                offer(h, t, !changes || passes(h));
                stopped = enough();
            }
            if (!stopped)
            {
                resolveAtCheckpoint(i);
                stopped = enough();
            }
        }
    }

    if (replayed)
    {
        ReplayModeScope restore(*this);
        RestoreLiveState(_liveSnapshot);
        restore.Exit();
        SetState(stateBefore);
    }

    enough();
    for (size_t k = 0; k < prefix && result.hits.size() < limit; ++k)
        if (candidates[k].keep)
            result.hits.push_back(candidates[k].hit);
    result.truncated = options.all && kept > limit;
    _walk.hits = hitsBefore + result.hits.size();
    _walk.whole = !result.cancelled && kept < want && result.blockingMarker.reason[0] == '\0';

    // The walk ended at the last hit it needed (the newest one, or the list's oldest when cut)
    if (result.cancelled)
        reportWindow(cancelledAt);
    else if (result.truncated || (!options.all && !result.hits.empty()))
        reportWindow(result.hits.back().access.time);
    else if (result.blockingMarker.reason[0] != '\0')
        reportWindow(result.blockingMarker.time);
    else
        reportWindow(std::max(sessionStart, TTDTimePoint{options.fromFrame, 0}));
    return result;
}

TTDProbeFramesResult TimeTravelController::ProbeFrames(const std::vector<controllers::HapticProbe>& probes,
                                                       uint64_t fromFrame, uint64_t toFrame, size_t limit)
{
    // Replays checkpoints and puts the machine back: an operation that changes it
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDProbeFramesResult result;
    const KnownMemoryScope knownMemory{*this};   // the frame loop restores checkpoints incrementally

    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    BreakpointManager* breakpoints = _context && _context->pDebugManager
                                         ? _context->pDebugManager->GetBreakpointsManager()
                                         : nullptr;
    if (probes.empty() || probes.size() > controllers::HapticFrame::kMaxProbes)
    {
        result.error = "probe-frames takes 1.." + std::to_string(controllers::HapticFrame::kMaxProbes) + " probes";
        return result;
    }
    // A frame is complete when the next one's checkpoint ends it: the last checkpoint is the history's end. The
    // checkpoints are the active lineage's (engine indices; one line without branches)
    const LineageViewGuard lineageView{*this};
    const size_t firstIndex = LineageFirstIndex();
    const size_t endIndex = LineageEndIndex();
    if (endIndex < firstIndex + 2 || !_context || !_context->pEmulator || !breakpoints)
    {
        result.error = breakpoints ? "no complete recorded frame" : "no debugger on this machine";
        return result;
    }
    const uint64_t firstFrame = ViewLineageCheckpoint(firstIndex)->time.frame;
    const uint64_t lastFrame = ViewLineageCheckpoint(endIndex - 2)->time.frame;
    result.fromFrame = std::max(fromFrame, firstFrame);
    result.toFrame = std::min(toFrame, lastFrame);
    if (result.fromFrame > result.toFrame)
    {
        result.error = "the window holds no complete recorded frame (recorded: frames " + std::to_string(firstFrame) +
                       ".." + std::to_string(lastFrame) + ")";
        return result;
    }
    limit = std::clamp(limit, size_t{1}, kProbeFramesLimitMax);

    // The probes as taps of the replay's own sink: the live haptics' taps and every breakpoint stay silent
    controllers::HapticProbes sink(_context, "ttd-probe-frames", "TTD probe-frames query");
    std::vector<std::string> errors;
    sink.Arm(probes, &errors);
    result.probes.resize(probes.size());
    bool armed = false;
    for (size_t p = 0; p < probes.size(); ++p)
    {
        result.probes[p].error = p < errors.size() ? errors[p] : std::string();
        armed = armed || result.probes[p].error.empty();
    }

    // The coverage index prunes a frame when no memory probe may hit in it; a port probe needs every frame
    std::vector<std::pair<TTDCoverageKind, TTDCoverageOffsetSet>> prune;
    bool canPrune = true;
    for (size_t p = 0; p < probes.size() && canPrune; ++p)
    {
        const controllers::HapticProbe& probe = probes[p];
        if (!result.probes[p].error.empty())
            continue;
        TTDSearchQuery q;
        q.addrFrom = probe.address;
        q.addrTo = std::max(probe.end, probe.address);
        q.access = probe.kind == controllers::HapticProbeKind::Exec    ? TTDAccessType::Execute
                   : probe.kind == controllers::HapticProbeKind::Read  ? TTDAccessType::Read
                   : probe.kind == controllers::HapticProbeKind::Write ? TTDAccessType::Write
                                                                       : TTDAccessType::Io;
        if (probe.page != 0xFFFF)
        {
            q.hasPhysPageFilter = true;
            q.physPage = static_cast<PhysPage>(probe.page);
        }
        canPrune = CanPruneByCoverage(q);
        const TTDCoverageKind kind = q.access == TTDAccessType::Execute ? TTDCoverageKind::Executed
                                     : q.access == TTDAccessType::Write ? TTDCoverageKind::Written
                                                                        : TTDCoverageKind::Read;
        prune.emplace_back(kind, TTDCoverageOffsetSet{});
        CoverageOffsets(q, prune.back().second);
    }
    auto pruned = [&](uint64_t frame) {
        if (!canPrune)
            return false;
        for (const auto& [kind, offsets] : prune)
            if (CoverageMayContain(kind, frame, offsets))
                return false;
        return true;
    };

    bool replayed = false;  // the live machine was saved before the first replay
    const TTDSessionState stateBefore = _state;
    if (armed)
    {
        breakpoints->SetReplayTapSink(sink.SinkId());
        _replayTaps = true;
        size_t i = firstIndex;
        while (i + 1 < endIndex && ViewLineageCheckpoint(i)->time.frame < result.fromFrame)
            ++i;
        // Run as a job (S2): the frames done are its progress, a cancel ends the window where it stands
        const size_t windowStart = i;
        const uint64_t windowFrames = result.toFrame >= result.fromFrame ? result.toFrame - result.fromFrame + 1 : 0;
        jobs::Context* job = jobs::Current();
        for (; i + 1 < endIndex && ViewLineageCheckpoint(i)->time.frame <= result.toFrame; ++i)
        {
            const TTDCheckpoint& cp = *ViewLineageCheckpoint(i);
            const uint64_t frame = cp.time.frame;
            if (job != nullptr)
            {
                job->Progress(i - windowStart, windowFrames, "frames");
                if (job->CancelRequested() && i > windowStart)
                {
                    result.cancelled = true;
                    result.truncated = true;
                    result.nextFromFrame = frame;
                    result.toFrame = frame - 1;
                    break;
                }
            }
            if (const std::optional<TTDExternalEvent> barrier =
                    FirstBarrierBetween(cp.time, TTDTimePoint{frame, FrameSpan()}))
            {
                if (result.barrierFrames.empty())
                    result.firstBarrier = *barrier;
                result.barrierFrames.push_back(frame);
                continue;   // its replay would not be the recorded frame
            }
            if (pruned(frame))
            {
                ++result.prunedFrames;
                continue;
            }
            if (!replayed)
            {
                SaveLiveState(_liveSnapshot);
                replayed = true;
            }
            RestoreCheckpointForReplay(cp);
            sink.Clear();
            ReplayModeScope replay(*this);
            ReplayWithinFrame(frame, FrameSpan());
            replay.Exit();
            ++result.replayedFrames;

            controllers::HapticFrame hits;
            sink.TakeFrame(hits);
            bool full = true;
            for (size_t p = 0; p < result.probes.size(); ++p)
            {
                TTDProbeFrames& entry = result.probes[p];
                if (hits.probeHits[p] != 0)
                {
                    ++entry.frameCount;
                    entry.hitCount += hits.probeHits[p];
                    if (entry.frames.size() < limit)
                    {
                        entry.frames.push_back(frame);
                        entry.hits.push_back(hits.probeHits[p]);
                    }
                }
                full = full && (!entry.error.empty() || entry.frames.size() >= limit);
            }
            // Every list is full: the rest of the window is the next call's
            if (full && frame < result.toFrame && i + 2 < endIndex)
            {
                result.truncated = true;
                result.nextFromFrame = frame + 1;
                result.toFrame = frame;
                break;
            }
        }
        _replayTaps = false;
        breakpoints->SetReplayTapSink(BRK_NO_TAP);
    }
    sink.Disarm();

    if (replayed)
    {
        ReplayModeScope restore(*this);
        RestoreLiveState(_liveSnapshot);
        restore.Exit();
        SetState(stateBefore);
    }
    return result;
}

TTDCpuView TimeTravelController::ReadCpuView(const TTDTimePoint& at, uint16_t offset, size_t length)
{
    // At a checkpoint the store holds every mapped page: a read, the machine untouched (phase 2, B4), a recording
    // that runs left as it is (RQ-2)
    if (TTDCpuView stored; ReadCpuViewStored(at, offset, length, stored))
        return stored;

    // Replays and puts the machine back: an operation that changes it
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDCpuView view;
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    const LineageViewGuard lineageView{*this};   // with branches: the lineage line holding the moment
    ViewOwnerOfFrame(at.frame);
    Memory* memory = _context ? _context->pMemory : nullptr;
    if (_line->timeline.empty() || !memory || !_context->pEmulator)
    {
        view.error = "no recorded history";
        return view;
    }
    if (at < _line->timeline.front().time || SessionEndPosition() < at)
    {
        view.error = "the point is outside the recorded history";
        return view;
    }
    length = std::min<size_t>(length, size_t{0x10000} - offset);

    // Save, replay to the point, read through the CPU's mapping, restore verbatim (marker-proof, exact); the
    // session state the caller saw comes back with it
    const TTDSessionState stateBefore = _state;
    SaveLiveState(_liveSnapshot);
    ReplayModeScope replay(*this);
    TTDSeekResult seek;
    const bool reached = SeekToInternal(at, &seek) && seek.reached && seek.arrivedAt == at;
    if (reached)
    {
        view.at = seek.arrivedAt;
        view.bytes.resize(length);
        for (size_t i = 0; i < length; ++i)
            view.bytes[i] = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(offset + i));
        for (uint8_t w = 0; w < 4; ++w)
        {
            const MemoryPageDescriptor page = memory->MapZ80AddressToPhysicalPage(static_cast<uint16_t>(w * 0x4000));
            view.windows[w].kind = static_cast<uint8_t>(page.mode);
            view.windows[w].page = page.page;
            view.windows[w].name = memory->GetCurrentBankName(w);
        }
        view.ok = true;
    }
    else if (seek.haltReason == TTDSeekHaltReason::ExternalEvent)
        view.error = "a replay barrier (" + std::string(seek.blockingMarker.reason) + ") at frame " +
                     std::to_string(seek.blockingMarker.time.frame) + " stands before the point";
    else
        view.error = "the replay could not reach the point";
    RestoreLiveState(_liveSnapshot);
    replay.Exit();
    SetState(stateBefore);
    return view;
}

bool TimeTravelController::ReadCpuViewFromStore(const TTDTimePoint& at, uint16_t offset, size_t length,
                                                TTDCpuView& view)
{
    Memory* memory = _context ? _context->pMemory : nullptr;
    const LineageViewGuard lineageView{*this};   // with branches: the lineage line holding the moment
    ViewOwnerOfFrame(at.frame);
    if (_line->timeline.empty() || !memory || !_engine)
        return false;
    const int64_t i = TimelineIndexAtOrBefore(at);
    if (i < 0 || at.frame > _line->timeline.back().time.frame)
        return false;
    const TTDCheckpoint& cp = _line->timeline[size_t(i)];
    const int64_t engineIndex = _engine->CheckpointIndexOf({0, cp.time.frame, 0});
    const TTDEngineCheckpoint* engineCp = engineIndex >= 0 ? _engine->Checkpoint(size_t(engineIndex)) : nullptr;
    // The seek lands on the checkpoint itself up to the CPU's overshoot past the frame boundary
    if (!cp.cpuWindows.valid || !engineCp || cp.time.frame != at.frame || at.tInFrame > GetChipsetCpuTInFrame(engineCp->chipset))
        return false;

    // Each window's 16 KB: from the stored region holding it, or the ROM (not recorded: it stays as it is)
    const uint8_t* block = memory->BlockAt(0);
    const uint8_t* romStart = memory->ROMBase();
    const uint8_t* romEnd = romStart + size_t(MAX_ROM_PAGES) * PAGE_SIZE;
    const std::vector<TTDRegionDesc>& regions = _engine->Regions();
    std::vector<uint8_t> window(0x4000);
    std::vector<uint8_t> bytes(size_t{0x10000});
    for (uint8_t w = 0; w < 4; ++w)
    {
        const uint8_t* read = block + cp.cpuWindows.offset[w];
        bool found = false;
        for (uint32_t r = 0; r < regions.size() && !found; ++r)
        {
            const TTDRegionDesc& desc = regions[r];
            if (!desc.memory || read < desc.memory || read + 0x4000 > desc.memory + desc.bytes)
                continue;
            const size_t start = size_t(read - desc.memory);
            if (start % kTTDPieceSize != 0)
                return false;
            for (uint32_t k = 0; k < 0x4000 / kTTDPieceSize; ++k)
            {
                const uint32_t id = _engine->VersionAt(size_t(engineIndex), r, uint32_t(start / kTTDPieceSize) + k);
                if (id == TimeTravelEngine::kAbsent || !_engine->PieceStore().Decode(id, window.data() + k * kTTDPieceSize))
                    return false;
            }
            found = true;
        }
        if (!found)
        {
            if (read < romStart || read + 0x4000 > romEnd)
                return false;
            std::memcpy(window.data(), read, 0x4000);
        }
        std::memcpy(bytes.data() + size_t(w) * 0x4000, window.data(), 0x4000);
        const MemoryPageDescriptor page = memory->DescribeWindow(cp.cpuWindows.mode[w], cp.cpuWindows.offset[w]);
        view.windows[w].kind = static_cast<uint8_t>(page.mode);
        view.windows[w].page = page.page;
        view.windows[w].name = memory->WindowName(cp.cpuWindows.mode[w], cp.cpuWindows.offset[w]);
    }
    length = std::min<size_t>(length, size_t{0x10000} - offset);
    view.bytes.assign(bytes.begin() + offset, bytes.begin() + offset + std::ptrdiff_t(length));
    view.at = at;
    view.ok = true;
    return true;
}

bool TimeTravelController::StepBackInstruction()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::StepBackInstruction — no recorded history");
        return false;
    }

    // Find the most recent Execute (M1) access strictly before the current
    // position. That is the previous instruction boundary.
    const TTDTimePoint now = CurrentPosition();
    const uint64_t nowGlobalT = GlobalT(now);

    // Refuse at position (0, 0) — no prior instruction exists.
    if (now.frame == 0 && now.tInFrame == 0)
    {
        MLOGINFO("TimeTravelController::StepBackInstruction — already at session start");
        return false;
    }

    TTDSearchQuery q;
    q.access        = TTDAccessType::Execute;
    q.addrFrom      = 0;
    q.addrTo        = 0xFFFF;
    q.beforeGlobalT = nowGlobalT > 0 ? nowGlobalT - 1 : 0;

    auto result = FindLastAccess(q);
    if (!result)
    {
        MLOGINFO("TimeTravelController::StepBackInstruction — no prior instruction found");
        return false;
    }

    // FindLastAccess already SeekTo'd the answer.
    return true;
}

bool TimeTravelController::StepForwardInstruction()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // From a card position: the main CPU's instruction with the card behind it, as the machine runs from there
    LeaveCardStand();
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::StepForwardInstruction — no recorded history");
        return false;
    }

    const TTDTimePoint now        = CurrentPosition();
    const TTDTimePoint sessionEnd = SessionEndPosition();

    // Refuse if at or past the session end.
    if (now.frame > sessionEnd.frame ||
        (now.frame == sessionEnd.frame && now.tInFrame >= sessionEnd.tInFrame))
    {
        MLOGINFO("TimeTravelController::StepForwardInstruction — at or past session end");
        return false;
    }

    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::StepForwardInstruction — null context or emulator");
        return false;
    }

    // Run exactly one instruction via silent replay. RunTStates(1, true)
    // enters the Z80Step loop once — Z80Step executes one complete
    // instruction regardless of its t-state length.
    ReplayModeScope replay(*this);
    _context->pEmulator->RunTStates(1, true);
    replay.Exit();

    PresentPosition(false);
    return true;
}

namespace
{
// RET, RET cc, and RETN / RETI with their undocumented ED duplicates
bool IsReturnOpcode(uint8_t op, uint8_t next)
{
    if (op == 0xC9 || (op & 0xC7) == 0xC0)
        return true;
    return op == 0xED && (next & 0xC7) == 0x45;
}

// a is at the stack level of b or above it (a stack that grew less); the difference is taken modulo 64K
bool StackAtOrAbove(uint16_t a, uint16_t b)
{
    return static_cast<int16_t>(static_cast<uint16_t>(a - b)) >= 0;
}
}  // namespace

ttd::TTDReverseStepOverResult TimeTravelController::ReverseStepOver()
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDReverseStepOverResult result;
    Z80* cpu = _context && _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (!cpu || !_context->pMemory)
        return result;
    // The stack level the step back over returns to: where the machine stands now
    const uint16_t level = cpu->sp;
    if (!StepBackInstruction())
        return result;
    result.moved = true;
    const TTDTimePoint ret = CurrentPosition();
    result.arrivedAt = ret;
    result.pc = cpu->pc;
    const uint8_t opcode = _context->pMemory->DirectReadFromZ80Memory(cpu->pc);
    const uint8_t next = _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(cpu->pc + 1));
    // Only a return that lifted the stack to this level closes a routine; any other instruction is the step back
    if (!IsReturnOpcode(opcode, next) || StackAtOrAbove(cpu->sp, level))
        return result;
    result.overCall = true;

    // Walk back a frame at a time, newest instruction first: the routine's instructions run below this level; the
    // first one at it or above is the CALL / RST that entered the routine, or the instruction an interrupt came after
    const uint64_t retT = GlobalT(ret);
    const TTDTimePoint start = _lines.front()->timeline.empty() ? _line->timeline.front().time
                                                                : _lines.front()->timeline.front().time;
    const uint64_t floorT = GlobalT(start);
    std::optional<TTDM1Record> found;
    uint32_t skipped = 1;   // the return itself
    TTDExternalEvent barrier;
    std::vector<TTDM1Record> m1s;
    for (uint64_t endT = retT; !found && endT > floorT;)
    {
        const TTDTimePoint at = TimePointAt(endT - 1);
        const uint64_t fromT = std::max(floorT, GlobalT(TTDTimePoint{at.frame, 0}));
        EnumerateM1InRange(fromT, endT, m1s, &barrier);
        for (auto it = m1s.rbegin(); it != m1s.rend(); ++it)
        {
            if (it->globalT >= retT)
                continue;
            if (StackAtOrAbove(it->sp, level))
            {
                found = *it;
                break;
            }
            ++skipped;
        }
        if (barrier.reason[0] != '\0')
            break;
        endT = fromT;
    }

    if (!found)
    {
        // Out of reach: the machine stays on the return, one instruction back
        result.callOutOfReach = true;
        if (barrier.reason[0] != '\0')
            result.blockingMarker = barrier;
        SeekTo(ret);
        return result;
    }
    result.skipped = skipped;
    result.arrivedAt = TimePointAt(found->globalT);
    if (!SeekTo(result.arrivedAt))
    {
        MLOGWARNING("TimeTravelController::ReverseStepOver — SeekTo the routine's caller failed");
        result.callOutOfReach = true;
        SeekTo(ret);
        result.arrivedAt = ret;
        result.overCall = true;
        return result;
    }
    result.pc = cpu->pc;
    return result;
}

// ===========================================================================
// Phase 4 reverse execution: M1 enumeration + ReverseStep / ReverseContinue
// ===========================================================================
//
// The single-opcode StepBackInstruction above calls FindLastAccess(Execute)
// which restores a checkpoint + replays forward — once per call. For N
// backward opcodes, that's N independent restore+replay passes.
//
// The reverse-execution primitives do ONE restore+replay pass over the
// whole interval of interest, recording every M1 cycle in a vector, then
// index/scan the result. Strategy thresholds are pinned by
// `core/benchmarks/debugger/ttd/ttd_reverse_benchmark.cpp`.
// ===========================================================================

TimeTravelController::EnumerateResult
TimeTravelController::EnumerateM1InRange(uint64_t startGlobalT,
                                      uint64_t endGlobalT,
                                      std::vector<TTDM1Record>& outM1s,
                                      TTDExternalEvent* outBlockingMarkerStorage)
{
    if (_lines.size() <= 1)
        return EnumerateM1InRangeOnLine(startGlobalT, endGlobalT, outM1s, outBlockingMarkerStorage);
    // Branches (§4.4): each lineage line's part of the range, newest first, prepended to keep the order
    EnumerateResult result;
    outM1s.clear();
    std::vector<TTDM1Record> part;
    WalkLineageBack(endGlobalT, [&](uint64_t lineStart, uint64_t upTo) {
        const EnumerateResult r =
            EnumerateM1InRangeOnLine(std::max(startGlobalT, lineStart), upTo, part, outBlockingMarkerStorage);
        outM1s.insert(outM1s.begin(), part.begin(), part.end());
        if (!part.empty() || r.barrier)
            result.earliestScannedGlobalT = r.earliestScannedGlobalT;
        result.barrier = r.barrier;
        return !r.barrier && lineStart > startGlobalT && !_walk.cancelled;
    });
    return result;
}

TimeTravelController::EnumerateResult
TimeTravelController::EnumerateM1InRangeOnLine(uint64_t startGlobalT, uint64_t endGlobalT,
                                               std::vector<TTDM1Record>& outM1s,
                                               TTDExternalEvent* outBlockingMarkerStorage)
{
    EnumerateResult result;
    const KnownMemoryScope knownMemory{*this};   // the frame loop restores checkpoints incrementally
    if (outBlockingMarkerStorage)
        *outBlockingMarkerStorage = TTDExternalEvent{};

    outM1s.clear();

    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::EnumerateM1InRange — null _context or pEmulator");
        return result;
    }
    if (_line->timeline.empty())
    {
        MLOGINFO("TimeTravelController::EnumerateM1InRange — empty timeline");
        return result;
    }
    if (startGlobalT >= endGlobalT)
    {
        MLOGINFO("TimeTravelController::EnumerateM1InRange — empty interval "
                 "(start=%llu, end=%llu)",
                 static_cast<unsigned long long>(startGlobalT),
                 static_cast<unsigned long long>(endGlobalT));
        return result;
    }

    const uint32_t frameT = FrameSpan();  // TTD time units per frame (B4)
    const uint64_t sessionEndGlobalT =
        GlobalT(_line->timeline.back().time);
    if (endGlobalT > sessionEndGlobalT)
        endGlobalT = sessionEndGlobalT;
    if (startGlobalT >= endGlobalT)
        return result;

    // Decompose endpoints into (frame, tInFrame).
    TTDTimePoint startTime;
    startTime = TimePointAt(startGlobalT);

    TTDTimePoint endTime;
    endTime = TimePointAt(endGlobalT);

    // Find the checkpoint at-or-before endTime. This is the latest interval
    // we'll scan. (Same upper_bound pattern as SeekToInternal.)
    const int64_t endAtOrBefore = TimelineIndexAtOrBefore(endTime);
    if (endAtOrBefore < 0)
    {
        // endTime precedes the first checkpoint — nothing to scan.
        return result;
    }
    const size_t endCpIdx = static_cast<size_t>(endAtOrBefore);

    // Walk backward from endCpIdx, collecting M1 records in each interval.
    // Hits get prepended to keep `outM1s` sorted ascending by globalT.
    // We stop when we either (a) hit the startGlobalT boundary or (b) hit
    // a marker barrier.
    bool hitBarrier = false;
    for (size_t i = endCpIdx + 1; i-- > 0; )
    {
        const TTDCheckpoint& cp = _line->timeline[i];

        // Interval end for this checkpoint. For the endCpIdx we use
        // endTime.tInFrame; for earlier checkpoints the whole frame.
        uint32_t replayEndT = (i == endCpIdx) ? endTime.tInFrame : frameT;

        // Skip zero-length interval (e.g. endTime exactly at frame boundary).
        if (replayEndT == 0 && i == endCpIdx)
            continue;

        // Marker barrier check (same logic as FindLastAccess).
        TTDTimePoint intervalEnd;
        intervalEnd.frame    = cp.time.frame;
        intervalEnd.tInFrame = replayEndT;
        if (const std::optional<TTDExternalEvent> found = FirstBarrierBetween(cp.time, intervalEnd))
        {
            _barrierScratch = *found;
            const TTDExternalEvent* barrier = &_barrierScratch;
            MLOGINFO("TimeTravelController::EnumerateM1InRange — marker barrier at "
                     "(frame=%llu, tInFrame=%u) blocks interval %zu",
                     static_cast<unsigned long long>(barrier->time.frame),
                     static_cast<unsigned>(barrier->time.tInFrame), i);
            result.barrier = barrier;
            if (outBlockingMarkerStorage)
                *outBlockingMarkerStorage = *barrier;
            hitBarrier = true;
            break;
        }

        // A reverse search run as a job and cancelled (RQ-1): the records of the frames after this one stand
        if (WindowWalkStops(cp.time.frame))
            break;

        // Record the earliest globalT actually scanned (for the caller's
        // "we covered this much" logic).
        const uint64_t intervalStartGlobalT =
            GlobalT(TTDTimePoint{cp.time.frame, 0});
        result.earliestScannedGlobalT =
            (i == 0) ? intervalStartGlobalT : result.earliestScannedGlobalT;
        if (i == endCpIdx)
            result.earliestScannedGlobalT = intervalStartGlobalT;

        // Restore the checkpoint (z80.t = its overshoot, see RestoreCheckpoint)
        RestoreCheckpointForReplay(cp);

        // Arm probe with Execute + full address range, no value/PC filter.
        TTDSearchQuery q;
        q.access        = TTDAccessType::Execute;
        q.addrFrom      = 0;
        q.addrTo        = 0xFFFF;
        q.beforeGlobalT = UINT64_MAX;
        _context->ttdProbe.Reset();
        _context->ttdProbe.Arm(q);

        ReplayModeScope replay(*this);
        ReplayWithinFrame(cp.time.frame, replayEndT);
        replay.Exit();

        auto hits = _context->ttdProbe.ExtractHits();
        _context->ttdProbe.Disarm();

        // Convert hits (TTDSearchResult) → TTDM1Record and prepend to keep
        // ascending time order.
        std::vector<TTDM1Record> intervalM1s;
        intervalM1s.reserve(hits.size());
        for (const TTDSearchResult& h : hits)
        {
            TTDM1Record m1;
            m1.globalT  = GlobalT(h.time);
            m1.pc       = h.pc;
            m1.physPage = h.physPage;
            m1.sp       = h.sp;
            intervalM1s.push_back(m1);
        }

        if (!intervalM1s.empty())
        {
            // Prepend. (vector::insert at begin is O(N) but the cumulative
            // size across all intervals stays bounded by total instructions
            // in the session — typically a few thousand for the magnitudes
            // we're called with. A deque would be marginally faster but the
            // outM1s storage is also consumed as a vector by callers, so the
            // conversion would cost the same.)
            outM1s.insert(outM1s.begin(),
                          std::make_move_iterator(intervalM1s.begin()),
                          std::make_move_iterator(intervalM1s.end()));
        }

        // If this checkpoint's frame is at or before startTime.frame, we've
        // reached the lower bound — stop scanning further back.
        if (cp.time.frame <= startTime.frame)
            break;
    }

    // Trim leading M1s whose globalT < startGlobalT. (The earliest interval
    // may have captured instructions before startGlobalT; drop them.)
    outM1s.erase(outM1s.begin(),
                 std::lower_bound(outM1s.begin(), outM1s.end(), startGlobalT,
                                  [](const TTDM1Record& m, uint64_t t) { return m.globalT < t; }));

    MLOGINFO("TimeTravelController::EnumerateM1InRange — enumerated %zu M1 records "
             "in [%llu, %llu)%s",
             outM1s.size(),
             static_cast<unsigned long long>(startGlobalT),
             static_cast<unsigned long long>(endGlobalT),
             hitBarrier ? " (stopped at barrier)" : "");
    (void)hitBarrier;
    return result;
}

bool TimeTravelController::ReverseStepInstructions(uint32_t n)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    if (n == 0)
    {
        MLOGWARNING("TimeTravelController::ReverseStepInstructions — n=0 is a no-op");
        return true;
    }

    // State guards — same shape as StepBackInstruction.
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::ReverseStepInstructions — no recorded history");
        return false;
    }
    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::ReverseStepInstructions — null _context or pEmulator");
        return false;
    }

    // Strategy A: small n delegates to repeated StepBackInstruction.
    if (n <= kReverseSeqStepMaxN)
    {
        for (uint32_t i = 0; i < n; ++i)
        {
            if (!StepBackInstruction())
            {
                MLOGINFO("TimeTravelController::ReverseStepInstructions — ran out of "
                         "history after %u/%u steps", i, n);
                return false;
            }
        }
        return true;
    }

    // Strategy B: M1 enumeration + index Nth-from-end.
    const TTDTimePoint now = CurrentPosition();
    const uint32_t frameT  = FrameSpan();  // TTD time units per frame (B4)
    const uint64_t nowGlobalT =
        GlobalT(now);

    if (now.frame == 0 && now.tInFrame == 0)
    {
        MLOGINFO("TimeTravelController::ReverseStepInstructions — already at session start");
        return false;
    }

    // Estimate a safe lower bound for the enumeration window. The longest
    // Z80 instruction is 23 cycles, so N instructions fit in N*23 t-states.
    // We add one frame of slack to absorb estimation error at frame
    // boundaries (the leading-trim in EnumerateM1InRange drops over-scan).
    const uint64_t estimatedTStates = static_cast<uint64_t>(n) * 23;
    const uint64_t slack            = frameT;
    uint64_t startGlobalT = (estimatedTStates >= nowGlobalT)
                            ? 0
                            : (nowGlobalT - estimatedTStates);
    if (startGlobalT >= slack)
        startGlobalT -= slack;
    else
        startGlobalT = 0;

    // Enumerate M1s in [startGlobalT, nowGlobalT). The end is exclusive in
    // our intent (we want M1s strictly before the current position), so we
    // subtract 1 from nowGlobalT to exclude the M1 at the current position
    // itself (matches StepBackInstruction's beforeGlobalT = nowGlobalT - 1).
    const uint64_t endGlobalT = nowGlobalT > 0 ? nowGlobalT - 1 : 0;
    if (endGlobalT == 0)
        return false;  // At session start — caller should've been caught above.

    std::vector<TTDM1Record> m1s;
    TTDExternalEvent barrierStorage;
    EnumerateM1InRange(startGlobalT, endGlobalT, m1s, &barrierStorage);

    if (m1s.size() < n)
    {
        MLOGINFO("TimeTravelController::ReverseStepInstructions — only %zu M1s in "
                 "range, need %u",
                 m1s.size(), n);
        return false;
    }

    // Nth-from-end (0-indexed: size - n).
    const size_t targetIdx = m1s.size() - n;
    const TTDM1Record& target = m1s[targetIdx];

    TTDTimePoint targetTime;
    targetTime = TimePointAt(target.globalT);

    if (!SeekTo(targetTime))
    {
        MLOGWARNING("TimeTravelController::ReverseStepInstructions — SeekTo(target) failed");
        return false;
    }

    MLOGINFO("TimeTravelController::ReverseStepInstructions — stepped back %u opcodes "
             "to (frame=%llu, tInFrame=%u) pc=0x%04X",
             n,
             static_cast<unsigned long long>(targetTime.frame),
             static_cast<unsigned>(targetTime.tInFrame),
             target.pc);
    return true;
}

bool TimeTravelController::ReverseStepTStates(uint64_t n)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // State guards.
    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::ReverseStepTStates — no recorded history");
        return false;
    }
    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::ReverseStepTStates — null _context or pEmulator");
        return false;
    }

    const TTDTimePoint now = CurrentPosition();
    const uint32_t frameT  = FrameSpan();  // TTD time units per frame (B4)
    const uint64_t nowGlobalT =
        GlobalT(now);

    if (n >= nowGlobalT)
    {
        MLOGINFO("TimeTravelController::ReverseStepTStates — n=%llu >= nowGlobalT=%llu "
                 "(would step past session start)",
                 static_cast<unsigned long long>(n),
                 static_cast<unsigned long long>(nowGlobalT));
        return false;
    }

    const uint64_t targetGlobalT = nowGlobalT - n;

    // Enumerate M1s in a window around target. Start one frame below target
    // to ensure the M1 ≤ target is captured (instructions span up to 23
    // t-states, so the M1 ≤ target.globalT could be up to 23 t-states earlier).
    uint64_t startGlobalT = (targetGlobalT > frameT) ? (targetGlobalT - frameT) : 0;

    std::vector<TTDM1Record> m1s;
    TTDExternalEvent barrierStorage;
    EnumerateM1InRange(startGlobalT, nowGlobalT, m1s, &barrierStorage);

    // Find the last M1 whose globalT <= targetGlobalT.
    auto it = std::find_if(m1s.rbegin(), m1s.rend(),
        [&](const TTDM1Record& m) { return m.globalT <= targetGlobalT; });
    if (it == m1s.rend())
    {
        MLOGINFO("TimeTravelController::ReverseStepTStates — no M1 ≤ targetGlobalT=%llu "
                 "in window",
                 static_cast<unsigned long long>(targetGlobalT));
        return false;
    }

    const TTDM1Record& target = *it;
    TTDTimePoint targetTime;
    targetTime = TimePointAt(target.globalT);

    if (!SeekTo(targetTime))
    {
        MLOGWARNING("TimeTravelController::ReverseStepTStates — SeekTo(target) failed");
        return false;
    }

    MLOGINFO("TimeTravelController::ReverseStepTStates — stepped back %llu t-states "
             "to (frame=%llu, tInFrame=%u) pc=0x%04X",
             static_cast<unsigned long long>(n),
             static_cast<unsigned long long>(targetTime.frame),
             static_cast<unsigned>(targetTime.tInFrame),
             target.pc);
    return true;
}

TimeTravelController::TTDReverseContinueResult
TimeTravelController::ReverseContinue(const std::vector<uint16_t>& breakpoints)
{
    TTDReverseContinueQuery query;
    query.pcs = breakpoints;
    return ReverseContinue(query);
}

BreakpointConditionPtr TimeTravelController::CompileReverseCondition(const std::string& text, std::string& error) const
{
    BreakpointManager* breakpoints =
        _context && _context->pDebugManager ? _context->pDebugManager->GetBreakpointsManager() : nullptr;
    BreakpointConditionPtr condition;
    error = "no debugger on this machine";
    if (breakpoints)
        condition = breakpoints->CompileCondition(BRK_MEMORY, BRK_MEM_EXECUTE, text, BreakpointConditionDialect::Unreal,
                                                  error);
    if (condition && condition->UsesPrevious())
    {
        condition.reset();
        error = "condition: x@prev has no meaning in a backward search (it would compare with a later moment)";
    }
    if (!condition)
    {
        error = error.rfind("condition", 0) == 0 ? error : "condition: " + error;
        return nullptr;
    }
    error.clear();
    return condition;
}

std::string TimeTravelController::CheckReverseCondition(const std::string& condition) const
{
    std::string error;
    if (!condition.empty())
        (void)CompileReverseCondition(condition, error);
    return error;
}

TimeTravelController::TTDReverseContinueResult
TimeTravelController::ReverseContinue(const TTDReverseContinueQuery& query)
{
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    TTDReverseContinueResult result;

    // Browsing while recording pauses the recording (D8): resumed where it paused, it goes on
    if (_state == TTDSessionState::Recording)
        PauseRecordingForBrowsing();
    if (_line->timeline.empty())
    {
        MLOGWARNING("TimeTravelController::ReverseContinue — no recorded history");
        return result;
    }
    if (!_context || !_context->pEmulator)
    {
        MLOGWARNING("TimeTravelController::ReverseContinue — null _context or pEmulator");
        return result;
    }
    if (query.pcs.empty())
    {
        MLOGINFO("TimeTravelController::ReverseContinue — empty breakpoint set, no-op");
        return result;
    }

    // A condition: checked during the replays at each wanted PC's instruction start, with the machine as the
    // replay has it there (the moment a live execution breakpoint checks its own). The probe keeps only the
    // instruction starts it holds for, so the walk below needs no change and the index still nominates the frames
    BreakpointConditionPtr condition;
    if (!query.condition.empty())
    {
        condition = CompileReverseCondition(query.condition, result.error);
        if (!condition)
            return result;
    }
    std::vector<uint64_t> conditionPcs;   // the wanted PCs as a 64K-bit set (the probe's filter)
    TTDAccessProbe::ExecuteFilter filter;
    if (condition)
    {
        conditionPcs.assign(0x10000 / 64, 0);
        for (const uint16_t pc : query.pcs)
            conditionPcs[pc >> 6] |= uint64_t{1} << (pc & 63);
        filter.pcBits = conditionPcs.data();
        filter.condition = [this, &condition]() {
            BreakpointConditionContext x;
            x.cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
            x.memory = _context->pMemory;
            x.state = &_context->emulatorState;
            x.machine = _context->pConditionMachine;
            return condition->Evaluate(x) == BreakpointConditionResult::True;   // an error: not a hit
        };
    }
    struct FilterScope
    {
        TTDAccessProbe& probe;
        ~FilterScope() { probe.SetExecuteFilter(nullptr); }
    } filterScope{_context->ttdProbe};
    _context->ttdProbe.SetExecuteFilter(condition ? &filter : nullptr);

    const bool all = query.all || query.firstPerPc;
    const size_t limit = all ? std::clamp(query.limit, size_t{1}, kReverseHitLimitMax) : 1;
    std::vector<uint16_t> pcs = query.pcs;
    std::sort(pcs.begin(), pcs.end());
    pcs.erase(std::unique(pcs.begin(), pcs.end()), pcs.end());
    // firstPerPc: the PCs that have their hit (the index no longer nominates frames for them)
    std::vector<bool> hit(pcs.size(), false);
    size_t pcsHit = 0;
    const bool hasPage = query.physPage.has_value();
    const PhysPage page = hasPage ? *query.physPage : PhysPage{0};
    auto matches = [&](const TTDM1Record& m) {
        return std::binary_search(pcs.begin(), pcs.end(), m.pc) && (!hasPage || m.physPage == page);
    };

    // The search walks back over [floorT, endT): strictly before now, or at or before the caller's bound
    const TTDTimePoint now = CurrentPosition();
    const uint64_t endT = query.beforeGlobalT == UINT64_MAX ? GlobalT(now) : query.beforeGlobalT + 1;
    const uint64_t floorT = query.fromFrame > 0 ? GlobalT(TTDTimePoint{query.fromFrame, 0}) : 0;
    const TTDTimePoint windowTo = query.beforeGlobalT == UINT64_MAX
                                      ? now
                                      : std::min(TimePointAt(query.beforeGlobalT), SessionEndPosition());
    // The walk covers the whole lineage: its floor is the trunk's start, not the viewed line's fork
    const TTDTimePoint sessionStart = _lines.front()->timeline.empty() ? _line->timeline.front().time
                                                                         : _lines.front()->timeline.front().time;
    const TTDTimePoint windowFloor = std::max(sessionStart, TTDTimePoint{query.fromFrame, 0});

    // TD-8: the scan walks back from the bound and ends at the limit, at a barrier it cannot replay across, at
    // from_frame or at the session start
    auto reportWindow = [&result, &windowTo](const TTDTimePoint& from)
    {
        result.window.searched = true;
        result.window.from = from;
        result.window.to = windowTo;
    };

    // All mode replays checkpoints and puts the machine back verbatim (marker-proof, exact), like a frame cache
    // build; the session state the caller saw comes back with it
    const TTDSessionState stateBefore = _state;
    if (all)
        SaveLiveState(_liveSnapshot);
    // Single mode without a hit stays where it was. A candidate frame without a hit (an offset shared by
    // several addresses, or a condition that does not hold) has replayed the machine elsewhere by then
    LiveStateSnapshot here;
    if (!all)
        SaveLiveState(here);

    // Run as a job (RQ-1): the frames walked are its progress, a cancel ends the walk before the next frame
    const WindowWalkScope walk{*this, query.job, windowFloor.frame};
    bool cancelled = false;

    // One enumerated interval, newest instruction first. True: the walk is over (the limit, or a barrier)
    bool done = false;
    auto collect = [&](uint64_t from, uint64_t to) {
        if (from >= to)
            return;
        std::vector<TTDM1Record> m1s;
        TTDExternalEvent barrier;
        EnumerateM1InRange(from, to, m1s, &barrier);
        for (auto it = m1s.rbegin(); it != m1s.rend(); ++it)
        {
            if (!matches(*it))
                continue;
            const size_t pcIndex = size_t(std::lower_bound(pcs.begin(), pcs.end(), it->pc) - pcs.begin());
            if (query.firstPerPc && hit[pcIndex])
                continue;
            if (result.hits.size() == limit)
            {
                result.truncated = true;
                done = true;
                break;
            }
            result.hits.push_back(TTDReverseHit{TimePointAt(it->globalT), it->globalT, it->pc, it->physPage});
            if (query.firstPerPc)
            {
                hit[pcIndex] = true;
                if (++pcsHit == pcs.size())
                {
                    done = true;
                    break;
                }
            }
        }
        if (barrier.reason[0] != '\0')
        {
            // The interval holds a marker the replay cannot cross: what lies before it is out of reach, so the
            // walk ends here - an older hit is never reported over a newer one it could not see
            result.blockingMarker = barrier;
            done = true;
        }
        if (!all && !result.hits.empty())
            done = true;
        _walk.hits = result.hits.size();
        // The cancel ended the enumeration and nothing else ended the walk: a cancelled search (a walk that has its
        // hit, its limit or every PC by then is a complete answer)
        if (_walk.cancelled && !done)
        {
            cancelled = true;
            done = true;
        }
    };

    // ------------------------------------------------------------------
    // Fast path: let the coverage index nominate candidate frames.
    //
    // The fallback below enumerates every M1 cycle from session start, which
    // means silently replaying the entire recording — measured at 68-168 ms and
    // growing without bound as the session gets longer. The index already knows
    // which frames executed which addresses, so instead of replaying everything
    // we replay one candidate frame at a time, newest first, and stop at the
    // first real hit (single mode) or at the limit (all mode).
    //
    // The index is keyed by (physical page, offset within page), while a
    // breakpoint is a bare Z80 address. Without a page, asking "any page, this
    // offset" over-approximates — four Z80 addresses share an offset — so a
    // candidate frame may turn out not to contain the PC at all. That costs one
    // wasted frame enumeration; it can never skip a real hit, which is the only
    // direction that would be wrong. With a page the index prunes exactly.
    //
    // Note on degradation. With a large breakpoint set the index stops pruning:
    // nearly every frame becomes a candidate. That is not a cliff: enumerating
    // N frames one at a time costs about the same replay work as enumerating
    // them in one pass, differing only by N checkpoint restores. Measured with
    // 100 breakpoints: 65 ms per-frame against 76 ms bulk. An explicit bail-out
    // to the bulk path was tried and made it worse (97 ms), because the
    // fruitless per-frame work is then paid twice. The PCs not hit yet are one
    // offset set, so a frame's key set is decoded once whatever their number
    // (RSI-bpset, Pentagon 128, 300 frames, no hit: 1 PC 0.53 ms against
    // 602 ms unindexed; 16 PCs 286 / 332 ms; 1024 PCs 399 / 434 ms: past a
    // few PCs one of their offsets runs in some bank, mostly ROM).
    // ------------------------------------------------------------------
    uint64_t coverFirst = 0, coverLast = 0;
    const bool coverageUsable =
        _enableCoverageIndex &&
        LineageCoveredRange(TTDCoverageKind::Executed, coverFirst, coverLast);
    // Coverage may reach back before the history limit's start
    coverFirst = std::max(coverFirst, _lines.front()->timeline.empty() ? _line->timeline.front().time.frame
                                                                         : _lines.front()->timeline.front().time.frame);

    if (coverageUsable && endT > 0)
    {
        const uint64_t scanFrom = std::min<uint64_t>(TimePointAt(endT - 1).frame, coverLast);
        const uint64_t scanTo = std::max<uint64_t>(coverFirst, query.fromFrame);
        // The PCs still searched for, as one offset set: one decode of a frame's executed keys answers for all of
        // them (a decode per PC per frame cost more than the replays it saved once the set held tens of PCs).
        // Rebuilt when first_per_pc retires a PC
        TTDCoverageOffsetSet wanted;
        size_t wantedHit = SIZE_MAX;
        for (uint64_t frame = scanFrom + 1; !done && frame-- > scanTo;)
        {
            if (WindowWalkStops(frame))
            {
                cancelled = true;
                break;
            }
            if (wantedHit != pcsHit)
            {
                wanted = TTDCoverageOffsetSet{};
                for (size_t k = 0; k < pcs.size(); ++k)
                {
                    if (hit[k])
                        continue;
                    TTDSearchQuery at;   // the PC's offset in its page, either half on the Next's 8K slots
                    at.addrFrom = at.addrTo = pcs[k];
                    at.hasPhysPageFilter = hasPage;
                    at.physPage = page;
                    CoverageOffsets(at, wanted);
                }
                wantedHit = pcsHit;
            }
            const bool candidate = CoverageMayContain(TTDCoverageKind::Executed, frame, wanted);
            // Enumerate only this frame, clipped to the bounds
            if (candidate)
                collect(std::max(floorT, GlobalT(TTDTimePoint{frame, 0})),
                        std::min<uint64_t>(endT, GlobalT(TTDTimePoint{frame + 1, 0})));
            if (frame == 0)
                break;
        }

        // The indexed range does not necessarily start where the session does.
        // Coverage is sealed at frame boundaries, so the first recorded frame
        // has no entry: the index covers [coverFirst, coverLast] while the
        // timeline starts at coverFirst - 1 or earlier. Frames below coverFirst
        // are UNKNOWN, not empty, and skipping them silently loses hits that
        // happened during the session's opening frames.
        if (!done && !cancelled)
            collect(floorT, std::min<uint64_t>(endT, GlobalT(TTDTimePoint{coverFirst, 0})));
    }
    else
    {
        // No index: enumerate every M1 in the window in one pass
        collect(floorT, endT);
    }

    if (cancelled)
    {
        // The frames after the one the walk stopped before were searched: the search goes on from that frame's end
        const TTDTimePoint reached{_walk.stoppedFrame + 1, 0};
        result.cancelled = true;
        result.nextBefore = GlobalT(reached) - 1;
        reportWindow(reached);
    }
    else if (result.truncated || (!all && !result.hits.empty()) || (query.firstPerPc && pcsHit == pcs.size()))
        reportWindow(result.hits.back().time);
    else if (result.blockingMarker.reason[0] != '\0')
    {
        reportWindow(result.blockingMarker.time);
        MLOGINFO("TimeTravelController::ReverseContinue — barrier at (frame=%llu, tInFrame=%u) halted the scan",
                 static_cast<unsigned long long>(result.blockingMarker.time.frame),
                 static_cast<unsigned>(result.blockingMarker.time.tInFrame));
    }
    else
    {
        reportWindow(windowFloor);
        _walk.whole = true;
    }

    if (all)
    {
        ReplayModeScope restore(*this);
        RestoreLiveState(_liveSnapshot);
        restore.Exit();
        SetState(stateBefore);
        result.matched = !result.hits.empty();
        if (result.matched)
            result.pc = result.hits.front().pc;
        return result;
    }

    if (result.hits.empty())
    {
        ReplayModeScope restore(*this);
        RestoreLiveState(here);
        restore.Exit();
        SetState(stateBefore);
        MLOGINFO("TimeTravelController::ReverseContinue — no PC match");
        return result;
    }

    result.matched = true;
    result.pc = result.hits.front().pc;
    result.arrivedAt = result.hits.front().time;
    if (!SeekTo(result.arrivedAt))
    {
        MLOGWARNING("TimeTravelController::ReverseContinue — SeekTo(arrivedAt) failed");
        result.matched = false;
        return result;
    }

    MLOGINFO("TimeTravelController::ReverseContinue — hit PC=0x%04X at "
             "(frame=%llu, tInFrame=%u)",
             result.pc,
             static_cast<unsigned long long>(result.arrivedAt.frame),
             static_cast<unsigned>(result.arrivedAt.tInFrame));
    return result;
}

// ===========================================================================
// Per-frame decode cache (reverse-browsing accelerator)
// ===========================================================================

void TimeTravelController::ClearFrameCache()
{
    // Nothing to clear writes nothing: the running loop reads the capture switch on every M1 and OUT, and an
    // operation on an idle session (InvalidateSession on a media load) does not hold the CPU. Capture is on only
    // inside a build, which holds it
    _frameCache.reset();          // frees the entries vector
    if (_capturingCache)
        _capturingCache = nullptr;
    if (_frameCaptureActive)
        _frameCaptureActive = false;
}

void TimeTravelController::CaptureM1(uint16_t pc)
{
    if (!_capturingCache || !_context)
        return;

    Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (!z80 || !_memory)
        return;

    TTDFrameCacheEntry e;
    e.tInFrame = _context->emulatorState.TtdTInFrame(z80->t);
    e.pc  = pc;
    e.sp  = z80->sp;
    e.af  = z80->af;
    e.bc  = z80->bc;
    e.de  = z80->de;
    e.hl  = z80->hl;
    e.ix  = z80->ix;
    e.iy  = z80->iy;
    e.af2 = z80->alt.af;
    e.bc2 = z80->alt.bc;
    e.de2 = z80->alt.de;
    e.hl2 = z80->alt.hl;
    e.i   = z80->i;
    e.r   = z80->r_low;
    e.im  = z80->im;

    for (int i = 0; i < 4; ++i)
        e.opcodes[i] = _memory->DirectReadFromZ80Memory(static_cast<uint16_t>(pc + i));
    uint16_t lo = _memory->DirectReadFromZ80Memory(z80->sp);
    uint16_t hi = _memory->DirectReadFromZ80Memory(static_cast<uint16_t>(z80->sp + 1));
    e.spContent = static_cast<uint16_t>(lo | (hi << 8));

    // 128K-style 4-slot view (ROM page + RAM banks 1..3). The DZRP layer maps
    // these to DeZog's model; a 48K machine still reports 4 here harmlessly.
    e.slotCount = 4;
    e.bankSlots[0] = static_cast<uint8_t>(_memory->GetROMPage());
    e.bankSlots[1] = static_cast<uint8_t>(_memory->GetRAMPageForBank1());
    e.bankSlots[2] = static_cast<uint8_t>(_memory->GetRAMPageForBank2());
    e.bankSlots[3] = static_cast<uint8_t>(_memory->GetRAMPageForBank3());

    // Accesses of this instruction pack contiguously into the shared arena,
    // starting at the current arena end. The write hooks below append and bump
    // accessCount until the next M1 begins a new entry.
    e.accessOffset = static_cast<uint32_t>(_capturingCache->accesses.size());
    e.accessCount = 0;

    _capturingCache->entries.push_back(e);
}

void TimeTravelController::BuildFrameCache(uint64_t frame, TTDFrameCache& out)
{
    out.frame = frame;
    out.entries.clear();
    out.accesses.clear();

    Emulator* emu = _context ? _context->pEmulator : nullptr;
    Z80* z80 = (_context && _context->pCore) ? _context->pCore->GetZ80() : nullptr;
    if (!emu || !z80)
        return;

    const uint32_t frameT = _context->config.frame;

    // Upper bound on instructions in a frame. A frame is config.frame t-states
    // at 1x, and scales with the CPU frequency multiplier (turbo runs more
    // instructions per frame). The shortest Z80 instruction is
    // kMinInstructionTStates long, so at most (frameT * multiplier) / that many
    // instructions — hence records — fit in the largest frame. Reserve once so
    // the fill never reallocates mid-capture; on a reused cache block these are
    // no-ops (capacity retained). The arena is one pre-allocated segment packed
    // sequentially each build — no fragmentation to manage.
    const size_t frameTStates = _context->emulatorState.BaseToCpuT(frameT);
    // Ceiling division (an instruction can straddle the frame boundary) + margin.
    const size_t maxInstrPerFrame =
        (frameTStates + kMinInstructionTStates - 1) / kMinInstructionTStates + kFrameReserveMargin;
    out.entries.reserve(maxInstrPerFrame);
    out.accesses.reserve(maxInstrPerFrame);  // ~≤1 write/instruction typical; grows if exceeded

    // Restore the start of the target frame (Detached).
    if (!SeekToInternal(TTDTimePoint{frame, 0}, nullptr))
        return;

    // Install the M1 capture hook for the duration of the replay only.
    auto prevHook = z80->m1TraceHook;
    _capturingCache = &out;
    _frameCaptureActive = true;
    z80->m1TraceHook = [this](uint16_t pc) { CaptureM1(pc); };

    // Replay the rest of the frame forward. A frame is frameT t-states at 1x
    // and scales with the CPU frequency multiplier (turbo runs more
    // instructions per frame — e.g. 16x at 56 MHz), so run to the scaled
    // frame end, otherwise a turbo frame would be captured only
    // 1/multiplier of the way. The frame starts where the restore left the
    // CPU - the previous frame's overshoot past the boundary, not 0 - so
    // only the remainder is run (running a full frame spilled into the next)
    const uint32_t startT = static_cast<uint32_t>(z80->t);
    if (startT < frameTStates)
        emu->RunTStates(static_cast<unsigned>(frameTStates - startT), /*skipBreakpoints=*/true);

    z80->m1TraceHook = prevHook;
    _frameCaptureActive = false;
    _capturingCache = nullptr;
}

void TimeTravelController::SaveLiveState(LiveStateSnapshot& out, bool withMemory)
{
    Z80* z80 = (_context && _context->pCore) ? _context->pCore->GetZ80() : nullptr;
    if (z80)
    {
        out.cpu = CaptureCpuState(*static_cast<Z80State*>(z80));
        out.cpu.nmi_pending = z80->IsNmiPending() ? 1 : 0;
    }
    out.chipset = CaptureChipsetState(_context->emulatorState, z80 ? static_cast<uint32_t>(z80->t) : 0u,
                                      z80 ? static_cast<uint8_t>(z80->t_l) : 0);
    CaptureBankOverrides(out.bankOverrides);
    if (_context->pScreen)
    {
    }
    // z80.t (the per-frame t-state counter) is not part of TTDCpuState; a
    // live snapshot can sit anywhere inside a frame, so it is kept here
    // (checkpoints carry it in TTDChipsetState::cpu_t_in_frame).
    out.z80TInFrame = z80 ? z80->t : 0;
    out.cardStand = _cardStand;

    // Peripherals — the same registry the checkpoints are captured through
    _peripherals.SaveLive(out.deviceStates);
    _context->histories.SaveFollowers(out.historyFollowers);
    out.inputCursor = _line->inputCursor;
    out.inputPlaybackArmed = _inputPlaybackArmed;
    out.engineEventCursor = _engineEventCursor;
    out.cardEditFrame = _cardEditFrame;
    out.inputStartFrame = _inputStartFrame;
    out.inputFrameStart = _inputFrameStart;
    out.inputFrameKnown = _inputFrameKnown;
    if (_replayEngine)
    {
        out.busReadMode = _replayEngine->BusReads().GetMode();
        out.busReadCursor = _replayEngine->BusReads().Cursor();
        out.busWriteMode = _replayEngine->BusWrites().GetMode();
        out.busWriteCursor = _replayEngine->BusWrites().Cursor();
        out.busVectorMode = _replayEngine->BusVectors().GetMode();
        out.busVectorCursor = _replayEngine->BusVectors().Cursor();
        out.mediaReadMode = _replayEngine->MediaReads().GetMode();
        out.mediaReadCursor = _replayEngine->MediaReads().Cursor();
    }
    out.portReadHook = _context->ttdPortReads;
    out.portWriteHook = _context->ttdPortWrites;

    out.hasKeyboard = _context->pKeyboard != nullptr;
    if (out.hasKeyboard)
        out.keyboard = _context->pKeyboard->CaptureInputState();

    out.framebuffer.clear();
    if (!withMemory)
    {
        out.planeB.clear();
        out.ram.clear();
        return;
    }
    if (_context->pScreen)
    {
        out.screenPrevTstate = _context->pScreen->GetPrevTstate();
        uint32_t* fb = nullptr;
        size_t fbSize = 0;
        _context->pScreen->GetFramebufferData(&fb, &fbSize);
        if (fb && fbSize)
            out.framebuffer.assign(reinterpret_cast<const uint8_t*>(fb),
                                   reinterpret_cast<const uint8_t*>(fb) + fbSize);

        size_t planeBCount = 0;
        const uint16_t* planeB = _context->pScreen->GetPlaneB(&planeBCount);
        if (planeB)
            out.planeB.assign(planeB, planeB + planeBCount);
        else
            out.planeB.clear();
    }

    // Full RAM copy (model pages only — e.g. 128 KB on a 128K model). The
    // build replay overwrites live RAM with historic content as it runs, so
    // only a verbatim copy restores the caller's memory exactly.
    if (_memory)
    {
        const size_t pageBytes = 4 * kTTDPieceSize;  // 16 KB
        out.ram.resize(static_cast<size_t>(_modelRamPages) * pageBytes);
        for (uint16_t p = 0; p < _modelRamPages; ++p)
        {
            const uint8_t* pageData = _memory->RAMPageAddress(p);
            if (pageData)
                std::memcpy(&out.ram[static_cast<size_t>(p) * pageBytes], pageData, pageBytes);
        }
    }
    else
    {
        out.ram.clear();
    }
}

void TimeTravelController::RestoreLiveState(const LiveStateSnapshot& snap)
{
    _engineMemoryKnown = false;   // the caller's memory comes back behind the engine
    Z80* z80 = (_context && _context->pCore) ? _context->pCore->GetZ80() : nullptr;
    const ScreenDrawHold drawHold(_context ? _context->pScreen : nullptr);

    // Mirror RestoreCheckpoint's ordering (TDD §8.1): CPU, chipset,
    // peripherals, bank rebuild, RAM, screen resync. Peripherals MUST
    // restore before the bank rebuild — model serializers (Scorpion's
    // #1FFD/ProfROM, ATM paging, ...) restore the latches the paging chain
    // reads, so rebuilding banks first pages from stale values and never
    // re-derives (same reasoning as RestoreCheckpoint's step 2a2).
    if (z80)
    {
        RestoreCpuState(snap.cpu, static_cast<Z80State*>(z80));
        z80->SetNmiPending(snap.cpu.nmi_pending != 0);
    }
    RestoreChipsetState(snap.chipset, &_context->emulatorState);
    // The audio timeline jumps: the host-side post-processing (voicing, character chains) restarts
    if (_context->pSoundManager)
        _context->pSoundManager->onStateRestored();
    if (z80)
    {
        z80->t = snap.z80TInFrame;
        z80->t_l = snap.chipset.cpu_t_fraction;
        z80->RecomputeFrameTiming();  // geometry follows the restored multiplier
    }
    _peripherals.LoadLive(snap.deviceStates);
    _context->histories.LoadFollowers(snap.historyFollowers);
    if (_memory)
    {
        _memory->RestorePaging();
        ApplyBankOverrides(snap.bankOverrides);
    }

    if (!snap.ram.empty() && _memory)
    {
        const size_t pageBytes = 4 * kTTDPieceSize;  // 16 KB
        const uint16_t pages = static_cast<uint16_t>(std::min<size_t>(
            _modelRamPages, snap.ram.size() / pageBytes));
        for (uint16_t p = 0; p < pages; ++p)
        {
            uint8_t* pageData = _memory->RAMPageAddress(p);
            if (pageData)
                std::memcpy(pageData, &snap.ram[static_cast<size_t>(p) * pageBytes], pageBytes);
        }
    }

    _line->inputCursor = snap.inputCursor;
    _inputPlaybackArmed = snap.inputPlaybackArmed;
    // The engine's events too: a replay in between (the picture of a seek) delivered the ones up to its end, which
    // the caller's position has still ahead (a fast tape load's edit right after the first keyframe)
    _engineEventCursor = snap.engineEventCursor;
    // The card targets hold the edits of the frame a replay in between delivered last: give them back the caller's
    // (none when the caller had none: UINT64_MAX clears them). Mid-frame the cursor is past some of the frame's
    // edits, so the scan starts at the frame's first event
    if (_cardEditFrame != snap.cardEditFrame)
        DeliverCardEdits(snap.cardEditFrame, true);
    _inputStartFrame = snap.inputStartFrame;
    _inputFrameStart = snap.inputFrameStart;
    _inputFrameKnown = snap.inputFrameKnown;
    // The caller's card position: its card copy again (the devices' blobs above hold no card memory regions)
    _cardStand = snap.cardStand;
    ReapplyCardStand();
    UpdateInputWorkFlag();
    // The frames replayed in between published theirs (a read of frame 5 left 6 while the machine stood at 20, until
    // its next frame): the position the machine is back at, at once
    if (_context->pCore)
        _context->pCore->PublishBoundaryFrame();
    if (_replayEngine)
    {
        // The engine's journals where the caller had them (a machine on the recorded history keeps playing them)
        _replayEngine->BusReadsMutable().RestorePosition(snap.busReadMode, snap.busReadCursor);
        _replayEngine->BusWritesMutable().RestorePosition(snap.busWriteMode, snap.busWriteCursor);
        _replayEngine->BusVectors().RestorePosition(snap.busVectorMode, snap.busVectorCursor);
        if (snap.mediaReadMode == TTDMediaJournal::Mode::Play)
            _replayEngine->MediaReads().StartPlayback(snap.mediaReadCursor);
        else
            _replayEngine->MediaReads().Stop();
    }
    _context->ttdPortReads = snap.portReadHook;
    _context->ttdPortWrites = snap.portWriteHook;
    SyncMediaReadJournal();

    if (snap.hasKeyboard && _context->pKeyboard)
        _context->pKeyboard->RestoreInputState(snap.keyboard);

    ResyncScreenState();

    // The snapshot may sit mid-frame: hand back the exact draw cursor, not the
    // frame-start one ResyncScreenState sets.
    if (_context->pScreen)
        _context->pScreen->SetPrevTstate(snap.screenPrevTstate);

    if (!snap.framebuffer.empty() && _context->pScreen)
    {
        uint32_t* fb = nullptr;
        size_t fbSize = 0;
        _context->pScreen->GetFramebufferData(&fb, &fbSize);
        if (fb && fbSize == snap.framebuffer.size())
            std::memcpy(fb, snap.framebuffer.data(), fbSize);
    }

    if (!snap.planeB.empty() && _context->pScreen)
    {
        size_t planeBCount = 0;
        uint16_t* planeB = _context->pScreen->GetPlaneB(&planeBCount);
        if (planeB && planeBCount == snap.planeB.size())
            std::memcpy(planeB, snap.planeB.data(), planeBCount * sizeof(uint16_t));
    }
}

const TTDFrameCache* TimeTravelController::GetFrameCache(uint64_t frame)
{
    // A build rewrites the machine (save, replay, restore): an operation. Paused is not parked - a breakpoint's
    // stop publishes the session (OnMachineParking) before the loop parks; the hold waits for it
    const SessionOperation op{*this, SessionOperation::Kind::Change};
    // Never build a cache during live recording — the accelerator is a
    // replay-scope facility only. Exception: a recording while the
    // emulator is paused (a debugger browsing its history, reverse-debugging.md §6) — the emulator thread is
    // parked, the build replays under EnterReplayMode (journaling muted) and
    // round-trips live state exactly, so debugger history browsing must not
    // stop the recording to look at it.
    if (_state == TTDSessionState::Recording &&
        !(_context && _context->pEmulator && _context->pEmulator->IsPaused()))
    {
        return nullptr;
    }
    const LineageViewGuard lineageView{*this};   // with branches: the lineage line holding the frame
    ViewOwnerOfFrame(frame);
    if (_line->timeline.empty())
        return nullptr;
    if (frame > _line->timeline.back().time.frame)
        return nullptr;

    if (_frameCache && _frameCache->frame == frame)
        return _frameCache.get();

    if (!_context || !_context->pEmulator)
        return nullptr;

    // Reuse the existing cache block across frame crossings: BuildFrameCache
    // clear()s the vectors and reuses their capacity, so the pre-allocated
    // records + arena segments are allocated at most once for the browse scope.
    if (!_frameCache)
        _frameCache = std::make_unique<TTDFrameCache>();

    // Remember where the caller was, then make the build replay transparent
    // via an EXACT snapshot restore. The previous mechanism — SeekToInternal
    // back to the caller's position — replays from the nearest checkpoint,
    // and replay CANNOT cross external-event markers (their effects are not
    // reproducible): any recorded debugger edit inside the present frame
    // (soft breakpoints are WRITE_MEM edits) parked the emulator at the
    // marker instead of the present. A verbatim snapshot/restore is
    // marker-proof and exact.
    //
    // The build replays through SeekToInternal, which transitions the
    // session to Detached (TDD §4.2). A cache build is a transparent
    // facility, NOT a state transition: restore the caller's session state
    // so a debugger's browse (Recording while paused, §6) keeps recording,
    // and a Session-mode browse stays Detached exactly as before. Without
    // this restore every browse stranded the manager in Detached while the
    // capture was still live — the debugger's history hold then refused and
    // history silently died at the first browse.
    const TTDSessionState stateBeforeBuild = _state;

    SaveLiveState(_liveSnapshot);

    ReplayModeScope replay(*this);
    BuildFrameCache(frame, *_frameCache);
    RestoreLiveState(_liveSnapshot);
    replay.Exit();

    SetState(stateBeforeBuild);

    if (_frameCache->entries.empty())
    {
        // Nothing recorded in that frame. Keep the block (capacity retained) but
        // mark it unmatched so a later call rebuilds rather than returning empty.
        _frameCache->frame = UINT64_MAX;
        return nullptr;
    }

    return _frameCache.get();
}

TTDCoverageProbeResult TimeTravelController::QueryCoverageProbe(
    uint64_t frame,
    TTDCoverageKind kind,
    uint16_t addrFrom,
    uint16_t addrTo,
    std::optional<PhysPage> physPage) const
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    TTDCoverageProbeResult result;
    result.frame = frame;
    result.kind = kind;
    result.addrFrom = addrFrom;
    result.addrTo = addrTo;
    result.physPage = physPage;
    result.touched = false;

    // Per-frame availability. FrameMayContain is a conservative pruning primitive (it answers
    // "true" whenever it cannot prove absence), so an exact probe must first confirm the frame
    // is inside [firstCovered, lastCovered]. Frames outside the covered range report
    // indexAvailable=false instead of a false-positive "touched".
    result.indexAvailable = CoverageOfFrame(frame).CoversFrame(kind, frame);
    if (!result.indexAvailable)
    {
        return result;
    }

    // The range's in-page offsets (CoverageOffsets): a range that wraps a 16 KB boundary is its two intervals, 16 KB
    // or more (or a reversed range) every offset
    const bool hasPage = physPage.has_value();
    const PhysPage page = hasPage ? *physPage : PhysPage{0};

    TTDSearchQuery q;
    q.addrFrom = addrFrom;
    q.addrTo = addrTo;
    q.hasPhysPageFilter = hasPage;
    q.physPage = page;
    result.touched = CoverageMayContain(kind, frame, q);   // both halves of a page on the Next's 8K slots
    return result;
}

TTDCoverageScanResult TimeTravelController::QueryCoverageScan(
    uint64_t fromFrame,
    uint64_t toFrame,
    TTDCoverageKind kind,
    uint16_t addrFrom,
    uint16_t addrTo,
    std::optional<PhysPage> physPage,
    size_t limit,
    bool newestFirst,
    bool asRanges) const
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    TTDCoverageScanResult result;
    result.kind = kind;
    result.addrFrom = addrFrom;
    result.addrTo = addrTo;
    result.physPage = physPage;

    result.indexAvailable = (LineageHasCoverage(kind));
    if (!result.indexAvailable)
    {
        return result;
    }

    limit = std::clamp(limit, size_t{1}, kCoverageScanLimitMax);

    uint64_t firstCovered = 0, lastCovered = 0;
    if (!LineageCoveredRange(kind, firstCovered, lastCovered))
    {
        return result;
    }
    result.coveredFrom = firstCovered;
    result.coveredTo = lastCovered;

    uint64_t startFrame = std::max(fromFrame, firstCovered);
    uint64_t endFrame = std::min(toFrame, lastCovered);
    if (startFrame > endFrame)
    {
        return result;
    }

    // The range's in-page offsets (CoverageOffsets): a range that wraps a 16 KB boundary is its two intervals, 16 KB
    // or more (or a reversed range) every offset
    const bool hasPage = physPage.has_value();
    const PhysPage page = hasPage ? *physPage : PhysPage{0};

    // Every frame of the window is scanned: the counts and first / last match stay true when the list is cut.
    // The list keeps the first `limit` items in scan order; the cursor names the window after the last one
    uint64_t previous = UINT64_MAX;   // the last matching frame seen, in scan order (a run goes on next to it)
    bool listFull = false;
    auto take = [&](uint64_t f) {
        result.matchingFrames++;
        if (result.matchingFrames == 1)
            result.firstMatch = result.lastMatch = f;
        result.firstMatch = std::min(result.firstMatch, f);
        result.lastMatch = std::max(result.lastMatch, f);
        const bool adjacent = previous != UINT64_MAX && (newestFirst ? previous == f + 1 : f == previous + 1);
        previous = f;
        if (asRanges)
        {
            if (adjacent && !listFull)
            {
                (newestFirst ? result.ranges.back().first : result.ranges.back().second) = f;
                return;
            }
            if (result.ranges.size() < limit && !listFull)
            {
                result.ranges.emplace_back(f, f);
                return;
            }
        }
        else if (result.frames.size() < limit)
        {
            result.frames.push_back(f);
            return;
        }
        if (!listFull)
        {
            listFull = true;
            result.truncated = true;
            const uint64_t lastListed = asRanges ? (newestFirst ? result.ranges.back().first : result.ranges.back().second)
                                                 : result.frames.back();
            result.nextFrom = newestFirst ? startFrame : lastListed + 1;
            result.nextTo = newestFirst ? lastListed - 1 : endFrame;
        }
    };
    TTDSearchQuery q;
    q.addrFrom = addrFrom;
    q.addrTo = addrTo;
    q.hasPhysPageFilter = hasPage;
    q.physPage = page;
    TTDCoverageOffsetSet offsets;
    CoverageOffsets(q, offsets);   // both halves of a page on the Next's 8K slots
    for (uint64_t i = 0; i <= endFrame - startFrame; ++i)
    {
        const uint64_t f = newestFirst ? endFrame - i : startFrame + i;
        result.scannedFrames++;
        if (CoverageMayContain(kind, f, offsets))
            take(f);
    }

    return result;
}

TTDCoverageRareResult TimeTravelController::QueryCoverageRare(
    uint64_t fromFrame,
    uint64_t toFrame,
    TTDCoverageKind kind,
    uint16_t addrFrom,
    uint16_t addrTo,
    std::optional<PhysPage> physPage,
    uint32_t maxFrames,
    size_t limit) const
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    TTDCoverageRareResult result;
    result.kind = kind;
    result.maxFrames = maxFrames = std::clamp<uint32_t>(maxFrames, 1, kCoverageRareMaxFrames);
    limit = std::clamp(limit, size_t{1}, kCoverageScanLimitMax);
    result.indexAvailable = LineageHasCoverage(kind);
    uint64_t firstCovered = 0, lastCovered = 0;
    if (!result.indexAvailable || !LineageCoveredRange(kind, firstCovered, lastCovered))
        return result;
    result.coveredFrom = firstCovered;
    result.coveredTo = lastCovered;
    const uint64_t startFrame = std::max(fromFrame, firstCovered);
    const uint64_t endFrame = std::min(toFrame, lastCovered);
    if (startFrame > endFrame)
        return result;

    // The range as QueryCoverageScan reads it (CoverageOffsets): its offsets in a page - two intervals when it wraps
    // a 16 KB boundary, every offset when it spans a page or more, either half on the Next's 8K slots
    TTDSearchQuery q;
    q.addrFrom = addrFrom;
    q.addrTo = addrTo;
    TTDCoverageOffsetSet offsets;
    CoverageOffsets(q, offsets);
    const std::optional<uint32_t> pageField =
        physPage ? std::optional<uint32_t>(CoveragePageField(*physPage)) : std::nullopt;
    auto offsetIn = [&](uint16_t offset) { return offsets.Contains(offset); };

    // Per key: its frame count, and its frames while they are few enough to list
    struct Seen
    {
        uint32_t count = 0;
        std::vector<uint64_t> frames;
    };
    std::unordered_map<TTDCoverageKey, Seen> seen;
    std::vector<TTDCoverageKey> keys;
    for (uint64_t f = startFrame; f <= endFrame; ++f)
    {
        result.scannedFrames++;
        if (!CoverageOfFrame(f).GetFrameKeys(kind, f, keys))
        {
            result.unindexedFrames++;
            continue;
        }
        for (const TTDCoverageKey key : keys)
        {
            const uint16_t offset = static_cast<uint16_t>(key & 0x3FFF);
            if (!offsetIn(offset) || (pageField && (key >> 14) != *pageField))
                continue;
            Seen& entry = seen[key];
            if (++entry.count <= maxFrames)
                entry.frames.push_back(f);
            else if (entry.count == maxFrames + 1)
                std::vector<uint64_t>().swap(entry.frames);
        }
    }
    result.distinctKeys = seen.size();

    std::vector<TTDCoverageKey> rare;
    for (const auto& [key, entry] : seen)
        if (entry.count <= maxFrames)
            rare.push_back(key);
    std::sort(rare.begin(), rare.end());
    result.rareKeys = rare.size();

    // Neighbouring keys of one page with the same frames form a block
    const uint32_t gap = kind == TTDCoverageKind::Executed ? 4 : 1;
    std::vector<TTDCoverageRareBlock> blocks;
    for (const TTDCoverageKey key : rare)
    {
        const std::vector<uint64_t>& frames = seen[key].frames;
        TTDCoverageRareBlock* last = blocks.empty() ? nullptr : &blocks.back();
        const uint16_t offset = static_cast<uint16_t>(key & 0x3FFF);
        if (last && last->pageField == (key >> 14) && static_cast<uint32_t>(offset - last->offsetTo) <= gap &&
            last->frames == frames)
        {
            last->offsetTo = offset;
            last->keys++;
            continue;
        }
        TTDCoverageRareBlock block;
        block.pageField = key >> 14;
        block.offsetFrom = block.offsetTo = offset;
        block.keys = 1;
        block.frames = frames;
        blocks.push_back(std::move(block));
    }
    result.rareBlocks = blocks.size();
    std::stable_sort(blocks.begin(), blocks.end(), [](const TTDCoverageRareBlock& a, const TTDCoverageRareBlock& b) {
        return a.frames.size() < b.frames.size();
    });
    if (blocks.size() > limit)
    {
        blocks.resize(limit);
        result.truncated = true;
    }

    // The CPU address of each listed block: the window that showed its page at the start of its first frame
    Memory* memory = _context ? _context->pMemory : nullptr;
    for (TTDCoverageRareBlock& block : blocks)
    {
        if (!memory || block.frames.empty() || block.pageField > kCoverageNoPageField)
            continue;
        const TTDCheckpoint* cp = LineageCheckpointAtFrame(block.frames.front());
        if (!cp || !cp->cpuWindows.valid)
            continue;
        const TTDCpuWindows& windows = cp->cpuWindows;
        int found = -1;
        for (uint8_t w = 0; w < 4; ++w)
        {
            const MemoryPageDescriptor page = memory->DescribeWindow(windows.mode[w], windows.offset[w]);
            const bool match = block.pageField == kCoverageNoPageField
                                   ? page.mode == BANK_ROM || page.mode == BANK_CACHE
                                   : page.mode == BANK_RAM && page.page == block.pageField;
            if (match)
                found = found < 0 ? w : 4;
        }
        if (found >= 0 && found < 4)
            block.z80From = static_cast<uint16_t>(found * 0x4000 + block.offsetFrom);
    }
    result.blocks = std::move(blocks);
    return result;
}

TTDCoverageSummaryResult TimeTravelController::QueryCoverageSummary(
    uint64_t fromFrame,
    uint64_t toFrame,
    std::optional<TTDCoverageKind> kind,
    uint64_t bucketSize,
    size_t limit) const
{
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    TTDCoverageSummaryResult result;
    result.fromFrame = fromFrame;
    result.toFrame = toFrame;

    result.indexAvailable = (LineageHasCoverage(TTDCoverageKind::Executed) ||
                             LineageHasCoverage(TTDCoverageKind::Written) ||
                             LineageHasCoverage(TTDCoverageKind::Read));
    if (!result.indexAvailable)
    {
        return result;
    }

    // Echo the covered window (union across all covered kinds) so callers can see
    // how the requested range relates to what the index actually covers.
    for (int k = 0; k < 3; ++k)
    {
        const TTDCoverageKind coveredKind = static_cast<TTDCoverageKind>(k);
        uint64_t firstCovered = 0, lastCovered = 0;
        if (LineageCoveredRange(coveredKind, firstCovered, lastCovered))
        {
            result.coveredFrom = (result.coveredFrom == 0) ? firstCovered : std::min(result.coveredFrom, firstCovered);
            result.coveredTo = std::max(result.coveredTo, lastCovered);
        }
    }

    limit = std::clamp(limit, size_t{1}, size_t{500});
    if (toFrame < fromFrame)
    {
        toFrame = fromFrame;
    }

    const uint64_t totalFrames = toFrame - fromFrame + 1;
    if (bucketSize == 0)
    {
        bucketSize = (totalFrames + limit - 1) / limit;
        if (bucketSize == 0) bucketSize = 1;
    }

    result.bucketSize = bucketSize;
    const size_t bucketCount = static_cast<size_t>((totalFrames + bucketSize - 1) / bucketSize);
    result.bucketCount = std::min(bucketCount, limit);

    std::vector<TTDCoverageKey> keysScratch;
    std::unordered_set<TTDCoverageKey> distinctExec;
    std::unordered_set<TTDCoverageKey> distinctWrite;
    std::unordered_set<TTDCoverageKey> distinctRead;

    for (size_t b = 0; b < result.bucketCount; ++b)
    {
        TTDCoverageSummaryBucket bucket;
        bucket.frameStart = fromFrame + b * bucketSize;
        bucket.frameEnd = std::min(bucket.frameStart + bucketSize - 1, toFrame);

        // A key frame: a checkpoint that stores every piece whole, where a
        // segment of the engine's history starts (D41)
        bucket.hasKeyframe = false;
        for (const TTDSegmentInfo& segment : _engine->Segments())
            if (segment.firstFrame >= bucket.frameStart && segment.firstFrame <= bucket.frameEnd)
            {
                bucket.hasKeyframe = true;
                break;
            }

        if (!kind || *kind == TTDCoverageKind::Executed)
        {
            distinctExec.clear();
            for (uint64_t f = bucket.frameStart; f <= bucket.frameEnd; ++f)
            {
                if (CoverageOfFrame(f).GetFrameKeys(TTDCoverageKind::Executed, f, keysScratch))
                {
                    distinctExec.insert(keysScratch.begin(), keysScratch.end());
                }
            }
            bucket.executedDistinct = static_cast<uint32_t>(distinctExec.size());
        }

        if (!kind || *kind == TTDCoverageKind::Written)
        {
            distinctWrite.clear();
            for (uint64_t f = bucket.frameStart; f <= bucket.frameEnd; ++f)
            {
                if (CoverageOfFrame(f).GetFrameKeys(TTDCoverageKind::Written, f, keysScratch))
                {
                    distinctWrite.insert(keysScratch.begin(), keysScratch.end());
                }
            }
            bucket.writtenDistinct = static_cast<uint32_t>(distinctWrite.size());
        }

        if (!kind || *kind == TTDCoverageKind::Read)
        {
            distinctRead.clear();
            for (uint64_t f = bucket.frameStart; f <= bucket.frameEnd; ++f)
            {
                if (CoverageOfFrame(f).GetFrameKeys(TTDCoverageKind::Read, f, keysScratch))
                {
                    distinctRead.insert(keysScratch.begin(), keysScratch.end());
                }
            }
            bucket.readDistinct = static_cast<uint32_t>(distinctRead.size());
        }

        result.buckets.push_back(bucket);
    }

    return result;
}

} // namespace ttd
