#pragma once

/// @file ttdsessiontypes.h
/// @brief The types a time-travel session reports and takes - status
/// (TTDSessionInfo), seek / reverse / coverage / journal-build results, clip
/// export options and frames, performance and heap counters, kept apart from
/// the controller's header; TTDControl and the surfaces use them by these names.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "debugger/targets/debugcpuid.h"
#include "debugger/ttd/timetravelhooks.h"
#include "ttdcheckpoint.h"
#include "ttdcoverageindex.h"
#include "ttdexternalevents.h"
#include "ttdfileinfo.h"
#include "ttdphyspage.h"
#include "ttdprobe.h"
#include "ttdwritejournal.h"
#include "engine/ttdbranchtable.h"
#include "engine/ttdrestoreresult.h"
#include "engine/ttdwriteindex.h"

struct FrameSnapshot;   // emulator/video/screen.h: one frame's pixels and geometry (screen-at)

namespace jobs
{
class Context;
}

namespace ttd
{
/// @brief Recording mode: which surface owns the session lifecycle.
///
/// Session (default) — the classic record/browse/seek/resume/.ttd flow
/// used by the scrubber, WebAPI and CLI: StartRecording wipes and
/// re-baselines, GetFrameCache is replay-scope only (never while
/// Recording).
///
/// DebuggerLive — entered by debugger sessions (DeZog DZRP/ZRCP via the
/// shared adapter): recording is continuous across browse cycles, and
/// GetFrameCache may build while Recording when the emulator is paused
/// (mode-scoped invariant relaxation; SeekTo/StepBack stay forbidden
/// while Recording). See docs/inprogress/2026-08-27-dezog-integration/
/// reverse-debugging.md §6.
enum class TTDRecordMode : uint8_t
{
    Session      = 0,  ///< Classic .ttd session (scrubber/WebAPI/CLI).
    DebuggerLive = 1,  ///< Always-recording live history for debuggers.
};

/// @brief Lightweight session summary returned by GetSessionInfo().
/// Matches the shape automation clients (WebAPI/Lua/CLI) consume per TDD §10.4.
/// Timings of the last capture and the last restore, in nanoseconds (the
/// benchmark harness, PLAN #40 Phase 0, Step 2, BM-2 / BM-6). Two clock reads per frame
/// while recording and a handful per restore - free next to a frame's work
/// Work the last frame capture did, counted rather than timed. For a
/// replayable workload the counts repeat exactly on every host and under any
/// load, so the TTD CI gate (core/tests/debugger/ttd/bench) compares them
/// against its baseline like byte counts: a capture path that starts walking,
/// copying or compressing more shows up without a clock
struct TTDCaptureWork
{
    uint64_t pagesVisited = 0;        ///< RAM pages the capture walked
    uint64_t deltaBaseBytes = 0;      ///< bytes copied into the delta base (_prevPageCache)
    uint64_t deviceBlobBytes = 0;     ///< device-state bytes stored
    uint64_t deviceStateBytes = 0;    ///< device-state bytes serialized (raw, before compression)
    uint64_t bytesScanned = 0;        ///< page store: bytes XOR'd and zero-checked
    uint64_t compressCalls = 0;       ///< page store: zstd calls
    uint64_t compressInputBytes = 0;  ///< page store: bytes handed to zstd
    uint64_t slotsDecoded = 0;        ///< page store: chain links decoded
};

struct TTDPerfCounters
{
    uint64_t lastCaptureNs = 0;              ///< checkpoint capture of the last frame (incl. coverage seal)
    uint64_t lastRestoreCpuChipsetNs = 0;    ///< CPU registers + chipset latches + frame timing
    uint64_t lastRestoreDevicesNs = 0;       ///< peripheral blobs (model state, sound, disk, ...)
    uint64_t lastRestoreMemoryNs = 0;        ///< bank rebuild + RAM pages from the page store
    uint64_t lastRestoreScreenNs = 0;        ///< screen state resync
    uint64_t lastReplayNs = 0;               ///< intra-frame re-execution of the last seek (0 = frame-aligned)
    uint64_t lastPresentNs = 0;              ///< picture of the last seek's position (ComposeDisplay + publish)
    /// The last seek's own checkpoint restore (the picture's restores follow it and overwrite lastRestore*)
    uint64_t lastSeekRestoreNs = 0;
    uint64_t lastSeekMemoryNs = 0;           ///< of it: memory (with a read back from the disk tier)
    uint64_t lastSeekPiecesDecoded = 0;      ///< pieces it wrote into memory
    uint64_t lastSeekLinksDecoded = 0;       ///< differences it applied
    uint64_t readBackNs = 0;                 ///< segments read back from their files, summed over the session
    TTDCaptureWork lastCaptureWork;          ///< counted work of the last capture (deterministic)
    uint64_t lastRestoreTotalNs() const
    {
        return lastRestoreCpuChipsetNs + lastRestoreDevicesNs + lastRestoreMemoryNs + lastRestoreScreenNs;
    }
};

/// Where the session heap goes (sessionHeapBytes = Total()). Allocated
/// bytes. The page-store payloads are split exactly into content
/// (ramPayload) and unused allocation (ramPayloadSlack), two parts of the
/// sum; the other *Slack fields name the unused allocation inside the part
/// before them and are not added again
struct TTDHeapBreakdown
{
    size_t pageStoreTable = 0;    ///< slot table, free list, decode scratch
    size_t ramPayload = 0;        ///< compressed piece content (live slots)
    size_t ramPayloadSlack = 0;   ///< allocated payload capacity beyond the content (and free slots')
    size_t checkpoints = 0;       ///< the checkpoint structs themselves
    size_t pageRefs = 0;          ///< per-checkpoint page reference tables (capacity)
    size_t deviceBlobs = 0;       ///< per-checkpoint device-state blobs (capacity)
    size_t inputJournals = 0;     ///< input + external-event journals, dirty-page scratch
    size_t writeJournal = 0;      ///< committed ring chunks
    size_t writeJournalSlack = 0; ///< committed chunk space not holding a record yet
    size_t coverage = 0;
    size_t coverageSlack = 0;     ///< unused capacity of compressed coverage blocks
    size_t portReads = 0;
    size_t portWrites = 0;
    size_t portJournalSlack = 0;  ///< unused capacity of compressed port blocks (reads + writes)
    size_t frameCache = 0;

