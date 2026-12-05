/// @file cli-processor-ttd.cpp
/// @brief CLI Time-Travel Debug (TTD) command handlers.
///
/// Exposes the full TTD engine surface (Phase 2 complete) to CLI automation:
///   ttd status                 — session info (state, frame range, checkpoint count)
///   ttd start [--journal]      — begin recording (--journal: record the write journal too)
///   ttd journal [on|off|build [from] [to]] — the write journal: switch it at any moment, or build it by replay
///   ttd stop                   — stop recording (history retained, browsable)
///   ttd invalidate [reason]    — drop all history, return to Idle
///   ttd seek <frame> [tinframe] — seek to a point in the timeline
///   ttd step-back              — step back one frame (preserve intra-frame pos)
///   ttd step-forward           — step forward one frame (preserve intra-frame pos)
///   ttd resume [frame] [tin] [media=ask|empty|keep] — resume recording from current or specified point
///   ttd position               — show current TTDTimePoint (frame + tInFrame)
///   ttd markers                — list external-event markers (replay barriers)
///   ttd bookmark [add|note|export|del|list] — agent bookmarks with notes (advisory, never barriers)
///   ttd seek --bookmark <label> — seek to a bookmarked position
///   ttd branches [...]         — the branches of the history (a resume keeps the old future as a branch)
///   ttd branch switch|update|delete|info <branch> — continue on a branch, rename / tag / pin it, delete it, show it
///   ttd branch back | sibling [next|prev] — the branch left last; the next / previous one at the nearest fork
///   ttd branch create [name] [...]  — a branch at a moment, optionally run headless with scripted input
///   ttd branch prune [filters] [--apply] — delete the branches a filter picks (a dry run without --apply)
///   ttd cause <addr>|<reg>     — the cause chain: where a byte or a register got its value
///   ttd event <kind> ...       — find event: when a value, the screen, a run, a port, the border or a key changed
///   ttd explain [F]            — explain frame: what one frame did (time, routines, ports, memory, screen, keys)
///   ttd diff F[+T] [G[+T]]     — diff of two moments: registers, paging, memory with the last writes, screen, devices
///   ttd replay-check [F [G]]   — replay each frame and compare it with the next checkpoint
///   ttd seek-check [on|off]    — every seek also replay-checks the frame it lands in
///   ttd ... --cpu gs|ms        — seek, si-back / si-forward (--over / --out: step over / out in the history,
///                                --to <pc>: run to the cursor in the history), reverse-step, reverse-step-over and
///                                reverse-continue on a sound card's CPU
///
/// All commands operate on the currently selected emulator instance. The TTD
/// engine requires the emulator to be paused for seek/step/resume operations
/// (existing pause discipline — same as RestoreCheckpointForTesting).

#include "cli-processor.h"

#include <algorithm>
#include <cctype>

#include <common/base64.h>
#include <debugger/ttd/timetravelcontroller.h>
#include <debugger/ttd/ttdcausechain.h>
#include <debugger/ttd/ttdcontrol.h>
#include "cli-ttd-cards.h"
#include <debugger/ttd/ttdsession.h>
#include <debugger/ttd/ttdbookmarks.h>
#include <debugger/ttd/ttdexternalevents.h>
#include <debugger/ttd/ttdfileinfo.h>
#include <debugger/ttd/machinestatehash.h>
#include <debugger/ttd/ttdprobe.h>
#include <emulator/emulator.h>
#include <emulator/emulatorcontext.h>

#include <fstream>
#include <iomanip>
#include <sstream>

namespace
{
/// "frames 10:0 .. 24:71680, 40:1200 .. 60:0" or "none"
std::string DescribeJournalSpans(const ttd::TTDSessionInfo& info)
{
    if (info.writeJournalSpans.empty())
        return "nothing (write searches replay)";
    std::stringstream ss;
    if (info.writeJournalComplete)
        ss << "the whole session (";
    else
        ss << info.writeJournalSpans.size() << " span(s), searches outside them replay (";
    for (size_t i = 0; i < info.writeJournalSpans.size(); ++i)
    {
        const auto& [from, to] = info.writeJournalSpans[i];
        if (i == 4)
        {
            ss << ", ...";
            break;
        }
        ss << (i ? ", " : "") << "frame " << from.frame << ":" << from.tInFrame << " .. " << to.frame << ":" << to.tInFrame;
    }
    ss << ")";
    return ss.str();
}
}  // namespace


/// region <TTD Commands>


/// TD-8: the part of history a backward search examined, one line (a TTDControl
/// reply's covered_* fields)
static std::string FormatSearchWindow(const StateNode& body)
{
    const StateNode* from = body.find("covered_from");
    if (!from)
        return {};
    std::stringstream ss;
    ss << "  Searched: frame " << from->i << " t=" << body.find("covered_from_tinframe")->i << " .. frame "
       << body.find("covered_to")->i << " t=" << body.find("covered_to_tinframe")->i << CLIProcessor::NEWLINE;
    return ss.str();
}

/// How exactly the position came back (a TTDControl reply's "check"): nothing when exact, otherwise the status and
/// one line per issue (other settings, a medium written since)
static std::string FormatCheck(const StateNode& body)
{
    const StateNode* check = body.find("check");
    if (!check || check->find("status")->s == "exact")
        return {};
    std::stringstream ss;
    ss << "  Not exact (" << check->find("status")->s << "):" << CLIProcessor::NEWLINE;
    for (const StateNode& issue : check->find("issues")->items)
    {
        const std::string& device = issue.find("device")->s;
        ss << "    " << issue.find("kind")->s << ": " << (device.empty() ? "" : device + ": ") << issue.find("detail")->s
           << CLIProcessor::NEWLINE;
    }
    return ss.str();
}

namespace
{

/// The recorded machine as indented lines (ttd info <path>, ttd status).
std::string FormatRecordedMachine(const ttd::TTDRecordedMachine& m)
{
    std::stringstream ss;
    ss << "  Model:                  " << (m.model.empty() ? "unknown" : m.model) << " (id "
       << static_cast<unsigned>(m.modelId) << "), RAM page bound " << m.ramPageBound << CLIProcessor::NEWLINE;
    ss << "  ROM signature:          ";
    if (m.romSignature == 0)
        ss << "unknown (not checked)";
    else
        ss << "0x" << ttd::HashToString(m.romSignature);
    ss << CLIProcessor::NEWLINE;
    ss << "  General Sound:          " << ttd::GeneralSoundName(m.generalSound) << CLIProcessor::NEWLINE;
    ss << "  TurboSound slot:        " << m.turboSound << CLIProcessor::NEWLINE;
    ss << "  Devices:                ";
    if (m.peripherals.empty())
        ss << "none";
    for (size_t i = 0; i < m.peripherals.size(); ++i)
        ss << (i ? ", " : "") << m.peripherals[i];
    ss << CLIProcessor::NEWLINE;
    if (!m.notRecorded.empty())
    {
        ss << "  Not recorded:           ";
        for (size_t i = 0; i < m.notRecorded.size(); ++i)
            ss << (i ? ", " : "") << m.notRecorded[i];
        ss << " (fitted, run live through seeks)" << CLIProcessor::NEWLINE;
    }
    return ss.str();
}

}  // namespace

/// ttd info <path>: a .ttd file's header, sections and recorded machine, read
/// without loading it (no emulator needed).
void CLIProcessor::HandleTTDFileInfo(const ClientSession& session, const std::string& path)
{
    ttd::TTDFileInfo info;
    std::string err;
    if (!ttd::ReadTTDFileInfo(path, info, err))
    {
        session.SendResponse("Error: " + err + NEWLINE);
        return;
    }
    std::stringstream ss;
    ss << "TTD File" << NEWLINE;
    ss << "========" << NEWLINE;
    ss << NEWLINE;
    ss << "  Path:                   " << info.path << NEWLINE;
    ss << "  Size:                   " << info.fileBytes << " bytes" << NEWLINE;
    ss << "  Schema:                 v" << info.schemaVersion << ", flags 0x" << std::hex << std::setw(4)
       << std::setfill('0') << info.flags << std::dec << std::setfill(' ') << NEWLINE;
    if (info.capturedAtUnixMs != 0)
        ss << "  Captured at:            " << info.capturedAtUnixMs << " (unix ms)" << NEWLINE;
    if (!info.emulatorId.empty())
        ss << "  Recorded by:            " << info.emulatorId << NEWLINE;
    ss << "  Frames:                 " << info.startFrame << " .. " << info.endFrame << NEWLINE;
    ss << "  Checkpoints:            " << info.checkpointCount << " (" << info.pageStoreCount << " page slots)"
       << NEWLINE;
    ss << NEWLINE;
    ss << FormatRecordedMachine(info.machine);
    ss << "  Device set from:        "
       << (info.peripheralsFromHeader ? "header" : "first checkpoint (file written before the header mask)")
       << NEWLINE;
    ss << NEWLINE;
    ss << "  Sections:               ";
    const std::pair<bool, const char*> sections[] = {
        {info.hasWriteJournal, "write-journal"}, {info.writeJournalComplete, "journal-complete"},
        {info.hasCoverageIndex, "coverage-index"}, {info.hasBookmarks, "bookmarks"},
        {info.hasInputJournal, "input-journal"},   {info.hasExternalEvents, "external-events"},
        {info.hasPortJournals, "port-journals"},   {info.topClockTime, "top-clock-time"}};
    bool any = false;
    for (const auto& [present, name] : sections)
        if (present)
        {
            ss << (any ? ", " : "") << name;
            any = true;
        }
    ss << (any ? "" : "none") << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTD(const ClientSession& session, const std::vector<std::string>& args)
{
    // ttd info <path> reads a file: no emulator needed
    if (args.size() >= 2 && (args[0] == "info" || args[0] == "file-info"))
    {
        HandleTTDFileInfo(session, args[1]);
        return;
    }

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        return;
    }

    auto context = emulator->GetContext();
    if (!context)
    {
        session.SendResponse(std::string("Error: Emulator context not available") + NEWLINE);
        return;
    }

    if (!ttd::HasTimeTravelSession(context))
    {
        session.SendResponse(std::string("Error: TTD engine not available in this build") + NEWLINE);
        return;
    }

    if (args.empty())
    {
        ShowTTDHelp(session);
        return;
    }

    std::string subcommand = args[0];

    if (subcommand == "status" || subcommand == "info")
    {
        HandleTTDStatus(session, context);
    }
    else if (subcommand == "start" || subcommand == "record")
    {
        HandleTTDStart(session, context, args);
    }
    else if (subcommand == "journal")
    {
        HandleTTDJournal(session, context, args);
    }
    else if (subcommand == "stop")
    {
        HandleTTDStop(session, context);
    }
    else if (subcommand == "limit" || subcommand == "history-limit")
    {
        HandleTTDHistoryLimit(session, context, args);
    }
    else if (subcommand == "invalidate" || subcommand == "clear" || subcommand == "reset")
    {
        HandleTTDInvalidate(session, context, args);
    }
    else if (subcommand == "seek" || subcommand == "goto")
    {
        HandleTTDSeek(session, context, args);
    }
    else if (subcommand == "step-back" || subcommand == "back" || subcommand == "sb")
    {
        HandleTTDStepBack(session, context);
    }
    else if (subcommand == "step-forward" || subcommand == "forward" || subcommand == "sf")
    {
        HandleTTDStepForward(session, context);
    }
    else if (subcommand == "resume")
    {
        HandleTTDResume(session, context, args);
    }
    else if (subcommand == "position" || subcommand == "pos")
    {
        HandleTTDPosition(session, context);
    }
    else if (subcommand == "markers" || subcommand == "barriers")
    {
        HandleTTDMarkers(session, context);
    }
    else if (subcommand == "bookmark" || subcommand == "bookmarks" || subcommand == "bm")
    {
        HandleTTDBookmark(session, context, args);
    }
    else if (subcommand == "branches" || subcommand == "branch" || subcommand == "br")
    {
        HandleTTDBranch(session, context, args);
    }
    else if (subcommand == "dump" || subcommand == "save")
    {
        HandleTTDDump(session, context, args);
    }
    else if (subcommand == "load" || subcommand == "open")
    {
        HandleTTDLoad(session, context, args);
    }
    else if (subcommand == "export-clip" || subcommand == "clip")
    {
        HandleTTDExportClip(session, context, args);
    }
    else if (subcommand == "find-last" || subcommand == "fl")
    {
        HandleTTDFindLast(session, context, args);
    }
    else if (subcommand == "port-events" || subcommand == "pe")
    {
        HandleTTDPortEvents(session, context, args);
    }
    else if (subcommand == "step-instruction" ||
             subcommand == "si-back"    ||
             subcommand == "si-forward")
    {
        HandleTTDStepInstruction(session, context, args);
    }
    else if (subcommand == "reverse-step-over" || subcommand == "rso")
    {
        HandleTTDReverseStepOver(session, context, args);
    }
    else if (subcommand == "reverse-step"   ||
             subcommand == "reverse-continue" ||
             subcommand == "rs"             ||
             subcommand == "rc")
    {
        if (subcommand == "reverse-continue" || subcommand == "rc")
            HandleTTDReverseContinue(session, context, args);
        else
            HandleTTDReverseStep(session, context, args);
    }
    else if (subcommand == "probe-frames" || subcommand == "pf")
    {
        HandleTTDProbeFrames(session, context, args);
    }
    else if (subcommand == "timeline" || subcommand == "tl")
    {
        HandleTTDTimeline(session, context, args);
    }
    else if (subcommand == "cause" || subcommand == "cause-chain")
    {
        HandleTTDCauseChain(session, context, args);
    }
    else if (subcommand == "bt" || subcommand == "backtrace")
    {
        HandleTTDBacktrace(session, context, args);
    }
    else if (subcommand == "event" || subcommand == "find-event")
    {
        HandleTTDFindEvent(session, context, args);
    }
    else if (subcommand == "explain" || subcommand == "explain-frame")
    {
        HandleTTDExplainFrame(session, context, args);
    }
    else if (subcommand == "inputs" || subcommand == "in")
    {
        HandleTTDInputs(session, context, args);
    }
    else if (subcommand == "activity" || subcommand == "act")
    {
        HandleTTDActivity(session, context, args);
    }
    else if (subcommand == "watches" || subcommand == "watch")
    {
        HandleTTDWatches(session, context, args);
    }
    else if (subcommand == "diff")
    {
        HandleTTDDiffMoments(session, context, args);
    }
    else if (subcommand == "replay-check")
    {
        HandleTTDReplayCheck(session, context, args);
    }
    else if (subcommand == "seek-check")
    {
        HandleTTDSeekCheck(session, context, args);
    }
    else if (subcommand == "coverage" || subcommand == "cov")
    {
        HandleTTDCoverage(session, context, args);
    }
    else if (subcommand == "memory-at" || subcommand == "mat" || subcommand == "memory-diff" || subcommand == "mdiff")
    {
        HandleTTDMemoryAt(session, context, args);
    }
    else if (subcommand == "memory-series" || subcommand == "mser" || subcommand == "screen-at" || subcommand == "sat")
    {
        HandleTTDPastRead(session, context, args);
    }
    else if (subcommand == "help" || subcommand == "?")
    {
        ShowTTDHelp(session);
    }
    else
    {
        session.SendResponse(std::string("Error: Unknown TTD subcommand '") + args[0] + "'" + NEWLINE +
                             "Use 'ttd' without arguments to see available subcommands." + NEWLINE);
    }
}