    /// ramPayloadSlack is a part of its own; the other slack fields are not added again
    size_t Total() const
    {
        return pageStoreTable + ramPayload + ramPayloadSlack + checkpoints + pageRefs + deviceBlobs + inputJournals +
               writeJournal + coverage + portReads + portWrites + frameCache;
    }
};

/// What BuildWriteJournal did
struct TTDJournalBuildResult
{
    bool ok = false;              ///< false: refused, see `error` (a cancelled build is ok, with `cancelled`)
    std::string error;
    bool cancelled = false;       ///< the progress callback asked to stop; the frames built so far are kept
    uint64_t framesBuilt = 0;     ///< replayed, their writes added to the journal
    uint64_t framesCovered = 0;   ///< already inside a journal segment, left as they were
    uint64_t framesRefused = 0;   ///< hold a marker without its data (a barrier): cannot be replayed
    uint64_t records = 0;         ///< writes added
};

/// Called after each frame of a build: (frames done, frames to build). Return
/// false to stop; what is built so far is kept
using TTDJournalBuildProgress = std::function<bool(uint64_t done, uint64_t total)>;

/// The session's branches as an observer sees them (TTD branches, surfaces.md §1): the live branches by id, the
/// active branch's lineage. Published with the session info and shared by its copies until the table changes
struct TTDBranchesView
{
    std::vector<TTDBranchInfo> branches;   ///< live ones, the trunk first, by id
    std::vector<TTDLineageSpan> lineage;   ///< the active branch's, trunk first
    uint64_t revision = 0;                 ///< TTDBranchTable::Revision() it was taken at

    const TTDBranchInfo* Find(uint32_t id) const
    {
        for (const TTDBranchInfo& b : branches)
            if (b.id == id)
                return &b;
        return nullptr;
    }
};

/// A branch that leaves the shown timeline at a frame (TTDForkPoints)
struct TTDForkLeave
{
    uint32_t branch = kTTDTrunk;
    std::string name;
    uint64_t frames = 0;   ///< its length past the fork
};

/// Every frame of the lineage where another future goes on (the TTD panel's slider marks, the debuggers' "fork here",
/// TTD branches debuggers.md §4.2): a branch off the lineage forks from the part its parent holds (the part's last
/// frame included: siblings forking where the lineage's branch forks), or the lineage leaves a parent that has frames
/// past the fork (the future a resume kept on the parent). end: the timeline's last frame
inline std::map<uint64_t, std::vector<TTDForkLeave>> TTDForkPoints(const TTDBranchesView& view, uint64_t end)
{
    std::map<uint64_t, std::vector<TTDForkLeave>> points;
    auto onLineage = [&view](uint32_t id) {
        for (const TTDLineageSpan& span : view.lineage)
            if (span.branch == id)
                return true;
        return false;
    };
    for (size_t i = 0; i < view.lineage.size(); ++i)
    {
        const uint64_t from = view.lineage[i].from.frame;
        const uint64_t to = i + 1 < view.lineage.size() ? view.lineage[i + 1].from.frame : end;
        for (const TTDBranchInfo& b : view.branches)
            if (!onLineage(b.id) && b.parent == view.lineage[i].branch && b.fork.frame >= from && b.fork.frame <= to)
                points[b.fork.frame].push_back({b.id, b.meta.name, b.Length()});
        if (i + 1 < view.lineage.size())
            if (const TTDBranchInfo* parent = view.Find(view.lineage[i].branch); parent && parent->end.frame > to)
                points[to].push_back({parent->id, parent->meta.name, parent->end.frame - to});
    }
    return points;
}

/// The branches at the fork nearest @p frame on the active lineage (ttd.branch_next_sibling / _prev_sibling, TTD
/// branches surfaces.md §2): the last fork at or before the frame, else the first after it. The lineage's own branch
/// past the fork and the ones leaving there, by creation; @p self indexes the lineage's, @p at is the fork's frame.
/// @p end: the timeline's last frame. Empty: no fork on the lineage
inline std::vector<uint32_t> TTDSiblingsAtNearestFork(const TTDBranchesView* view, uint64_t end, uint64_t frame,
                                                      size_t& self, uint64_t& at)
{
    std::vector<uint32_t> out;
    self = 0;
    at = 0;
    if (view == nullptr || view->branches.size() < 2)
        return out;
    const auto points = TTDForkPoints(*view, end);
    if (points.empty())
        return out;
    auto it = points.upper_bound(frame);
    if (it != points.begin())
        --it;
    at = it->first;
    // The lineage's branch past the fork: the last span starting at or before it
    uint32_t own = view->lineage.empty() ? kTTDTrunk : view->lineage.front().branch;
    for (const TTDLineageSpan& span : view->lineage)
        if (span.from.frame <= at)
            own = span.branch;
    out.push_back(own);
    for (const TTDForkLeave& leave : it->second)
        if (std::find(out.begin(), out.end(), leave.branch) == out.end())
            out.push_back(leave.branch);
    auto created = [view](uint32_t id) {
        const TTDBranchInfo* b = view->Find(id);
        return std::make_pair(b != nullptr ? b->meta.createdHostMicros : 0, id);
    };
    std::sort(out.begin(), out.end(), [&created](uint32_t a, uint32_t b) { return created(a) < created(b); });
    self = static_cast<size_t>(std::find(out.begin(), out.end(), own) - out.begin());
    return out;
}

/// The last change of the branch table (TTD branches surfaces.md §5.2: the `ttd.branches` topic). `seq` grows with
/// every change of the session (0: none yet), so a reader that saw a gap lists the branches again
struct TTDBranchEvent
{
    uint64_t seq = 0;
    std::string event;                 ///< created, updated, deleted, switched
    uint32_t branch = kTTDTrunk;       ///< the branch it concerns (a delete: the one asked for; its descendants went too)
    TTDGuid guid{};
    std::string name;
    uint32_t removed = 0;              ///< deleted: the branches removed with it (itself included)
};

/// The branches as last published (ITimeTravelHooks::PublishedBranches): what the `ttd.position` and
/// `ttd.branches` topics read, without asking the machine for a fresh publish
struct TTDBranchesPublished
{
    std::shared_ptr<const TTDBranchesView> view;   ///< null: the trunk alone
    uint32_t active = kTTDTrunk;
    uint32_t viewed = kTTDTrunk;
    uint32_t previous = kTTDNoBranch;   ///< the branch ttd.branch_prev goes to; none: kTTDNoBranch
    TTDBranchEvent event;
};

struct TTDSessionInfo
{
    TTDSessionState state = TTDSessionState::Idle;
    uint64_t sessionStartFrame = 0;   ///< Frame counter at session start
    uint64_t currentEndFrame    = 0;  ///< Last captured frame (== current position when Recording)
    size_t   checkpointCount   = 0;
    size_t   pageStoreBytes    = 0;   ///< Capacity (allocated) — for budget checks
    size_t   pageStoreUsedBytes = 0;  ///< Live slot bytes
    uint64_t historyLimitFrames = 0;  ///< Oldest frames released beyond this many checkpoints (0 = no limit)
    uint64_t historyLimitBytes  = 0;  ///< ... or beyond this many bytes of checkpoint data (0 = no limit)
    uint64_t evictedCheckpoints = 0;  ///< Checkpoints the history limit released since the session started
    uint64_t historyBytes       = 0;  ///< What the byte limit measures (TimeTravelController::HistoryBytes)
    /// Two tiers (P3): with a recording folder the limits move segments to disk instead of releasing them
    bool     diskTierActive = false;          ///< the limits evict to the folder's files (nothing is released)
    uint64_t evictedToDiskSegments = 0;       ///< segments held on disk only now
    uint64_t evictedToDiskCheckpoints = 0;    ///< their checkpoints (still seekable: read back on demand)
    uint64_t readBackSegments = 0;            ///< the read-back cache: segments in memory again for a restore
    uint64_t readBackBytes = 0;               ///< their payload bytes
    uint64_t readBackCapacity = 0;            ///< the cache's capacity in segments
    uint64_t readBackLoads = 0;               ///< segments read back from their files in this session
    uint64_t readBackHits = 0;                ///< loader calls whose segment was already in memory
    uint64_t readBackFailures = 0;            ///< read backs that failed (the restore reported the segment)
    uint64_t baselineFramesCaptured = 0;  ///< Live page slots (distinct RAM snapshots in store)