void CLIProcessor::ShowTTDHelp(const ClientSession& session)
{
    std::stringstream ss;
    ss << "Time-Travel Debug (TTD) Commands" << NEWLINE;
    ss << "=================================" << NEWLINE;
    ss << NEWLINE;
    ss << "  ttd status                       Show session info (state, frames, checkpoints; alias: info)" << NEWLINE;
    ss << "  ttd info <path>                  Describe a .ttd file without loading it: frames, sections and" << NEWLINE;
    ss << "                                     the recorded machine (model, ROM, General Sound card, devices)" << NEWLINE;
    ss << "  ttd start [--journal]            Begin recording (captures baseline checkpoint)" << NEWLINE;
    ss << "  ttd start --black-box [--minutes N]  Record as the black box: the last N minutes (default 5)" << NEWLINE;
    ss << "                                     --journal: also record the write journal (off by default)" << NEWLINE;
    ss << "  ttd journal [on|off]             The write journal: who wrote an address last, at once." << NEWLINE;
    ss << "                                     Switch it at any moment, also while recording; each on-off" << NEWLINE;
    ss << "                                     span is a segment. No argument: its state and segments" << NEWLINE;
    ss << "  ttd journal build [from] [to]    Build it by replaying frames from..to (default: the whole" << NEWLINE;
    ss << "                                     session); about 2-4 ms per frame. Not while recording" << NEWLINE;
    ss << "  ttd journal build-cancel         Stop a build that runs (from another connection)" << NEWLINE;
    ss << "  ttd stop                         Stop recording (history retained, browsable)" << NEWLINE;
    ss << "  ttd limit [frames <n>] [bytes <n>[K|M|G]]" << NEWLINE;
    ss << "                                   Bound the history: while recording, the oldest frames are" << NEWLINE;
    ss << "                                     released beyond it (0 = no limit; 'ttd limit off' clears both;" << NEWLINE;
    ss << "                                     no arguments: show the limit and what it holds)" << NEWLINE;
    ss << "  ttd invalidate [reason]          Drop all history, return to Idle" << NEWLINE;
    ss << "  ttd seek <frame> [tinframe]      Seek to a point in the timeline" << NEWLINE;
    ss << "  ttd step-back                    Step back one frame (preserve intra-frame pos)" << NEWLINE;
    ss << "  ttd step-forward                 Step forward one frame (preserve intra-frame pos)" << NEWLINE;
    ss << "  ttd resume [frame] [tinframe] [media=ask|empty|keep]" << NEWLINE;
    ss << "                                   Resume recording from current or specified point; a medium that" << NEWLINE;
    ss << "                                   cannot go back there: empty (default) takes it out, keep leaves it," << NEWLINE;
    ss << "                                   ask lists them and resumes nothing" << NEWLINE;
    ss << "  ttd position                     Show current TTDTimePoint (frame + tInFrame)" << NEWLINE;
    ss << "  ttd markers                      List external-event markers (replay barriers)" << NEWLINE;
    ss << "  ttd bookmark [list] [--tag T]    List agent bookmarks with notes, tags, context (never barriers)" << NEWLINE;
    ss << "  ttd bookmark add <l> [f] [t]     Add bookmark <label> at frame/tinframe (default: here):" << NEWLINE;
    ss << "        [--note TEXT] [--tags a,b] [--watch #A130,#A140:4] [--no-context]" << NEWLINE;
    ss << "  ttd bookmark note <label>        Edit: --note TEXT | --append TEXT, --tags, --add-tags," << NEWLINE;
    ss << "        --remove-tags, --rename L" << NEWLINE;
    ss << "  ttd bookmark export              The bookmarks written up: [--format markdown|profile|json]" << NEWLINE;
    ss << "        [--tag T] [--title T] [--path FILE]" << NEWLINE;
    ss << "  ttd bookmark del <label>         Remove a bookmark by label" << NEWLINE;
    ss << "  ttd seek --bookmark <label>      Seek to a bookmarked position" << NEWLINE;
    ss << NEWLINE;
    ss << "Branches (a resume in the past keeps the old future as a branch; <branch>: an id, a GUID or a name):" << NEWLINE;
    ss << "  ttd branches                     List the branches ('*' the active one): [--scope all|lineage]" << NEWLINE;
    ss << "        [--created-by P] [--run ID] [--tag a,b] [--name-prefix P] [--pinned true|false]" << NEWLINE;
    ss << "        [--min-length F] [--max-length F] [--created-after US] [--created-before US] [--limit N] [--offset N]"
       << NEWLINE;
    ss << "  ttd branch info <b>              The branch: its fork, children, ancestors and files" << NEWLINE;
    ss << "  ttd branch create [name]         A branch here (--frame F [--tinframe T], --on <b>: on that branch's" << NEWLINE;
    ss << "        lineage), --reason R, --tags a,b, --note TEXT, --pin, --run ID; --frames N runs it headless N" << NEWLINE;
    ss << "        frames, --input 0:a,10:caps+5:4 feeds keys (frame:key[+key][:hold|:down|:up], joy.fire for a" << NEWLINE;
    ss << "        joystick button, frame:release_all), --poke #8100=5 / --regs pc=#8000 edit the fork first," << NEWLINE;
    ss << "        --read #5C00:16 reads memory at the end, --return goes back where you stood; --media ask|empty|keep"
       << NEWLINE;
    ss << "  ttd branch prune [filters]       What the --created-by/--run/--tag/... filter picks (a dry run);" << NEWLINE;
    ss << "        --apply deletes them (the active lineage and pinned branches stay)" << NEWLINE;
    ss << "  ttd branch switch <b> [f] [t]    Continue on branch <b>, at frame/tinframe (default: its end)" << NEWLINE;
    ss << "  ttd branch back                  The branch left last (again: further back; alias prev)" << NEWLINE;
    ss << "  ttd branch sibling [next|prev]   The next / previous branch at the nearest fork (by creation)" << NEWLINE;
    ss << "  ttd branch update <b>            Edit: --name N, --note TEXT, --tags a,b, --add-tags, --remove-tags," << NEWLINE;
    ss << "        --pin | --unpin" << NEWLINE;
    ss << "  ttd branch del <b> [--force]     Delete a branch and its descendants (--force: pinned ones too)" << NEWLINE;
    ss << NEWLINE;
    ss << "Phase 4 — Reverse Search + Automation:" << NEWLINE;
    ss << "  ttd dump <path> [--lineage]      Serialize session to .ttd file (--lineage: only the active branch's" << NEWLINE;
    ss << "                                   lineage, as one linear history; default: every branch)" << NEWLINE;
    ss << "  ttd load <path>                  Load a .ttd session for playback (alias: open)" << NEWLINE;
    ss << "  ttd export-clip <from> <to> <dir|file.gif|.mp4|...> [--chunk N]" << NEWLINE;
    ss << "                                   Write frames from..to as a lossless clip into dir (alias: clip)" << NEWLINE;
    ss << "  ttd find-last --addr <A>         Reverse search: find last access at address" << NEWLINE;
    ss << "    [--access write|read|execute|io]  (default: write)" << NEWLINE;
    ss << "    [--value V] [--pc-from X] [--pc-to Y]" << NEWLINE;
    ss << "    [--before-frame F] [--before-tin T] [--before T] [--from-frame F] [--space ram|vram|cache]" << NEWLINE;
    ss << "    [--phys-page P|rom] [--all] [--changes-only] [--limit N]" << NEWLINE;
    ss << "  ttd memory-at --space S --frame F [--tinframe T] [--offset O] [--length N]   (alias: mat)" << NEWLINE;
    ss << "                                   A memory at a past checkpoint, without seeking (S: ram, ramN, or a" << NEWLINE;
    ss << "                                   region: vram, cache, neogs.ram, ... - memory regions lists them)" << NEWLINE;
    ss << "  ttd memory-diff --space S --from F1 --to F2 [--limit N]       (alias: mdiff)" << NEWLINE;
    ss << "                                   The bytes of a memory that differ between two checkpoints" << NEWLINE;
    ss << "  ttd memory-series --ranges R [--from F1] [--to F2] [--step N] [--frames F,F,..]   (alias: mser)" << NEWLINE;
    ss << "    [--changes-only] [--format hex|base64|values] [--limit ROWS] [--max-bytes N]" << NEWLINE;
    ss << "                                   Ranges at many frame starts in one walk, without seeking" << NEWLINE;
    ss << "                                   (R: \"[space:]offset:length, ...\", e.g. \"0x5B00:32,ram7:0x1800:768\")" << NEWLINE;
    ss << "  ttd screen-at --frame F [--which shown|normal|shadow] [--format png|bitmap|attributes|raw]   (alias: sat)" << NEWLINE;
    ss << "    [--area full|screen] [--encoding base64|hex] [--save FILE]" << NEWLINE;
    ss << "                                   A past frame's picture or screen bytes, without seeking" << NEWLINE;
    ss << "  ttd port-events <event> [arg] [option=value ...]   (alias: pe)" << NEWLINE;
    ss << "                                   When did the program ... - from the port journals, no replay:" << NEWLINE;
    ss << "    key [KEY]       saw a key down (KEY: a, enter, space, caps, symbol...; none: any key)" << NEWLINE;
    ss << "    ear             saw the tape (EAR) signal change" << NEWLINE;
    ss << "    ay-read [R]  ay-write [R]  ay-select [R]   AY accesses (R: register 0..15)" << NEWLINE;
    ss << "    border  beeper  OUT #FE changed the border color / beeper bit" << NEWLINE;
    ss << "    in  out         every IN / OUT, narrowed by port=, port_mask=, value=, value_mask=" << NEWLINE;
    ss << "    options: limit=N newest=true from=F[:T] to=F[:T] match=any|equals|any-clear|any-set" << NEWLINE;
    ss << "             trigger=every|rising|change stream_mask=M ay_register=R" << NEWLINE;
    ss << "             file=<path.ttd>  search a saved session without loading it" << NEWLINE;
    ss << "             context=true|false  each hit's HL DE BC SP and (SP) at its instruction, replayed" << NEWLINE;
    ss << "                      (default on; off while a recording runs, true pauses it; not with file=)" << NEWLINE;
    ss << "    a keyboard read shows the half-rows it selects (rows) and the keys it saw down" << NEWLINE;
    ss << "  ttd step-instruction <back|fwd>  Step one instruction (aliases: si-back, si-forward)" << NEWLINE;
    ss << NEWLINE;
    ss << "Sound card CPU positions (--cpu gs|neogs|ms|multisound; the main CPU follows by replay):" << NEWLINE;
    ss << "  ttd seek --cpu gs <instruction>  The card at its instruction count (ttd position shows it)" << NEWLINE;
    ss << "  ttd si-back --cpu gs [--count N] / ttd si-forward --cpu gs [--count N]   N card instructions" << NEWLINE;
    ss << "  ttd si-forward --cpu gs --over | --out   Card step over / step out through the history (its" << NEWLINE;
    ss << "                                  breakpoints end it; not ended: to the history's end)" << NEWLINE;
    ss << "  ttd si-forward --cpu gs --to <pc> [--max-frames N]   Card run to the cursor through the history (not" << NEWLINE;
    ss << "                                  reached: nothing moves)" << NEWLINE;
    ss << "  ttd reverse-step --cpu gs [--count N]                                     N card instructions back" << NEWLINE;
    ss << "  ttd reverse-continue --cpu gs [--max-frames N]   Back to the card's previous breakpoint hit" << NEWLINE;
    ss << "  ttd reverse-step-over --cpu gs   Card step over back: past a card routine whose return comes before" << NEWLINE;
    ss << NEWLINE;
    ss << "Phase 4 — Reverse Execution:" << NEWLINE;
    ss << "  ttd reverse-step [--count N]     Step back N instructions (default: 1)" << NEWLINE;
    ss << "  ttd reverse-step-over            Step back over a routine (its return before): back to its CALL" << NEWLINE;
    ss << "    [--tstates T]                     Step back T t-states (aligns to M1)" << NEWLINE;
    ss << "    [--scanlines L]                   Step back L scanlines (the machine's line length each)" << NEWLINE;
    ss << "  ttd reverse-continue --pc <A>    Run backward until any PC matches" << NEWLINE;
    ss << "      [--phys-page P|rom] [--all] [--limit N] [--before-frame F [--before-tin T] | --before T] [--from-frame F]"
       << NEWLINE;
    ss << "    [--pc <B> ...]                    (repeat --pc for multiple breakpoints)" << NEWLINE;
    ss << "    [--condition <expression>]        Only where it holds at the instruction (last: the rest of the line)"
       << NEWLINE;
    ss << "  ttd probe-frames <exec|read|write|port-in|port-out> <address>   The frames a profile probe fired in" << NEWLINE;
    ss << "      [--end A] [--page N] [--port-mask M] [--if \"COND\"] | --probes '[{...}, ...]'" << NEWLINE;
    ss << "      [--from-frame F] [--to-frame F] [--limit N]   (replays the window; the machine stays)" << NEWLINE;
    ss << "  ttd timeline [--from-frame F] [--to-frame F] [--bucket-size N] [--limit N] [--buckets] [--no-ports]" << NEWLINE;
    ss << "      [--min-phase-ms N] [--file PATH [--branch B]]   The recording cut into phases of the same activity" << NEWLINE;
    ss << "      (no replay; --file: a .ttd file or a recording's folder, read without loading it)" << NEWLINE;
    ss << "  ttd cause <addr>[:page] | <reg> [--frame F [--tin T]] [--depth N] [--links N] [--frames N] [--flags]" << NEWLINE;
    ss << "      Where a byte or a register got its value: the chain back to constants, ports, initial memory" << NEWLINE;
    ss << "  ttd bt [F[+T]] [--depth N] [--slots N]   The call stack at moment F+T (default: the current position):" << NEWLINE;
    ss << "      each return address above SP with the CALL / RST / interrupt that pushed it and when" << NEWLINE;
    ss << "  ttd event <kind> ... [--last] [--from F] [--to F] [--limit N]   When did it happen (frames filtered, hits replayed)"
       << NEWLINE;
    ss << "    mem <addr>[:page] [changed|increased|decreased|equals V|becomes V|differs V|bit_set B|bit_clear B]" << NEWLINE;
    ss << "        [--size 2] [--exact]          a byte / word; --exact follows every CPU write" << NEWLINE;
    ss << "    screen [PERCENT|cleared]          a scene change: PERCENT of the picture differs (default 50)" << NEWLINE;
    ss << "    exec <addr>[-<to>][:page]         an address (range) ran: its first / last start" << NEWLINE;
    ss << "    port <in|out> <port> [value V] [--mask M] [--value-mask M]" << NEWLINE;
    ss << "    border [COLOUR]                   the border changed (to COLOUR)" << NEWLINE;
    ss << "    key [KEY] [--released]            a key pressed (released), from the input journal" << NEWLINE;
    ss << "  ttd explain [F] [--sections a,b,...] [--limit N]   What frame F (default: the current) did: time split," << NEWLINE;
    ss << "      routines by time, interrupt, paging, ports, memory changed with its writers, screen, keys (one replay)" << NEWLINE;
    ss << "  ttd inputs [--from F] [--to G] [--branch B] [--kinds k,..] [--limit N]   (alias: in)   The recorded input" << NEWLINE;
    ss << "      of frames F..G on B's lineage (default: the active branch): events, holds from press to release" << NEWLINE;
    ss << "  ttd activity [--from F] [--to G] [--columns N] [--rows R] [--page-rows P] [--space auto|cpu|ram] [--kinds k,..]"
       << NEWLINE;
    ss << "      (alias: act)" << NEWLINE;
    ss << "      Memory activity as an address x time grid from the coverage index: the busiest bands written, read," << NEWLINE;
    ss << "      executed and when (cpu: 64 KB as the CPU saw it; ram: per physical page; auto: cpu when mapped)" << NEWLINE;
    ss << "  ttd watches [list | add NAME ADDR [--space S] [--size 1|2] [--signed] [--format dec|hex|bin]" << NEWLINE;
    ss << "      [--view values|graph] [--position P] | update NAME [--name NEW] [fields] | remove NAME | move NAME POS" << NEWLINE;
    ss << "      | set JSON | clear]   The session's watch list (at most 16 variables, kept with the recording)" << NEWLINE;
    ss << "  ttd diff F[+T] [G[+T]] [--sections a,b,...] [--limit N] [--no-writers]   What differs between moment F+T" << NEWLINE;
    ss << "      and G+T (default: the current position): registers, latches, mapping, memory with the last write, screen," << NEWLINE;
    ss << "      devices, the time, keys and markers in between" << NEWLINE;
    ss << "  ttd replay-check [F [G]] [--stride N] [--limit N]   Replay frames F..G (default: all) from their checkpoints" << NEWLINE;
    ss << "      and compare each with the next checkpoint: what diverged (cpu, chipset, ram, device, region)" << NEWLINE;
    ss << "  ttd seek-check [on|off]   Every seek also replay-checks the frame it lands in (off by default); the counts" << NEWLINE;
    ss << "  Aliases: rs=reverse-step, rso=reverse-step-over, rc=reverse-continue, pf=probe-frames, tl=timeline, cause-chain=cause, "
          "backtrace=bt, find-event=event, explain-frame=explain, inputs=in, activity=act" << NEWLINE;
    ss << NEWLINE;
    ss << "Notes:" << NEWLINE;
    ss << "  - Seek/step/resume require the emulator to be paused." << NEWLINE;
    ss << "  - Frame indices are absolute (from session start)." << NEWLINE;
    ss << "  - 'tinframe' is the intra-frame t-state offset (default: 0)." << NEWLINE;

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDStatus(const ClientSession& session, EmulatorContext* context)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    ttd::TTDSessionInfo info = mgr->ReadSessionInfo();

    std::stringstream ss;
    ss << "TTD Session Status" << NEWLINE;
    ss << "==================" << NEWLINE;
    ss << NEWLINE;
    ss << "  Origin:                 "
       << (info.loadedFromFile ? "loaded from file" : "recorded in this process") << NEWLINE;
    if (info.loadedFromFile && !info.sourcePath.empty())
        ss << "  Source:                 " << info.sourcePath << NEWLINE;
    if (info.capturedAtUnixMs != 0)
        ss << "  Captured at:            " << info.capturedAtUnixMs << " (unix ms)" << NEWLINE;
    if (info.checkpointCount != 0)
        ss << FormatRecordedMachine(info.machine);
    else
        ss << "  Model:                  id=" << static_cast<unsigned>(info.modelId)
           << ", RAM page bound " << info.modelRamPages << NEWLINE;
    if (!info.recordedBy.empty())
        ss << "  Recorded by:            " << info.recordedBy << NEWLINE;
    ss << "  State:                  " << ttd::TTDSessionStateToString(info.state) << NEWLINE;
    if (info.state == ttd::TTDSessionState::Detached)
    {
        // How exactly the position the machine stands on came back
        ss << "  Position check:         " << ttd::TTDRestoreStatusName(info.lastCheck.status);
        if (!info.lastCheck.message.empty())
            ss << " - " << info.lastCheck.message;
        ss << NEWLINE;
    }
    ss << "  Session start frame:    " << info.sessionStartFrame << NEWLINE;
    ss << "  Current end frame:      " << info.currentEndFrame << NEWLINE;
    ss << "  Checkpoint count:       " << info.checkpointCount << NEWLINE;
    ss << "  Page store capacity:    " << info.pageStoreBytes << " bytes" << NEWLINE;
    ss << "  Page store used:        " << info.pageStoreUsedBytes << " bytes" << NEWLINE;
    ss << "  Baseline frames cap'd:  " << info.baselineFramesCaptured << NEWLINE;
    ss << "  Session heap total:     " << info.sessionHeapBytes << " bytes" << NEWLINE;
    ss << "  History limit:          ";
    if (info.historyLimitFrames == 0 && info.historyLimitBytes == 0)
        ss << "none";
    if (info.historyLimitFrames != 0)
        ss << info.historyLimitFrames << " frames ";
    if (info.historyLimitBytes != 0)
        ss << info.historyLimitBytes << " bytes";
    ss << " (" << info.historyBytes << " bytes held, " << info.evictedCheckpoints << " oldest released)" << NEWLINE;
    ss << "  Disk tier:              " << (info.diskTierActive ? "on" : "off") << ", "
       << info.evictedToDiskSegments << " segments (" << info.evictedToDiskCheckpoints
       << " checkpoints) on disk only" << NEWLINE;
    ss << "  Read-back cache:        " << info.readBackSegments << "/" << info.readBackCapacity << " segments, "
       << info.readBackBytes << " bytes; " << info.readBackLoads << " loads, " << info.readBackHits << " hits, "
       << info.readBackFailures << " failures" << NEWLINE;
    ss << NEWLINE;
    ss << "  Write journal:          " << (info.writeJournalEnabled ? "on" : "off") << ", "
       << info.writeJournalRecords << " records (" << info.writeJournalBytes << " bytes in memory)" << NEWLINE;
    ss << "  Journal covers:         " << DescribeJournalSpans(info) << NEWLINE;
    if (info.coverageIndexFrames != 0)
    {
        ss << "  Coverage index:         " << info.coverageIndexFrames << " frames ("
           << info.coverageIndexBytes << " bytes)" << NEWLINE;
    }
    else
    {
        ss << "  Coverage index:         absent (reverse queries fall back to replay)"
           << NEWLINE;
    }
    ss << "  Bookmarks:              " << info.bookmarkCount << " (advisory, never barriers)" << NEWLINE;
    if (info.branches)
    {
        // Only a session with branches says anything about them
        const ttd::TTDBranchInfo* active = info.branches->Find(info.activeBranch);
        const ttd::TTDBranchInfo* viewed = info.branches->Find(info.viewedBranch);
        ss << "  Branches:               " << info.branches->branches.size() << ", active '"
           << (active ? active->meta.name : std::string("trunk")) << "'";
        if (viewed && info.viewedBranch != info.activeBranch)
            ss << ", viewing '" << viewed->meta.name << "'";
        ss << " (ttd branches lists them)" << NEWLINE;
    }
    ss << "  Input events:           " << info.inputEventCount << NEWLINE;
    ss << "  Replay barriers:        " << info.externalEventCount << NEWLINE;
    if (!info.inputHistoryComplete)
        ss << "  Input history:          incomplete (the file predates saved input: in-frame replay may "
              "differ from the recording)"
           << NEWLINE;
    if (info.portJournalActive)
        ss << "  Port journals:          " << info.portReadCount << " IN, " << info.portWriteCount << " OUT ("
           << info.portJournalBytes << " bytes), replay isolated from media and host devices" << NEWLINE;
    else if (!info.portJournalOffReason.empty())
        ss << "  Port journals:          off - " << info.portJournalOffReason << NEWLINE;
    if (info.portReplayValueMismatches != 0 || info.portReplayDivergences != 0)
        ss << "  Replay mismatches:      " << info.portReplayValueMismatches
           << " device answer(s) (the CPU got the recorded values), " << info.portReplayDivergences
           << " divergence(s)" << NEWLINE;
    if (!info.lastDropReason.empty())
        ss << "  Last session dropped:   " << info.lastDropReason << NEWLINE;
    if (!info.lastStopReason.empty())
        ss << "  Recording stopped by:   " << info.lastStopReason << NEWLINE;
    if (info.startPending)
        ss << "  Recording starts:       at the next frame boundary (asked inside the sound card's run)" << NEWLINE;
    if (info.recordingPaused)
        ss << "  Recording paused:       yes (browsing; resume at its end goes on, stop ends it)" << NEWLINE;
    if (!info.unavailableReason.empty())
        ss << "  Not available:          " << info.unavailableReason << NEWLINE;

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDStart(const ClientSession& session, EmulatorContext* context,
                                   const std::vector<std::string>& args)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    if (mgr->IsRecording())
    {
        session.SendResponse(std::string("TTD: Already recording (no-op)") + NEWLINE);
        return;
    }

    // The write journal is off unless asked for (D40)
    std::map<std::string, std::string> options{{"journal", "false"}};
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "--journal" || args[i] == "-j")
            options["journal"] = "true";
        else if (args[i] == "--black-box")
            options["black_box"] = "true";
        else if (args[i] == "--minutes" && i + 1 < args.size())
            options["minutes"] = args[++i];
        else
        {
            session.SendResponse("TTD: unknown option '" + args[i] +
                                 "' (ttd start [--journal] [--black-box [--minutes N]])" + NEWLINE);
            return;
        }
    }

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"start", options});
    if (reply.Ok() && reply.body.find("started")->b)
    {
        std::string text = options["journal"] == "true" ? "TTD: Recording started (with the write journal)"
                                                        : "TTD: Recording started";
        if (reply.body.find("start_pending")->b)
            text += " at the next frame boundary (the machine is stopped inside the sound card's run)";
        if (options.count("black_box"))
            text += std::string(" as the black box: the last ") +
                    (options.count("minutes") ? options["minutes"] : std::string("5")) +
                    " minutes, turbo and host speed stay free";
        session.SendResponse(text + NEWLINE);
    }
    else
        session.SendResponse(std::string("TTD: Failed to start recording") +
                             (reply.message.empty() ? "" : ": " + reply.message) + NEWLINE);
}


void CLIProcessor::HandleTTDJournal(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    const std::string action = args.size() > 1 ? args[1] : "status";
    if (action == "on" || action == "off")
    {
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"journal", {{"enabled", action}}});
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message + NEWLINE);
            return;
        }
        session.SendResponse(std::string("TTD: write journal ") + action +
                             (mgr->IsRecording() ? " (a segment " + std::string(action == "on" ? "starts" : "ends") +
                                                       " here)"
                                                 : "") +
                             NEWLINE);
        return;
    }
    if (action == "build")
    {
        std::map<std::string, std::string> options;
        if (args.size() > 2)
            options["from_frame"] = args[2];
        if (args.size() > 3)
            options["to_frame"] = args[3];
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"journal-build", options});
        if (reply.error == ttd::TTDControlError::BadRequest)
        {
            session.SendResponse(std::string("TTD: usage: ttd journal build [from-frame] [to-frame]") + NEWLINE);
            return;
        }
        if (!reply.Ok())
        {
            session.SendResponse("TTD: cannot build the write journal: " + reply.message + NEWLINE);
            return;
        }
        const StateNode& b = reply.body;
        std::stringstream ss;
        ss << "TTD: write journal built for " << b.find("frames_built")->i << " frame(s), " << b.find("records")->i
           << " writes";
        if (b.find("frames_covered")->i)
            ss << "; " << b.find("frames_covered")->i << " already covered";
        if (b.find("frames_refused")->i)
            ss << "; " << b.find("frames_refused")->i << " not replayable (a marker without its data)";
        if (b.find("cancelled")->b)
            ss << "; cancelled";
        ss << NEWLINE << "  Journal covers: " << DescribeJournalSpans(mgr->GetSessionInfo()) << NEWLINE;
        session.SendResponse(ss.str());
        return;
    }
    if (action == "build-cancel" || action == "cancel")
    {
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"journal-build-cancel", {}});
        if (!reply.Ok())
        {
            session.SendResponse("TTD: " + reply.message + NEWLINE);
            return;
        }
        const StateNode* cancelled = reply.body.find("cancelled");
        session.SendResponse(std::string(cancelled != nullptr && cancelled->b ? "TTD: the write journal build is cancelled"
                                                                               : "TTD: no write journal build runs") +
                             NEWLINE);
        return;
    }
    if (action != "status")
    {
        session.SendResponse("TTD: unknown journal action '" + action + "' (on, off, build, build-cancel, status)" + NEWLINE);
        return;
    }
    const ttd::TTDSessionInfo info = mgr->GetSessionInfo();
    session.SendResponse(std::string("Write journal: ") + (info.writeJournalEnabled ? "on" : "off") + ", " +
                         std::to_string(info.writeJournalRecords) + " records" + NEWLINE +
                         "  Covers: " + DescribeJournalSpans(info) + NEWLINE);
}

namespace
{
/// "1234", "512K", "64M", "4G" -> bytes; false when it is not a number
bool ParseTTDByteCount(const std::string& text, uint64_t& out)
{
    if (text.empty())
        return false;
    uint64_t multiplier = 1;
    std::string digits = text;
    const char suffix = static_cast<char>(std::toupper(static_cast<unsigned char>(text.back())));
    if (suffix == 'K' || suffix == 'M' || suffix == 'G')
    {
        multiplier = suffix == 'K' ? 1024ull : suffix == 'M' ? 1024ull * 1024 : 1024ull * 1024 * 1024;
        digits.pop_back();
    }
    if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos || digits.size() > 15)
        return false;
    out = std::stoull(digits) * multiplier;
    return true;
}
}  // namespace

void CLIProcessor::HandleTTDHistoryLimit(const ClientSession& session, EmulatorContext* context,
                                         const std::vector<std::string>& args)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    ttd::TTDSessionInfo info = mgr->ReadSessionInfo();
    uint64_t frames = info.historyLimitFrames;
    uint64_t bytes = info.historyLimitBytes;
    bool change = false;
    if (args.size() == 2 && args[1] == "off")
    {
        frames = bytes = 0;
        change = true;
    }
    else
    {
        for (size_t i = 1; i < args.size(); i += 2)
        {
            uint64_t value = 0;
            if (i + 1 >= args.size() || !ParseTTDByteCount(args[i + 1], value) ||
                (args[i] != "frames" && args[i] != "bytes") ||
                (args[i] == "frames" && args[i + 1].find_first_not_of("0123456789") != std::string::npos))
            {
                session.SendResponse(std::string("Usage: ttd limit [frames <n>] [bytes <n>[K|M|G]] | ttd limit off") +
                                     NEWLINE);
                return;
            }
            (args[i] == "frames" ? frames : bytes) = value;
            change = true;
        }
    }
    if (change)
    {
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute(
            {"history-limit", {{"frames", std::to_string(frames)}, {"bytes", std::to_string(bytes)}}});
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message + NEWLINE);
            return;
        }
        info = mgr->ReadSessionInfo();
    }

    std::stringstream ss;
    ss << "TTD history limit: ";
    if (info.historyLimitFrames == 0 && info.historyLimitBytes == 0)
        ss << "none";
    if (info.historyLimitFrames != 0)
        ss << info.historyLimitFrames << " frames ";
    if (info.historyLimitBytes != 0)
        ss << info.historyLimitBytes << " bytes (" << info.historyLimitBytes / (1024 * 1024) << " MB)";
    ss << NEWLINE;
    ss << "  History: frames " << info.sessionStartFrame << " .. " << info.currentEndFrame << ", "
       << info.checkpointCount << " checkpoints, " << info.historyBytes << " bytes held, " << info.evictedCheckpoints
       << " oldest released" << NEWLINE;
    ss << "  Disk tier: " << (info.diskTierActive ? "on" : "off") << ", " << info.evictedToDiskSegments
       << " segments (" << info.evictedToDiskCheckpoints << " checkpoints) on disk only; read-back cache "
       << info.readBackSegments << "/" << info.readBackCapacity << " segments, " << info.readBackBytes << " bytes"
       << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDStop(const ClientSession& session, EmulatorContext* context)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    if (!mgr->IsRecording())
    {
        session.SendResponse(std::string("TTD: Not recording (no-op)") + NEWLINE);
        return;
    }
    (void)ttd::TTDControl(context).Execute({"stop", {}});
    session.SendResponse(std::string("TTD: Recording stopped (history retained)") + NEWLINE);
}

void CLIProcessor::HandleTTDInvalidate(const ClientSession& session, EmulatorContext* context,
                                        const std::vector<std::string>& args)
{
    const std::string reason = args.size() > 1 ? args[1] : "CLI invalidate";
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"invalidate", {{"reason", reason}}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    session.SendResponse(std::string("TTD: Session invalidated (") + reason + ")" + NEWLINE);
}