    /// @brief Total heap footprint of the recorded session, in bytes.
    ///
    /// Real counter (not an estimate, not a percentage). Sums every
    /// allocation the session owns:
    ///   - page store: slot table + every compressed page payload
    ///   - per-checkpoint struct + peripheral blob + page-ref vector
    ///   - input journal + external-event journal backing
    ///   - session-scope dirty-page scratch buffer
    ///   - write journal (committed ring chunks), coverage index, frame cache
    ///
    /// This is the number to display when a user asks "how much memory is
    /// my recording consuming right now?". Distinct from pageStoreBytes
    /// (which is just the page-store vector) and pageStoreUsedBytes (which
    /// counts only live slots, not free-list capacity that's still
    /// allocated).
    size_t   sessionHeapBytes = 0;

    // --- Phase 5 codec telemetry (XOR+zstd-1 compression) ---
    uint64_t keyFrameCount    = 0;  ///< Number of I-frames captured
    uint64_t deltaFrameCount  = 0;  ///< Number of P-frames captured
    double   compressionRatio = 1.0; ///< kPageSize / mean(payload) across live slots
    size_t   livePayloadBytes = 0;  ///< Sum of compressed payload bytes (live slots)

    /// The write journal is recorded now (while recording) or will be at the
    /// next start (D40: off by default, switchable at any moment)
    bool writeJournalEnabled = false;
    /// The spans the write journal covers (D40), oldest first, in machine time...
    std::vector<TTDJournalSegment> writeJournalSegments;
    /// ...and as positions (frame, T-state): `from` excluded, `to` included
    std::vector<std::pair<TTDTimePoint, TTDTimePoint>> writeJournalSpans;
    /// One segment over the whole session: every write search answers from the
    /// journal. Outside the segments a write search replays (same answer, slower)
    bool writeJournalComplete = false;

    // --- Provenance -------------------------------------------------------
    //
    // "Is this something I just recorded, or something I opened?" is the first
    // question when a session is handed around, and nothing in the numbers
    // above answers it: a loaded session and a live one look identical.

    /// True when the timeline came from a file rather than from live capture.
    bool loadedFromFile = false;

    /// Path the session was loaded from. Empty for live recordings.
    std::string sourcePath;

    /// Wall-clock capture time recorded in the file (ms since Unix epoch).
    /// Zero for a live recording, which has not been written anywhere yet.
    uint64_t capturedAtUnixMs = 0;

    // --- Machine ----------------------------------------------------------

    uint8_t  modelId = 0;         ///< eModel value the session belongs to
    uint16_t modelRamPages = 0;   ///< Exclusive RAM page-index bound (see TDD 6.2a)

    /// The machine the session was recorded on, as a .ttd file states it
    /// (ttdfileinfo.h): model, ROM signature (the file's when loaded, the live
    /// ROM's otherwise), the fitted devices of the baseline checkpoint and the
    /// General Sound / TurboSound slot devices among them. Empty (modelId 0,
    /// no devices) while there is no session.
    ttd::TTDRecordedMachine machine;

    /// Symbolic id of the instance that recorded a loaded session (the file's
    /// emulator_id); empty for a live recording.
    std::string recordedBy;

    // --- Sections ---------------------------------------------------------

    uint64_t writeJournalRecords = 0;  ///< Records currently held in the ring
    size_t   writeJournalBytes = 0;    ///< Their in-memory footprint

    /// Coverage index: frames indexed and bytes held. Zero when the session
    /// carries no index — correct but slower for reverse queries.
    size_t coverageIndexFrames = 0;
    size_t coverageIndexBytes = 0;

    /// Advisory bookmarks currently held (TD-4). Zero is a session without
    /// annotations — complete and correct.
    size_t bookmarkCount = 0;

    /// Replay inputs of the session: input events (keyboard, mouse, GS host
    /// stimuli) and external-event markers (replay barriers) currently held.
    size_t inputEventCount = 0;
    size_t externalEventCount = 0;