void CLIProcessor::HandleTTDSeek(const ClientSession& session, EmulatorContext* context,
                                  const std::vector<std::string>& argsIn)
{
    // `ttd seek --cpu gs <instruction>`: a card position (the card's instruction count)
    std::vector<std::string> args = argsIn;
    if (const std::string cpu = CliTTDCards::TakeCpuFlag(args); !cpu.empty())
    {
        if (args.size() < 2)
        {
            session.SendResponse(std::string("Error: Missing instruction argument") + NEWLINE +
                                 "Usage: ttd seek --cpu <gs|ms> <instruction>" + NEWLINE);
            return;
        }
        session.SendResponse(CliTTDCards::FormatCardMove(
            ttd::TTDControl(context).Execute({"seek", {{"cpu", cpu}, {"instruction", args[1]}}}), NEWLINE));
        return;
    }

    // TD-4: `ttd seek --bookmark <label>` (alias -b) resolves the label to
    // its stored position; everything else is a coordinate seek.
    std::string bookmarkLabel;
    std::vector<std::string> positional;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if ((args[i] == "--bookmark" || args[i] == "-b") && i + 1 < args.size())
        {
            bookmarkLabel = args[++i];
        }
        else if (args[i] == "--bookmark" || args[i] == "-b")
        {
            session.SendResponse(std::string("Error: --bookmark requires a label") + NEWLINE +
                                 "Usage: ttd seek --bookmark <label>" + NEWLINE);
            return;
        }
        else
        {
            positional.push_back(args[i]);
        }
    }

    if (bookmarkLabel.empty() && positional.empty())
    {
        session.SendResponse(std::string("Error: Missing frame argument") + NEWLINE +
                             "Usage: ttd seek <frame> [tinframe]" + NEWLINE +
                             "       ttd seek --bookmark <label>" + NEWLINE);
        return;
    }

    std::map<std::string, std::string> options;
    if (!bookmarkLabel.empty())
        options["bookmark"] = bookmarkLabel;
    else
    {
        options["frame"] = positional[0];
        if (positional.size() > 1)
            options["tinframe"] = positional[1];
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"seek", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }

    const StateNode& b = reply.body;
    const StateNode& at = *b.find("arrived_at");
    std::stringstream ss;
    ss << (b.find("reached")->b ? "TTD: Seek reached target" : "TTD: Seek halted at") << " (frame="
       << at.find("frame")->i << ", tInFrame=" << at.find("tinframe")->i << ")" << NEWLINE;
    if (!b.find("reached")->b)
    {
        const std::string reason = b.find("halt_reason")->s;
        if (reason == "external_event")
        {
            const StateNode& marker = *b.find("blocking_marker");
            ss << "  Reason: External-event marker barrier" << NEWLINE;
            ss << "  Marker kind: " << marker.find("kind")->s << NEWLINE;
            ss << "  Marker reason: " << marker.find("reason")->s << NEWLINE;
        }
        else if (reason == "out_of_range")
            ss << "  Reason: Target out of range" << NEWLINE;
        else
            ss << "  Reason: Unknown" << NEWLINE;
    }
    if (!bookmarkLabel.empty())
        ss << "  (bookmark '" << bookmarkLabel << "')" << NEWLINE;
    ss << FormatCheck(b);
    session.SendResponse(ss.str());
}

// -------------------------------------------------------------------------
// TD-4 — agent bookmarks (advisory annotations, never replay barriers).
// Labels are keys: non-empty, at most 63 characters, unique per session.
// -------------------------------------------------------------------------

void CLIProcessor::HandleTTDBookmark(const ClientSession& session, EmulatorContext* context,
                                      const std::vector<std::string>& args)
{
    const std::string action = args.size() > 1 ? args[1] : "list";

    // The options after the positional arguments: --note TEXT, --append TEXT, --tags a,b, --add-tags, --remove-tags,
    // --rename L, --watch #A130,#A140:4, --no-context, --tag T, --format F, --title T, --path P
    std::map<std::string, std::string> options;
    std::vector<std::string> positional;
    for (size_t i = 2; i < args.size(); ++i)
    {
        static const std::map<std::string, std::string> valued = {
            {"--note", "note"},       {"--tags", "tags"},           {"--add-tags", "add_tags"},
            {"--remove-tags", "remove_tags"}, {"--rename", "rename"}, {"--watch", "watch"},
            {"--tag", "tag"},         {"--format", "format"},       {"--title", "title"},
            {"--path", "path"}};
        if (const auto it = valued.find(args[i]); it != valued.end())
        {
            if (i + 1 >= args.size())
            {
                session.SendResponse("Error: " + args[i] + " needs a value" + NEWLINE);
                return;
            }
            options[it->second] = args[++i];
        }
        else if (args[i] == "--append" && i + 1 < args.size())
        {
            options["note"] = args[++i];
            options["append"] = "true";
        }
        else if (args[i] == "--no-context")
            options["context"] = "false";
        else if (args[i].rfind("--", 0) == 0)
        {
            session.SendResponse("Error: unknown option " + args[i] + NEWLINE);
            return;
        }
        else
            positional.push_back(args[i]);
    }
    auto run = [&](const char* verb) {
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({verb, options});
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message + NEWLINE);
            return;
        }
        const StateNode* text = reply.body.find("text");
        std::string out = text ? text->s : std::string();
        if (const StateNode* path = reply.body.find("path"))
            out += "Written to " + path->s + " (" + std::to_string(reply.body.find("bytes")->i) + " bytes)\n";
        if (!out.empty() && out.back() != '\n')
            out += "\n";
        session.SendResponse(out);
    };

    if (action == "list" || action == "ls")
    {
        options["text"] = "true";
        run("bookmarks");
        return;
    }

    if (action == "add" || action == "mark")
    {
        if (positional.empty())
        {
            session.SendResponse(std::string("Error: Missing label argument") + NEWLINE +
                                 "Usage: ttd bookmark add <label> [frame] [tinframe] [--note TEXT] [--tags a,b] "
                                 "[--watch #A130,#A140:4] [--no-context]" + NEWLINE +
                                 "       (frame omitted → bookmark the current position)" + NEWLINE);
            return;
        }
        // Optional position; omitted: the current position (mark here)
        options["label"] = positional[0];
        if (positional.size() > 1)
        {
            options["frame"] = positional[1];
            options["tinframe"] = positional.size() > 2 ? positional[2] : "0";
        }
        run("bookmark-add");
        return;
    }

    if (action == "note" || action == "edit")
    {
        if (positional.empty())
        {
            session.SendResponse(std::string("Error: Missing label argument") + NEWLINE +
                                 "Usage: ttd bookmark note <label> [--note TEXT | --append TEXT] [--tags a,b] "
                                 "[--add-tags a] [--remove-tags a] [--rename L]" + NEWLINE);
            return;
        }
        options["label"] = positional[0];
        run("bookmark-note");
        return;
    }

    if (action == "export")
    {
        run("bookmark-export");
        return;
    }

    if (action == "del" || action == "delete" || action == "remove" || action == "rm")
    {
        if (positional.empty())
        {
            session.SendResponse(std::string("Error: Missing label argument") + NEWLINE +
                                 "Usage: ttd bookmark del <label>" + NEWLINE);
            return;
        }

        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"bookmark-delete", {{"label", positional[0]}}});
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message + NEWLINE);
            return;
        }

        session.SendResponse(std::string("TTD: Bookmark '") + positional[0] + "' removed" + NEWLINE);
        return;
    }

    session.SendResponse(std::string("Error: Unknown bookmark action '") + action + "'" + NEWLINE +
                         "Usage: ttd bookmark [list|add|note|export|del]" + NEWLINE);
}

// -------------------------------------------------------------------------
// TTD branches: a resume in the past keeps the old future as a branch. A branch is named by its id, its GUID or its
// name; the trunk is id 0.
// -------------------------------------------------------------------------

void CLIProcessor::HandleTTDBranch(const ClientSession& session, EmulatorContext* context,
                                    const std::vector<std::string>& args)
{
    // `ttd branches [--options]` and `ttd branch [list]` list; `ttd branch switch|update|delete <branch> ...` act
    std::string action = "list";
    size_t first = 1;
    if (args.size() > 1 && args[1].rfind("--", 0) != 0)
    {
        action = args[1];
        first = 2;
    }

    // The options after the positional arguments: --scope S, --created-by P, --tag T, --name-prefix P, --pinned B,
    // --limit N, --offset N (list); --name N, --note TEXT, --tags a,b, --add-tags, --remove-tags, --pin, --unpin,
    // --color 0..31|none (update); --force (delete)
    std::map<std::string, std::string> options;
    std::vector<std::string> positional;
    for (size_t i = first; i < args.size(); ++i)
    {
        static const std::map<std::string, std::string> valued = {
            {"--scope", "scope"},     {"--created-by", "created_by"}, {"--tag", "tag"},
            {"--name-prefix", "name_prefix"}, {"--pinned", "pinned"}, {"--limit", "limit"},
            {"--offset", "offset"},   {"--name", "name"},             {"--note", "note"},
            {"--tags", "tags"},       {"--add-tags", "add_tags"},     {"--remove-tags", "remove_tags"},
            {"--run", "run"},         {"--min-length", "min_length"}, {"--max-length", "max_length"},
            {"--created-after", "created_after"}, {"--created-before", "created_before"},
            {"--reason", "reason"},   {"--frame", "frame"},           {"--tinframe", "tinframe"},
            {"--on", "branch"},       {"--frames", "run_frames"},     {"--input", "input"},
            {"--read", "read"},       {"--media", "media"},           {"--poke", "poke"},
            {"--regs", "regs"},       {"--color", "color"}};
        if (const auto it = valued.find(args[i]); it != valued.end())
        {
            if (i + 1 >= args.size())
            {
                session.SendResponse("Error: " + args[i] + " needs a value" + NEWLINE);
                return;
            }
            options[it->second] = args[++i];
        }
        else if (args[i] == "--pin" || args[i] == "--unpin")
            options["pinned"] = args[i] == "--pin" ? "true" : "false";
        else if (args[i] == "--force")
            options["force"] = "true";
        else if (args[i] == "--return")
            options["go_back"] = "true";
        else if (args[i] == "--apply")
            options["dry_run"] = "false";
        else if (args[i].rfind("--", 0) == 0)
        {
            session.SendResponse("Error: unknown option " + args[i] + NEWLINE);
            return;
        }
        else
            positional.push_back(args[i]);
    }
    auto run = [&](const char* verb) {
        const ttd::TTDReply reply = ttd::TTDControl(context).Execute({verb, options});
        if (!reply.Ok())
        {
            session.SendResponse("Error: " + reply.message + NEWLINE);
            return;
        }
        const StateNode* text = reply.body.find("text");
        std::string out = text ? text->s : std::string();
        // A page of a longer list says how much is left
        const StateNode* total = reply.body.find("total");
        const StateNode* list = reply.body.find("branches");
        if (total && list && static_cast<uint64_t>(total->i) > list->size())
            out += std::to_string(list->size()) + " of " + std::to_string(total->i) +
                   " branches shown (--offset N --limit N pages on)\n";
        if (!out.empty() && out.back() != '\n')
            out += "\n";
        session.SendResponse(out);
    };
    auto needsBranch = [&](const char* usage) {
        if (!positional.empty())
        {
            options["branch"] = positional[0];
            return true;
        }
        session.SendResponse(std::string("Error: Missing branch argument (an id, a GUID or a name)") + NEWLINE +
                             "Usage: " + usage + NEWLINE);
        return false;
    };

    if (action == "list" || action == "ls")
    {
        run("branches");
        return;
    }

    // The branch left last (repeated calls walk further back); the next / previous branch at the nearest fork
    if (action == "back" || action == "prev" || action == "previous")
    {
        options["to"] = "previous";
        run("branch-switch");
        return;
    }
    if (action == "sibling" || action == "sib")
    {
        const std::string dir = positional.empty() ? std::string("next") : positional[0];
        if (dir != "next" && dir != "prev")
        {
            session.SendResponse(std::string("Error: Usage: ttd branch sibling [next|prev]") + NEWLINE);
            return;
        }
        options["to"] = dir == "next" ? "next_sibling" : "prev_sibling";
        run("branch-switch");
        return;
    }

    if (action == "switch" || action == "sw" || action == "checkout")
    {
        if (!needsBranch("ttd branch switch <branch> [frame] [tinframe]"))
            return;
        // Optional position on the branch; omitted: the branch's end
        if (positional.size() > 1)
        {
            options["frame"] = positional[1];
            options["tinframe"] = positional.size() > 2 ? positional[2] : "0";
        }
        run("branch-switch");
        return;
    }

    if (action == "update" || action == "edit" || action == "note")
    {
        if (!needsBranch("ttd branch update <branch> [--name N] [--note TEXT] [--tags a,b] [--add-tags a] "
                         "[--remove-tags a] [--pin|--unpin] [--color 0..31|none]"))
            return;
        run("branch-update");
        return;
    }

    if (action == "del" || action == "delete" || action == "remove" || action == "rm")
    {
        if (!needsBranch("ttd branch del <branch> [--force]"))
            return;
        run("branch-delete");
        return;
    }

    if (action == "info" || action == "show")
    {
        if (!needsBranch("ttd branch info <branch>"))
            return;
        run("branch-info");
        return;
    }

    if (action == "create" || action == "new" || action == "fork")
    {
        // The positional argument is the new branch's name; --on names the branch whose lineage holds the moment
        if (!positional.empty())
            options["name"] = positional[0];
        // --pin makes the new branch pinned (the list's --pinned filter has no meaning here)
        run("branch-create");
        return;
    }

    if (action == "prune")
    {
        run("branch-prune");
        return;
    }

    session.SendResponse(std::string("Error: Unknown branch action '") + action + "'" + NEWLINE +
                         "Usage: ttd branch [list|info|create|switch|back|sibling|update|del|prune]" + NEWLINE);
}

void CLIProcessor::HandleTTDStepBack(const ClientSession& session, EmulatorContext* context)
{
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"step-back", {}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    if (reply.body.find("stepped")->b)
    {
        std::stringstream ss;
        ss << "TTD: Stepped back to (frame=" << reply.body.find("frame")->i << ", tInFrame=" << reply.body.find("tinframe")->i
           << ")" << NEWLINE << FormatCheck(reply.body);
        session.SendResponse(ss.str());
    }
    else
    {
        session.SendResponse(std::string("TTD: Cannot step back (at or before first captured frame)") + NEWLINE);
    }
}

void CLIProcessor::HandleTTDStepForward(const ClientSession& session, EmulatorContext* context)
{
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"step-forward", {}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    if (reply.body.find("stepped")->b)
    {
        std::stringstream ss;
        ss << "TTD: Stepped forward to (frame=" << reply.body.find("frame")->i << ", tInFrame=" << reply.body.find("tinframe")->i
           << ")" << NEWLINE << FormatCheck(reply.body);
        session.SendResponse(ss.str());
    }
    else
    {
        session.SendResponse(std::string("TTD: Cannot step forward (at or beyond last captured frame)") + NEWLINE);
    }
}