    /// False only for a session loaded from a file written before inputs and
    /// markers were saved (.ttd header bits 6-7 absent): replay inside a frame
    /// runs without the recorded input and may differ from the recording, and
    /// seeks may cross points replay cannot reproduce. Restoring a checkpoint
    /// itself stays exact.
    bool inputHistoryComplete = true;

    /// Port-read journal (ttd-port-read-journal.md): true when the session
    /// holds every IN result of its history, so replay feeds the CPU recorded
    /// values and needs no media or host device. False on configurations the
    /// first version does not isolate (portJournalOffReason says which) and
    /// for files without the section.
    bool portJournalActive = false;
    std::string portJournalOffReason;
    uint64_t portReadCount = 0;        ///< IN results recorded
    uint64_t portWriteCount = 0;       ///< OUTs recorded
    size_t portJournalBytes = 0;       ///< both journals' size in a .ttd file
    /// Replayed reads whose live device answer differed from the recording
    /// (the CPU got the recorded value): a changed or missing medium, a host
    /// device. portReplayDivergences counts replayed INs and OUTs at another
    /// time, from another instruction or to another port, and OUTs of another
    /// value: execution itself left the recording (expected 0)
    uint64_t portReplayValueMismatches = 0;
    uint64_t portReplayDivergences = 0;

    /// Why the last session with history was dropped (the InvalidateSession
    /// reason, e.g. a device TTD cannot follow ending a recording); empty
    /// when none was dropped in this run.
    std::string lastDropReason;

    /// Why the last recording stopped when something other than a stop request ended
    /// it: "feature-off:timetravel" / "feature-off:debugmode" (FR-17, the clean stop
    /// before the feature switches off), "capture-failed" (the engine did not take a
    /// frame; the history before it stays). Empty otherwise; a new recording clears it.
    std::string lastStopReason;

    /// D8 (the engine's controller): a navigation while recording paused the
    /// recording; state is detached, and resuming at the paused end, or running
    /// into it, continues the same recording
    bool recordingPaused = false;

    /// A start was asked while the machine stood inside another CPU's run (a General Sound breakpoint): the
    /// recording begins at the next frame boundary; state stays idle until then
    bool startPending = false;

    /// Why time travel is not available for this instance at all (for example
    /// a member of a ZX-Poly machine); empty when it is available.
    std::string unavailableReason;

    /// How exactly the last position the machine was moved to came back (the
    /// engine's settings and media check, LastEngineCheck): published with the
    /// rest so an observer on another thread reads a copy, not the live result
    TTDRestoreResult lastCheck;

    /// check_seeks (SetCheckSeeks): every seek also checks the replay of the frame it landed in
    bool checkSeeks = false;
    uint64_t seekChecks = 0;            ///< seeks whose frame was checked
    uint64_t seekCheckDivergences = 0;  ///< ... and diverged
    std::string lastSeekDivergence;     ///< the last diverged check's text; empty when none diverged

    // --- Branches (TTD branches) -------------------------------------------