void CLIProcessor::HandleTTDResume(const ClientSession& session, EmulatorContext* context,
                                    const std::vector<std::string>& args)
{
    // ttd resume [frame [tinframe]] [media=ask|empty|keep]: what happens to a medium that cannot go back there
    std::map<std::string, std::string> options;
    std::vector<std::string> position;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (args[i].rfind("media=", 0) == 0)
            options["media"] = args[i].substr(6);
        else
            position.push_back(args[i]);
    }
    if (!position.empty())
    {
        options["frame"] = position[0];
        options["tinframe"] = position.size() > 1 ? position[1] : "0";
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"resume", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    // The media that could not go back to the cut point, with the decision taken (or wanted)
    auto listMedia = [&]() {
        const StateNode* media = reply.body.find("media");
        if (!media)
            return;
        for (const StateNode& item : media->items)
        {
            const StateNode* decision = item.find("decision");
            const StateNode* error = item.find("error");
            session.SendResponse("  " + item.find("slot")->s + ": " + item.find("reason")->s +
                                 (decision ? " -> " + decision->s : std::string()) +
                                 (error ? " (" + error->s + ")" : std::string()) + NEWLINE);
        }
    };
    if (const StateNode* needs = reply.body.find("needs_decision"); needs && needs->b)
    {
        session.SendResponse(std::string("TTD: These media cannot go back there; resume with media=empty or "
                                         "media=keep:") + NEWLINE);
        listMedia();
        return;
    }
    if (reply.body.find("resumed")->b)
    {
        std::stringstream ss;
        ss << "TTD: Resumed recording from (frame=" << reply.body.find("frame")->i
           << ", tInFrame=" << reply.body.find("tinframe")->i << ")" << NEWLINE;
        session.SendResponse(ss.str());
        listMedia();
    }
    else
    {
        session.SendResponse(std::string("TTD: Cannot resume (invalid state or out of bounds)") + NEWLINE);
    }
}

void CLIProcessor::HandleTTDPosition(const ClientSession& session, EmulatorContext* context)
{
    // The position verb every surface answers from (the live position and the published cursor: never parks)
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"position", {}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    auto number = [&reply](const char* object, const char* key) -> int64_t {
        const StateNode* node = object ? reply.body.find(object) : &reply.body;
        const StateNode* value = node ? node->find(key) : nullptr;
        return value ? value->i : 0;
    };
    const StateNode* history = reply.body.find("history");
    const StateNode* paused = reply.body.find("paused");
    const StateNode* fps = reply.body.find("fps");
    const StateNode* state = reply.body.find("state");

    std::stringstream ss;
    ss << "TTD Position" << NEWLINE;
    ss << "============" << NEWLINE;
    ss << "  Current: (frame=" << number("current", "frame") << ", tInFrame=" << number("current", "tinframe") << ")"
       << NEWLINE;
    ss << "  End:     (frame=" << number("session_end", "frame") << ", tInFrame=" << number("session_end", "tinframe")
       << ")" << NEWLINE;
    if (history && history->b)
        ss << "  First:   frame=" << number(nullptr, "first_frame") << NEWLINE;
    ss << "  State:   " << (state ? state->s : std::string("?")) << (paused && paused->b ? ", paused" : "")
       << NEWLINE;
    if (fps)
        ss << "  Fps:     " << fps->d << NEWLINE;
    if (const StateNode* cards = reply.body.find("cards"))
        for (const StateNode& card : cards->items)
            ss << CliTTDCards::FormatCardLine(card, NEWLINE);

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDMarkers(const ClientSession& session, EmulatorContext* context)
{
    const ttd::TTDSessionView view(context);
    const ttd::TTDSessionView* mgr = &view;
    const ttd::TTDExternalEventJournal& journal = mgr->GetExternalEvents();

    std::stringstream ss;
    ss << "TTD External-Event Markers (" << journal.Size() << " total)" << NEWLINE;
    ss << "=============================================" << NEWLINE;

    if (journal.Size() == 0)
    {
        ss << "  (none)" << NEWLINE;
    }
    else
    {
        const auto events = journal.SnapshotEvents();
        for (size_t i = 0; i < events.size(); ++i)
        {
            const auto& e = events[i];
            ss << "  [" << i << "] frame=" << e.time.frame
               << " tInFrame=" << e.time.tInFrame
               << " kind=" << ttd::TTDExternalEventKindToString(e.kind)
               << " reason=\"" << e.reason << "\"" << NEWLINE;
        }
    }

    session.SendResponse(ss.str());
}

// -------------------------------------------------------------------------
// Phase 4 — Reverse-search + dump + instruction-step handlers
// -------------------------------------------------------------------------

void CLIProcessor::HandleTTDDump(const ClientSession& session, EmulatorContext* context,
                                  const std::vector<std::string>& args)
{
    // ttd dump <path> [--lineage]: the flag may stand before or after the path
    std::string path;
    bool lineage = false;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "--lineage")
            lineage = true;
        else if (args[i].rfind("--", 0) == 0)
        {
            session.SendResponse("Error: unknown option " + args[i] + NEWLINE);
            return;
        }
        else if (path.empty())
            path = args[i];
    }
    if (path.empty())
    {
        session.SendResponse(std::string("Error: Missing path argument") + NEWLINE + "Usage: ttd dump <path> [--lineage]" +
                             NEWLINE);
        return;
    }
    std::map<std::string, std::string> options{{"path", path}};
    if (lineage)
        options["lineage"] = "true";
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"dump", options});
    if (!reply.Ok())
    {
        session.SendResponse(std::string(reply.message.rfind("Cannot open", 0) == 0 ? "Error: " : "TTD: Dump failed: ") +
                             reply.message + NEWLINE);
        return;
    }
    std::stringstream ss;
    ss << "TTD: Session dumped to '" << path << "' (" << reply.body.find("bytes")->i << " bytes"
       << (lineage ? ", the active lineage only" : "") << ")" << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDLoad(const ClientSession& session, EmulatorContext* context,
                                 const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Error: Missing path argument") + NEWLINE + "Usage: ttd load <path>" + NEWLINE);
        return;
    }
    const std::string& path = args[1];
    // The most common failure is a model mismatch: a session only restores into an
    // instance of the model it was recorded on
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"load", {{"path", path}}});
    if (!reply.Ok())
    {
        session.SendResponse(std::string(reply.message.rfind("Cannot open", 0) == 0 ? "Error: " : "TTD: Load failed: ") +
                             reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::stringstream ss;
    ss << "TTD: Session loaded from '" << path << "' (" << b.find("checkpoint_count")->i << " checkpoints, frames "
       << b.find("session_start_frame")->i << ".." << b.find("current_end_frame")->i << ")" << NEWLINE
       << "     Session is idle - use 'ttd seek' to position the emulator." << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDExportClip(const ClientSession& session, EmulatorContext* context,
                                       const std::vector<std::string>& args)
{
    // ttd export-clip <from> <to> <dir | a .gif / .mp4 / .mkv / .webm / .mov / .avi file> [--chunk N]
    std::vector<std::string> positional;
    std::map<std::string, std::string> options;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "--chunk" && i + 1 < args.size())
            options["chunk"] = args[++i];
        else
            positional.push_back(args[i]);
    }
    if (positional.size() != 3)
    {
        session.SendResponse(std::string("Error: Missing arguments") + NEWLINE +
                             "Usage: ttd export-clip <from-frame> <to-frame> <dir | file.gif / .mp4 / ...> [--chunk N]" + NEWLINE);
        return;
    }
    options["from"] = positional[0];
    options["to"] = positional[1];
    options["path"] = positional[2];
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"export-clip", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::stringstream ss;
    ss << "TTD: Clip written to '" << b.find("path")->s << "': " << b.find("frames")->i << " frame(s), "
       << b.find("width")->i << "x" << b.find("height")->i << ", " << b.find("bytes")->i << " bytes"
       << (b.find("planeb")->b ? ", plane B included" : "") << " in " << b.find("seconds")->d << " s" << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDPortEvents(const ClientSession& session, EmulatorContext* context,
                                        const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Usage: ttd port-events <event> [arg] [option=value ...]  (ttd help)") +
                             NEWLINE);
        return;
    }

    // args[1] is the event; an argument without '=' after it is the event's
    // argument (a key name, an AY register); the rest are option=value
    std::map<std::string, std::string> options{{"event", args[1]}};
    size_t next = 2;
    if (args.size() > 2 && args[2].find('=') == std::string::npos)
        options["arg"] = args[next++];
    for (; next < args.size(); ++next)
    {
        const size_t eq = args[next].find('=');
        if (eq == std::string::npos)
        {
            session.SendResponse("Error: expected option=value, got '" + args[next] + "'" + NEWLINE);
            return;
        }
        options[args[next].substr(0, eq)] = args[next].substr(eq + 1);
    }

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"port-events", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::stringstream ss;
    ss << b.find("count")->i << " hit(s)" << (b.find("truncated")->b ? " (more than the limit)" : "") << ", "
       << b.find("scanned")->i << (b.find("direction")->s == "in" ? " IN" : " OUT") << " record(s) scanned" << NEWLINE;
    for (const StateNode& h : b.find("hits")->items)
    {
        ss << "  frame " << h.find("frame")->i << " t " << h.find("tinframe")->i << "  PC #" << std::hex
           << std::uppercase << std::setw(4) << std::setfill('0') << h.find("pc")->i << "  port #" << std::setw(4)
           << h.find("port")->i << "  value #" << std::setw(2) << h.find("value")->i << std::dec << std::setfill(' ');
        if (const StateNode* r = h.find("ay_register"))
            ss << "  R" << r->i;
        if (const StateNode* rows = h.find("rows"))
        {
            ss << "  rows #" << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << rows->i << std::dec
               << std::setfill(' ');
            std::string keys;
            for (const StateNode& k : h.find("keys")->items)
                keys += (keys.empty() ? "" : "+") + k.s;
            if (!keys.empty())
                ss << "  keys " << keys;
        }
        if (const StateNode* what = h.find("what"))
            ss << "  - " << what->s;
        if (const StateNode* regs = h.find("registers"))
        {
            ss << std::hex << std::uppercase << std::setfill('0');
            for (const char* name : {"hl", "de", "bc", "sp"})
                ss << "  " << static_cast<char>(std::toupper(name[0])) << static_cast<char>(std::toupper(name[1]))
                   << " #" << std::setw(4) << regs->find(name)->i;
            ss << "  (SP) #" << std::setw(4) << h.find("stack_top")->i << std::dec << std::setfill(' ');
        }
        else if (const StateNode* err = h.find("context_error"))
            ss << "  (no context: " << err->s << ")";
        ss << NEWLINE;
    }
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDFindLast(const ClientSession& session, EmulatorContext* context,
                                      const std::vector<std::string>& args)
{
    // --key value pairs from args[1..]; the verb checks every value
    static const std::map<std::string, std::string> flags = {
        {"--addr", "addr"},       {"--addr-from", "addr_from"},   {"--addr-to", "addr_to"},
        {"--access", "access"},   {"--value", "value"},           {"--pc-from", "pc_from"},
        {"--pc-to", "pc_to"},     {"--phys-page", "phys_page"},   {"--before-frame", "before_frame"},
        {"--before-tin", "before_tin"}, {"--space", "space"},   {"--before", "before"},
        {"--from-frame", "from_frame"}, {"--limit", "limit"}};
    std::map<std::string, std::string> options;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (args[i] == "--all")
            options["all"] = "true";   // the hit list, newest first
        else if (args[i] == "--changes-only")
            options["changes_only"] = "true";   // writes that changed the byte
        else if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
    }
    // --before-tin alone: T-state of frame 0, as before
    if (options.count("before_tin") && !options.count("before_frame"))
        options["before_frame"] = "0";

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"find-last", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE +
                             (reply.error == ttd::TTDControlError::BadRequest
                                  ? std::string("Usage: ttd find-last [--addr <A> | --addr-from <F> --addr-to <T>] "
                                                "[--access write|read|execute|io] [--value V] [--pc-from X] [--pc-to Y] "
                                                "[--phys-page P|rom] [--space ram|vram|cache] [--before-frame F] [--before-tin T] "
                                                "[--before T] [--from-frame F] [--all] [--changes-only] [--limit N]") +
                                        NEWLINE
                                  : std::string()));
        return;
    }

    const StateNode& b = reply.body;
    std::stringstream ss;
    if (const StateNode* hits = b.find("hits"))
    {
        // --all: the list, newest first
        ss << "TTD: " << b.find("count")->i << " match(es), newest first" << NEWLINE;
        for (const StateNode& h : hits->items)
        {
            ss << "  frame " << h.find("frame")->i << " t " << h.find("tinframe")->i << "  " << h.find("access")->s
               << "  PC #" << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << h.find("pc")->i
               << "  value #" << std::setw(2) << h.find("value")->i;
            if (const StateNode* old = h.find("old_value"); old && old->kind != StateNode::Kind::Null)
                ss << " (was #" << std::setw(2) << old->i << ")";
            if (const StateNode* addr = h.find("addr"))
                ss << "  addr #" << std::setw(4) << addr->i;
            else if (const StateNode* offset = h.find("offset"))
                ss << "  " << h.find("space")->s << " #" << std::setw(5) << offset->i;
            ss << std::dec << std::setfill(' ');
            if (h.find("phys_page")->kind != StateNode::Kind::Null)
                ss << "  page " << h.find("phys_page")->i;
            ss << NEWLINE;
        }
        if (b.find("truncated")->b)
            ss << "More: --before " << b.find("next_before")->i << NEWLINE;
        if (b.find("blocked"))
            ss << "Stopped at the marker at frame=" << b.find("marker_frame")->i << " tInFrame=" << b.find("marker_tinframe")->i
               << " (" << b.find("marker_reason")->s << ")" << NEWLINE;
    }
    else if (b.find("found")->b)
    {
        ss << "TTD: Match found" << NEWLINE;
        ss << "  Frame:    " << b.find("frame")->i << NEWLINE;
        ss << "  tInFrame: " << b.find("tinframe")->i << NEWLINE;
        ss << "  PC:       0x" << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << b.find("pc")->i
           << NEWLINE;
        ss << "  Value:    0x" << std::setw(2) << b.find("value")->i << NEWLINE;
        if (const StateNode* old = b.find("old_value"); old && old->kind != StateNode::Kind::Null)
            ss << "  Was:      0x" << std::setw(2) << old->i << NEWLINE;
        ss << "  PhysPage: " << std::dec;
        const StateNode* offset = b.find("offset");   // --space vram / cache: the offset in that memory
        if (offset)
            ss << "none (" << b.find("space")->s << ")" << NEWLINE;
        else if (b.find("phys_page")->kind == StateNode::Kind::Null)
            ss << "none (ROM / no RAM page)" << NEWLINE;
        else
            ss << b.find("phys_page")->i << NEWLINE;
        if (offset)
            ss << "  Offset:   " << b.find("space")->s << " 0x" << std::hex << std::uppercase << std::setw(5) << offset->i
               << std::dec << NEWLINE;
        ss << "  Access:   " << b.find("access")->s << NEWLINE;
    }
    else if (b.find("blocked"))
    {
        ss << "TTD: Search blocked by external-event marker" << NEWLINE;
        ss << "  Marker at frame=" << b.find("marker_frame")->i << " tInFrame=" << b.find("marker_tinframe")->i
           << NEWLINE;
        ss << "  Kind: " << b.find("marker_kind")->s << NEWLINE;
        ss << "  Reason: " << b.find("marker_reason")->s << NEWLINE;
    }
    else
    {
        ss << "TTD: No match found" << NEWLINE;
    }
    ss << FormatSearchWindow(b);
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDStepInstruction(const ClientSession& session, EmulatorContext* context,
                                             const std::vector<std::string>& argsIn)
{
    std::vector<std::string> args = argsIn;
    const std::string cardCpu = CliTTDCards::TakeCpuFlag(args);
    // Determine direction from subcommand or explicit arg.
    bool forward = false;
    if (!args.empty())
    {
        const std::string& sub = args[0];
        if (sub == "si-forward")
            forward = true;
        else if (sub == "si-back")
            forward = false;
        else if (args.size() > 1 && (args[1] == "forward" || args[1] == "fwd"))
            forward = true;
    }
    if (!cardCpu.empty())
    {
        // `ttd si-back --cpu gs [--count N]`: N card instructions (the main CPU follows by replay)
        std::map<std::string, std::string> options{{"cpu", cardCpu}, {"dir", forward ? "forward" : "back"}};
        for (size_t i = 1; i < args.size(); ++i)
            if (args[i] == "--count" && i + 1 < args.size())
                options["count"] = args[i + 1];
            else if (args[i] == "--over" || args[i] == "--out")
                options["kind"] = args[i].substr(2);   // `ttd si-forward --cpu gs --over`: a card step over in the past
            else if (args[i] == "--to" && i + 1 < args.size())
            {
                // `ttd si-forward --cpu gs --to 0x8000`: the card's run to the cursor in the past
                options["kind"] = "to";
                options["pc"] = args[++i];
            }
            else if (args[i] == "--max-frames" && i + 1 < args.size())
                options["max_frames"] = args[++i];
        session.SendResponse(CliTTDCards::FormatCardMove(ttd::TTDControl(context).Execute({"step-instruction", options}), NEWLINE));
        return;
    }

    const ttd::TTDReply reply =
        ttd::TTDControl(context).Execute({"step-instruction", {{"dir", forward ? "forward" : "back"}}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    if (reply.body.find("stepped")->b)
    {
        std::stringstream ss;
        ss << "TTD: Stepped " << (forward ? "forward" : "back") << " to (frame=" << reply.body.find("frame")->i
           << ", tInFrame=" << reply.body.find("tinframe")->i << ")" << NEWLINE << FormatCheck(reply.body);
        session.SendResponse(ss.str());
    }
    else
    {
        session.SendResponse(std::string("TTD: Cannot step ") +
                             (forward ? "forward (at session end)" : "back (at session start)") + NEWLINE);
    }
}

void CLIProcessor::HandleTTDReverseStep(const ClientSession& session, EmulatorContext* context,
                                          const std::vector<std::string>& args)
{
    // --count N, --tstates T or --scanlines L; none: one instruction
    std::map<std::string, std::string> options;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const std::string& tok = args[i];
        if (tok == "--count" && i + 1 < args.size())
            options["count"] = args[++i];
        else if (tok == "--tstates" && i + 1 < args.size())
            options["tstates"] = args[++i];
        else if (tok == "--scanlines" && i + 1 < args.size())
            options["scanlines"] = args[++i];
        else if (tok == "--cpu" && i + 1 < args.size())
            options["cpu"] = args[++i];
    }
    if (!options.count("tstates") && !options.count("scanlines") && !options.count("count"))
        options["count"] = "1";
    if (const auto cpu = options.find("cpu"); cpu != options.end())
    {
        std::string lower = cpu->second;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "main")
            options.erase(cpu);
        else
        {
            // `ttd reverse-step --cpu gs [--count N]`: N card instructions back
            session.SendResponse(CliTTDCards::FormatCardMove(ttd::TTDControl(context).Execute({"reverse-step", options}), NEWLINE));
            return;
        }
    }

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"reverse-step", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    if (reply.body.find("reached")->b)
    {
        std::stringstream ss;
        if (options.count("tstates"))
            ss << "TTD: Stepped back " << options["tstates"] << " t-states to ";
        else if (options.count("scanlines"))
            ss << "TTD: Stepped back " << options["scanlines"] << " scanline" << (options["scanlines"] == "1" ? "" : "s")
               << " to ";
        else
            ss << "TTD: Stepped back " << options["count"] << " instruction" << (options["count"] == "1" ? "" : "s")
               << " to ";
        ss << "(frame=" << reply.body.find("frame")->i << ", tInFrame=" << reply.body.find("tinframe")->i << ")"
           << NEWLINE << FormatCheck(reply.body);
        session.SendResponse(ss.str());
    }
    else
    {
        session.SendResponse(std::string("TTD: Reverse-step failed (at session start or out of history)") + NEWLINE);
    }
}

void CLIProcessor::HandleTTDReverseStepOver(const ClientSession& session, EmulatorContext* context,
                                            const std::vector<std::string>& argsIn)
{
    // `ttd reverse-step-over --cpu gs`: the card CPU's step over back (the main CPU follows by replay)
    std::vector<std::string> args = argsIn;
    if (const std::string cpu = CliTTDCards::TakeCpuFlag(args); !cpu.empty())
    {
        session.SendResponse(CliTTDCards::FormatCardMove(
            ttd::TTDControl(context).Execute({"reverse-step-over", {{"cpu", cpu}}}), NEWLINE));
        return;
    }
    if (args.size() > 1)
    {
        session.SendResponse("Usage: ttd reverse-step-over [--cpu gs|neogs|ms|multisound]" + std::string(NEWLINE));
        return;
    }
    // Back over a routine when the instruction before is its return, else one instruction back
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"reverse-step-over", {}});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::stringstream ss;
    ss << "TTD: " << reply.body.find("text")->s;
    if (reply.body.find("stepped")->b)
        ss << " (frame=" << reply.body.find("frame")->i << ", tInFrame=" << reply.body.find("tinframe")->i << ")";
    ss << NEWLINE << FormatCheck(reply.body);
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDReverseContinue(const ClientSession& session, EmulatorContext* context,
                                             const std::vector<std::string>& argsIn)
{
    // `ttd reverse-continue --cpu gs [--max-frames N]`: back to the card CPU's previous breakpoint hit (its own
    // breakpoints: bp ... --cpu gs)
    std::vector<std::string> args = argsIn;
    if (const std::string cpu = CliTTDCards::TakeCpuFlag(args); !cpu.empty())
    {
        std::map<std::string, std::string> options{{"cpu", cpu}};
        for (size_t i = 1; i + 1 < args.size(); ++i)
            if (args[i] == "--max-frames")
                options["max_frames"] = args[i + 1];
        session.SendResponse(CliTTDCards::FormatCardMove(ttd::TTDControl(context).Execute({"reverse-continue", options}), NEWLINE));
        return;
    }

    // One or more --pc <V> arguments, then the page, bounds and the --all list
    static const std::map<std::string, std::string> flags = {
        {"--phys-page", "phys_page"},   {"--before-frame", "before_frame"}, {"--before-tin", "before_tin"},
        {"--before", "before"},         {"--from-frame", "from_frame"},     {"--limit", "limit"}};
    std::map<std::string, std::string> options;
    std::string pcs;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (args[i] == "--pc" && i + 1 < args.size())
            pcs += (pcs.empty() ? "" : ",") + args[++i];
        else if (args[i] == "--all")
            options["all"] = "true";
        else if (args[i] == "--first-per-pc")
            options["first_per_pc"] = "true";   // the list, each PC's newest hit only
        else if (args[i] == "--condition" && i + 1 < args.size())
        {
            // Only hits where it holds: the rest of the line is the condition (it may hold spaces)
            std::string condition;
            while (++i < args.size())
                condition += (condition.empty() ? "" : " ") + args[i];
            options["condition"] = condition;
        }
        else if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
    }
    if (pcs.empty())
    {
        session.SendResponse(std::string("Error: --pc is required (at least one)") + NEWLINE +
                             "Usage: ttd reverse-continue --pc <A> [--pc <B> ...] [--phys-page P|rom] [--all | --first-per-pc] [--limit N] "
                             "[--before-frame F [--before-tin T] | --before T] [--from-frame F] [--condition <expression>]" + NEWLINE);
        return;
    }
    options["pcs"] = pcs;

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"reverse-continue", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::stringstream ss;
    if (const StateNode* hits = b.find("hits"))
    {
        // --all: every hit, newest first; the machine did not move
        ss << "TTD: " << b.find("count")->i << " PC hit(s), newest first" << NEWLINE;
        for (const StateNode& h : hits->items)
        {
            ss << "  frame " << h.find("frame")->i << " t " << h.find("tinframe")->i << "  PC #" << std::hex
               << std::uppercase << std::setfill('0') << std::setw(4) << h.find("pc")->i << std::dec << std::setfill(' ')
               << "  page ";
            const StateNode* page = h.find("phys_page");   // a number, or "rom" (the page-less bucket)
            if (page->kind == StateNode::Kind::String)
                ss << page->s;
            else
                ss << page->i;
            ss << NEWLINE;
        }
        if (b.find("truncated")->b)
            ss << "More: --before " << b.find("next_before")->i << NEWLINE;
        if (const StateNode* m = b.find("blocked_by_marker"))
            ss << "Stopped at the marker at (frame=" << m->find("frame")->i << ", tInFrame=" << m->find("tinframe")->i
               << "): " << m->find("reason")->s << NEWLINE;
    }
    else if (b.find("matched")->b)
    {
        ss << "TTD: Reverse-continue hit PC=0x" << std::hex << std::uppercase << std::setfill('0') << std::setw(4)
           << b.find("pc")->i << std::dec << " at (frame=" << b.find("frame")->i
           << ", tInFrame=" << b.find("tinframe")->i << ")" << NEWLINE;
    }
    else if (const StateNode* m = b.find("blocked_by_marker"))
    {
        ss << "TTD: Reverse-continue blocked by marker at (frame=" << m->find("frame")->i
           << ", tInFrame=" << m->find("tinframe")->i << ")" << NEWLINE;
        ss << "  Kind: " << m->find("kind")->s << NEWLINE;
        ss << "  Reason: " << m->find("reason")->s << NEWLINE;
    }
    else
    {
        ss << "TTD: Reverse-continue found no match (reached session start)" << NEWLINE;
    }
    ss << FormatSearchWindow(b) << FormatCheck(b);
    session.SendResponse(ss.str());
}

/// `ttd probe-frames <kind> <address> [--end A] [--page N] [--port-mask M] [--if "COND"]` or `--probes JSON`, with
/// `[--from-frame F] [--to-frame F] [--limit N]`: the frames a game profile's probes fired in (a replay of the window)
void CLIProcessor::HandleTTDProbeFrames(const ClientSession& session, EmulatorContext* context,
                                        const std::vector<std::string>& args)
{
    static const std::map<std::string, std::string> flags = {
        {"--end", "end"},           {"--page", "page"},         {"--port-mask", "port_mask"}, {"--if", "if"},
        {"--probes", "probes"},     {"--from-frame", "from_frame"}, {"--to-frame", "to_frame"}, {"--limit", "limit"}};
    std::map<std::string, std::string> options;
    std::vector<std::string> positional;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
        else
            positional.push_back(args[i]);
    }
    if (positional.size() >= 1)
        options["probe"] = positional[0];
    if (positional.size() >= 2)
        options["address"] = positional[1];
    if (!options.count("probes") && positional.size() != 2)
    {
        session.SendResponse(std::string("Usage: ttd probe-frames <exec|read|write|port-in|port-out> <address> [--end A] "
                                         "[--page N] [--port-mask M] [--if \"COND\"] | --probes '[{...}]' "
                                         "[--from-frame F] [--to-frame F] [--limit N]") + NEWLINE);
        return;
    }

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"probe-frames", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::stringstream ss;
    ss << "Frames " << b.find("from_frame")->i << ".." << b.find("to_frame")->i << ": " << b.find("replayed_frames")->i
       << " replayed, " << b.find("pruned_frames")->i << " pruned by the coverage index";
    if (const StateNode* barriers = b.find("barrier_frames"); barriers && !barriers->items.empty())
        ss << ", " << barriers->items.size() << " behind a replay barrier (not searched)";
    ss << NEWLINE;
    for (const StateNode& probe : b.find("probes")->items)
    {
        ss << "  " << probe.find("probe")->s << " " << probe.find("address")->s;
        if (const StateNode* end = probe.find("end"))
            ss << ".." << end->s;
        if (const StateNode* page = probe.find("page"))
            ss << " page=" << page->i;
        if (const StateNode* mask = probe.find("port_mask"))
            ss << " mask=" << mask->s;
        if (const StateNode* cond = probe.find("if"))
            ss << " if " << cond->s;
        if (const StateNode* error = probe.find("error"))
        {
            ss << ": not armed (" << error->s << ")" << NEWLINE;
            continue;
        }
        ss << ": " << probe.find("frame_count")->i << " frames, " << probe.find("hit_count")->i << " hits";
        const std::vector<StateNode>& frames = probe.find("frames")->items;
        const std::vector<StateNode>& hits = probe.find("hits")->items;
        if (!frames.empty())
            ss << ":";
        for (size_t i = 0; i < frames.size(); ++i)
            ss << " " << frames[i].i << (hits[i].i > 1 ? "x" + std::to_string(hits[i].i) : "");
        if (probe.find("truncated")->b)
            ss << " ...";
        ss << NEWLINE;
    }
    if (const StateNode* next = b.find("next_from_frame"))
        ss << "More: --from-frame " << next->i << NEWLINE;
    session.SendResponse(ss.str());
}