    /// Null while the session has the trunk alone: nothing about branches shows then (surfaces.md, the rule).
    /// The active branch's end in it is where its recording stood at the last change of the table; it goes on
    /// to currentEndFrame
    std::shared_ptr<const TTDBranchesView> branches;
    /// The trunk's record while it is alone (branches null): its metadata (name, tags, note, pinned, color) can be
    /// edited before the first fork, and branch-info shows it. Null once there are branches (they hold it)
    std::shared_ptr<const TTDBranchInfo> trunkAlone;
    uint32_t activeBranch = kTTDTrunk;   ///< continued at its end; the lineage shown ends with it
    uint32_t viewedBranch = kTTDTrunk;   ///< the one the current moment belongs to (on the active lineage)
    TTDBranchEvent branchEvent;          ///< the table's last change
    uint32_t previousBranch = kTTDNoBranch;   ///< where ttd.branch_prev goes (the branch left last); none: kTTDNoBranch
};

/// @brief String conversion for TTDCoverageKind.
inline const char* TTDCoverageKindToString(TTDCoverageKind kind)
{
    switch (kind)
    {
        case TTDCoverageKind::Executed: return "executed";
        case TTDCoverageKind::Written:  return "written";
        case TTDCoverageKind::Read:     return "read";
        default:                        return "unknown";
    }
}

/// @brief Parse TTDCoverageKind from string ("executed"/"exec", "written"/"write", "read").
inline bool TTDCoverageKindFromString(const std::string& str, TTDCoverageKind& outKind)
{
    if (str == "executed" || str == "exec" || str == "execute")
    {
        outKind = TTDCoverageKind::Executed;
        return true;
    }
    if (str == "written" || str == "write")
    {
        outKind = TTDCoverageKind::Written;
        return true;
    }
    if (str == "read")
    {
        outKind = TTDCoverageKind::Read;
        return true;
    }
    return false;
}

/// @brief Result of a coverage probe query (TD-7 §3.1.1).
struct TTDCoverageProbeResult
{
    uint64_t frame = 0;
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint16_t addrFrom = 0;
    uint16_t addrTo = 0xFFFF;
    std::optional<PhysPage> physPage;  ///< 0..255, or kPhysPageNone for the ROM/no-page bucket
    bool touched = false;
    bool indexAvailable = false;
};

/// @brief Result of a coverage scan query (TD-7 §3.1.2).
struct TTDCoverageScanResult
{
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint16_t addrFrom = 0;
    uint16_t addrTo = 0xFFFF;
    std::optional<PhysPage> physPage;  ///< 0..255, or kPhysPageNone for the ROM/no-page bucket
    uint64_t scannedFrames = 0;
    uint64_t matchingFrames = 0;
    std::vector<uint64_t> frames;            ///< Matching frames in scan order (asRanges: empty)
    std::vector<std::pair<uint64_t, uint64_t>> ranges;   ///< asRanges: runs of consecutive matches [from, to]
    uint64_t firstMatch = 0;                 ///< Oldest matching frame in the window (valid iff matchingFrames)
    uint64_t lastMatch = 0;                  ///< Newest matching frame in the window, also when truncated
    uint64_t coveredFrom = 0;                ///< First frame the index covers; the query window is clamped to it
    uint64_t coveredTo = 0;                  ///< Last frame the index covers
    /// Truncated: the window the next call scans to go on (from/to frame), the list's last item excluded
    uint64_t nextFrom = 0;
    uint64_t nextTo = 0;
    bool truncated = false;
    bool indexAvailable = false;
};

/// @brief One block of a rare-coverage query: neighbouring keys of one page touched in the same few frames.
struct TTDCoverageRareBlock
{
    uint32_t pageField = 0;      ///< The keys' page field: RAM page 0..255, kCoverageNoPageField, or a space's page
    uint16_t offsetFrom = 0;     ///< First key's offset in the 16 KB page
    uint16_t offsetTo = 0;       ///< Last key's offset in the page
    uint32_t keys = 0;           ///< Keys in the block (addresses touched, instruction starts for executed)
    std::vector<uint64_t> frames;  ///< The frames that touched them, oldest first
    /// Where the page sat in the CPU's address space at the start of the first frame, when exactly one window
    /// showed it (a RAM page, or the one ROM window for the ROM bucket)
    std::optional<uint16_t> z80From;
};

/// @brief Result of a rare-coverage query: the keys of a window touched in at most `maxFrames` frames.
struct TTDCoverageRareResult
{
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint32_t maxFrames = 1;
    uint64_t scannedFrames = 0;
    uint64_t unindexedFrames = 0;  ///< Frames of the window the index holds no set for (their keys are not counted)
    uint64_t distinctKeys = 0;     ///< Keys of the range touched anywhere in the window
    uint64_t rareKeys = 0;         ///< Of them, touched in at most maxFrames frames
    uint64_t rareBlocks = 0;       ///< Blocks they form, also when the list is cut
    std::vector<TTDCoverageRareBlock> blocks;  ///< Rarest first, then by page and offset
    uint64_t coveredFrom = 0;
    uint64_t coveredTo = 0;
    bool truncated = false;
    bool indexAvailable = false;
};

/// @brief One bucket in a coverage summary query (TD-7 §3.1.3).
struct TTDCoverageSummaryBucket
{
    uint64_t frameStart = 0;
    uint64_t frameEnd = 0;
    uint32_t executedDistinct = 0;
    uint32_t writtenDistinct = 0;
    uint32_t readDistinct = 0;
    bool hasKeyframe = false;
};

/// @brief Result of a coverage summary query (TD-7 §3.1.3).
struct TTDCoverageSummaryResult
{
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    uint64_t coveredFrom = 0;                ///< First frame any covered kind covers
    uint64_t coveredTo = 0;                  ///< Last frame any covered kind covers
    uint64_t bucketSize = 50;
    size_t bucketCount = 0;
    std::vector<TTDCoverageSummaryBucket> buckets;
    bool indexAvailable = false;
};

/// @brief The address x time grid of memory activity (TTD Studio G4, ttdcontrolleractivity.cpp).
///
/// Space Cpu: rows split the 64 KB the CPU addressed (a key goes to the window that showed its page in that frame).
/// Space Ram: per physical page touched in the window (RAM pages, then the ROM bucket) pageRows bands of its
/// 16 KB. Auto picks Cpu when the frames carry the CPU's mapping (a live recording) and Ram otherwise (a session loaded
/// from a file keeps no mapping)
enum class TTDActivitySpace : uint8_t
{
    Auto = 0,
    Cpu = 1,
    Ram = 2
};

struct TTDActivityQuery
{
    uint64_t fromFrame = 0;
    uint64_t toFrame = UINT64_MAX;  ///< UINT64_MAX: the lineage's end
    uint32_t columns = 200;         ///< Time buckets (fewer when the range has fewer frames)
    uint32_t rows = 32;             ///< Cpu: bands over 64 KB (a power of two)
    uint32_t pageRows = 8;          ///< Ram: bands per 16 KB page (a power of two)
    TTDActivitySpace space = TTDActivitySpace::Auto;
    uint8_t kinds = 0x7;            ///< Bit per TTDCoverageKind (executed 1, written 2, read 4)
    static constexpr uint32_t kMaxColumns = 2000;
    static constexpr uint32_t kMaxRows = 1024;
};

/// One row of the grid: an address band
struct TTDActivityRow
{
    uint32_t pageField = 0;  ///< Ram: the page (kCoverageNoPageField: ROM and cache); Cpu: 0
    uint32_t from = 0;       ///< First address of the band: a CPU address (Cpu) or an offset in the page (Ram)
    uint32_t to = 0;         ///< Last address, inclusive
};

struct TTDActivityResult
{
    std::string error;  ///< Non-empty: nothing else is valid
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    uint64_t bucketSize = 1;
    TTDActivitySpace space = TTDActivitySpace::Ram;
    uint8_t kinds = 0;  ///< Kinds answered: asked and indexed for some frame of the range
    std::vector<TTDActivityRow> rows;
    /// Per kind (TTDCoverageKind order), rows x columns distinct addresses touched, row-major; empty when not answered
    std::vector<uint32_t> cells[3];
    uint32_t max[3] = {0, 0, 0};  ///< The largest cell per kind
    uint64_t coveredFrom = 0;     ///< The frames the index covers (any asked kind), inside the range
    uint64_t coveredTo = 0;
    bool covered = false;          ///< Some frame of the range is indexed
    uint64_t unmappedFrames = 0;   ///< Cpu: frames with no CPU mapping (skipped)
    size_t columnCount = 0;       ///< Time buckets: cells[k][row * columnCount + column]
    double ms = 0;
};

/// @brief Why a SeekTo call stopped where it did.
///
/// Mirrors the automation contract per parent TDD §10.4 / §717:
///   halt_reason ∈ {target, external_event, out_of_range}
enum class TTDSeekHaltReason : uint8_t
{
    Target        = 0,  ///< Reached the requested target normally.
    ExternalEvent = 1,  ///< Stopped at an external-event marker (Item 6).
    OutOfRange    = 2,  ///< Target was beyond the session end.
};

/// @brief Struct returned by the barrier-aware SeekTo overload.
///
/// `reached` is true iff the emulator is now positioned at the requested
/// target. When false, `haltReason` explains why and (if ExternalEvent)
/// `blockingMarker` describes the barrier.
struct TTDSeekResult
{
    bool              reached       = false;
    TTDTimePoint      arrivedAt     {};
    TTDSeekHaltReason haltReason    = TTDSeekHaltReason::Target;
    TTDExternalEvent  blockingMarker{};  ///< Valid iff haltReason == ExternalEvent.
    /// OutOfRange before the history (D12): the earliest position kept, where
    /// "jump to start" goes. Frame 0 when not set
    TTDTimePoint      earliest      {};
    bool              beforeEarliest = false;
    /// check_seeks on (SetCheckSeeks): the replay check of the frame the seek landed in. checked is false when the
    /// frame cannot be checked (no next checkpoint, a barrier inside, a cut at its end)
    bool              checked       = false;
    bool              checkDiverged = false;
    std::string       checkText;    ///< TTDReplayCheckText of the check
};

struct TTDClipExportOptions
{
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    std::string directory;      ///< created if missing
    uint32_t chunkFrames = 500;  ///< frames per zstd chunk
    int zstdLevel = 3;
};

struct TTDClipExportResult
{
    bool ok = false;
    std::string error;
    uint64_t frames = 0;
    uint64_t bytesWritten = 0;
    bool planeB = false;  ///< plane B written (feature zxdlss on)
    uint32_t width = 0;
    uint32_t height = 0;
    double seconds = 0.0;
};

/// One composed frame handed to a VisitComposedFrames callback. The
/// pointers are valid only during the callback.
struct TTDComposedFrame
{
    uint64_t frame = 0;
    const uint8_t* rgba = nullptr;    ///< width x height RGBA8 (the framebuffer)
    size_t rgbaBytes = 0;
    const uint16_t* planeB = nullptr; ///< width x height plane B, nullptr when zxdlss is off
    size_t planeBCount = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t p7FFD = 0;                ///< at the frame's start
    uint8_t activeScreen = 0;
    uint8_t border = 0;
};
using TTDFrameVisitor = std::function<bool(const TTDComposedFrame&)>;  ///< false stops the walk

/// A build in progress, readable from any thread (surfaces poll it)
struct TTDJournalBuildState
{
    bool active = false;
    uint64_t done = 0;    ///< frames built so far
    uint64_t total = 0;   ///< frames to build
};

/// @brief Memory as the CPU saw it at a point of the history (memory-at space cpu).
struct TTDCpuView
{
    struct Window
    {
        uint8_t kind = 0xFF;    ///< MemoryBankModeEnum: 0 ROM, 1 RAM, 2 cache; 0xFF unknown
        uint16_t page = 0xFF;   ///< The ROM, RAM or cache page mapped there
        std::string name;       ///< The bank's name as the debugger shows it
    };
    bool ok = false;
    std::string error;          ///< !ok: why
    TTDTimePoint at{};          ///< Where the replay stood when it read
    std::vector<uint8_t> bytes;
    Window windows[4];          ///< The four 16 KB windows' mapping
};

/// @brief One range of a memory series (memory-series, PLAN #122 S1): Z80 addresses through the CPU's mapping at
/// each frame start, or bytes of one engine region (machine RAM, a device memory)
struct TTDSeriesRange
{
    bool cpu = false;       ///< Z80 addresses (offset is the address, offset + length at most 0x10000)
    uint32_t region = 0;    ///< !cpu: the engine region (TimeTravelEngine::Regions())
    uint64_t offset = 0;    ///< cpu: the Z80 address; otherwise the byte offset in the region
    uint32_t length = 0;
};

/// @brief What a memory series reads: the ranges at each asked frame's start, in ascending frame order.
struct TTDSeriesQuery
{
    std::vector<TTDSeriesRange> ranges;
    /// The frames: an explicit ascending list, or fromFrame..toFrame every step frames (list empty)
    std::vector<uint64_t> frames;
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    uint64_t step = 1;
    bool fromStart = false;     ///< fromFrame is the history's first frame
    bool toEnd = false;         ///< toFrame is the history's last frame
    bool changesOnly = false;   ///< a row only where any range differs from the previous frame read (the first: always)
    size_t maxRows = 1000;      ///< rows answered at most
    size_t maxBytes = 1u << 20; ///< bytes of rows answered at most (one row always fits)
};

/// @brief One frame of a memory series: the bytes of every range back to back, as at the frame's start.
struct TTDSeriesRow
{
    uint64_t frame = 0;          ///< the frame asked
    uint64_t atFrame = 0;        ///< the checkpoint read (the newest at or before frame; equal when exact)
    uint32_t atTinframe = 0;     ///< where the CPU stood in it (TTD units): past the instruction that crossed the
                                 ///< boundary (a write it made after the boundary is not in the bytes)
    uint32_t changed = 0;        ///< changesOnly: bit r set when range r differs from the previous frame read (r < 32)
    bool restored = false;       ///< the CPU ranges were read from the restored checkpoint (no stored CPU windows)
    std::vector<uint8_t> bytes;
};

/// @brief A memory series' answer.
struct TTDSeriesResult
{
    bool ok = false;
    std::string error;           ///< !ok: why
    bool notRecorded = false;    ///< !ok: a range was not recorded by then (the session had not seen the memory)
    uint64_t firstFrame = 0;     ///< the frames the history holds (the active lineage's)
    uint64_t lastFrame = 0;
    std::vector<TTDSeriesRow> rows;
    uint64_t framesRead = 0;     ///< frames read (with changesOnly more than rows)
    uint64_t restoredFrames = 0; ///< frames whose CPU ranges needed a checkpoint restore (no stored windows)
    uint64_t piecesDecoded = 0;  ///< 4 KB pieces decoded (a piece unchanged since the frame before is not decoded again)
    bool truncated = false;      ///< the row or byte limit stopped the walk
    uint64_t nextFrame = 0;      ///< truncated: the first frame not answered (go on from there)
    bool cancelled = false;      ///< run as a job and cancelled: truncated at nextFrame
};

/// @brief The picture and the screens of one past frame (screen-at, PLAN #122 V2).
struct TTDScreenAtResult
{
    bool ok = false;
    std::string error;
    bool barrier = false;            ///< !ok: a replay barrier cuts the frame
    uint64_t frame = 0;
    /// The frame's final picture: what the beam drew from its start to its end (the picture a live machine showed
    /// when the frame ended; the same as positioning by frame number shows). RGBA8, geometry as Screen describes it
    std::shared_ptr<const ::FrameSnapshot> picture;
    bool shadowCapable = false;      ///< the machine has a second screen (#7FFD bit 3 picks RAM page 7)
    uint8_t shownAtStart = 0;        ///< the screen the ULA showed at the frame's start: 0 normal (page 5), 1 shadow (page 7)
    uint8_t shownAtEnd = 0;          ///< and at its end (the next frame's start)
    uint16_t pageAtStart = 5;        ///< their RAM pages
    uint16_t pageAtEnd = 5;
    uint8_t p7FFDAtStart = 0;
    uint8_t p7FFDAtEnd = 0;
    uint8_t border = 0;              ///< the border color at the frame's start
    /// Where inside the frame the shown screen changed: (tinframe in TTD units, the screen shown from there), sampled
    /// at kScreenAtSamples points of the frame (a flip and back between two samples is not seen)
    std::vector<std::pair<uint32_t, uint8_t>> flips;
    std::vector<uint8_t> normal;     ///< 6912 bytes of RAM page 5 at the frame's end (bitmap then attributes)
    std::vector<uint8_t> shadow;     ///< 6912 bytes of RAM page 7 at the frame's end; empty without a shadow screen
};

/// @brief How FindAccesses walks: one hit or a list, every access or only the writes that changed the byte.
struct TTDFindOptions
{
    bool all = false;           ///< Up to `limit` hits (false: the newest one)
    bool changesOnly = false;   ///< Memory writes only: skip a write that stores the byte already there
    size_t limit = 100;         ///< all: most hits returned
    uint64_t fromFrame = 0;     ///< Not older than this frame's start
    /// The job the search runs as (RQ-1): the frames walked are its progress, its cancel ends the walk. Null: none
    jobs::Context* job = nullptr;
};

/// @brief One access FindAccesses found.
struct TTDFoundAccess
{
    TTDSearchResult access;
    uint64_t globalT = 0;
    bool hasOldValue = false;   ///< changesOnly: the byte the write replaced is known
    uint8_t oldValue = 0;
};

/// @brief FindAccesses' answer: the hits newest first, and where the walk ended.
struct TTDFindResult
{
    std::vector<TTDFoundAccess> hits;
    bool truncated = false;               ///< Stopped at the limit: older hits exist
    TTDExternalEvent blockingMarker{};    ///< Set iff a barrier ended the walk
    TTDSearchWindow window{};
    /// Run as a job and cancelled (RQ-1): the hits of the frames walked so far, the walk stopped at window.from (a
    /// frame boundary); the same search with `before` = nextBefore goes on from there
    bool cancelled = false;
    uint64_t nextBefore = 0;
};

/// @brief One probe's answer of a probe-frames query (TimeTravelController::ProbeFrames)
struct TTDProbeFrames
{
    std::string error;                ///< Its condition does not compile on this machine: never armed, no frames
    std::vector<uint64_t> frames;     ///< The frames it fired in, oldest first, the first `limit`
    std::vector<uint32_t> hits;       ///< Per listed frame, its hits there (65535 at most)
    uint64_t frameCount = 0;          ///< Frames it fired in over the searched window, also past the list
    uint64_t hitCount = 0;            ///< Its hits over the searched window
};

/// @brief ProbeFrames' answer: per probe the frames it fired in, and the window the replay covered.
struct TTDProbeFramesResult
{
    std::string error;                ///< Set when nothing was searched (no history, no probe, an empty window)
    uint64_t fromFrame = 0;           ///< The searched window, inclusive: every frame of it replayed, pruned or
    uint64_t toFrame = 0;             ///< behind a barrier (barrierFrames)
    uint64_t replayedFrames = 0;
    uint64_t prunedFrames = 0;        ///< Proven by the coverage index to hold no hit: not replayed
    std::vector<uint64_t> barrierFrames;  ///< Frames a replay barrier cut: not searched (their hits are unknown)
    TTDExternalEvent firstBarrier{};  ///< The first of them, when any
    std::vector<TTDProbeFrames> probes;   ///< In the order asked
    bool truncated = false;           ///< Every probe's list is full and the window goes on: ask again from nextFromFrame
    uint64_t nextFromFrame = 0;
    bool cancelled = false;           ///< Run as a job and cancelled: the window ends at toFrame, the rest from nextFromFrame
};

/// @brief What ReverseContinue looks for and how far.
struct TTDReverseContinueQuery
{
    std::vector<uint16_t> pcs;            ///< Z80 addresses an instruction starts at (any of them)
    std::optional<PhysPage> physPage;     ///< Only runs on this page (kPhysPageNone: ROM / no RAM page)
    uint64_t beforeGlobalT = UINT64_MAX;  ///< At or before this machine time; UINT64_MAX: strictly before now
    uint64_t fromFrame = 0;               ///< Not older than this frame's start
    bool all = false;                     ///< Collect up to `limit` hits and leave the machine where it is
    size_t limit = 100;                   ///< all: most hits returned
    /// The list as `all`, one hit per PC (its newest); the walk ends once every PC has one
    bool firstPerPc = false;
    /// Only hits where this condition holds (the breakpoint condition language, breakpointcondition.h), checked at
    /// the instruction's start with the machine as the replay has it there - where a live execution breakpoint
    /// checks its own. Empty: every hit. `x@prev` is refused (a backward walk has no "before"); HITS reads 0
    std::string condition;
    /// The job the search runs as (RQ-1): the frames walked are its progress, its cancel ends the walk. Null: none
    jobs::Context* job = nullptr;
};

/// @brief One instruction start a reverse search found.
struct TTDReverseHit
{
    TTDTimePoint time{};
    uint64_t globalT = 0;
    uint16_t pc = 0;
    PhysPage physPage = kPhysPageNone;   ///< RAM page behind pc, or kPhysPageNone (ROM)
};

/// @brief Result struct returned by ReverseContinue.
struct TTDReverseContinueResult
{
    bool           matched   = false;
    uint16_t       pc        = 0xFFFF;   ///< Valid iff matched.
    TTDTimePoint   arrivedAt{};          ///< Where the emulator landed (single mode).
    TTDExternalEvent blockingMarker{};   ///< Set iff a barrier halted the scan.
    TTDSearchWindow  window{};           ///< Part of history the scan examined (TD-8).
    std::vector<TTDReverseHit> hits;     ///< Newest first; single mode: the one hit
    bool truncated = false;              ///< all: the walk stopped at the limit, older hits may exist
    std::string error;                   ///< The query was refused (a condition that does not compile): no walk
    /// Run as a job and cancelled (RQ-1): the hits of the frames walked so far (single mode: none, the machine
    /// stays), the walk stopped at window.from (a frame's start); `before` = nextBefore goes on from there
    bool cancelled = false;
    uint64_t nextBefore = 0;
};

/// @brief What a reverse step over did (TimeTravelController::ReverseStepOver).
struct TTDReverseStepOverResult
{
    bool moved = false;               ///< The machine went back (false: no earlier instruction, nothing changed)
    /// The instruction stepped back over was the return of a routine (or of an interrupt handler): the machine went
    /// back past the whole routine, to the instruction at this stack level before it (the CALL / RST, or the one an
    /// interrupt came after)
    bool overCall = false;
    /// overCall wanted but the routine's start is out of reach (older than the history, or behind a barrier): the
    /// machine stays one instruction back, on the return
    bool callOutOfReach = false;
    uint32_t skipped = 0;             ///< overCall: the instructions of the routine passed over
    uint16_t pc = 0;                  ///< moved: PC where the machine stands now
    TTDTimePoint arrivedAt{};         ///< moved: the moment it stands at
    TTDExternalEvent blockingMarker{};   ///< callOutOfReach because of a barrier: the marker
};

/// @brief Where a sound card's CPU stands in a session (gs-debugger design §8, owner decision 2026-11-17).
///
/// A card position: the card has run `instruction` instructions and stands at the boundary of the next one. The
/// main CPU is then shown at its last instruction boundary at or before the card's moment (`mainBoundary`, its
/// registers those there) and `tOffset` T-states into the instruction it runs (`mainPc`); a run from there lets
/// that instruction finish first. Without a card position (a main one) the card is where its lazy run left it
/// (`caughtUp` false: it may stand behind the main CPU; a card step first runs it up to the main CPU's moment).
struct TTDCardPosition
{
    bool known = false;               ///< the card has a CPU and an instruction count
    DebugCpuId cpu = DebugCpuId::GS;
    bool cardPosition = false;        ///< the machine stands at a card position (a card seek or step put it there)
    uint64_t instruction = 0;         ///< card instructions run (GeneralSoundCard::cardInstructionCount)
    uint16_t pc = 0;                  ///< the card's next instruction
    int64_t cardTime = 0;             ///< in the card's unit
    bool caughtUp = false;            ///< the card stands at the main CPU's moment (a card position always does)
    TTDTimePoint mainBoundary{};      ///< the main CPU's last instruction boundary (where it stands)
    uint16_t mainPc = 0;              ///< the main instruction the card's moment is in (cardPosition)
    uint32_t tOffset = 0;             ///< main T-states from mainBoundary to the card's moment (rounded)
    bool inside = false;              ///< the card's moment lies inside that instruction (tOffset > 0)
};

/// @brief What a card seek, card step or card reverse continue did (TimeTravelController::SeekToCardInstruction,
/// StepCardInstructions, StepCardForward, RunCardToCursor, ReverseStepOverCard, ReverseContinueCard).
struct TTDCardMoveResult
{
    enum class Status : uint8_t
    {
        Ok,
        NoCard,          ///< no card with a CPU for that target
        NoCount,         ///< the recording has no card instruction counts (made before them)
        NoHistory,       ///< no recorded history
        AtStart,         ///< before the earliest card position the history holds
        AtEnd,           ///< past the session's end (the live end)
        NoBreakpoints,   ///< reverse continue: the card CPU has no active stopping breakpoint
        NoHit,           ///< reverse continue: no hit; run to the cursor: not reached (frames searched; the machine stayed)
        Failed,          ///< the replay did not reach the instruction (named in message)
    };
    Status status = Status::Failed;
    std::string message;              ///< why not (status != Ok)
    uint64_t from = 0;                ///< the card's count where the move started
    uint64_t target = 0;              ///< the count asked for
    TTDCardPosition position;         ///< where the machine stands after it (moved or not)
    uint64_t searchedFrames = 0;      ///< reverse continue: frames replayed
    bool truncated = false;           ///< reverse continue: stopped at max_frames with older history left
    uint16_t breakpointId = 0xFFFF;   ///< reverse continue: the hit's breakpoint
    uint8_t hitKind = 0;              ///< BreakpointHitKind of the hit
    uint16_t hitAddress = 0;          ///< the hit's PC, memory address, port or event kind
    /// reverse step over: the card instruction stepped back over was a routine's return (or an interrupt handler's)
    /// and the card went back past the whole routine, to the instruction at this stack level before it
    bool overCall = false;
    /// reverse step over: overCall wanted, but the routine's start is out of reach (older than the history or than
    /// kCardReverseMaxFrames frames back): the card stays one instruction back, on the return
    bool callOutOfReach = false;
    uint64_t skipped = 0;             ///< reverse step over, overCall: the routine's instructions passed over
    /// step over / step out through the past: the step did not end in the history; the card went to the history's
    /// end (the next step runs on live, D-3). A step back from a card past the history's end (it stepped on live,
    /// unrecorded): the card went to the history's newest card instruction
    bool historyEnd = false;
    /// step over / step out / run to the cursor through the past: one of the card's breakpoints ended it first
    bool stoppedByBreakpoint = false;
    bool Ok() const { return status == Status::Ok; }
};

inline const char* TTDCardMoveStatusName(TTDCardMoveResult::Status status)
{
    switch (status)
    {
        case TTDCardMoveResult::Status::Ok: return "ok";
        case TTDCardMoveResult::Status::NoCard: return "no_card";
        case TTDCardMoveResult::Status::NoCount: return "no_count";
        case TTDCardMoveResult::Status::NoHistory: return "no_history";
        case TTDCardMoveResult::Status::AtStart: return "at_start";
        case TTDCardMoveResult::Status::AtEnd: return "at_end";
        case TTDCardMoveResult::Status::NoBreakpoints: return "no_breakpoints";
        case TTDCardMoveResult::Status::NoHit: return "no_hit";
        default: return "failed";
    }
}
}  // namespace ttd