/// `ttd cause <addr>[:page] | <reg> [--frame F [--tin T]] [--depth N] [--links N] [--frames N] [--flags]`: the cause
/// chain of a memory byte or a register, one line per link
void CLIProcessor::HandleTTDCauseChain(const ClientSession& session, EmulatorContext* context,
                                       const std::vector<std::string>& args)
{
    static const std::map<std::string, std::string> flags = {{"--frame", "frame"},     {"--tin", "tinframe"},
                                                             {"--depth", "depth"},     {"--links", "max_links"},
                                                             {"--frames", "max_frames"}};
    const std::string usage = std::string("Usage: ttd cause <addr>[:page] | <reg> [--frame F [--tin T]] [--depth N] "
                                          "[--links N] [--frames N] [--flags]") + NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
        else if (args[i] == "--flags")
            options["flags"] = "true";
        else if (i == 1 && !args[i].empty() && args[i][0] != '-')
        {
            std::vector<ttd::TTDCauseReg> regs;
            if (ttd::TTDCauseRegsByName(args[i], regs))
                options["reg"] = args[i];
            else if (const size_t colon = args[i].find(':'); colon != std::string::npos)
            {
                options["addr"] = args[i].substr(0, colon);
                options["phys_page"] = args[i].substr(colon + 1);
            }
            else
                options["addr"] = args[i];
        }
        else
        {
            session.SendResponse(usage);
            return;
        }
    }
    if (!options.count("reg") && !options.count("addr"))
    {
        session.SendResponse(usage);
        return;
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"cause-chain", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd bt [F[+T]] [--depth N] [--slots N]`: the call stack at a moment, one line per frame
void CLIProcessor::HandleTTDBacktrace(const ClientSession& session, EmulatorContext* context,
                                      const std::vector<std::string>& args)
{
    static const std::map<std::string, std::string> flags = {{"--depth", "max_depth"}, {"--slots", "max_slots"}};
    const std::string usage = std::string("Usage: ttd bt [F[+T]] [--depth N] [--slots N]") + NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
        else if (i == 1 && !args[i].empty() && args[i][0] != '-')
        {
            const size_t plus = args[i].find('+');
            options["frame"] = args[i].substr(0, plus);
            if (plus != std::string::npos)
                options["tinframe"] = args[i].substr(plus + 1);
        }
        else
        {
            session.SendResponse(usage);
            return;
        }
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"backtrace", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out + NEWLINE);
}

/// `ttd event <kind> ... [--last] [--from F] [--to F] [--limit N]`: the first (or last) moments an event happened,
/// one line per hit (find event)
void CLIProcessor::HandleTTDFindEvent(const ClientSession& session, EmulatorContext* context,
                                      const std::vector<std::string>& args)
{
    const std::string usage =
        std::string("Usage: ttd event mem <addr>[:page] [cond [V|B]] [--size 2] [--exact] | screen [PERCENT|cleared] | "
                    "exec <addr>[-<to>][:page] | port <in|out> <port> [value V] [--mask M] [--value-mask M] | "
                    "border [COLOUR] | key [KEY] [--released];  [--last] [--from F] [--to F] [--limit N]") +
        NEWLINE;
    if (args.size() < 2)
    {
        session.SendResponse(usage);
        return;
    }
    static const std::map<std::string, std::string> flags = {{"--from", "from_frame"},  {"--to", "to_frame"},
                                                             {"--limit", "limit"},      {"--size", "size"},
                                                             {"--mask", "port_mask"},   {"--value-mask", "value_mask"},
                                                             {"--max-frames", "max_frames"}};
    const std::string kind = args[1];
    std::map<std::string, std::string> options = {{"text", "true"}, {"kind", kind}};
    std::vector<std::string> words;
    for (size_t i = 2; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
        else if (args[i] == "--last")
            options["order"] = "last";
        else if (args[i] == "--exact")
            options["exact"] = "true";
        else if (args[i] == "--released")
            options["pressed"] = "false";
        else if (!args[i].empty() && args[i][0] == '-' && args[i].size() > 1 && !std::isdigit(static_cast<unsigned char>(args[i][1])))
        {
            session.SendResponse(usage);
            return;
        }
        else
            words.push_back(args[i]);
    }
    auto addrPage = [&](std::string a) {
        if (const size_t colon = a.find(':'); colon != std::string::npos)
        {
            options["phys_page"] = a.substr(colon + 1);
            a = a.substr(0, colon);
        }
        if (const size_t dash = a.find('-'); kind == "exec" && dash != std::string::npos && dash > 0)
        {
            options["addr_to"] = a.substr(dash + 1);
            a = a.substr(0, dash);
        }
        options["addr"] = a;
    };
    bool ok = true;
    if (kind == "mem")
    {
        ok = !words.empty() && words.size() <= 3;
        if (ok)
        {
            addrPage(words[0]);
            if (words.size() >= 2)
                options["cond"] = words[1];
            if (words.size() == 3)
                options[words[1].rfind("bit_", 0) == 0 ? "bit" : "value"] = words[2];
        }
    }
    else if (kind == "screen")
    {
        ok = words.size() <= 1;
        if (ok && words.size() == 1)
        {
            if (words[0] == "cleared" || words[0] == "change")
                options["cond"] = words[0];
            else
                options["min_changed"] = words[0];
        }
    }
    else if (kind == "exec")
    {
        ok = words.size() == 1;
        if (ok)
            addrPage(words[0]);
    }
    else if (kind == "port")
    {
        ok = words.size() == 2 || (words.size() == 4 && words[2] == "value");
        if (ok)
        {
            options["dir"] = words[0];
            options["port"] = words[1];
            if (words.size() == 4)
                options["value"] = words[3];
        }
    }
    else if (kind == "border")
    {
        ok = words.size() <= 1;
        if (ok && words.size() == 1)
            options["value"] = words[0];
    }
    else if (kind == "key")
    {
        ok = words.size() <= 1;
        if (ok && words.size() == 1)
            options["key"] = words[0];
    }
    else
        ok = false;
    if (!ok)
    {
        session.SendResponse(usage);
        return;
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"find-event", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd explain [F] [--sections a,b] [--limit N]`: what frame F (default: the current one) did, as text
void CLIProcessor::HandleTTDExplainFrame(const ClientSession& session, EmulatorContext* context,
                                         const std::vector<std::string>& args)
{
    const std::string usage =
        std::string("Usage: ttd explain [F] [--sections time,routines,interrupt,paging,ports,memory,screen,input,markers] "
                    "[--limit N]") +
        NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    bool haveFrame = false;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if ((args[i] == "--sections" || args[i] == "--limit") && i + 1 < args.size())
        {
            options[args[i].substr(2)] = args[i + 1];
            ++i;
        }
        else if (!haveFrame && !args[i].empty() && std::isdigit(static_cast<unsigned char>(args[i][0])))
        {
            options["frame"] = args[i];
            haveFrame = true;
        }
        else
        {
            session.SendResponse(usage);
            return;
        }
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"explain-frame", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd inputs [--from F] [--to G] [--branch B] [--kinds k,..] [--limit N]`: the recorded input of a frame range, as
/// text (TTD Studio G1)
void CLIProcessor::HandleTTDInputs(const ClientSession& session, EmulatorContext* context,
                                   const std::vector<std::string>& args)
{
    const std::string usage =
        std::string("Usage: ttd inputs [--from F] [--to G] [--branch B] [--kinds key,joystick,...] [--limit N]") +
        NEWLINE;
    static const std::map<std::string, std::string> flags = {{"--from", "from_frame"}, {"--to", "to_frame"},
                                                             {"--branch", "branch"},   {"--kinds", "kinds"},
                                                             {"--limit", "limit"}};
    std::map<std::string, std::string> options = {{"text", "true"}};
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto it = flags.find(args[i]);
        if (it == flags.end() || i + 1 >= args.size())
        {
            session.SendResponse(usage);
            return;
        }
        options[it->second] = args[++i];
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"inputs", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd watches [list | add NAME ADDR [flags] | update NAME [--name NEW] [flags] | remove NAME | move NAME POS |
/// set JSON | clear]`: the session's watch list (TTD Studio G5)
void CLIProcessor::HandleTTDWatches(const ClientSession& session, EmulatorContext* context,
                                    const std::vector<std::string>& args)
{
    const std::string usage =
        std::string("Usage: ttd watches [list | add NAME ADDR [--space cpu|ram7|...] [--size 1|2] [--signed] "
                    "[--format dec|hex|bin] [--view values|graph] [--position P] | update NAME [--name NEW] [--address A] "
                    "[same flags] | remove NAME | move NAME POS | set JSON | clear]") +
        NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    const std::string action = args.size() > 1 ? args[1] : "list";
    options["action"] = action;
    size_t next = 2;
    auto take = [&](const char* key) {
        if (next >= args.size())
            return false;
        options[key] = args[next++];
        return true;
    };
    bool ok = true;
    if (action == "set")
    {
        // The JSON may hold spaces: the rest of the line
        std::string json;
        for (; next < args.size(); ++next)
            json += (json.empty() ? "" : " ") + args[next];
        options["list"] = json;
        ok = !json.empty();
    }
    else if (action == "add")
        ok = take("name") && take("address");
    else if (action == "update" || action == "remove")
        ok = take("name");
    else if (action == "move")
        ok = take("name") && take("position");
    else if (action != "list" && action != "clear")
        ok = false;
    static const std::map<std::string, std::string> flags = {
        {"--space", "space"},   {"--size", "size"},       {"--format", "format"},   {"--view", "view"},
        {"--position", "position"}, {"--name", "new_name"}, {"--address", "address"}, {"--page", "page"}};
    while (ok && next < args.size())
    {
        if (args[next] == "--signed")
        {
            options["signed"] = "true";
            ++next;
            continue;
        }
        const auto it = flags.find(args[next]);
        if (it == flags.end() || next + 1 >= args.size())
        {
            ok = false;
            break;
        }
        options[it->second] = args[next + 1];
        next += 2;
    }
    if (!ok)
    {
        session.SendResponse(usage);
        return;
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"watches", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string out;
    for (char c : reply.body.find("text")->s)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd activity [--from F] [--to G] [--columns N] [--rows R] [--page-rows P] [--space auto|cpu|ram] [--kinds k,..]`:
/// memory activity
/// as an address x time grid, as text (TTD Studio G4)
void CLIProcessor::HandleTTDActivity(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    const std::string usage = std::string("Usage: ttd activity [--from F] [--to G] [--columns N] [--rows R] "
                                          "[--page-rows P] [--space auto|cpu|ram] [--kinds executed,written,read]") +
                              NEWLINE;
    static const std::map<std::string, std::string> flags = {
        {"--from", "from_frame"}, {"--to", "to_frame"}, {"--columns", "columns"},
        {"--rows", "rows"},       {"--page-rows", "page_rows"}, {"--space", "space"}, {"--kinds", "kinds"}};
    std::map<std::string, std::string> options = {{"text", "true"}};
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto it = flags.find(args[i]);
        if (it == flags.end() || i + 1 >= args.size())
        {
            session.SendResponse(usage);
            return;
        }
        options[it->second] = args[++i];
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"activity", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string out;
    for (char c : reply.body.find("text")->s)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd diff F[+T] [G[+T]] [--sections a,b] [--limit N] [--no-writers]`: what differs between two moments, as text
void CLIProcessor::HandleTTDDiffMoments(const ClientSession& session, EmulatorContext* context,
                                        const std::vector<std::string>& args)
{
    const std::string usage =
        std::string("Usage: ttd diff F[+T] [G[+T]] [--sections cpu,paging,memory,screen,devices,between] [--limit N] "
                    "[--no-writers]") +
        NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    int moments = 0;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if ((args[i] == "--sections" || args[i] == "--limit") && i + 1 < args.size())
        {
            options[args[i].substr(2)] = args[i + 1];
            ++i;
        }
        else if (args[i] == "--no-writers")
            options["writers"] = "false";
        else if (moments < 2 && !args[i].empty() && std::isdigit(static_cast<unsigned char>(args[i][0])))
        {
            // F, F+T or F:T
            const std::string& m = args[i];
            const size_t sep = m.find_first_of("+:");
            const std::string prefix = moments == 0 ? "from_" : "to_";
            options[prefix + "frame"] = m.substr(0, sep);
            if (sep != std::string::npos)
                options[prefix + "tinframe"] = m.substr(sep + 1);
            ++moments;
        }
        else
        {
            session.SendResponse(usage);
            return;
        }
    }
    if (moments == 0)
    {
        session.SendResponse(usage);
        return;
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"diff", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd replay-check [F [G]] [--stride N] [--limit N]`: each frame of F..G replayed from its checkpoint and compared with
/// the next checkpoint, as text
void CLIProcessor::HandleTTDReplayCheck(const ClientSession& session, EmulatorContext* context,
                                        const std::vector<std::string>& args)
{
    const std::string usage = std::string("Usage: ttd replay-check [F [G]] [--stride N] [--limit N]") + NEWLINE;
    std::map<std::string, std::string> options = {{"text", "true"}};
    int frames = 0;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if ((args[i] == "--stride" || args[i] == "--limit") && i + 1 < args.size())
        {
            options[args[i].substr(2)] = args[i + 1];
            ++i;
        }
        else if (frames < 2 && !args[i].empty() && std::isdigit(static_cast<unsigned char>(args[i][0])))
            options[frames++ == 0 ? "from_frame" : "to_frame"] = args[i];
        else
        {
            session.SendResponse(usage);
            return;
        }
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"replay-check", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::string text = reply.body.find("text")->s;
    std::string out;
    for (char c : text)
        out += c == '\n' ? std::string(NEWLINE) : std::string(1, c);
    session.SendResponse(out);
}

/// `ttd seek-check [on|off]`: whether every seek replay-checks the frame it lands in, and the counts
void CLIProcessor::HandleTTDSeekCheck(const ClientSession& session, EmulatorContext* context,
                                      const std::vector<std::string>& args)
{
    std::map<std::string, std::string> options;
    if (args.size() > 1)
    {
        if (args[1] != "on" && args[1] != "off")
        {
            session.SendResponse(std::string("Usage: ttd seek-check [on|off]") + NEWLINE);
            return;
        }
        options["enabled"] = args[1] == "on" ? "true" : "false";
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"seek-check", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    std::stringstream ss;
    ss << "TTD seek check: " << (reply.body.find("enabled")->b ? "on" : "off") << ", "
       << reply.body.find("seek_checks")->i << " seek(s) checked, " << reply.body.find("seek_check_divergences")->i
       << " diverged" << NEWLINE;
    const StateNode* last = reply.body.find("last_seek_divergence");
    if (last && last->kind == StateNode::Kind::String)
    {
        ss << "Last divergence:" << NEWLINE;
        for (char c : last->s)
            ss << (c == '\n' ? std::string(NEWLINE) : std::string(1, c));
    }
    session.SendResponse(ss.str());
}

/// `ttd timeline [--from-frame F] [--to-frame F] [--bucket-size N] [--limit N] [--buckets] [--no-ports]
/// [--min-phase-ms N] [--file PATH [--branch B]]`: the phases of the recording, each with its tags and the facts
/// that made them; --file reads a .ttd file (or a recording's folder) without loading it
void CLIProcessor::HandleTTDTimeline(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    static const std::map<std::string, std::string> flags = {{"--from-frame", "from_frame"},
                                                             {"--to-frame", "to_frame"},
                                                             {"--bucket-size", "bucket_size"},
                                                             {"--limit", "limit"},
                                                             {"--min-phase-ms", "min_phase_ms"},
                                                             {"--file", "file"},
                                                             {"--branch", "branch"}};
    std::map<std::string, std::string> options;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
        else if (args[i] == "--buckets")
            options["buckets"] = "true";
        else if (args[i] == "--no-ports")
            options["ports"] = "false";
        else
        {
            session.SendResponse(std::string("Usage: ttd timeline [--from-frame F] [--to-frame F] [--bucket-size N] "
                                             "[--limit N] [--buckets] [--no-ports] [--min-phase-ms N] "
                                             "[--file PATH [--branch B]]") + NEWLINE);
            return;
        }
    }

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({"timeline", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    const std::vector<StateNode>& devices = b.find("devices")->items;
    auto line = [&](std::stringstream& ss, const StateNode& p) {
        ss << p.find("frame_start")->i << ".." << p.find("frame_end")->i << " ";
        std::string tags;
        for (const StateNode& tag : p.find("tags")->items)
            tags += (tags.empty() ? "" : ",") + tag.s;
        ss << (tags.empty() ? "-" : tags) << ": exec " << p.find("executed")->i << ", written " << p.find("written")->i
           << ", in " << p.find("in")->i << ", out " << p.find("out")->i;
        if (p.find("screen_frames")->i)
            ss << ", screen " << p.find("screen_frames")->i << " fr";
        if (p.find("halted_frames")->i)
            ss << ", halted " << p.find("halted_frames")->i << " fr";
        if (p.find("ula_reads")->i)
            ss << ", #FE reads " << p.find("ula_reads")->i;
        if (p.find("beeper_toggles")->i)
            ss << ", beeper " << p.find("beeper_toggles")->i;
        if (p.find("sectors")->i)
            ss << ", sectors " << p.find("sectors")->i;
        if (!p.find("keys")->items.empty())
        {
            ss << ", keys";
            for (const StateNode& key : p.find("keys")->items)
                ss << " " << key.s;
        }
        for (const StateNode& dev : p.find("devices")->items)
        {
            if (const StateNode* slot = dev.find("slot"))
                ss << "; " << slot->s << " " << dev.find("sectors")->i << " sectors";
            else if (const StateNode* region = dev.find("region"))
                ss << "; " << region->s << " changed " << dev.find("frames")->i << " fr";
            else if (const StateNode* state = dev.find("state"))
                ss << "; " << state->s << " state " << dev.find("frames")->i << " fr";
            else if (static_cast<size_t>(dev.find("device")->i) < devices.size())
                ss << "; " << devices[static_cast<size_t>(dev.find("device")->i)].find("name")->s << " in "
                   << dev.find("in")->i << " out " << dev.find("out")->i;
        }
        ss << NEWLINE;
    };
    std::stringstream ss;
    if (const StateNode* file = b.find("file"))
        ss << "File " << file->s << " (" << b.find("model")->s << ", branch " << b.find("branch")->i << "): ";
    ss << "Frames " << b.find("from_frame")->i << ".." << b.find("to_frame")->i;
    if (b.find("bucket_count")->i)
        ss << ", " << b.find("bucket_count")->i << " buckets of " << b.find("bucket_size")->i;
    ss << (b.find("truncated")->b ? " (window cut at the limit)" : "") << ", " << b.find("phases")->items.size()
       << " phases" << NEWLINE;
    for (const StateNode& p : b.find("phases")->items)
    {
        ss << "  ";
        line(ss, p);
    }
    if (const StateNode* buckets = b.find("buckets"))
    {
        ss << "Buckets:" << NEWLINE;
        for (const StateNode& bucket : buckets->items)
        {
            ss << "  ";
            line(ss, bucket);
        }
    }
    for (const StateNode& e : b.find("events")->items)
        ss << "  event " << e.find("frame")->i << " " << e.find("kind")->s << " " << e.find("text")->s << NEWLINE;
    if (const StateNode* every = b.find("states_every_frame"); every && !every->items.empty())
    {
        ss << "  state changed in every frame:";
        for (const StateNode& name : every->items)
            ss << " " << name.s;
        ss << NEWLINE;
    }
    for (const StateNode& m : b.find("missing")->items)
        ss << "  missing " << m.find("fact")->s << ": " << m.find("reason")->s << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleTTDCoverage(const ClientSession& session, EmulatorContext* context, const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Usage: ttd coverage [probe|scan|rare|summary] [options]") + NEWLINE);
        return;
    }
    const std::string sub = args[1];
    if (sub != "probe" && sub != "scan" && sub != "rare" && sub != "summary")
    {
        session.SendResponse("Unknown coverage subcommand '" + sub + "'. Expected: probe, scan, rare, summary" + NEWLINE);
        return;
    }

    // Flags to the verb's options; the verb checks every value
    static const std::map<std::string, std::string> flags = {
        {"--frame", "frame"},         {"-f", "frame"},           {"--from-frame", "from_frame"},
        {"--to-frame", "to_frame"},   {"--kind", "kind"},        {"-k", "kind"},
        {"--from", "addr_from"},      {"--addr-from", "addr_from"}, {"-a", "addr_from"},
        {"--to", "addr_to"},          {"--addr-to", "addr_to"},  {"-b", "addr_to"},
        {"--page", "phys_page"},      {"--phys-page", "phys_page"}, {"-p", "phys_page"},
        {"--space", "space"},
        {"--limit", "limit"},         {"-l", "limit"},           {"--bucket", "bucket_size"},
        {"--bucket-size", "bucket_size"}, {"--order", "order"},  {"--max-frames", "max_frames"},
        {"-n", "max_frames"}};
    std::map<std::string, std::string> options;
    for (size_t i = 2; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (args[i] == "--ranges")
            options["ranges"] = "true";   // runs of consecutive frames instead of the frame list
        else if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
    }
    const std::string verb = "coverage-" + sub;
    // Options another subcommand takes are ignored, as before
    const auto& allowed = ttd::TTDControl::OptionsFor(verb);
    for (auto it = options.begin(); it != options.end();)
        it = std::find(allowed.begin(), allowed.end(), it->first) == allowed.end() ? options.erase(it) : std::next(it);

    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({verb, options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE);
        return;
    }
    const StateNode& b = reply.body;
    std::ostringstream ss;
    if (!b.find("index_available")->b)
    {
        if (sub == "probe")
            ss << "Coverage index not available for frame " << b.find("frame")->i << NEWLINE;
        else
            ss << "Coverage index not available for this session" << NEWLINE;
    }
    else if (sub == "probe")
    {
        // A range in another memory (--space vram / cache) by its offsets
        const bool space = b.find("space") != nullptr;
        ss << "Frame " << b.find("frame")->i << " kind=" << b.find("kind")->s
           << (space ? " space=" + b.find("space")->s : std::string()) << " range=["
           << (space ? b.find("offset_from")->s : b.find("addr_from")->s) << ".."
           << (space ? b.find("offset_to")->s : b.find("addr_to")->s) << "]: " << (b.find("touched")->b ? "TOUCHED" : "NOT touched")
           << NEWLINE;
    }
    else if (sub == "scan")
    {
        ss << "Scanned " << b.find("scanned_frames")->i << " frames, matched " << b.find("matching_frames")->i
           << " frames (first=" << b.find("first_match")->i << ", last=" << b.find("last_match")->i << ")"
           << " [index covers " << b.find("covered_from")->i << ".." << b.find("covered_to")->i << "]";
        if (b.find("truncated")->b)
            ss << " [TRUNCATED]";
        ss << NEWLINE;
        const std::string order = b.find("order")->s;
        if (const StateNode* ranges = b.find("ranges"))
        {
            if (!ranges->items.empty())
            {
                ss << "Matching runs (" << order << " first): ";
                for (size_t n = 0; n < ranges->items.size(); ++n)
                {
                    const auto& run = ranges->items[n].items;
                    ss << (n ? ", " : "") << run[0].i;
                    if (run[1].i != run[0].i)
                        ss << "-" << run[1].i;
                }
                ss << NEWLINE;
            }
        }
        else if (const StateNode* frames = b.find("frames"); frames && !frames->items.empty())
        {
            ss << "Matching frames (" << order << " first): ";
            for (size_t n = 0; n < frames->items.size(); ++n)
                ss << (n ? ", " : "") << frames->items[n].i;
            ss << NEWLINE;
        }
        if (const StateNode* next = b.find("next_from_frame"))
            ss << "More: --from-frame " << next->i << NEWLINE;
        else if (const StateNode* nextTo = b.find("next_to_frame"))
            ss << "More: --to-frame " << nextTo->i << NEWLINE;
        if (!b.find("exact")->b && b.find("matching_frames")->i > 0)
            ss << "Not exact: without --page the offset matched on every page; give --page N (or rom)" << NEWLINE;
    }
    else if (sub == "rare")
    {
        // A block: its CPU address where the page was mapped, else the page and its offsets
        ss << "Scanned " << b.find("scanned_frames")->i << " frames: " << b.find("distinct_keys")->i << " keys, "
           << b.find("rare_keys")->i << " in at most " << b.find("max_frames")->i << " frames, "
           << b.find("rare_blocks")->i << " blocks";
        if (b.find("unindexed_frames")->i)
            ss << " (" << b.find("unindexed_frames")->i << " frames not indexed)";
        if (b.find("truncated")->b)
            ss << " [TRUNCATED]";
        ss << NEWLINE;
        for (const StateNode& block : b.find("blocks")->items)
        {
            if (const StateNode* addr = block.find("addr_from"))
                ss << "  " << addr->s << ".." << block.find("addr_to")->s;
            else
                ss << "  page offset " << block.find("page_offset_from")->s << ".." << block.find("page_offset_to")->s;
            if (const StateNode* page = block.find("phys_page"))
                ss << " page=" << (page->kind == StateNode::Kind::String ? page->s : std::to_string(page->i));
            else if (const StateNode* space = block.find("space"))
                ss << " space=" << space->s << " offset=" << block.find("offset_from")->s;
            ss << " keys=" << block.find("keys")->i << " frames:";
            for (const StateNode& f : block.find("frames")->items)
                ss << " " << f.i;
            ss << NEWLINE;
        }
    }
    else
    {
        ss << "Coverage summary (" << b.find("from_frame")->i << ".." << b.find("to_frame")->i << ", index covers "
           << b.find("covered_from")->i << ".." << b.find("covered_to")->i << ", bucket_size=" << b.find("bucket_size")->i
           << ", buckets=" << b.find("bucket_count")->i << "):" << NEWLINE;
        for (const StateNode& bucket : b.find("buckets")->items)
            ss << "  [" << bucket.find("frame_start")->i << ".." << bucket.find("frame_end")->i << "]"
               << " exec=" << bucket.find("executed_distinct")->i << " write=" << bucket.find("written_distinct")->i
               << " read=" << bucket.find("read_distinct")->i << (bucket.find("has_keyframe")->b ? " [I-frame]" : "")
               << NEWLINE;
    }
    session.SendResponse(ss.str());
}

/// `ttd memory-at --space S --frame F [--offset O] [--length N]` and `ttd memory-diff --space S --from F1 --to F2
/// [--limit N]`: a memory at a past checkpoint, and what changed between two (the engine's store, no seek)
void CLIProcessor::HandleTTDMemoryAt(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    const bool diff = args[0] == "memory-diff" || args[0] == "mdiff";
    static const std::map<std::string, std::string> flags = {
        {"--space", "space"}, {"--frame", "frame"},       {"--offset", "offset"}, {"--length", "length"},
        {"--tinframe", "tinframe"}, {"--tstate", "tinframe"},
        {"--from", "from_frame"}, {"--to", "to_frame"},   {"--limit", "limit"}};
    std::map<std::string, std::string> options;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
    }
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({diff ? "memory-diff" : "memory-at", options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE +
                             (reply.error == ttd::TTDControlError::BadRequest
                                  ? std::string(diff ? "Usage: ttd memory-diff --space S --from F1 --to F2 [--limit N]"
                                                     : "Usage: ttd memory-at --space S --frame F [--tinframe T] [--offset O] [--length N] "
                                                       "(--space cpu without --frame: the machine now)") +
                                        NEWLINE
                                  : std::string()));
        return;
    }
    const StateNode& b = reply.body;
    std::ostringstream ss;
    if (diff)
    {
        ss << b.find("space")->s << ": " << b.find("changed_bytes")->i << " bytes differ between frame "
           << b.find("at_from")->i << " and frame " << b.find("at_to")->i << NEWLINE;
        for (const StateNode& r : b.find("ranges")->items)
            ss << "  0x" << std::hex << std::uppercase << std::setw(5) << std::setfill('0') << r.find("offset")->i << std::dec
               << " +" << r.find("length")->i << NEWLINE;
        if (b.find("truncated")->b)
            ss << "  ... (more: --limit)" << NEWLINE;
    }
    else
    {
        const std::string& hex = b.find("hex")->s;
        // space cpu without --frame (or at the machine's own frame past the history): the machine now
        const StateNode* live = b.find("live");
        if (live && live->b)
            ss << "cpu at frame " << b.find("at_frame")->i << " t=" << b.find("at_tinframe")->i << " (the machine now"
               << (b.find("exact")->b ? "" : ", not the asked T-state") << "):" << NEWLINE;
        else
            ss << b.find("space")->s << " at frame " << b.find("at_frame")->i
               << (b.find("tinframe")->i ? " t=" + std::to_string(b.find("tinframe")->i) : std::string())
               << (b.find("exact")->b ? "" : " (the checkpoint at or before frame " + std::to_string(b.find("frame")->i) + ")")
               << ":" << NEWLINE;
        // E4: the moment the bytes stand for, in words
        if (const StateNode* moment = b.find("moment_text"))
            ss << "  (" << moment->s << ")" << NEWLINE;
        const int64_t offset = b.find("offset")->i;
        for (size_t i = 0; i < hex.size(); i += 32)
        {
            ss << "  0x" << std::hex << std::uppercase << std::setw(5) << std::setfill('0') << offset + static_cast<int64_t>(i / 2)
               << std::dec << ":";
            for (size_t j = i; j < std::min(i + 32, hex.size()); j += 2)
                ss << " " << hex.substr(j, 2);
            ss << NEWLINE;
        }
    }
    session.SendResponse(ss.str());
}

/// `ttd memory-series --ranges R ...` and `ttd screen-at --frame F ...` (PLAN #122 S1, V2): reads of the past
/// without seeking
void CLIProcessor::HandleTTDPastRead(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    const bool screen = args[0] == "screen-at" || args[0] == "sat";
    static const std::map<std::string, std::string> flags = {
        {"--ranges", "ranges"},  {"--from", "from_frame"}, {"--to", "to_frame"},        {"--step", "step"},
        {"--frames", "frames"},  {"--format", "format"},   {"--limit", "limit"},        {"--max-bytes", "max_bytes"},
        {"--frame", "frame"},    {"--which", "which"},     {"--area", "area"},          {"--encoding", "encoding"}};
    std::map<std::string, std::string> options;
    std::string save;
    for (size_t i = 1; i < args.size(); ++i)
    {
        const auto flag = flags.find(args[i]);
        if (args[i] == "--changes-only")
            options["changes_only"] = "true";
        else if (args[i] == "--save" && i + 1 < args.size())
            save = args[++i];
        else if (flag != flags.end() && i + 1 < args.size())
            options[flag->second] = args[++i];
    }
    if (!screen && !options.count("format"))
        options["format"] = "hex";   // readable on a terminal
    const std::string verb = screen ? "screen-at" : "memory-series";
    // A flag the other subcommand takes is ignored
    const auto& allowed = ttd::TTDControl::OptionsFor(verb);
    for (auto it = options.begin(); it != options.end();)
        it = std::find(allowed.begin(), allowed.end(), it->first) == allowed.end() ? options.erase(it) : std::next(it);
    const ttd::TTDReply reply = ttd::TTDControl(context).Execute({verb, options});
    if (!reply.Ok())
    {
        session.SendResponse("Error: " + reply.message + NEWLINE +
                             (reply.error == ttd::TTDControlError::BadRequest
                                  ? std::string(screen ? "Usage: ttd screen-at --frame F [--which shown|normal|shadow] "
                                                         "[--format png|bitmap|attributes|raw] [--save FILE]"
                                                       : "Usage: ttd memory-series --ranges \"[space:]offset:length,...\" "
                                                         "[--from F1] [--to F2] [--step N] [--frames F,F] [--changes-only]") +
                                        NEWLINE
                                  : std::string()));
        return;
    }
    const StateNode& b = reply.body;
    std::ostringstream ss;
    if (screen)
    {
        const StateNode* shown = b.find("shown");
        const StateNode* mime = b.find("mime");
        const std::string& data = b.find("data") && b.find("data")->kind == StateNode::Kind::String ? b.find("data")->s
                                                                                                   : std::string();
        ss << "frame " << b.find("frame")->i << ": " << b.find("moment_text")->s << NEWLINE;
        ss << "  shown at start: " << shown->find("at_start")->find("screen")->s << " (page "
           << shown->find("at_start")->find("page")->i << "), at end: " << shown->find("at_end")->find("screen")->s
           << " (page " << shown->find("at_end")->find("page")->i << ")"
           << (shown->find("changed_during_frame")->b ? ", changed during the frame" : "") << NEWLINE;
        for (const StateNode& f : shown->find("flips")->items)
            ss << "  flip to " << f.find("screen")->s << " at t=" << f.find("tinframe")->i << NEWLINE;
        if (!save.empty())
        {
            std::vector<uint8_t> bytes;
            const bool base64 = mime || b.find("encoding")->s == "base64";
            if (base64)
                base64::Decode(data, bytes);
            else
                for (size_t i = 0; i + 1 < data.size(); i += 2)
                    bytes.push_back(static_cast<uint8_t>(std::stoul(data.substr(i, 2), nullptr, 16)));
            std::ofstream out(save, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!out)
            {
                session.SendResponse("Error: cannot write " + save + NEWLINE);
                return;
            }
            ss << "  saved " << bytes.size() << " bytes to " << save << NEWLINE;
        }
        else if (mime)
            ss << "  " << b.find("width")->i << "x" << b.find("height")->i << " png, " << b.find("size")->i
               << " bytes (base64 in the data; --save FILE writes it)" << NEWLINE;
        else
            ss << "  " << data.substr(0, std::min<size_t>(data.size(), 512)) << (data.size() > 512 ? "..." : "") << NEWLINE;
        session.SendResponse(ss.str());
        return;
    }
    ss << b.find("row_count")->i << " row(s), " << b.find("frames_read")->i << " frame(s) read; each row: the start of "
       << "its frame, before its first instruction" << NEWLINE;
    for (const StateNode& row : b.find("rows")->items)
    {
        ss << "  frame " << row.find("frame")->i;
        if (!row.find("exact")->b)
            ss << " (as at " << row.find("at_frame")->i << ")";
        ss << ":";
        for (const StateNode& d : row.find("data")->items)
        {
            if (d.kind == StateNode::Kind::String)
                ss << " " << d.s;
            else
            {
                ss << " [";
                for (size_t i = 0; i < d.items.size(); ++i)
                    ss << (i ? "," : "") << d.items[i].i;
                ss << "]";
            }
        }
        ss << NEWLINE;
    }
    if (b.find("truncated")->b)
        ss << "  ... more: --from " << b.find("next_from_frame")->i << NEWLINE;
    session.SendResponse(ss.str());
}

/// endregion </TTD Commands>
