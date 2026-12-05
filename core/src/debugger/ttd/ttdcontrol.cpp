#include "ttdcontrol.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <type_traits>

#include "3rdparty/message-center/messagecenter.h"
#include "common/filehelper.h"
#include "debugger/ttd/machinestatehash.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdbookmarkexport.h"
#include "debugger/ttd/ttdbookmarks.h"
#include "debugger/ttd/ttdexternalevents.h"
#include "debugger/ttd/ttdfileinfo.h"
#include "debugger/ttd/ttdperipheralmask.h"
#include "debugger/ttd/ttdportdescribe.h"
#include "debugger/ttd/ttdportsearch.h"
#include "debugger/ttd/ttdprobe.h"
#include "debugger/ttd/ttdrecordingfolders.h"
#include "debugger/debugmanager.h"
#include "debugger/joystick/debugjoystickmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/capture/recordingcontrol.h"
#include "emulator/config.h"
#include "emulator/cpu/z80.h"
#include "emulator/coordinator/ports.h"
#include "emulator/emulator.h"
#include "emulator/memory/devicememory.h"
#include "emulator/emulatorcontext.h"
#include "emulator/jobs/jobcontrol.h"
#include "emulator/mainloop.h"
#include "emulator/media/mediamanager.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/state/statenodejson.h"
#include "emulator/video/screen.h"
#include "emulator/video/screenshotter.h"
#include "3rdparty/lodepng/lodepng.h"
#include "platform/processinfo.h"

namespace ttd
{
/// region <Errors and the reply>

int TTDControlErrorHttpStatus(TTDControlError error)
{
    switch (error)
    {
        case TTDControlError::None: return 200;
        case TTDControlError::NotAvailable: return 501;
        case TTDControlError::BadRequest: return 400;
        case TTDControlError::NotFound: return 404;
        case TTDControlError::Conflict: return 409;
        case TTDControlError::Internal: return 500;
        case TTDControlError::InsufficientStorage: return 507;
    }
    return 500;
}

const char* TTDControlErrorPhrase(TTDControlError error)
{
    switch (error)
    {
        case TTDControlError::None: return "";
        case TTDControlError::NotAvailable: return "Not Available";
        case TTDControlError::BadRequest: return "Bad Request";
        case TTDControlError::NotFound: return "Not Found";
        case TTDControlError::Conflict: return "Conflict";
        case TTDControlError::Internal: return "Internal Error";
        case TTDControlError::InsufficientStorage: return "Insufficient Storage";
    }
    return "Internal Error";
}

StateNode TTDReply::ToValue() const
{
    if (Ok())
        return body;
    StateNode value = StateNode::Object();
    value["error"] = body.find("error") ? *body.find("error") : StateNode(TTDControlErrorPhrase(error));
    value["message"] = message;
    for (const auto& [key, field] : body.members)
        if (key != "error")
            value[key] = field;
    return value;
}

/// endregion </Errors and the reply>

namespace
{
TTDReply Fail(TTDControlError error, std::string message, StateNode body = StateNode::Object())
{
    TTDReply reply;
    reply.error = error;
    reply.message = std::move(message);
    reply.body = std::move(body);
    return reply;
}

StateNode StringOrNull(const std::string& s)
{
    return s.empty() ? StateNode() : StateNode(s);
}

/// A non-negative integer: decimal, or hex as 0x.., #.. or $..; nothing else (no sign, no fraction)
bool ParseU64(const std::string& text, uint64_t& out)
{
    if (text.empty())
        return false;
    size_t i = 0;
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        base = 16;
        i = 2;
    }
    else if (text.size() > 1 && (text[0] == '#' || text[0] == '$'))
    {
        base = 16;
        i = 1;
    }
    uint64_t value = 0;
    for (; i < text.size(); ++i)
    {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
        int digit;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else
            return false;
        if (value > (UINT64_MAX - static_cast<uint64_t>(digit)) / static_cast<uint64_t>(base))
            return false;
        value = value * static_cast<uint64_t>(base) + static_cast<uint64_t>(digit);
    }
    out = value;
    return true;
}

/// true / false / 1 / 0 / on / off / yes / no; a flag without a value ("") is true
bool ParseBool(const std::string& text, bool& out)
{
    std::string t = text;
    std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (t.empty() || t == "true" || t == "1" || t == "on" || t == "yes")
        out = true;
    else if (t == "false" || t == "0" || t == "off" || t == "no")
        out = false;
    else
        return false;
    return true;
}

const std::string* Option(const TTDRequest& request, const char* name)
{
    auto it = request.options.find(name);
    return it == request.options.end() ? nullptr : &it->second;
}

StateNode RecordedMachineNodeImpl(const TTDRecordedMachine& m)
{
    StateNode v = StateNode::Object();
    v["model_id"] = static_cast<unsigned>(m.modelId);
    v["model"] = StringOrNull(m.model);
    v["ram_page_bound"] = static_cast<unsigned>(m.ramPageBound);
    // A string: a 64-bit hash does not survive a JSON number (doubles)
    v["rom_signature"] = m.romSignature == 0 ? StateNode() : StateNode("0x" + HashToString(m.romSignature));
    // The devices with a legacy id as that id's set, as before D23 (`peripherals` names every device): ids 0..63 as one
    // number, `peripheral_mask_words` every 64-id word (ids 64.. in words 1..3)
    const PeripheralMask mask = m.V1Mask();
    v["peripheral_mask"] = static_cast<uint64_t>(mask.Low());
    StateNode words = StateNode::Array();
    for (size_t w = 0; w < mask.WordCount(); ++w)
        words.push(static_cast<uint64_t>(mask.Word(w)));
    v["peripheral_mask_words"] = words;
    StateNode list = StateNode::Array();
    for (const std::string& name : m.peripherals)
        list.push(name);
    v["peripherals"] = list;
    StateNode notRecorded = StateNode::Array();
    for (const std::string& name : m.notRecorded)
        notRecorded.push(name);
    v["not_recorded"] = notRecorded;
    v["general_sound"] = GeneralSoundName(m.generalSound);
    v["turbo_sound"] = m.turboSound;
    return v;
}

StateNode TimePointNode(const TTDTimePoint& t)
{
    StateNode node = StateNode::Object();
    node["frame"] = t.frame;
    node["tinframe"] = static_cast<unsigned>(t.tInFrame);
    return node;
}

/// TD-8: the part of history a backward search examined
void AddSearchWindow(StateNode& body, const TTDSearchWindow& window)
{
    if (!window.searched)
        return;
    body["covered_from"] = window.from.frame;
    body["covered_from_tinframe"] = static_cast<unsigned>(window.from.tInFrame);
    body["covered_to"] = window.to.frame;
    body["covered_to_tinframe"] = static_cast<unsigned>(window.to.tInFrame);
}

/// An address-sized number (decimal, 0x.., #.., $..) no larger than @p max
bool ParseUpTo(const std::string& text, uint64_t max, uint64_t& out);

/// The `space` of find-last and the coverage queries: the machine's RAM (Z80 addresses, the default), or a memory
/// whose accesses time travel records by its own addresses (ttdphyspage.h). Empty: all good; otherwise the 400 text
std::string TrackedSpace(const TTDRequest& request, TTDMemorySpace& space)
{
    space = TTDMemorySpace::Ram;
    const std::string* text = Option(request, "space");
    if (!text)
        return "";
    std::string name = *text;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name == "ram" || name == "cpu")
        return "";
    if (name == "vram" || name == "sprinter.vram")
        space = TTDMemorySpace::Vram;
    else if (name == "cache" || name == "sprinter.fastram")
        space = TTDMemorySpace::Cache;
    else
        return "space '" + *text + "': time travel records no accesses to it (spaces with accesses: ram, vram = "
               "sprinter.vram, cache = sprinter.fastram); its contents at a checkpoint: memory-at, memory-diff";
    return "";
}

bool ParseUpTo(const std::string& text, uint64_t max, uint64_t& out)
{
    return ParseU64(text, out) && out <= max;
}

/// A RAM page 0..255, or "rom": the one bucket every access without a RAM page shares (ROM, the cache)
bool ParsePhysPage(const std::string& text, std::optional<PhysPage>& out)
{
    std::string t = text;
    std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (t == "rom")
    {
        out = kPhysPageNone;
        return true;
    }
    uint64_t n = 0;
    if (!ParseUpTo(text, kPhysPageMax, n))
        return false;
    out = static_cast<PhysPage>(n);
    return true;
}

/// A boolean option (true / false / 1 / 0 / on / off / yes / no); absent: false. Empty: all good; otherwise the 400 text
std::string FlagOption(const TTDRequest& request, const char* name, bool& out)
{
    out = false;
    const std::string* text = Option(request, name);
    if (text && !ParseBool(*text, out))
        return std::string("Invalid ") + name + ": '" + *text + "' (expected true or false)";
    return "";
}

/// A phys_page as the reply names it: the page number, or "rom" for the page-less bucket
StateNode PhysPageNode(PhysPage page)
{
    return page == kPhysPageNone ? StateNode(std::string("rom")) : StateNode(static_cast<unsigned>(page));
}

/// A position in the reply body: frame and tinframe as top-level fields
void AddPosition(StateNode& body, const TTDTimePoint& t)
{
    body["frame"] = t.frame;
    body["tinframe"] = static_cast<unsigned>(t.tInFrame);
}

/// How exactly the position the machine stands on came back (the engine's settings and media check, D7): status
/// ("exact", "not_bit_exact", ...), the message, and each issue with its kind, severity, device and detail
StateNode CheckNode(const TTDRestoreResult& check)
{
    StateNode node = StateNode::Object();
    node["status"] = TTDRestoreStatusName(check.status);
    node["message"] = check.message;
    StateNode issues = StateNode::Array();
    for (const TTDRestoreIssue& issue : check.issues)
    {
        StateNode i = StateNode::Object();
        i["kind"] = TTDRestoreIssueKindName(issue.kind);
        i["severity"] = TTDRestoreStatusName(issue.severity);
        i["device"] = issue.device.instance;
        i["detail"] = issue.detail;
        issues.push(i);
    }
    node["issues"] = issues;
    return node;
}

/// The two tiers' counters (P3): the memory report of status and history-limit replies on every plane
void AddDiskTier(StateNode& body, const TTDSessionInfo& info)
{
    body["disk_tier_active"] = info.diskTierActive;
    body["evicted_to_disk_segments"] = info.evictedToDiskSegments;
    body["evicted_to_disk_checkpoints"] = info.evictedToDiskCheckpoints;
    body["read_back_segments"] = info.readBackSegments;
    body["read_back_bytes"] = info.readBackBytes;
    body["read_back_capacity"] = info.readBackCapacity;
    body["read_back_loads"] = info.readBackLoads;
    body["read_back_hits"] = info.readBackHits;
    body["read_back_failures"] = info.readBackFailures;
}
}  // namespace

/// region <Backends>

/// The verbs over the instance's TimeTravelController
class TTDControl::Backend
{
public:
    virtual ~Backend() = default;
    /// @p verb is known and its options checked
    virtual TTDReply Execute(const std::string& verb, const TTDRequest& request) = 0;
    /// Before @p verb is queued as a job: the refusal of a request the verb would refuse without touching the
    /// session (Ok: queue it)
    virtual TTDReply CheckJobRequest(const std::string& verb, const TTDRequest& request) = 0;
};

/// The folder the engine writes the session into as it records (empty: none - a test, nothing recorded)
std::string RecordingFolderOf(const TimeTravelController* manager)
{
    return manager ? manager->ShadowRecordingFolder() : std::string();
}

/// Before @p path is read as files: the live recording's folder (or a file in it) waits for a pause's file still
/// being written behind the pause (TimeTravelController::WaitShadowFiles)
static void WaitIfLiveFolder(TimeTravelController* manager, const std::string& path)
{
    const std::string folder = RecordingFolderOf(manager);
    if (manager && !folder.empty() && path.compare(0, folder.size(), folder) == 0 && manager->ShadowFilesFinishing())
        manager->WaitShadowFiles();
}

/// The black box is armed (the engine; D29): its recordings keep the last minutes and step aside for accelerations
bool BlackBoxOf(const TimeTravelController* manager)
{
    return manager && manager->IsBlackBox();
}

StateNode StatusBodyOf(const TimeTravelController* manager);
void AddWriteJournalOf(StateNode& body, const TimeTravelController& manager);

class TTDControlBackend final : public TTDControl::Backend
{
public:
    TTDControlBackend(EmulatorContext* context, TimeTravelController* manager) : _context(context), _manager(manager) {}
    TTDReply Execute(const std::string& verb, const TTDRequest& request) override;
    TTDReply CheckJobRequest(const std::string& verb, const TTDRequest& request) override;

private:
    TTDReply Run(const std::string& verb, const TTDRequest& request);
    TTDReply Status();
    TTDReply Start(const TTDRequest& request);
    TTDReply Stop();
    TTDReply Invalidate(const TTDRequest& request);
    TTDReply HistoryLimit(const TTDRequest& request);
    TTDReply Journal(const TTDRequest& request);
    TTDReply JournalBuild(const TTDRequest& request);
    TTDReply JournalBuildCancel();
    TTDReply Position();
    TTDReply Seek(const TTDRequest& request);
    TTDReply StepFrame(bool forward);
    TTDReply Resume(const TTDRequest& request);
    TTDReply StepInstruction(const TTDRequest& request);
    TTDReply ReverseStep(const TTDRequest& request);
    /// The card CPU a move names (`cpu`: gs / neogs / ms / multisound; main or absent: the main CPU). False with
    /// @p fail when the name is unknown
    static bool CardCpuOf(const TTDRequest& request, std::optional<DebugCpuId>& cpu, TTDReply& fail);
    /// The moves on a card CPU (gs-debugger design §8): seek to a card instruction, step by N either way, reverse
    /// continue to the card's previous breakpoint hit
    TTDReply CardMove(const std::string& verb, DebugCpuId cpu, const TTDRequest& request);
    TTDReply ReverseStepOver();
    TTDReply Markers();
    TTDReply Timeline(const TTDRequest& request);
    TTDReply CauseChain(const TTDRequest& request);
    TTDReply Backtrace(const TTDRequest& request);
    TTDReply FindEvent(const TTDRequest& request);
    TTDReply ExplainFrame(const TTDRequest& request);
    /// inputs (TTD Studio G1): the recorded input of a frame range on a lineage, events and paired holds
    TTDReply Inputs(const TTDRequest& request);
    /// activity (TTD Studio G4): memory activity as an address x time grid from the coverage index
    TTDReply Activity(const TTDRequest& request);
    TTDReply DiffMoments(const TTDRequest& request);
    TTDReply ReplayCheck(const TTDRequest& request);
    TTDReply SeekCheck(const TTDRequest& request);
    TTDReply Bookmarks(const TTDRequest& request);
    TTDReply BookmarkAdd(const TTDRequest& request);
    TTDReply BookmarkNote(const TTDRequest& request);
    TTDReply Branches(const TTDRequest& request);
    TTDReply BranchSwitch(const TTDRequest& request);
    /// The reply of a switch that went to @p id
    TTDReply BranchSwitched(uint32_t id);
    TTDReply BranchUpdate(const TTDRequest& request);
    TTDReply BranchDelete(const TTDRequest& request);
    TTDReply BranchInfo(const TTDRequest& request);
    TTDReply BranchCreate(const TTDRequest& request);
    TTDReply BranchPrune(const TTDRequest& request);
    /// watches (TTD Studio G5): the session's watch list - list, set, add, update, remove, move, clear
    TTDReply Watches(const TTDRequest& request);
    /// The branch `branch` names (an id, a GUID or a name); empty: all good, otherwise the reply to send
    std::optional<TTDReply> ResolveBranch(const TTDRequest& request, uint32_t& id) const;
    TTDReply BookmarkExport(const TTDRequest& request);
    TTDReply BookmarkDelete(const TTDRequest& request);
    TTDReply PortEvents(const TTDRequest& request);
    TTDReply FindLast(const TTDRequest& request);
    /// find-last's options as the controller's query; a reply: the refusal (400)
    std::optional<TTDReply> ParseFindLast(const TTDRequest& request, TTDSearchQuery& q, TTDFindOptions& find) const;
    /// reverse-continue's options (the main CPU's form) as the controller's query; a reply: the refusal (400)
    std::optional<TTDReply> ParseReverseContinue(const TTDRequest& request, TTDReverseContinueQuery& query) const;
    /// find-last's list mode and changes_only (the controller's FindAccesses): the machine stays
    TTDReply FindAll(const TTDSearchQuery& q, const TTDFindOptions& find);
    TTDReply ReverseContinue(const TTDRequest& request);
    /// probe-frames: the frames a game profile's probes fired in (the controller's ProbeFrames); the machine stays
    TTDReply ProbeFrames(const TTDRequest& request);
    TTDReply CoverageProbe(const TTDRequest& request);
    TTDReply CoverageScan(const TTDRequest& request);
    TTDReply CoverageRare(const TTDRequest& request);
    TTDReply CoverageSummary(const TTDRequest& request);
    TTDReply MemoryAt(const TTDRequest& request);
    /// memory-at space cpu: Z80 addresses through the mapping at that point (the controller's ReadCpuViewStored at a
    /// frame start the store answers, else ReadCpuView)
    /// @p frame absent: the machine as it stands now
    TTDReply MemoryAtCpu(std::optional<uint64_t> frame, uint32_t tin, uint64_t offset, uint64_t length);
    /// memory-at with a memory's name: the engine's store read inside the controller's ReadStoredFrames
    TTDReply MemoryAtRegion(const std::string& space, uint64_t frame, uint64_t tin, uint64_t offset, uint64_t length);
    TTDReply MemoryDiff(const TTDRequest& request);
    /// memory-diff's read of the engine's store, inside the controller's ReadStoredFrames
    TTDReply MemoryDiffStored(const std::string& space, uint64_t fromFrame, uint64_t toFrame, uint64_t limit);
    /// memory-series (PLAN #122 S1): ranges at many frame starts in one walk of the checkpoints (the controller's
    /// ReadMemorySeries), bounded by rows and bytes
    TTDReply MemorySeries(const TTDRequest& request);
    /// screen-at (PLAN #122 V2): a past frame's picture, or the normal / shadow screen's bytes at its end
    TTDReply ScreenAt(const TTDRequest& request);
    /// The engine's region a memory name means (a region name or alias, "ram", "ramN"), the byte offset of the
    /// name's start in it, and the checkpoint at or before `frame`. Empty: all good; otherwise the reply to send
    std::optional<TTDReply> ResolveRegionAt(const std::string& name, uint64_t frame, uint32_t& region, uint32_t& base,
                                            size_t& index);
    TTDReply FileInfo(const TTDRequest& request);
    TTDReply Dump(const TTDRequest& request);
    TTDReply Load(const TTDRequest& request);
    TTDReply ExportClip(const TTDRequest& request);

    /// The searches' bounds: before_frame [+ before_tin] or before (machine T), at or before that point (unset:
    /// UINT64_MAX), and from_frame. Empty: all good; otherwise the 400 text
    std::string SearchBounds(const TTDRequest& request, uint64_t& beforeGlobalT, uint64_t& fromFrame) const;
    /// The all mode's `limit`: 1..kReverseHitLimitMax (default 100). Empty: all good; otherwise the 400 text
    static std::string HitLimit(const TTDRequest& request, size_t& limit);

    /// A verb that cannot run while a recording captures: refused (409). @p browses:
    /// the engine's controller pauses the recording for it instead (D8)
    bool RefuseWhileRecording(TTDReply& reply, bool browses = false) const;
    bool OnMachineThread() const;
    void PauseAndConfirm();
    void NotifyFrameRefresh();
    /// A verb that moved the machine through the history: its reply names how exactly that position came back
    TTDReply WithCheck(TTDReply reply) const;
    /// A verb that changes the session or moves the machine, as an operation of the machine coordinator: its rules
    /// and its log (IMachineOps::RunOwnLocked - TTD keeps its own lock and park). A failed reply is a failed
    /// operation; without a coordinator (a bare context) the verb runs alone
    TTDReply AsOperation(coordinator::OpKind kind, const std::string& verb, const TTDRequest& request,
                         const std::function<TTDReply()>& run);

    EmulatorContext* _context = nullptr;
    TimeTravelController* _manager = nullptr;
};

TTDControl::TTDControl(EmulatorContext* context) : _context(context)
{
    _backend = std::make_unique<TTDControlBackend>(context, context ? context->pTimeTravelController : nullptr);
}

TTDControl::TTDControl(EmulatorContext* context, TimeTravelController* controller)
    : _context(context), _backend(std::make_unique<TTDControlBackend>(context, controller))
{
}

TTDControl::~TTDControl() = default;

StateNode TTDControl::StatusBody(const TimeTravelController* controller)
{
    return StatusBodyOf(controller);
}

StateNode TTDControl::StatusBody(std::nullptr_t)
{
    return StatusBodyOf(static_cast<const TimeTravelController*>(nullptr));
}

void TTDControl::AddWriteJournal(StateNode& body, const TimeTravelController& controller)
{
    AddWriteJournalOf(body, controller);
}

/// endregion </Backends>

/// region <Verbs>


const std::vector<std::string>& TTDControl::Verbs()
{
    static const std::vector<std::string> verbs = {
        "status", "start", "stop", "invalidate", "history-limit", "journal", "journal-build", "journal-build-cancel",
        "position", "seek", "step-back", "step-forward", "resume", "step-instruction", "reverse-step", "reverse-step-over",
        "markers", "bookmarks", "bookmark-add", "bookmark-note", "bookmark-delete", "bookmark-export",
        "port-events", "find-last", "reverse-continue", "probe-frames", "coverage-probe", "coverage-scan", "coverage-rare", "coverage-summary",
        "timeline", "cause-chain", "backtrace", "find-event", "explain-frame", "inputs", "activity", "diff", "replay-check", "seek-check", "memory-at", "memory-series", "memory-diff", "screen-at", "file-info", "dump", "load", "export-clip",
        "branches", "branch-info", "branch-create", "branch-switch", "branch-update", "branch-delete", "branch-prune",
        "watches"};
    return verbs;
}

const std::vector<std::string>& TTDControl::OptionsFor(const std::string& verb)
{
    static const std::map<std::string, std::vector<std::string>> options = {
        {"start", {"journal", "history_limit_frames", "history_limit_bytes", "black_box", "minutes"}},
        {"invalidate", {"reason"}},
        {"history-limit", {"frames", "bytes"}},
        {"journal", {"enabled"}},
        {"journal-build", {"from_frame", "to_frame"}},
        {"seek", {"frame", "tinframe", "bookmark", "cpu", "instruction"}},
        {"resume", {"frame", "tinframe", "media"}},
        {"step-instruction", {"dir", "cpu", "count", "kind", "pc", "max_frames"}},
        {"reverse-step", {"count", "tstates", "scanlines", "cpu"}},
        {"reverse-step-over", {"cpu"}},
        {"bookmarks", {"tag", "text"}},
        {"bookmark-add", {"label", "frame", "tinframe", "note", "tags", "watch", "context", "color"}},
        {"bookmark-note", {"label", "note", "append", "tags", "add_tags", "remove_tags", "rename", "color"}},
        {"bookmark-export", {"format", "tag", "title", "path"}},
        {"bookmark-delete", {"label"}},
        {"port-events", {"*"}},
        {"find-last", {"addr", "addr_from", "addr_to", "access", "value", "pc_from", "pc_to", "phys_page", "space",
                       "before_frame", "before_tin", "before", "changes_only", "all", "limit", "from_frame"}},
        {"reverse-continue", {"pcs", "phys_page", "all", "first_per_pc", "condition", "limit", "before_frame",
                              "before_tin", "before", "from_frame", "cpu", "max_frames"}},
        {"coverage-probe", {"frame", "kind", "addr_from", "addr_to", "phys_page", "space"}},
        {"coverage-scan", {"from_frame", "to_frame", "kind", "addr_from", "addr_to", "phys_page", "space", "limit",
                           "order", "ranges"}},
        {"probe-frames", {"probe", "address", "end", "page", "port_mask", "if", "probes", "from_frame", "to_frame",
                          "limit"}},
        {"coverage-rare", {"from_frame", "to_frame", "kind", "addr_from", "addr_to", "phys_page", "space",
                           "max_frames", "limit"}},
        {"memory-at", {"space", "offset", "length", "frame", "tinframe"}},
        {"memory-diff", {"space", "from_frame", "to_frame", "limit"}},
        {"memory-series", {"ranges", "from_frame", "to_frame", "step", "frames", "changes_only", "format", "limit",
                           "max_bytes"}},
        {"screen-at", {"frame", "which", "format", "area", "encoding"}},
        {"coverage-summary", {"from_frame", "to_frame", "kind", "bucket_size", "limit"}},
        {"timeline", {"from_frame", "to_frame", "bucket_size", "limit", "buckets", "ports", "min_phase_ms", "file", "branch"}},
        {"cause-chain", {"addr", "phys_page", "reg", "frame", "tinframe", "depth", "max_links", "max_frames", "flags",
                         "text"}},
        {"backtrace", {"frame", "tinframe", "max_depth", "max_slots", "text"}},
        {"find-event", {"kind", "cond", "addr", "addr_to", "phys_page", "size", "value", "bit", "exact", "min_changed",
                        "dir", "port", "port_mask", "value_mask", "key", "pressed", "order", "from_frame", "to_frame",
                        "limit", "max_frames", "text"}},
        {"explain-frame", {"frame", "sections", "limit", "text"}},
        {"inputs", {"from_frame", "to_frame", "branch", "kinds", "limit", "text"}},
        {"activity", {"from_frame", "to_frame", "columns", "rows", "page_rows", "space", "kinds", "text"}},
        {"diff", {"from_frame", "from_tinframe", "to_frame", "to_tinframe", "sections", "limit", "writers", "text"}},
        {"replay-check", {"from_frame", "to_frame", "stride", "limit", "text"}},
        {"seek-check", {"enabled"}},
        {"file-info", {"path"}},
        {"dump", {"path", "lineage"}},
        {"branches", {"scope", "created_by", "run", "tag", "name_prefix", "pinned", "min_length", "max_length",
                      "created_after", "created_before", "limit", "offset"}},
        {"branch-info", {"branch"}},
        {"branch-create", {"branch", "frame", "tinframe", "name", "reason", "tags", "note", "pinned", "run",
                           "created_by", "media", "run_frames", "input", "read", "go_back", "poke", "regs"}},
        {"branch-prune", {"scope", "created_by", "run", "tag", "name_prefix", "pinned", "min_length", "max_length",
                          "created_after", "created_before", "dry_run"}},
        {"branch-switch", {"branch", "frame", "tinframe", "to"}},
        {"branch-update", {"branch", "name", "note", "tags", "add_tags", "remove_tags", "pinned", "color"}},
        {"branch-delete", {"branch", "force"}},
        {"watches", {"action", "name", "new_name", "space", "address", "page", "size", "signed", "format", "view",
                     "position", "list", "text"}},
        {"load", {"path"}},
        {"export-clip", {"from", "to", "path", "chunk", "codec", "scale"}},
    };
    static const std::vector<std::string> none;
    auto it = options.find(verb);
    return it == options.end() ? none : it->second;
}

TTDReply TTDControl::Execute(const TTDRequest& request)
{
    std::string verb = request.verb;
    std::transform(verb.begin(), verb.end(), verb.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto& verbs = Verbs();
    if (std::find(verbs.begin(), verbs.end(), verb) == verbs.end())
    {
        std::string known;
        for (const std::string& v : verbs)
            known += (known.empty() ? "" : ", ") + v;
        return Fail(TTDControlError::BadRequest, "unknown time-travel verb '" + request.verb + "' (verbs: " + known + ")");
    }

    // A long verb as a job (PLAN #122 S2): async=true queues it and answers the job at once; async=false is the
    // call as before
    bool async = false;
    if (const auto it = request.options.find("async"); it != request.options.end())
    {
        if (!jobs::ParseAsync(it->second, async))
            return Fail(TTDControlError::BadRequest, "async must be true or false (got '" + it->second + "')");
        if (async)
        {
            const auto& asyncVerbs = AsyncVerbs();
            if (std::find(asyncVerbs.begin(), asyncVerbs.end(), verb) == asyncVerbs.end())
            {
                std::string list;
                for (const std::string& v : asyncVerbs)
                    list += (list.empty() ? "" : ", ") + v;
                return Fail(TTDControlError::BadRequest,
                            "'" + verb + "' answers at once: async=true is for the long verbs (" + list + ")");
            }
        }
    }

    // Every option name is checked, so a typo fails the same way on every surface
    const auto& allowed = OptionsFor(verb);
    const bool anyName = allowed.size() == 1 && allowed.front() == "*";
    for (const auto& [name, value] : request.options)
    {
        (void)value;
        if (name == "async")
            continue;
        if (!anyName && std::find(allowed.begin(), allowed.end(), name) == allowed.end())
        {
            std::string list;
            for (const std::string& o : allowed)
                list += (list.empty() ? "" : ", ") + o;
            return Fail(TTDControlError::BadRequest, "'" + verb + "' has no option '" + name + "'" +
                                                         (list.empty() ? std::string(" (it takes none)")
                                                                       : " (options: " + list + ")"));
        }
    }

    if (request.options.count("async") != 0)
    {
        TTDRequest inner{verb, request.options};
        inner.options.erase("async");
        if (async)
        {
            // A search's request is checked here: a bad one is refused at once, no job is made for it
            if (TTDReply bad = _backend->CheckJobRequest(verb, inner); !bad.Ok())
                return bad;
            return SubmitJob(verb, inner);
        }
        return _backend->Execute(verb, inner);
    }
    return _backend->Execute(verb, request);
}

const std::vector<std::string>& TTDControl::AsyncVerbs()
{
    static const std::vector<std::string> verbs = {"dump",          "load",          "probe-frames",
                                                   "memory-series", "find-event",    "replay-check",
                                                   "export-clip",   "journal-build", "branch-create",
                                                   "find-last",     "reverse-continue"};
    return verbs;
}

TTDReply TTDControl::SubmitJob(const std::string& verb, const TTDRequest& request)
{
    Emulator* emulator = _context != nullptr ? _context->pEmulator : nullptr;
    if (emulator == nullptr)
        return Fail(TTDControlError::NotAvailable, "async needs an emulator instance");
    // The verbs whose loops poll the job's cancel (jobs::CurrentCancelRequested) or that have their own stop
    static const std::set<std::string> cancellable = {"probe-frames", "memory-series", "journal-build", "find-last",
                                                      "reverse-continue"};
    const bool canStop = cancellable.count(verb) != 0;
    std::function<void(Emulator&)> onCancel;
    if (verb == "journal-build")
        onCancel = [](Emulator& e) { (void)TTDControl(e.GetContext()).Execute({"journal-build-cancel", {}}); };
    std::string error;
    const uint64_t id = jobs::SubmitOnInstance(
        emulator->GetId(), "ttd." + verb, "ttd@" + emulator->GetId(), jobs::Summary(verb, request.options), canStop,
        [request](Emulator& e, jobs::Context& job) {
            const TTDReply reply = TTDControl(e.GetContext()).Execute(request);
            jobs::Outcome outcome;
            outcome.ok = reply.Ok();
            outcome.status = reply.HttpStatus();
            outcome.error = reply.message;
            outcome.result = reply.ToValue();
            const StateNode* cancelled = reply.body.find("cancelled");
            outcome.cancelled = job.CancelRequested() && cancelled != nullptr && cancelled->b;
            if (const StateNode* text = reply.body.find("text"); text != nullptr && text->kind == StateNode::Kind::String)
                outcome.text = text->s;
            else
                outcome.text = jobs::ResultText(outcome.status, outcome.result);
            return outcome;
        },
        std::move(onCancel), error);
    if (id == 0)
        return Fail(TTDControlError::Conflict, "the job was not queued: " + error);
    TTDReply reply;
    reply.accepted = true;
    reply.body = jobs::AcceptedBody(id);
    reply.body["verb"] = verb;
    return reply;
}

TTDReply TTDControlBackend::Execute(const std::string& verb, const TTDRequest& request)
{
    // Status answers without time travel too: it is the capability probe. So do the
    // coverage queries: "no index" (index_available false) is their answer then
    if (verb == "status")
        return Status();
    if (verb == "coverage-probe")
        return CoverageProbe(request);
    if (verb == "coverage-scan")
        return CoverageScan(request);
    if (verb == "coverage-rare")
        return CoverageRare(request);
    if (verb == "coverage-summary")
        return CoverageSummary(request);
    // A file on disk is described without any instance
    if (verb == "file-info")
        return FileInfo(request);
    if (!_manager)
        return Fail(TTDControlError::NotAvailable, "TTD engine not available in this build");
    return Run(verb, request);
}

TTDReply TTDControlBackend::CheckJobRequest(const std::string& verb, const TTDRequest& request)
{
    // The searches (RQ-1): their options are parsed as the verb parses them, so a typo or a condition that does not
    // compile is the call's refusal, not a failed job. The other long verbs refuse inside their job, as before
    if (verb != "find-last" && verb != "reverse-continue")
        return TTDReply{};
    if (!_manager)
        return Fail(TTDControlError::NotAvailable, "TTD engine not available in this build");
    if (verb == "find-last")
    {
        TTDSearchQuery q;
        TTDFindOptions find;
        if (std::optional<TTDReply> bad = ParseFindLast(request, q, find))
            return *bad;
        return TTDReply{};
    }
    // A card CPU's reverse-continue is a move bounded by max_frames, not a search of the window
    std::optional<DebugCpuId> cpu;
    if (TTDReply fail; !CardCpuOf(request, cpu, fail))
        return fail;
    if (cpu)
        return Fail(TTDControlError::BadRequest, "reverse-continue on a card CPU is a move bounded by max_frames: it "
                                                 "answers at once, async=true is for the main CPU's search");
    if (Option(request, "max_frames"))
        return Fail(TTDControlError::BadRequest,
                    "'max_frames' needs 'cpu' naming a sound card's CPU (gs, neogs, ms or multisound)");
    TTDReverseContinueQuery query;
    if (std::optional<TTDReply> bad = ParseReverseContinue(request, query))
        return *bad;
    if (const std::string error = _manager->CheckReverseCondition(query.condition); !error.empty())
        return Fail(TTDControlError::BadRequest, error);
    return TTDReply{};
}

TTDReply TTDControlBackend::Run(const std::string& verb, const TTDRequest& request)
{
    using coordinator::OpKind;
    // A move in time restores a checkpoint under the machine: not while its thread stands inside another CPU's run
    // (a General Sound breakpoint or a live card step), where the rest of that run and of the frame end would go on
    // over the restored machine (debuggers.md §7). The machine leaves it first: it runs on to the next main CPU
    // instruction start, the cards' stops dropped, and pauses there (D-3: a move right after a live card step at the
    // history's end). A start there waits for the next frame boundary (StartRecording)
    static const std::set<std::string> moves = {"seek", "step-back", "step-forward", "step-instruction",
                                                "reverse-step-over", "reverse-step", "reverse-continue", "resume",
                                                "branch-switch", "branch-create", "load"};
    if (_context && _context->pEmulator && _context->pEmulator->IsParkedInsideCardRun() && moves.count(verb))
    {
        std::string error;
        if (!_context->pEmulator->LeaveCardRun(error))
            return Fail(TTDControlError::Conflict, error);
    }
    // A move on a card CPU (the `cpu` option naming a card)
    if (verb == "seek" || verb == "step-instruction" || verb == "reverse-step" || verb == "reverse-continue" ||
        verb == "reverse-step-over")
    {
        std::optional<DebugCpuId> cpu;
        if (TTDReply fail; !CardCpuOf(request, cpu, fail))
            return fail;
        if (cpu)
            return AsOperation(OpKind::TimelineSeek, verb, request,
                               [&]() { return WithCheck(CardMove(verb, *cpu, request)); });
        const char* cardOnly = Option(request, "instruction")  ? "instruction"
                               : Option(request, "max_frames") ? "max_frames"
                               : verb == "step-instruction" && Option(request, "count") ? "count"
                               : verb == "step-instruction" && Option(request, "kind")  ? "kind"
                               : verb == "step-instruction" && Option(request, "pc")    ? "pc"
                                                                                        : nullptr;
        if (cardOnly)
            return Fail(TTDControlError::BadRequest, std::string("'") + cardOnly +
                                                         "' needs 'cpu' naming a sound card's CPU (gs, neogs, ms "
                                                         "or multisound)");
    }
    if (verb == "start")
        return AsOperation(OpKind::TtdStart, verb, request, [&]() { return Start(request); });
    if (verb == "stop")
        return AsOperation(OpKind::TtdStop, verb, request, [&]() { return Stop(); });
    if (verb == "invalidate")
        return AsOperation(OpKind::TtdDiscard, verb, request, [&]() { return Invalidate(request); });
    if (verb == "history-limit")
        return HistoryLimit(request);
    if (verb == "journal")
        return Journal(request);
    if (verb == "journal-build")
        return JournalBuild(request);
    if (verb == "journal-build-cancel")
        return JournalBuildCancel();
    if (verb == "position")
        return Position();
    if (verb == "seek")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(Seek(request)); });
    if (verb == "step-back" || verb == "step-forward")
        return AsOperation(OpKind::TimelineSeek, verb, request,
                           [&]() { return WithCheck(StepFrame(verb == "step-forward")); });
    if (verb == "resume")
        return Resume(request);
    if (verb == "step-instruction")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(StepInstruction(request)); });
    if (verb == "reverse-step-over")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(ReverseStepOver()); });
    if (verb == "reverse-step")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(ReverseStep(request)); });
    if (verb == "timeline")
        return Timeline(request);
    if (verb == "cause-chain")
        return CauseChain(request);
    if (verb == "backtrace")
        return Backtrace(request);
    if (verb == "find-event")
        return FindEvent(request);
    if (verb == "explain-frame")
        return ExplainFrame(request);
    if (verb == "inputs")
        return Inputs(request);
    if (verb == "activity")
        return Activity(request);
    if (verb == "diff")
        return DiffMoments(request);
    if (verb == "replay-check")
        return ReplayCheck(request);
    if (verb == "seek-check")
        return SeekCheck(request);
    if (verb == "markers")
        return Markers();
    if (verb == "bookmarks")
        return Bookmarks(request);
    if (verb == "bookmark-add")
        return BookmarkAdd(request);
    if (verb == "bookmark-note")
        return BookmarkNote(request);
    if (verb == "bookmark-export")
        return BookmarkExport(request);
    if (verb == "bookmark-delete")
        return BookmarkDelete(request);
    if (verb == "port-events")
        return PortEvents(request);
    if (verb == "find-last")
        return FindLast(request);
    if (verb == "probe-frames")
        return ProbeFrames(request);
    if (verb == "reverse-continue")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(ReverseContinue(request)); });
    if (verb == "dump")
        return Dump(request);
    if (verb == "load")
        return AsOperation(OpKind::TtdLoad, verb, request, [&]() { return Load(request); });
    if (verb == "export-clip")
        return ExportClip(request);
    if (verb == "memory-at")
        return MemoryAt(request);
    if (verb == "memory-diff")
        return MemoryDiff(request);
    if (verb == "memory-series")
        return MemorySeries(request);
    if (verb == "screen-at")
        return ScreenAt(request);
    if (verb == "branches")
        return Branches(request);
    if (verb == "branch-switch")
        return AsOperation(OpKind::TimelineSeek, verb, request, [&]() { return WithCheck(BranchSwitch(request)); });
    if (verb == "branch-update")
        return BranchUpdate(request);
    if (verb == "branch-delete")
        return BranchDelete(request);
    if (verb == "branch-info")
        return BranchInfo(request);
    if (verb == "branch-create")
        return BranchCreate(request);
    if (verb == "branch-prune")
        return BranchPrune(request);
    if (verb == "watches")
        return Watches(request);
    return Fail(TTDControlError::Internal, "verb '" + verb + "' has no implementation");
}

TTDReply TTDControlBackend::AsOperation(coordinator::OpKind kind, const std::string& verb,
                                          const TTDRequest& request, const std::function<TTDReply()>& run)
{
    coordinator::IMachineOps* ops = _context ? _context->pMachineOps : nullptr;
    if (!ops)
        return run();
    coordinator::MachineOp op;
    op.kind = kind;
    op.summary = verb;
    for (const auto& [name, value] : request.options)
        op.summary += " " + name + "=" + value;
    TTDReply reply;
    const coordinator::OpResult result = ops->RunOwnLocked(std::move(op), [&](coordinator::OpStage& stage) {
        stage.CommitPoint();
        reply = run();
        if (!reply.Ok())
            stage.error = reply.message;
        return reply.Ok();
    });
    if (result.status == coordinator::OpStatus::Refused)
        return Fail(TTDControlError::Conflict, result.reason);
    return reply;
}

TTDReply TTDControlBackend::WithCheck(TTDReply reply) const
{
    if (reply.Ok())
        reply.body["check"] = CheckNode(_manager->LastEngineCheck());
    return reply;
}

/// A branch named in a reply: {id, guid, name}
StateNode BranchRefNode(const TTDBranchInfo& b)
{
    StateNode node = StateNode::Object();
    node["id"] = static_cast<uint64_t>(b.id);
    node["guid"] = TTDGuidToString(b.guid);
    node["name"] = b.meta.name;
    return node;
}

/// A branch with its place in the tree and its metadata (the branches verb)
StateNode BranchNode(const TTDBranchInfo& b, const TTDSessionInfo& info)
{
    StateNode node = BranchRefNode(b);
    node["parent"] = b.parent == kTTDNoBranch ? StateNode() : StateNode(static_cast<uint64_t>(b.parent));
    if (b.parent != kTTDNoBranch)
        node["fork"] = TimePointNode({b.fork.frame, static_cast<uint32_t>(b.fork.tInFrame)});
    else
        node["fork"] = StateNode();
    // The active branch records on: its end is the session's
    TTDTimePoint end{b.end.frame, static_cast<uint32_t>(b.end.tInFrame)};
    if (b.id == info.activeBranch && info.currentEndFrame > end.frame)
        end = {info.currentEndFrame, 0};
    node["end"] = TimePointNode(end);
    node["length"] = end.frame >= b.fork.frame ? end.frame - b.fork.frame : 0;
    node["created_by"] = b.meta.createdBy;
    node["created_host_micros"] = b.meta.createdHostMicros;
    node["reason"] = b.meta.reason;
    node["run"] = StringOrNull(b.meta.run);
    StateNode tags = StateNode::Array();
    for (const std::string& t : b.meta.tags)
        tags.push(t);
    node["tags"] = tags;
    node["note"] = b.meta.note;
    node["pinned"] = b.meta.pinned;
    node["color"] = b.meta.color < 0 ? StateNode() : StateNode(static_cast<unsigned>(b.meta.color));
    node["children"] = static_cast<uint64_t>(b.children.size());
    node["active"] = b.id == info.activeBranch;
    bool onLineage = false;
    for (const TTDLineageSpan& span : info.branches->lineage)
        onLineage = onLineage || span.branch == b.id;
    node["on_lineage"] = onLineage;
    return node;
}

/// A card CPU's place (gs-debugger design §8): its instruction count and PC, and where the main CPU stands beside it
StateNode CardPositionNode(const TTDCardPosition& p)
{
    StateNode node = StateNode::Object();
    node["cpu"] = DebugCpuName(p.cpu);
    node["known"] = p.known;
    node["instruction"] = p.known ? StateNode(p.instruction) : StateNode();
    node["pc"] = static_cast<unsigned>(p.pc);
    node["card_position"] = p.cardPosition;
    node["caught_up"] = p.caughtUp;
    StateNode main = TimePointNode(p.mainBoundary);
    main["pc"] = static_cast<unsigned>(p.mainPc);
    main["t_offset"] = static_cast<unsigned>(p.tOffset);
    main["inside"] = p.inside;
    node["main"] = main;
    return node;
}

/// Every card CPU's readout as the last move left it (an empty array: no card with a CPU)
StateNode CardsNode(const TimeTravelController* manager)
{
    StateNode cards = StateNode::Array();
    if (manager)
        for (const TTDCardPosition& p : manager->PublishedCardPositions())
            cards.push(CardPositionNode(p));
    return cards;
}

StateNode StatusBodyOf(const TimeTravelController* manager)
{
    StateNode ret = StateNode::Object();
    if (!manager)
    {
        // The idle answer: automation detects "TTD not available" by ttd_available
        ret["state"] = TTDSessionStateToString(TTDSessionState::Idle);
        for (const char* key : {"session_start_frame", "current_end_frame", "checkpoint_count", "page_store_bytes",
                                "page_store_used_bytes", "baseline_frames_captured", "session_heap_bytes",
                                "bookmark_count", "input_event_count", "external_event_count"})
            ret[key] = 0;
        ret["input_history_complete"] = true;
        ret["port_journal_active"] = false;
        for (const char* key : {"history_limit_frames", "history_limit_bytes", "history_bytes", "evicted_checkpoints",
                                "evicted_to_disk_segments", "evicted_to_disk_checkpoints", "read_back_segments",
                                "read_back_bytes", "read_back_capacity", "read_back_loads", "read_back_hits",
                                "read_back_failures"})
            ret[key] = 0;
        ret["disk_tier_active"] = false;
        ret["port_journal_off_reason"] = StateNode();
        for (const char* key : {"port_read_count", "port_write_count", "port_journal_bytes",
                                "port_replay_value_mismatches", "port_replay_divergences", "seek_checks",
                                "seek_check_divergences"})
            ret[key] = 0;
        ret["check_seeks"] = false;
        ret["last_seek_divergence"] = StateNode();
        ret["ttd_available"] = false;
        ret["backend"] = StateNode();
        ret["recording_paused"] = false;
        ret["start_pending"] = false;
        ret["earliest"] = StateNode();
        ret["black_box"] = false;
        ret["recording_folder"] = StateNode();
        ret["cards"] = StateNode::Array();
        return ret;
    }
    ret["cards"] = CardsNode(manager);   // both CPUs: the main CPU's place is the position, the cards' here

    const TTDSessionInfo info = manager->ReadSessionInfo();
    ret["state"] = TTDSessionStateToString(info.state);
    // Browsing the history: how exactly the position the machine stands on came back
    if (info.state == TTDSessionState::Detached)
        ret["check"] = CheckNode(info.lastCheck);
    ret["session_start_frame"] = info.sessionStartFrame;
    ret["current_end_frame"] = info.currentEndFrame;
    ret["checkpoint_count"] = static_cast<uint64_t>(info.checkpointCount);
    ret["page_store_bytes"] = static_cast<uint64_t>(info.pageStoreBytes);
    ret["page_store_used_bytes"] = static_cast<uint64_t>(info.pageStoreUsedBytes);
    ret["baseline_frames_captured"] = static_cast<uint64_t>(info.baselineFramesCaptured);
    ret["session_heap_bytes"] = static_cast<uint64_t>(info.sessionHeapBytes);
    ret["bookmark_count"] = static_cast<uint64_t>(info.bookmarkCount);
    ret["input_event_count"] = static_cast<uint64_t>(info.inputEventCount);
    ret["external_event_count"] = static_cast<uint64_t>(info.externalEventCount);
    ret["input_history_complete"] = info.inputHistoryComplete;
    // Port-read journal: whether replay is isolated from media and host devices
    ret["port_journal_active"] = info.portJournalActive;
    // History limit: the oldest checkpoints are released beyond it while recording
    ret["history_limit_frames"] = info.historyLimitFrames;
    ret["history_limit_bytes"] = info.historyLimitBytes;
    ret["history_bytes"] = static_cast<uint64_t>(info.historyBytes);
    ret["evicted_checkpoints"] = static_cast<uint64_t>(info.evictedCheckpoints);
    AddDiskTier(ret, info);
    ret["port_journal_off_reason"] = StringOrNull(info.portJournalOffReason);
    ret["port_read_count"] = static_cast<uint64_t>(info.portReadCount);
    ret["port_write_count"] = static_cast<uint64_t>(info.portWriteCount);
    ret["port_journal_bytes"] = static_cast<uint64_t>(info.portJournalBytes);
    ret["port_replay_value_mismatches"] = static_cast<uint64_t>(info.portReplayValueMismatches);
    ret["port_replay_divergences"] = static_cast<uint64_t>(info.portReplayDivergences);
    // check_seeks (seek-check): every seek checks its frame's replay
    ret["check_seeks"] = info.checkSeeks;
    ret["seek_checks"] = info.seekChecks;
    ret["seek_check_divergences"] = info.seekCheckDivergences;
    ret["last_seek_divergence"] = StringOrNull(info.lastSeekDivergence);
    ret["ttd_available"] = true;
    // The implementation that records: always the engine since v1 was deleted (Phase 6)
    ret["backend"] = "engine";
    ret["black_box"] = BlackBoxOf(manager);
    ret["recording_folder"] = StringOrNull(RecordingFolderOf(manager));
    ret["loaded_from_file"] = info.loadedFromFile;
    ret["source_path"] = info.sourcePath;
    ret["captured_at_unix_ms"] = info.capturedAtUnixMs;
    ret["model_id"] = static_cast<unsigned>(info.modelId);
    ret["model_ram_pages"] = static_cast<unsigned>(info.modelRamPages);
    // The recorded machine (null while there is no session) and, for a loaded
    // file, the instance that recorded it
    ret["machine"] = info.checkpointCount != 0 ? TTDControl::RecordedMachineBody(info.machine) : StateNode();
    ret["recorded_by"] = StringOrNull(info.recordedBy);
    ret["write_journal_records"] = static_cast<uint64_t>(info.writeJournalRecords);
    ret["write_journal_bytes"] = static_cast<uint64_t>(info.writeJournalBytes);
    ret["coverage_index_frames"] = static_cast<uint64_t>(info.coverageIndexFrames);
    ret["coverage_index_bytes"] = static_cast<uint64_t>(info.coverageIndexBytes);
    // Why the last session with history was dropped (null when none was):
    // tells an agent why its recording is gone, e.g. a device TTD cannot follow
    ret["last_drop_reason"] = StringOrNull(info.lastDropReason);
    // Why the last recording stopped when no stop request ended it (FR-17: a feature
    // switched off); null otherwise
    ret["last_stop_reason"] = StringOrNull(info.lastStopReason);
    ret["recording_paused"] = info.recordingPaused;
    // A start asked while the machine stood inside a card's run: the recording begins at the next frame boundary
    ret["start_pending"] = info.startPending;
    // D12: the earliest position kept - where "jump to start" goes (branch 0: the trunk)
    if (info.checkpointCount)
    {
        StateNode earliest = StateNode::Object();
        earliest["branch"] = 0;
        earliest["frame"] = info.sessionStartFrame;
        earliest["tinframe"] = 0;
        ret["earliest"] = earliest;
    }
    else
        ret["earliest"] = StateNode();
    // Why time travel is not available for this machine at all (null when it is)
    ret["unavailable_reason"] = StringOrNull(info.unavailableReason);
    // Branches (TTD branches): only once the session has more than the trunk
    if (info.branches)
    {
        if (const TTDBranchInfo* active = info.branches->Find(info.activeBranch))
            ret["branch"] = BranchRefNode(*active);
        if (const TTDBranchInfo* viewed = info.branches->Find(info.viewedBranch))
            ret["viewed_branch"] = BranchRefNode(*viewed);
        ret["branch_count"] = static_cast<uint64_t>(info.branches->branches.size());
    }
    AddWriteJournalOf(ret, *manager);
    return ret;
}

void AddWriteJournalOf(StateNode& body, const TimeTravelController& manager)
{
    const TTDSessionInfo info = manager.ReadSessionInfo();
    body["write_journal_enabled"] = info.writeJournalEnabled;
    body["write_journal_complete"] = info.writeJournalComplete;
    StateNode spans = StateNode::Array();
    for (const auto& [from, to] : info.writeJournalSpans)
    {
        StateNode span = StateNode::Object();
        span["from_frame"] = from.frame;
        span["from_tinframe"] = static_cast<unsigned>(from.tInFrame);
        span["to_frame"] = to.frame;
        span["to_tinframe"] = static_cast<unsigned>(to.tInFrame);
        spans.push(span);
    }
    body["write_journal_segments"] = spans;
    const TTDJournalBuildState build = manager.GetJournalBuildState();
    StateNode b = StateNode::Object();
    b["active"] = build.active;
    b["done"] = build.done;
    b["total"] = build.total;
    body["write_journal_build"] = b;
}

TTDReply TTDControlBackend::Status()
{
    TTDReply reply;
    reply.body = StatusBodyOf(_manager);
    return reply;
}

TTDReply TTDControlBackend::Start(const TTDRequest& request)
{
    // Time travel not available for this machine at all (a ZX-Poly member)
    if (!_manager->GetUnavailableReason().empty())
    {
        StateNode body = StateNode::Object();
        body["state"] = TTDSessionStateToString(_manager->GetState());
        return Fail(TTDControlError::Conflict, _manager->GetUnavailableReason(), body);
    }

    // journal: record the write journal (D40). Absent: the current choice stands (Lua and
    // Python start() keep ttd_set_journal_enabled; the WebAPI and the CLI pass false)
    bool journal = false;
    const std::string* journalText = Option(request, "journal");
    if (journalText && !ParseBool(*journalText, journal))
        return Fail(TTDControlError::BadRequest, "journal must be true or false");

    // Optional history limit, the same as the history-limit verb
    const TTDSessionInfo current = _manager->ReadSessionInfo();
    uint64_t limitFrames = current.historyLimitFrames;
    uint64_t limitBytes = current.historyLimitBytes;
    const std::string* framesText = Option(request, "history_limit_frames");
    const std::string* bytesText = Option(request, "history_limit_bytes");
    if ((framesText && !ParseU64(*framesText, limitFrames)) || (bytesText && !ParseU64(*bytesText, limitBytes)))
        return Fail(TTDControlError::BadRequest,
                    "history_limit_frames and history_limit_bytes must be non-negative integers (0 = no limit)");

    // black_box: a recording that keeps the last `minutes` (default 5) and never
    // holds the machine at real speed (D29; the engine only). Absent or false: an
    // explicit recording, which holds the acceleration lock
    bool blackBox = false;
    const std::string* blackBoxText = Option(request, "black_box");
    if (blackBoxText && !ParseBool(*blackBoxText, blackBox))
        return Fail(TTDControlError::BadRequest, "black_box must be true or false");
    uint64_t minutes = 5;
    const std::string* minutesText = Option(request, "minutes");
    if (minutesText && (!ParseU64(*minutesText, minutes) || minutes == 0 || minutes > 24 * 60))
        return Fail(TTDControlError::BadRequest, "minutes must be an integer from 1 to 1440");

    const bool alreadyRecording = _manager->IsRecording();
    if (!alreadyRecording)
        _manager->SetBlackBox(blackBox, static_cast<uint32_t>(minutes));
    if (!alreadyRecording && journalText)
        _manager->SetEnableWriteJournal(journal);
    if (framesText || bytesText)
        _manager->SetHistoryLimit(limitFrames, limitBytes);
    const bool ok = _manager->StartRecording();

    TTDReply reply;
    reply.body["started"] = ok && !alreadyRecording;
    reply.body["already_active"] = alreadyRecording;
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    reply.body["write_journal_enabled"] = _manager->GetEnableWriteJournal();
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    reply.body["history_limit_frames"] = info.historyLimitFrames;
    reply.body["history_limit_bytes"] = info.historyLimitBytes;
    reply.body["black_box"] = BlackBoxOf(_manager);
    // Asked inside a card's run (a General Sound breakpoint): started, it begins at the next frame boundary (state
    // idle until then)
    reply.body["start_pending"] = _manager->IsStartPending();
    if (!ok)
    {
        // A refusal says why (a device table that does not build, a machine not ready): 409 with the reason
        const std::string& why = _manager->LastStartError();
        return Fail(TTDControlError::Conflict,
                    "the recording did not start: " + (why.empty() ? std::string("see the log") : why), reply.body);
    }
    return reply;
}

TTDReply TTDControlBackend::Stop()
{
    const bool wasRecording = _manager->IsRecording();
    _manager->StopRecording();
    TTDReply reply;
    reply.body["stopped"] = wasRecording;
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    return reply;
}

TTDReply TTDControlBackend::Invalidate(const TTDRequest& request)
{
    const std::string* reasonText = Option(request, "reason");
    const std::string reason = reasonText && !reasonText->empty() ? *reasonText : "invalidate";
    if (const std::string refusal = _manager->RecordingGuard(TTDGuardedAction::Invalidate); !refusal.empty())
        return Fail(TTDControlError::Conflict, refusal);
    _manager->InvalidateSession(reason.c_str());
    TTDReply reply;
    reply.body["invalidated"] = true;
    reply.body["reason"] = reason;
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    return reply;
}

TTDReply TTDControlBackend::HistoryLimit(const TTDRequest& request)
{
    TTDSessionInfo info = _manager->ReadSessionInfo();
    const std::string* framesText = Option(request, "frames");
    const std::string* bytesText = Option(request, "bytes");
    if (framesText || bytesText)
    {
        uint64_t frames = info.historyLimitFrames;
        uint64_t bytes = info.historyLimitBytes;
        if ((framesText && !ParseU64(*framesText, frames)) || (bytesText && !ParseU64(*bytesText, bytes)))
            return Fail(TTDControlError::BadRequest, "frames and bytes must be non-negative integers (0 = no limit)");
        _manager->SetHistoryLimit(frames, bytes);
        info = _manager->ReadSessionInfo();
    }
    TTDReply reply;
    reply.body["history_limit_frames"] = info.historyLimitFrames;
    reply.body["history_limit_bytes"] = info.historyLimitBytes;
    reply.body["history_bytes"] = static_cast<uint64_t>(info.historyBytes);
    reply.body["evicted_checkpoints"] = static_cast<uint64_t>(info.evictedCheckpoints);
    AddDiskTier(reply.body, info);
    reply.body["checkpoint_count"] = static_cast<uint64_t>(info.checkpointCount);
    reply.body["session_start_frame"] = info.sessionStartFrame;
    reply.body["current_end_frame"] = info.currentEndFrame;
    reply.body["state"] = TTDSessionStateToString(info.state);
    return reply;
}

TTDReply TTDControlBackend::Journal(const TTDRequest& request)
{
    if (const std::string* value = Option(request, "enabled"))
    {
        bool enabled = false;
        if (!ParseBool(*value, enabled))
            return Fail(TTDControlError::BadRequest, "enabled must be true or false");
        if (!_manager->SwitchWriteJournal(enabled))
            return Fail(TTDControlError::Conflict, "write journal not available");
    }
    TTDReply reply;
    AddWriteJournalOf(reply.body, *_manager);
    // The choice for recordings, also without a session (write_journal_enabled: recorded now)
    reply.body["write_journal_setting"] = _manager->GetEnableWriteJournal();
    reply.body["write_journal_records"] = static_cast<uint64_t>(_manager->GetSessionInfo().writeJournalRecords);
    return reply;
}

TTDReply TTDControlBackend::JournalBuild(const TTDRequest& request)
{
    if (TTDReply refusal; RefuseWhileRecording(refusal))
        return refusal;
    uint64_t from = 0;
    uint64_t to = UINT64_MAX;
    const std::string* fromText = Option(request, "from_frame");
    const std::string* toText = Option(request, "to_frame");
    if ((fromText && !ParseU64(*fromText, from)) || (toText && !ParseU64(*toText, to)))
        return Fail(TTDControlError::BadRequest, "from_frame and to_frame must be non-negative integers");

    PauseAndConfirm();
    const TTDJournalBuildResult r = _manager->BuildWriteJournalFrames(from, to);
    NotifyFrameRefresh();

    StateNode body = StateNode::Object();
    body["ok"] = r.ok;
    if (!r.ok)
        body["error"] = r.error;
    body["cancelled"] = r.cancelled;
    body["frames_built"] = r.framesBuilt;
    body["frames_covered"] = r.framesCovered;
    body["frames_refused"] = r.framesRefused;
    body["records"] = r.records;
    AddWriteJournalOf(body, *_manager);
    if (!r.ok)
        return Fail(TTDControlError::Conflict, r.error, body);
    TTDReply reply;
    reply.body = body;
    return reply;
}

TTDReply TTDControlBackend::JournalBuildCancel()
{
    const bool active = _manager->GetJournalBuildState().active;
    _manager->CancelJournalBuild();
    TTDReply reply;
    reply.body["cancelled"] = active;
    return reply;
}

bool TTDControlBackend::RefuseWhileRecording(TTDReply& reply, bool browses) const
{
    if (!_manager->IsRecording())
        return false;
    if (browses)
        return false;   // the controller pauses the recording (D8)
    StateNode body = StateNode::Object();
    body["state"] = TTDSessionStateToString(_manager->GetState());
    reply = Fail(TTDControlError::Conflict,
                 "Cannot scrub while recording is active - stop the recording first. Scrubbing during "
                 "recording would overwrite live emulator state with restored checkpoint data and corrupt "
                 "the timeline.",
                 body);
    return true;
}

TTDReply TTDControlBackend::Position()
{
    // A read companions poll (a Stream Deck strip, 50 times a second): the machine's live position and the
    // published cursor (the history's bounds), never a session operation, so it never parks the machine
    const TTDCursor cursor = _manager->PublishedCursor();
    TTDReply reply;
    reply.body["current"] = TimePointNode(_manager->CurrentPosition());
    reply.body["session_end"] = TimePointNode(TTDTimePoint{cursor.end, cursor.endTinframe});
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    reply.body["history"] = cursor.history;
    reply.body["first_frame"] = cursor.first;
    reply.body["paused"] = cursor.paused;
    reply.body["fps"] = TTDFrameRate(_context);
    // The card CPUs (gs-debugger design §8): at a card position its readout says so, with the main CPU beside it
    reply.body["cards"] = CardsNode(_manager);
    return reply;
}

TTDReply TTDControlBackend::Seek(const TTDRequest& request)
{
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;

    // The target: coordinates (frame [+ tinframe]) or a bookmark label (TD-4). A bookmark
    // is advisory and never a barrier: after the lookup it is a plain seek
    const std::string* bookmark = Option(request, "bookmark");
    const std::string* frameText = Option(request, "frame");
    const std::string* tText = Option(request, "tinframe");
    TTDTimePoint target{};
    if (bookmark)
    {
        TTDBookmark found;
        if (bookmark->empty())
            return Fail(TTDControlError::BadRequest, "Field bookmark must be a non-empty bookmark label");
        if (!_manager->FindBookmark(*bookmark, found))
            return Fail(TTDControlError::NotFound, "Unknown bookmark label: " + *bookmark);
        target = found.time;
    }
    else
    {
        if (!frameText)
            return Fail(TTDControlError::BadRequest, "Missing required field: frame (or bookmark)");
        uint64_t frame = 0;
        uint64_t t = 0;
        if (!ParseU64(*frameText, frame) || (tText && (!ParseU64(*tText, t) || t > UINT32_MAX)))
            return Fail(TTDControlError::BadRequest, "frame and tinframe must be non-negative integers");
        target = {frame, static_cast<uint32_t>(t)};
    }
    // Past the history's end: out_of_range before anything moves, naming where the history ends
    // and where the machine stands (as D12 does before the start). The session's own answer
    // came after a pause, with arrived_at {0, 0}: "stopped at frame 0" while nothing moved
    if (const TTDTimePoint end = _manager->SessionEndPosition(); target.frame > end.frame)
    {
        TTDReply reply;
        reply.body["reached"] = false;
        reply.body["arrived_at"] = TimePointNode(_manager->CurrentPosition());
        reply.body["halt_reason"] = "out_of_range";
        reply.body["session_end"] = TimePointNode(end);
        reply.body["message"] = "frame " + std::to_string(target.frame) + " is past the history: it ends at frame " +
                                std::to_string(end.frame) + "; the position did not move";
        reply.body["state"] = TTDSessionStateToString(_manager->GetState());
        return reply;
    }
    // D13 (the engine): a frame without a T-state is the frame's end - machine
    // state and picture are then the frame's final ones
    const bool frameEnd = !bookmark && !tText;

    // Park the machine so its thread cannot advance past the restored checkpoint; it
    // stays paused at the target (Detached) until resume
    PauseAndConfirm();
    [[maybe_unused]] const uint64_t requestedFrame = target.frame;
    if (frameEnd)
        target = _manager->FrameEndPosition(requestedFrame);
    TTDSeekResult result;
    const bool reached = _manager->SeekTo(target, &result);
    NotifyFrameRefresh();

    TTDReply reply;
    reply.body["reached"] = reached;
    TTDTimePoint arrived = result.arrivedAt;
    // The end of frame N is named in frame N: {N, its length}, the same machine time as {N+1, 0}
    if (frameEnd && reached && arrived == TTDTimePoint{requestedFrame + 1, 0} &&
        requestedFrame >= _manager->GetSessionInfo().sessionStartFrame)
        arrived = {requestedFrame, _manager->FrameLength(requestedFrame)};
    reply.body["arrived_at"] = TimePointNode(arrived);
    const char* reason = "target";
    if (result.haltReason == TTDSeekHaltReason::ExternalEvent)
        reason = "external_event";
    else if (result.haltReason == TTDSeekHaltReason::OutOfRange)
        reason = "out_of_range";
    reply.body["halt_reason"] = reason;
    if (result.beforeEarliest)
    {
        // D12: before the history, the answer names where it starts
        reply.body["earliest"] = TimePointNode(result.earliest);
        reply.body["message"] = "frame " + std::to_string(result.earliest.frame) +
                                " is the earliest position kept (the older frames were released or never recorded)";
    }
    if (result.haltReason == TTDSeekHaltReason::ExternalEvent)
    {
        StateNode marker = TimePointNode(result.blockingMarker.time);
        marker["kind"] = TTDExternalEventKindToString(result.blockingMarker.kind);
        marker["reason"] = std::string(result.blockingMarker.reason);
        reply.body["blocking_marker"] = marker;
    }
    if (result.checked)
    {
        // check_seeks on: the replay check of the frame the seek landed in
        StateNode check = StateNode::Object();
        check["diverged"] = result.checkDiverged;
        check["text"] = result.checkText;
        reply.body["replay_check"] = check;
    }
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    if (bookmark)
        reply.body["bookmark"] = *bookmark;
    return reply;
}

TTDReply TTDControlBackend::StepFrame(bool forward)
{
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const bool ok = forward ? _manager->StepForwardFrame() : _manager->StepBackFrame();
    NotifyFrameRefresh();
    TTDReply reply;
    reply.body["stepped"] = ok;
    AddPosition(reply.body, _manager->CurrentPosition());
    return reply;
}

TTDReply TTDControlBackend::Resume(const TTDRequest& request)
{
    // No frame: resume exactly where the machine stands
    TTDTimePoint from = _manager->CurrentPosition();
    if (const std::string* frameText = Option(request, "frame"))
    {
        uint64_t frame = 0;
        uint64_t t = 0;
        const std::string* tText = Option(request, "tinframe");
        if (!ParseU64(*frameText, frame) || (tText && (!ParseU64(*tText, t) || t > UINT32_MAX)))
            return Fail(TTDControlError::BadRequest, "frame and tinframe must be non-negative integers");
        from = {frame, static_cast<uint32_t>(t)};
    }
    else if (Option(request, "tinframe"))
        return Fail(TTDControlError::BadRequest, "tinframe needs a frame");

    // A medium that cannot go back to the cut point needs a decision (M5, F11): "ask" (Qt) answers with the slots
    // and changes nothing; "empty" (the default where nobody can be asked) takes the medium out; "keep" leaves it
    // as it is. A medium is never set back onto content it is not proven to be
    std::string media = "empty";
    if (const std::string* choice = Option(request, "media"))
    {
        if (*choice != "ask" && *choice != "empty" && *choice != "keep")
            return Fail(TTDControlError::BadRequest, "media must be ask, empty or keep");
        media = *choice;
    }
    const std::vector<TTDRestoreIssue> unproven = _manager->PlanCut(from);
    auto slotOf = [](const TTDRestoreIssue& issue) { return issue.detail.substr(0, issue.detail.find(": ")); };
    auto reasonOf = [](const TTDRestoreIssue& issue) {
        const size_t colon = issue.detail.find(": ");
        return colon == std::string::npos ? std::string() : issue.detail.substr(colon + 2);
    };
    auto mediaNode = [&](const std::string& decision) {
        StateNode list = StateNode::Array();
        for (const TTDRestoreIssue& issue : unproven)
        {
            StateNode item = StateNode::Object();
            item["slot"] = slotOf(issue);
            item["reason"] = reasonOf(issue);
            if (!decision.empty())
                item["decision"] = decision;
            list.push(item);
        }
        return list;
    };
    if (!unproven.empty() && media == "ask")
    {
        TTDReply reply;
        reply.body["resumed"] = false;
        reply.body["needs_decision"] = true;
        reply.body["media"] = mediaNode({});
        AddPosition(reply.body, from);
        reply.body["state"] = TTDSessionStateToString(_manager->GetState());
        return reply;
    }

    // The cut: the recording goes on from the point, then each medium that cannot go back there gets the decision.
    // One operation of the coordinator, logged with the decisions (TTD's own lock: RunOwnLocked)
    bool ok = false;
    StateNode decided = StateNode::Array();
    const std::shared_ptr<const TTDBranchesView> branchesBefore = _manager->ReadSessionInfo().branches;
    auto cut = [&](coordinator::OpStage& stage) {
        ok = _manager->ResumeRecordingFrom(from);
        if (!ok)
        {
            stage.error = "the recording could not go on from frame " + std::to_string(from.frame);
            return false;
        }
        MediaManager* manager = _context ? _context->pMediaManager : nullptr;
        for (const TTDRestoreIssue& issue : unproven)
        {
            const std::string slot = slotOf(issue);
            StateNode item = StateNode::Object();
            item["slot"] = slot;
            item["reason"] = reasonOf(issue);
            item["decision"] = media;
            std::string detail = issue.detail + "; " + media;
            if (media == "empty" && manager)
            {
                EjectOptions eject;
                eject.origin = coordinator::CurrentSource();
                const MediaResult out = manager->Eject(slot, eject);
                if (!out.Ok())
                {
                    item["decision"] = std::string("kept");
                    item["error"] = out.message;
                    detail += " refused (" + out.message + "): kept";
                }
            }
            decided.push(item);
            stage.detail += (stage.detail.empty() ? "" : " | ") + detail;   // one entry per slot
        }
        return true;
    };
    if (coordinator::IMachineOps* ops = _context ? _context->pMachineOps : nullptr)
    {
        coordinator::MachineOp op;
        op.kind = coordinator::OpKind::TimelineCut;
        op.summary = "frame " + std::to_string(from.frame);
        const coordinator::OpResult result = ops->RunOwnLocked(std::move(op), cut);
        if (result.status == coordinator::OpStatus::Refused)
            return Fail(TTDControlError::Conflict, result.reason);
    }
    else
    {
        coordinator::OpStage stage;
        cut(stage);
    }

    TTDReply reply;
    reply.body["resumed"] = ok;
    if (ok && !unproven.empty())
        reply.body["media"] = decided;
    // A resume in the past records on a new branch; its parent keeps the old future (surfaces.md §5.1)
    std::string text = ok ? "Recording from frame " + std::to_string(from.frame) : std::string();
    if (ok)
    {
        const TTDSessionInfo info = _manager->ReadSessionInfo();
        if (const TTDBranchInfo* active = info.branches ? info.branches->Find(info.activeBranch) : nullptr)
        {
            reply.body["branch"] = BranchRefNode(*active);
            text += " on branch '" + active->meta.name + "'";
            // The branch is new when the list before the cut did not have it: the fork kept the parent's future
            const bool forked = !branchesBefore || branchesBefore->Find(active->id) == nullptr;
            if (const TTDBranchInfo* kept = info.branches->Find(active->parent); kept && forked)
            {
                reply.body["kept"] = BranchRefNode(*kept);
                text += "; the previous future is kept on '" + kept->meta.name + "'";
            }
        }
        reply.body["text"] = text;
    }
    AddPosition(reply.body, from);
    reply.body["state"] = TTDSessionStateToString(_manager->GetState());
    return reply;
}

TTDReply TTDControlBackend::StepInstruction(const TTDRequest& request)
{
    bool forward = false;
    if (const std::string* dir = Option(request, "dir"))
    {
        if (*dir == "forward" || *dir == "fwd")
            forward = true;
        else if (*dir != "back")
            return Fail(TTDControlError::BadRequest, "dir must be back or forward");
    }
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const bool ok = forward ? _manager->StepForwardInstruction() : _manager->StepBackInstruction();
    NotifyFrameRefresh();
    TTDReply reply;
    reply.body["stepped"] = ok;
    reply.body["dir"] = forward ? "forward" : "back";
    AddPosition(reply.body, _manager->CurrentPosition());
    return reply;
}

TTDReply TTDControlBackend::ReverseStep(const TTDRequest& request)
{
    const std::string* countText = Option(request, "count");
    const std::string* tstatesText = Option(request, "tstates");
    // scanlines: N lines of the machine's t_line back (Stream Deck D3.1: the scanline unit), as t-states
    const std::string* scanlinesText = Option(request, "scanlines");
    const int given = (countText ? 1 : 0) + (tstatesText ? 1 : 0) + (scanlinesText ? 1 : 0);
    if (given > 1)
        return Fail(TTDControlError::BadRequest, "Specify exactly one of 'count', 'tstates' or 'scanlines'");
    if (given == 0)
        return Fail(TTDControlError::BadRequest, "Missing required field: 'count', 'tstates' or 'scanlines'");
    const std::string& text = countText ? *countText : tstatesText ? *tstatesText : *scanlinesText;
    uint64_t n = 0;
    if (!ParseU64(text, n) || (!tstatesText && n > UINT32_MAX))
        return Fail(TTDControlError::BadRequest, "count, tstates and scanlines must be non-negative integers");
    uint64_t lineT = 0;
    if (scanlinesText)
    {
        lineT = _context ? _context->config.t_line : 0;
        if (lineT == 0)
            return Fail(TTDControlError::Conflict, "the machine's scanline length is not known");
    }
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;

    PauseAndConfirm();
    const bool ok = tstatesText || scanlinesText ? _manager->ReverseStepTStates(scanlinesText ? n * lineT : n)
                                                 : _manager->ReverseStepInstructions(static_cast<uint32_t>(n));
    NotifyFrameRefresh();
    TTDReply reply;
    reply.body["reached"] = ok;
    reply.body["mode"] = tstatesText ? "tstates" : scanlinesText ? "scanlines" : "count";
    if (scanlinesText)
        reply.body["tstates"] = n * lineT;
    AddPosition(reply.body, _manager->CurrentPosition());
    return reply;
}

bool TTDControlBackend::CardCpuOf(const TTDRequest& request, std::optional<DebugCpuId>& cpu, TTDReply& fail)
{
    cpu.reset();
    const std::string* text = Option(request, "cpu");
    if (!text)
        return true;
    std::string name = *text;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    DebugCpuId id = DebugCpuId::Main;
    if (!DebugManager::ParseCpuName(name, id))
    {
        fail = Fail(TTDControlError::BadRequest,
                    "Unknown cpu '" + *text + "' (main, gs, neogs, ms or multisound)");
        return false;
    }
    if (IsCardCpu(id))
        cpu = id;
    return true;
}

TTDReply TTDControlBackend::CardMove(const std::string& verb, DebugCpuId cpu, const TTDRequest& request)
{
    // What each verb takes on a card CPU
    static const std::map<std::string, std::set<std::string>> cardOptions = {
        {"seek", {"cpu", "instruction"}},
        {"step-instruction", {"cpu", "dir", "count", "kind", "pc", "max_frames"}},
        {"reverse-step", {"cpu", "count"}},
        {"reverse-continue", {"cpu", "max_frames"}},
        {"reverse-step-over", {"cpu"}},
    };
    const std::set<std::string>& allowed = cardOptions.at(verb);
    for (const auto& [name, value] : request.options)
    {
        (void)value;
        if (!allowed.count(name))
        {
            std::string list;
            for (const std::string& o : allowed)
                list += (list.empty() ? "" : ", ") + o;
            return Fail(TTDControlError::BadRequest,
                        "'" + verb + "' on a card CPU has no option '" + name + "' (options: " + list + ")");
        }
    }

    TTDCardMoveResult result;
    uint64_t cursorPc = 0;   // step-instruction kind to: the cursor
    if (verb == "step-instruction" && (Option(request, "pc") || Option(request, "max_frames")) &&
        (!Option(request, "kind") || *Option(request, "kind") == "in"))
        return Fail(TTDControlError::BadRequest, std::string("'") + (Option(request, "pc") ? "pc" : "max_frames") +
                                                     "' goes with kind to (the card's run to the cursor)");
    if (verb == "seek")
    {
        const std::string* text = Option(request, "instruction");
        uint64_t instruction = 0;
        if (!text)
            return Fail(TTDControlError::BadRequest, "Missing required field: instruction (the card's instruction count)");
        if (!ParseU64(*text, instruction))
            return Fail(TTDControlError::BadRequest, "instruction must be a non-negative integer");
        if (TTDReply refusal; RefuseWhileRecording(refusal, true))
            return refusal;
        PauseAndConfirm();
        result = _manager->SeekToCardInstruction(cpu, instruction);
    }
    else if (verb == "step-instruction" && Option(request, "kind") && *Option(request, "kind") != "in")
    {
        // A step over / step out / run to the cursor through the past: forward only, one step
        const std::string& kind = *Option(request, "kind");
        if (kind != "over" && kind != "out" && kind != "to")
            return Fail(TTDControlError::BadRequest, "kind must be in, over, out or to");
        if (const std::string* dir = Option(request, "dir"); dir && *dir != "forward" && *dir != "fwd")
            return Fail(TTDControlError::BadRequest,
                        "kind " + kind + " steps forward only (a step over back is 'reverse-step-over' with 'cpu')");
        if (Option(request, "count"))
            return Fail(TTDControlError::BadRequest, "kind " + kind + " takes no 'count' (one step)");
        uint64_t& pc = cursorPc;
        uint64_t maxFrames = TimeTravelController::kCardReverseMaxFrames;
        if (kind == "to")
        {
            const std::string* pcText = Option(request, "pc");
            if (!pcText)
                return Fail(TTDControlError::BadRequest, "kind to needs 'pc': the cursor's address on the card");
            if (!ParseUpTo(*pcText, 0xFFFF, pc))
                return Fail(TTDControlError::BadRequest,
                            "pc must be 0..65535 (decimal, or hex as \"0x..\", \"#..\" or \"$..\")");
            if (const std::string* text = Option(request, "max_frames");
                text && (!ParseU64(*text, maxFrames) || maxFrames == 0))
                return Fail(TTDControlError::BadRequest, "max_frames must be a positive integer");
        }
        else if (Option(request, "pc") || Option(request, "max_frames"))
            return Fail(TTDControlError::BadRequest, "kind " + kind + " takes no '" +
                                                         (Option(request, "pc") ? "pc" : "max_frames") +
                                                         "' (only kind to: the run to the cursor)");
        if (TTDReply refusal; RefuseWhileRecording(refusal, true))
            return refusal;
        PauseAndConfirm();
        result = kind == "to" ? _manager->RunCardToCursor(cpu, static_cast<uint16_t>(pc), maxFrames)
                              : _manager->StepCardForward(cpu, kind == "over");
    }
    else if (verb == "step-instruction" || verb == "reverse-step")
    {
        bool forward = false;
        if (const std::string* dir = Option(request, "dir"))
        {
            if (*dir == "forward" || *dir == "fwd")
                forward = true;
            else if (*dir != "back")
                return Fail(TTDControlError::BadRequest, "dir must be back or forward");
        }
        uint64_t count = 1;
        const std::string* countText = Option(request, "count");
        if (verb == "reverse-step" && !countText)
            return Fail(TTDControlError::BadRequest, "Missing required field: 'count'");
        if (countText && (!ParseU64(*countText, count) || count == 0 || count > static_cast<uint64_t>(INT64_MAX)))
            return Fail(TTDControlError::BadRequest, "count must be a positive integer");
        if (TTDReply refusal; RefuseWhileRecording(refusal, true))
            return refusal;
        PauseAndConfirm();
        const int64_t delta = forward ? static_cast<int64_t>(count) : -static_cast<int64_t>(count);
        result = _manager->StepCardInstructions(cpu, delta);
    }
    else if (verb == "reverse-step-over")
    {
        if (TTDReply refusal; RefuseWhileRecording(refusal, true))
            return refusal;
        PauseAndConfirm();
        result = _manager->ReverseStepOverCard(cpu);
    }
    else
    {
        uint64_t maxFrames = TimeTravelController::kCardReverseMaxFrames;
        if (const std::string* text = Option(request, "max_frames");
            text && (!ParseU64(*text, maxFrames) || maxFrames == 0))
            return Fail(TTDControlError::BadRequest, "max_frames must be a positive integer");
        if (TTDReply refusal; RefuseWhileRecording(refusal, true))
            return refusal;
        PauseAndConfirm();
        result = _manager->ReverseContinueCard(cpu, maxFrames);
    }
    NotifyFrameRefresh();

    StateNode body = StateNode::Object();
    body["cpu"] = DebugCpuName(cpu);
    body["status"] = TTDCardMoveStatusName(result.status);
    body["reached"] = result.Ok();
    body["from"] = result.from;
    body["target"] = result.target;
    if (!result.message.empty())
        body["message"] = result.message;
    body["card"] = CardPositionNode(result.position);
    if (verb == "reverse-step-over")
    {
        // The main CPU's reply words beside the card move's: stepped, over_call, skipped, call_out_of_reach, pc, text
        body["stepped"] = result.Ok();
        body["over_call"] = result.Ok() && result.overCall && !result.callOutOfReach;
        if (result.Ok() && result.overCall && !result.callOutOfReach)
            body["skipped"] = result.skipped;
        if (result.Ok() && result.callOutOfReach)
            body["call_out_of_reach"] = true;
        char pc[8];
        std::snprintf(pc, sizeof(pc), "#%04X", static_cast<unsigned>(result.position.pc));
        if (result.Ok())
            body["pc"] = static_cast<uint64_t>(result.position.pc);
        const std::string name = DebugCpuName(cpu);
        std::string text;
        if (!result.Ok())
            text = name + ": no earlier card instruction stepped to (" + TTDCardMoveStatusName(result.status) +
                   (result.message.empty() ? std::string(")") : "): " + result.message);
        else if (result.overCall && !result.callOutOfReach)
            text = name + ": stepped back over a routine (" + std::to_string(result.skipped) + " instructions) to " +
                   pc + ", card instruction " + std::to_string(result.target);
        else if (result.callOutOfReach)
            text = name + ": stepped back one instruction to the return at " + pc +
                   ": the routine's start is out of reach (older than the history or " +
                   std::to_string(TimeTravelController::kCardReverseMaxFrames) + " frames)";
        else
            text = name + ": stepped back one instruction to " + pc + ", card instruction " +
                   std::to_string(result.target);
        body["text"] = text;
    }
    if (verb == "step-instruction" && Option(request, "kind"))
        body["kind"] = *Option(request, "kind");
    // A move back from past the history's end (the card stepped on live) that landed at the history's end
    if (result.historyEnd && (verb == "reverse-step" || verb == "reverse-step-over" ||
                              (verb == "step-instruction" && !Option(request, "kind"))))
        body["history_end"] = true;
    if (verb == "step-instruction" && Option(request, "kind") && *Option(request, "kind") != "in")
    {
        // Where the step over / out ended: itself, a breakpoint of the card, the history's end or the frame limit;
        // the run to the cursor: there (hit), a breakpoint of the card first, or not reached (nothing moved)
        const bool to = *Option(request, "kind") == "to";
        if (to)
        {
            body["cursor"] = cursorPc;
            body["hit"] = result.Ok() && !result.stoppedByBreakpoint;
        }
        body["searched_frames"] = result.searchedFrames;
        if (!to)
            body["history_end"] = result.historyEnd;
        body["truncated"] = result.truncated;
        if (result.Ok() && result.stoppedByBreakpoint)
        {
            StateNode hit = StateNode::Object();
            hit["id"] = static_cast<unsigned>(result.breakpointId);
            hit["kind"] = BreakpointHitKindName(static_cast<BreakpointHitKind>(result.hitKind));
            hit["address"] = static_cast<unsigned>(result.hitAddress);
            body["breakpoint"] = hit;
        }
    }
    if (verb == "reverse-continue")
    {
        body["searched_frames"] = result.searchedFrames;
        body["truncated"] = result.truncated;
        if (result.Ok())
        {
            StateNode hit = StateNode::Object();
            hit["id"] = static_cast<unsigned>(result.breakpointId);
            hit["kind"] = BreakpointHitKindName(static_cast<BreakpointHitKind>(result.hitKind));
            hit["address"] = static_cast<unsigned>(result.hitAddress);
            body["breakpoint"] = hit;
        }
    }
    AddPosition(body, _manager->CurrentPosition());
    body["state"] = TTDSessionStateToString(_manager->GetState());
    using Status = TTDCardMoveResult::Status;
    switch (result.status)
    {
        case Status::Ok:
        case Status::AtStart:
        case Status::AtEnd:
        case Status::NoHit:
            break;   // an answer: reached false names where the history or the search ends
        case Status::Failed:
            return Fail(TTDControlError::Internal, result.message, body);
        default:
            return Fail(TTDControlError::Conflict, result.message, body);
    }
    TTDReply reply;
    reply.body = body;
    return reply;
}

TTDReply TTDControlBackend::ReverseStepOver()
{
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDReverseStepOverResult result = _manager->ReverseStepOver();
    NotifyFrameRefresh();
    TTDReply reply;
    reply.body["stepped"] = result.moved;
    reply.body["over_call"] = result.overCall && !result.callOutOfReach;
    if (result.overCall && !result.callOutOfReach)
        reply.body["skipped"] = static_cast<uint64_t>(result.skipped);
    if (result.callOutOfReach)
        reply.body["call_out_of_reach"] = true;
    if (result.blockingMarker.reason[0] != '\0')
    {
        StateNode marker = TimePointNode(result.blockingMarker.time);
        marker["kind"] = TTDExternalEventKindToString(result.blockingMarker.kind);
        marker["reason"] = std::string(result.blockingMarker.reason);
        reply.body["blocking_marker"] = marker;
    }
    if (result.moved)
        reply.body["pc"] = static_cast<uint64_t>(result.pc);
    AddPosition(reply.body, _manager->CurrentPosition());
    char pc[8];
    std::snprintf(pc, sizeof(pc), "#%04X", static_cast<unsigned>(result.pc));
    std::string text;
    if (!result.moved)
        text = "No earlier instruction: nothing changed";
    else if (result.overCall && !result.callOutOfReach)
        text = std::string("Stepped back over a routine (") + std::to_string(result.skipped) +
               " instructions) to " + pc;
    else if (result.callOutOfReach)
        text = std::string("Stepped back one instruction to the return at ") + pc +
               ": the routine's start is out of reach" +
               (result.blockingMarker.reason[0] != '\0' ? " (a barrier)" : " (older than the history)");
    else
        text = std::string("Stepped back one instruction to ") + pc;
    reply.body["text"] = text;
    return reply;
}

TTDReply TTDControlBackend::Markers()
{
    const auto events = _manager->GetExternalEvents().SnapshotEvents();
    TTDReply reply;
    reply.body["count"] = static_cast<uint64_t>(events.size());
    StateNode list = StateNode::Array();
    for (const auto& e : events)
    {
        StateNode marker = TimePointNode(e.time);
        marker["kind"] = TTDExternalEventKindToString(e.kind);
        marker["reason"] = std::string(e.reason);
        list.push(marker);
    }
    reply.body["markers"] = list;
    return reply;
}

// TD-4: agent bookmarks are advisory annotations, never replay barriers. Labels are
// keys: non-empty, at most 63 characters, unique per session. Agent notes (2026-11-03): a note, tags, the context
// at the moment and watched bytes (docs/inprogress/2026-11-03-ttd-agent-bookmarks/design.md)
namespace
{

/// "a,b, c" -> {"a", "b", "c"} (blanks around the commas dropped, empty items skipped)
std::vector<std::string> SplitList(const std::string& text)
{
    std::vector<std::string> items;
    size_t from = 0;
    while (from <= text.size())
    {
        const size_t comma = std::min(text.find(',', from), text.size());
        std::string item = text.substr(from, comma - from);
        const size_t b = item.find_first_not_of(" \t");
        const size_t e = item.find_last_not_of(" \t");
        if (b != std::string::npos)
            items.push_back(item.substr(b, e - b + 1));
        from = comma + 1;
    }
    return items;
}

/// "#A130,#A140:4,23560" -> watched ranges (address[:length], hex as 0x / # / $, length 1..16)
bool ParseWatches(const std::string& text, std::vector<TTDBookmarkWatch>& out, std::string& err)
{
    for (const std::string& item : SplitList(text))
    {
        const size_t colon = item.find(':');
        uint64_t address = 0;
        uint64_t length = 1;
        if (!ParseU64(item.substr(0, colon), address) || address > 0xFFFF ||
            (colon != std::string::npos && (!ParseU64(item.substr(colon + 1), length) || length == 0 ||
                                            length > kMaxBookmarkWatchLength)))
        {
            err = "Invalid watch '" + item + "' (expected address[:length], length 1.." +
                  std::to_string(kMaxBookmarkWatchLength) + ")";
            return false;
        }
        TTDBookmarkWatch w;
        w.address = static_cast<uint16_t>(address);
        w.length = static_cast<uint8_t>(length);
        out.push_back(w);
    }
    return true;
}

const char* CodeKindName(uint8_t kind)
{
    switch (kind)
    {
        case 0: return "rom";
        case 1: return "ram";
        case 2: return "cache";
        default: return "unknown";
    }
}

/// "none" / "" or 0..kBookmarkColors-1 (the tag palette's index)
bool ParseBookmarkColor(const std::string& text, int& color)
{
    if (text.empty() || text == "none" || text == "null" || text == "-1")
    {
        color = kBookmarkNoColor;
        return true;
    }
    uint64_t value = 0;
    if (!ParseU64(text, value) || value >= static_cast<uint64_t>(kBookmarkColors))
        return false;
    color = static_cast<int>(value);
    return true;
}

StateNode BookmarkNode(const TTDBookmark& bm)
{
    StateNode entry = TimePointNode(bm.time);
    entry["label"] = bm.label;
    entry["branch"] = static_cast<unsigned>(bm.branch);
    entry["color"] = bm.color == kBookmarkNoColor ? StateNode() : StateNode(static_cast<unsigned>(bm.color));
    entry["note"] = bm.note;
    StateNode tags = StateNode::Array();
    for (const std::string& tag : bm.tags)
        tags.push(StateNode(tag));
    entry["tags"] = tags;
    const TTDBookmarkContext& c = bm.context;
    if (c.valid)
    {
        StateNode ctx = StateNode::Object();
        ctx["pc"] = static_cast<unsigned>(c.pc);
        ctx["sp"] = static_cast<unsigned>(c.sp);
        ctx["af"] = static_cast<unsigned>(c.af);
        ctx["bc"] = static_cast<unsigned>(c.bc);
        ctx["de"] = static_cast<unsigned>(c.de);
        ctx["hl"] = static_cast<unsigned>(c.hl);
        ctx["ix"] = static_cast<unsigned>(c.ix);
        ctx["iy"] = static_cast<unsigned>(c.iy);
        ctx["iff1"] = c.iff1 != 0;
        ctx["im"] = static_cast<unsigned>(c.im);
        ctx["p7ffd"] = static_cast<unsigned>(c.p7FFD);
        if (c.codePage != 0xFFFF)
        {
            ctx["code_page"] = static_cast<unsigned>(c.codePage);
            ctx["code_kind"] = std::string(CodeKindName(c.codeKind));
        }
        ctx["instruction"] = c.instruction;
        ctx["text"] = TTDBookmarkContextText(c);
        entry["context"] = ctx;
    }
    else
        entry["context"] = StateNode();
    StateNode watches = StateNode::Array();
    for (const TTDBookmarkWatch& w : bm.watches)
    {
        StateNode n = StateNode::Object();
        n["address"] = static_cast<unsigned>(w.address);
        n["length"] = static_cast<unsigned>(w.length);
        StateNode bytes = StateNode::Array();
        for (const uint8_t v : w.bytes)
            bytes.push(StateNode(static_cast<unsigned>(v)));
        n["bytes"] = bytes;
        watches.push(n);
    }
    entry["watch"] = watches;
    return entry;
}

/// One line per bookmark: "label f1834+21980 [tag,tag]: PC #8A14 ld (hl),a; #A130=02 - the note's first line"
std::string BookmarkLine(const TTDBookmark& bm)
{
    std::string line = "'" + bm.label + "' " + TTDBookmarkTimeText(bm.time);
    if (bm.branch != kTTDTrunk)
        line += " branch " + std::to_string(bm.branch);
    if (bm.color != kBookmarkNoColor)
        line += " color " + std::to_string(bm.color);
    if (!bm.tags.empty())
    {
        line += " [";
        for (size_t i = 0; i < bm.tags.size(); ++i)
            line += (i ? "," : "") + bm.tags[i];
        line += "]";
    }
    if (bm.context.valid)
        line += ": PC #" + [&] {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%04X", bm.context.pc);
            return std::string(buf);
        }() + (bm.context.instruction.empty() ? "" : " " + bm.context.instruction);
    if (!bm.watches.empty())
        line += "; " + TTDBookmarkWatchText(bm.watches);
    if (!bm.note.empty())
        line += " - " + bm.note;
    return line;
}

const char* const kColorRule = "color is 0..31 (the tag palette's index) or none";

}  // namespace

TTDReply TTDControlBackend::Bookmarks(const TTDRequest& request)
{
    const auto bookmarks = _manager->GetBookmarks();  // time-sorted snapshot copy
    const std::string* tag = Option(request, "tag");
    bool text = false;
    if (const std::string* t = Option(request, "text"); t && !ParseBool(*t, text))
        return Fail(TTDControlError::BadRequest, "text must be true or false");
    TTDReply reply;
    StateNode list = StateNode::Array();
    std::string lines;
    uint64_t count = 0;
    for (const auto& bm : bookmarks)
    {
        if (tag && !tag->empty() && !bm.HasTag(*tag))
            continue;
        list.push(BookmarkNode(bm));
        lines += BookmarkLine(bm) + "\n";
        ++count;
    }
    reply.body["count"] = count;
    reply.body["bookmarks"] = list;
    if (tag && !tag->empty())
        reply.body["tag"] = *tag;
    if (text)
        reply.body["text"] = std::to_string(count) + " bookmark(s)" + (tag && !tag->empty() ? " tagged " + *tag : "") +
                             (count ? ":\n" + lines : "\n");
    return reply;
}

TTDReply TTDControlBackend::BookmarkAdd(const TTDRequest& request)
{
    const std::string* label = Option(request, "label");
    if (!label || label->empty())
        return Fail(TTDControlError::BadRequest,
                    "Missing or empty required field: label (non-empty string, at most 63 characters)");

    // No frame: the current position ("mark here")
    TTDBookmark bookmark;
    bookmark.label = *label;
    bookmark.time = _manager->CurrentPosition();
    if (const std::string* frameText = Option(request, "frame"))
    {
        uint64_t frame = 0;
        uint64_t t = 0;
        const std::string* tText = Option(request, "tinframe");
        if (!ParseU64(*frameText, frame) || (tText && (!ParseU64(*tText, t) || t > UINT32_MAX)))
            return Fail(TTDControlError::BadRequest, "frame and tinframe must be non-negative integers");
        bookmark.time = {frame, static_cast<uint32_t>(t)};
    }
    else if (Option(request, "tinframe"))
        return Fail(TTDControlError::BadRequest, "tinframe needs a frame");
    if (const std::string* note = Option(request, "note"))
        bookmark.note = *note;
    if (const std::string* tags = Option(request, "tags"))
        bookmark.tags = SplitList(*tags);
    std::string err;
    if (const std::string* watch = Option(request, "watch"); watch && !ParseWatches(*watch, bookmark.watches, err))
        return Fail(TTDControlError::BadRequest, err);
    bool context = true;
    if (const std::string* c = Option(request, "context"); c && !ParseBool(*c, context))
        return Fail(TTDControlError::BadRequest, "context must be true or false");
    if (const std::string* c = Option(request, "color"); c && !ParseBookmarkColor(*c, bookmark.color))
        return Fail(TTDControlError::BadRequest, kColorRule);

    // The label and the bounds are the client's contract (400); a duplicate label or a position outside
    // the timeline conflicts with the session (409)
    if (!ValidateBookmark(bookmark, &err))
        return Fail(TTDControlError::BadRequest, err);
    if (!_manager->AddAgentBookmark(bookmark, context, &err))
        return Fail(TTDControlError::Conflict, err);
    TTDReply reply;
    reply.created = true;
    reply.body["added"] = true;
    reply.body["label"] = *label;
    AddPosition(reply.body, bookmark.time);
    TTDBookmark added;
    if (_manager->FindBookmark(*label, added))
    {
        reply.body["bookmark"] = BookmarkNode(added);
        reply.body["text"] = "Bookmark " + BookmarkLine(added);
    }
    return reply;
}

TTDReply TTDControlBackend::BookmarkNote(const TTDRequest& request)
{
    const std::string* label = Option(request, "label");
    if (!label || label->empty())
        return Fail(TTDControlError::BadRequest, "Missing required field: label");
    const std::string* note = Option(request, "note");
    const std::string* tags = Option(request, "tags");
    const std::string* addTags = Option(request, "add_tags");
    const std::string* removeTags = Option(request, "remove_tags");
    const std::string* rename = Option(request, "rename");
    const std::string* colorText = Option(request, "color");
    int color = kBookmarkNoColor;
    if (colorText && !ParseBookmarkColor(*colorText, color))
        return Fail(TTDControlError::BadRequest, kColorRule);
    bool append = false;
    if (const std::string* a = Option(request, "append"); a && !ParseBool(*a, append))
        return Fail(TTDControlError::BadRequest, "append must be true or false");
    if (!note && !tags && !addTags && !removeTags && !rename && !colorText)
        return Fail(TTDControlError::BadRequest,
                    "bookmark-note needs note (append), tags, add_tags, remove_tags, rename or color");
    if (rename && rename->empty())
        return Fail(TTDControlError::BadRequest, "rename must be a non-empty label");
    TTDBookmark found;
    if (!_manager->FindBookmark(*label, found))
        return Fail(TTDControlError::NotFound, "Unknown bookmark label: " + *label);
    std::string err;
    const bool ok = _manager->EditBookmark(
        *label,
        [&](TTDBookmark& b) {
            if (note)
                b.note = append && !b.note.empty() ? b.note + "\n" + *note : *note;
            if (tags)
                b.tags = SplitList(*tags);
            if (addTags)
                for (const std::string& t : SplitList(*addTags))
                    if (!b.HasTag(t))
                        b.tags.push_back(t);
            if (removeTags)
                for (const std::string& t : SplitList(*removeTags))
                    b.tags.erase(std::remove(b.tags.begin(), b.tags.end(), t), b.tags.end());
            if (rename)
                b.label = *rename;
            if (colorText)
                b.color = color;
        },
        &err);
    if (!ok)
        return Fail(err.find("already exists") != std::string::npos ? TTDControlError::Conflict
                                                                     : TTDControlError::BadRequest,
                    err);
    TTDBookmark edited;
    _manager->FindBookmark(rename ? *rename : *label, edited);
    TTDReply reply;
    reply.body["updated"] = true;
    reply.body["bookmark"] = BookmarkNode(edited);
    reply.body["text"] = "Bookmark " + BookmarkLine(edited);
    return reply;
}

std::optional<TTDReply> TTDControlBackend::ResolveBranch(const TTDRequest& request, uint32_t& id) const
{
    const std::string* text = Option(request, "branch");
    if (!text || text->empty())
        return Fail(TTDControlError::BadRequest, "Missing required field: branch (an id, a GUID or a name)");
    // The published copy: the live table is the machine's
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    if (!info.branches)
    {
        if (*text == "0" || *text == "trunk")
        {
            id = kTTDTrunk;
            return std::nullopt;
        }
        return Fail(TTDControlError::NotFound, "Unknown branch: " + *text + " (the session has the trunk alone)");
    }
    const std::vector<TTDBranchInfo>& list = info.branches->branches;
    uint64_t number = 0;
    TTDGuid guid{};
    const bool isNumber = ParseU64(*text, number) && number <= UINT32_MAX;
    const bool isGuid = TTDGuidFromString(*text, guid);
    for (const TTDBranchInfo& b : list)
        if ((isNumber && b.id == number) || (isGuid && b.guid == guid))
        {
            id = b.id;
            return std::nullopt;
        }
    for (const TTDBranchInfo& b : list)
        if (b.meta.name == *text)
        {
            id = b.id;
            return std::nullopt;
        }
    return Fail(TTDControlError::NotFound, "Unknown branch: " + *text);
}

namespace
{
/// The branch filter of `branches` and `branch-prune` (surfaces.md §5.1), read from the request
struct BranchListFilter
{
    bool lineageOnly = false;
    bool any = false;   ///< a criterion was given (scope excluded)
    std::optional<bool> pinned;
    std::optional<std::string> createdBy, run, namePrefix;
    std::vector<std::string> tags;   ///< every one of them
    std::optional<uint64_t> minLength, maxLength, createdAfter, createdBefore;

    bool Matches(const TTDBranchInfo& b, const TTDSessionInfo& info) const
    {
        if (lineageOnly && std::none_of(info.branches->lineage.begin(), info.branches->lineage.end(),
                                        [&](const TTDLineageSpan& s) { return s.branch == b.id; }))
            return false;
        if (createdBy && b.meta.createdBy.rfind(*createdBy, 0) != 0)
            return false;
        if (run && b.meta.run != *run)
            return false;
        for (const std::string& tag : tags)
            if (!std::binary_search(b.meta.tags.begin(), b.meta.tags.end(), tag))
                return false;
        if (namePrefix && b.meta.name.rfind(*namePrefix, 0) != 0)
            return false;
        if (pinned && b.meta.pinned != *pinned)
            return false;
        const uint64_t length = BranchLength(b, info);
        if ((minLength && length < *minLength) || (maxLength && length > *maxLength))
            return false;
        if ((createdAfter && b.meta.createdHostMicros < *createdAfter) ||
            (createdBefore && b.meta.createdHostMicros > *createdBefore))
            return false;
        return true;
    }

    /// Frames from the fork to the end; the active branch records on, its end is the session's
    static uint64_t BranchLength(const TTDBranchInfo& b, const TTDSessionInfo& info)
    {
        uint64_t end = b.end.frame;
        if (b.id == info.activeBranch && info.currentEndFrame > end)
            end = info.currentEndFrame;
        return end >= b.fork.frame ? end - b.fork.frame : 0;
    }
};

std::optional<TTDReply> ParseBranchListFilter(const TTDRequest& request, BranchListFilter& f)
{
    if (const std::string* scope = Option(request, "scope"))
    {
        if (*scope != "all" && *scope != "lineage")
            return Fail(TTDControlError::BadRequest, "scope must be all or lineage");
        f.lineageOnly = *scope == "lineage";
    }
    if (const std::string* p = Option(request, "pinned"))
    {
        bool value = false;
        if (!ParseBool(*p, value))
            return Fail(TTDControlError::BadRequest, "pinned must be true or false");
        f.pinned = value;
        f.any = true;
    }
    for (const auto& [name, field] : {std::pair<const char*, std::optional<std::string>*>{"created_by", &f.createdBy},
                                      {"run", &f.run}, {"name_prefix", &f.namePrefix}})
        if (const std::string* v = Option(request, name))
        {
            *field = *v;
            f.any = true;
        }
    if (const std::string* t = Option(request, "tag"))
    {
        f.tags = SplitList(*t);
        f.any = f.any || !f.tags.empty();
    }
    for (const auto& [name, field] :
         {std::pair<const char*, std::optional<uint64_t>*>{"min_length", &f.minLength}, {"max_length", &f.maxLength},
          {"created_after", &f.createdAfter}, {"created_before", &f.createdBefore}})
        if (const std::string* v = Option(request, name))
        {
            uint64_t value = 0;
            if (!ParseU64(*v, value))
                return Fail(TTDControlError::BadRequest, std::string(name) + " must be a non-negative integer");
            *field = value;
            f.any = true;
        }
    return std::nullopt;
}

/// A recording folder's files of branch line @p line: {name, bytes}, by name
std::vector<std::pair<std::string, uint64_t>> BranchFiles(const std::string& folder, uint32_t line)
{
    std::vector<std::pair<std::string, uint64_t>> files;
    if (folder.empty())
        return files;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(FileHelper::ToFsPath(folder), ec))
    {
        uint32_t number = 0;
        uint32_t fileLine = 0;
        const std::string name = entry.path().filename().string();
        if (!ParseSegmentFileName(name, number, fileLine) || fileLine != line)
            continue;
        std::error_code sizeError;
        const uintmax_t size = entry.file_size(sizeError);
        files.emplace_back(name, sizeError ? 0 : static_cast<uint64_t>(size));
    }
    std::sort(files.begin(), files.end());
    return files;
}

/// @p id and its live descendants in @p view, parents first
std::vector<uint32_t> BranchSubtree(const TTDBranchesView& view, uint32_t id)
{
    std::vector<uint32_t> out{id};
    for (size_t i = 0; i < out.size(); ++i)
        if (const TTDBranchInfo* b = view.Find(out[i]))
            out.insert(out.end(), b->children.begin(), b->children.end());
    return out;
}
}  // namespace

TTDReply TTDControlBackend::Branches(const TTDRequest& request)
{
    // The published copy: a list never parks the machine
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    BranchListFilter filter;
    if (auto refusal = ParseBranchListFilter(request, filter))
        return *refusal;
    uint64_t limit = 1000;
    uint64_t offset = 0;
    if (const std::string* l = Option(request, "limit"); l && (!ParseU64(*l, limit) || limit == 0))
        return Fail(TTDControlError::BadRequest, "limit must be a positive integer");
    if (const std::string* o = Option(request, "offset"); o && !ParseU64(*o, offset))
        return Fail(TTDControlError::BadRequest, "offset must be a non-negative integer");

    TTDReply reply;
    StateNode list = StateNode::Array();
    uint64_t matched = 0;
    std::string text;
    if (info.branches)
        for (const TTDBranchInfo& b : info.branches->branches)
        {
            if (!filter.Matches(b, info))
                continue;
            if (matched++ < offset || list.size() >= limit)
                continue;
            StateNode node = BranchNode(b, info);
            text += (b.id == info.activeBranch ? "* " : "  ") + b.meta.name + " (" + std::to_string(b.id) + "), " +
                    std::to_string(node["length"].i) + " frames" +
                    (b.parent == kTTDNoBranch ? std::string()
                                              : ", from frame " + std::to_string(b.fork.frame)) +
                    "\n";
            list.push(std::move(node));
        }
    reply.body["branches"] = list;
    reply.body["total"] = matched;
    reply.body["count"] = static_cast<uint64_t>(info.branches ? info.branches->branches.size() : 1);
    reply.body["active"] = static_cast<uint64_t>(info.activeBranch);
    reply.body["viewed"] = static_cast<uint64_t>(info.viewedBranch);
    // Where branch-switch to=previous goes (the branch left last); null: none
    reply.body["previous"] = info.previousBranch == kTTDNoBranch ? StateNode()
                                                                 : StateNode(static_cast<uint64_t>(info.previousBranch));
    StateNode lineage = StateNode::Array();
    if (info.branches)
        for (const TTDLineageSpan& span : info.branches->lineage)
        {
            StateNode node = StateNode::Object();
            node["branch"] = static_cast<uint64_t>(span.branch);
            node["from"] = TimePointNode({span.from.frame, static_cast<uint32_t>(span.from.tInFrame)});
            lineage.push(std::move(node));
        }
    reply.body["lineage"] = lineage;
    // The branches leaving the timeline at the moment's frame (the debuggers' "fork here"): a live read, no park
    StateNode forks = StateNode::Array();
    if (info.branches && info.branches->branches.size() > 1)
    {
        const std::map<uint64_t, std::vector<TTDForkLeave>> points =
            TTDForkPoints(*info.branches, std::max(info.currentEndFrame, info.sessionStartFrame + 1));
        if (const auto it = points.find(_manager->CurrentPosition().frame); it != points.end())
            for (const TTDForkLeave& leave : it->second)
            {
                StateNode node = StateNode::Object();
                node["id"] = static_cast<uint64_t>(leave.branch);
                node["name"] = leave.name;
                node["frames"] = leave.frames;
                forks.push(std::move(node));
                text += "Fork here: " + leave.name + " (" + std::to_string(leave.branch) + "), " +
                        std::to_string(leave.frames) + " frames\n";
            }
    }
    reply.body["forks_here"] = forks;
    reply.body["text"] = info.branches ? text : std::string("No branches: the history is one line (the trunk)\n");
    return reply;
}


TTDReply TTDControlBackend::BranchSwitch(const TTDRequest& request)
{
    uint32_t id = 0;
    if (const std::string* to = Option(request, "to"))
    {
        if (Option(request, "branch") || Option(request, "frame") || Option(request, "tinframe"))
            return Fail(TTDControlError::BadRequest, "to goes alone: without branch, frame and tinframe");
        if (*to == "previous")
        {
            PauseAndConfirm();
            std::string error;
            const bool ok = _manager->SwitchToPreviousBranch(id, error);
            NotifyFrameRefresh();
            if (!ok)
                return Fail(error.rfind("no branch", 0) == 0 ? TTDControlError::NotFound : TTDControlError::Conflict,
                            error);
            return BranchSwitched(id);
        }
        if (*to != "next_sibling" && *to != "prev_sibling")
            return Fail(TTDControlError::BadRequest, "to must be previous, next_sibling or prev_sibling");
        const TTDSessionInfo info = _manager->ReadSessionInfo();
        size_t self = 0;
        uint64_t forkFrame = 0;
        const std::vector<uint32_t> siblings = TTDSiblingsAtNearestFork(
            info.branches.get(), std::max(info.currentEndFrame, info.sessionStartFrame + 1),
            _manager->CurrentPosition().frame, self, forkFrame);
        if (siblings.size() < 2)
            return Fail(TTDControlError::NotFound, "no other branch forks on this lineage");
        const size_t n = siblings.size();
        id = siblings[*to == "next_sibling" ? (self + 1) % n : (self + n - 1) % n];
        PauseAndConfirm();
        std::string error;
        const bool ok = _manager->SwitchBranch(id, std::nullopt, error);
        NotifyFrameRefresh();
        if (!ok)
            return Fail(TTDControlError::Conflict, error);
        TTDReply reply = BranchSwitched(id);
        reply.body["fork_frame"] = forkFrame;
        reply.body["siblings"] = static_cast<uint64_t>(n);
        return reply;
    }
    if (auto refusal = ResolveBranch(request, id))
        return *refusal;
    std::optional<TTDTimePoint> at;
    if (const std::string* frameText = Option(request, "frame"))
    {
        uint64_t frame = 0;
        uint64_t t = 0;
        const std::string* tText = Option(request, "tinframe");
        if (!ParseU64(*frameText, frame) || (tText && (!ParseU64(*tText, t) || t > UINT32_MAX)))
            return Fail(TTDControlError::BadRequest, "frame and tinframe must be non-negative integers");
        at = TTDTimePoint{frame, static_cast<uint32_t>(t)};
    }
    else if (Option(request, "tinframe"))
        return Fail(TTDControlError::BadRequest, "tinframe needs frame");
    PauseAndConfirm();
    std::string error;
    const bool ok = _manager->SwitchBranch(id, at, error);
    NotifyFrameRefresh();
    if (!ok)
        return Fail(TTDControlError::Conflict, error);
    return BranchSwitched(id);
}

TTDReply TTDControlBackend::BranchSwitched(uint32_t id)
{
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    reply.body["switched"] = true;
    if (info.branches)
        if (const TTDBranchInfo* b = info.branches->Find(id))
            reply.body["branch"] = BranchNode(*b, info);
    reply.body["arrived_at"] = TimePointNode(_manager->CurrentPosition());
    reply.body["state"] = TTDSessionStateToString(info.state);
    const TTDBranchInfo* b = info.branches ? info.branches->Find(id) : nullptr;
    reply.body["text"] = "Switched to branch '" + (b ? b->meta.name : std::string("trunk")) + "' at frame " +
                         std::to_string(_manager->CurrentPosition().frame) + "\n";
    return reply;
}

TTDReply TTDControlBackend::BranchUpdate(const TTDRequest& request)
{
    uint32_t id = 0;
    if (auto refusal = ResolveBranch(request, id))
        return *refusal;
    TTDBranchUpdate update;
    if (const std::string* name = Option(request, "name"))
        update.name = *name;
    if (const std::string* note = Option(request, "note"))
        update.note = *note;
    if (const std::string* tags = Option(request, "tags"))
        update.tags = SplitList(*tags);
    if (const std::string* add = Option(request, "add_tags"))
        update.addTags = SplitList(*add);
    if (const std::string* remove = Option(request, "remove_tags"))
        update.removeTags = SplitList(*remove);
    if (const std::string* p = Option(request, "pinned"))
    {
        bool value = false;
        if (!ParseBool(*p, value))
            return Fail(TTDControlError::BadRequest, "pinned must be true or false");
        update.pinned = value;
    }
    if (const std::string* c = Option(request, "color"))
    {
        int color = kBookmarkNoColor;
        if (!ParseBookmarkColor(*c, color))
            return Fail(TTDControlError::BadRequest, kColorRule);
        update.color = color;
    }
    if (update.Empty())
        return Fail(TTDControlError::BadRequest,
                    "branch-update needs name, note, tags, add_tags, remove_tags, pinned or color");
    std::string error;
    if (!_manager->UpdateBranch(id, update, error))
        return Fail(error.find("already named") != std::string::npos ? TTDControlError::Conflict
                                                                      : TTDControlError::BadRequest,
                    error);
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    reply.body["updated"] = true;
    if (info.branches)
        if (const TTDBranchInfo* b = info.branches->Find(id))
        {
            reply.body["branch"] = BranchNode(*b, info);
            reply.body["text"] = "Branch '" + b->meta.name + "' updated\n";
        }
    return reply;
}

TTDReply TTDControlBackend::BranchDelete(const TTDRequest& request)
{
    uint32_t id = 0;
    if (auto refusal = ResolveBranch(request, id))
        return *refusal;
    bool force = false;
    if (const std::string* f = Option(request, "force"); f && !ParseBool(*f, force))
        return Fail(TTDControlError::BadRequest, "force must be true or false");
    const TTDSessionInfo before = _manager->ReadSessionInfo();
    std::vector<uint32_t> removed;
    std::string error;
    if (!_manager->DeleteBranch(id, force, removed, error))
        return Fail(TTDControlError::Conflict, error);
    std::vector<std::string> names;
    for (uint32_t b : removed)
        if (const TTDBranchInfo* info = before.branches ? before.branches->Find(b) : nullptr)
            names.push_back(info->meta.name);
    TTDReply reply;
    reply.body["deleted"] = true;
    StateNode ids = StateNode::Array();
    for (uint32_t b : removed)
        ids.push(static_cast<uint64_t>(b));
    reply.body["removed"] = ids;
    StateNode list = StateNode::Array();
    std::string joined;
    for (const std::string& n : names)
    {
        list.push(n);
        joined += (joined.empty() ? "'" : ", '") + n + "'";
    }
    reply.body["removed_names"] = list;
    reply.body["text"] = "Deleted " + joined + "\n";
    return reply;
}

TTDReply TTDControlBackend::BranchInfo(const TTDRequest& request)
{
    uint32_t id = 0;
    if (auto refusal = ResolveBranch(request, id))
        return *refusal;
    // The published copy and the folder's files: a read never parks the machine
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    std::string text;
    if (!info.branches)
    {
        // The trunk alone: nothing about branches to show but the trunk itself
        StateNode node = StateNode::Object();
        node["id"] = static_cast<uint64_t>(kTTDTrunk);
        node["name"] = info.trunkAlone && !info.trunkAlone->meta.name.empty() ? info.trunkAlone->meta.name
                                                                               : std::string("trunk");
        node["parent"] = StateNode();
        node["length"] = info.currentEndFrame >= info.sessionStartFrame ? info.currentEndFrame - info.sessionStartFrame : 0;
        node["active"] = true;
        // Its metadata can be edited before the first fork (the studio's main): shown as on a listed branch
        StateNode tags = StateNode::Array();
        if (info.trunkAlone)
            for (const std::string& t : info.trunkAlone->meta.tags)
                tags.push(t);
        node["tags"] = tags;
        node["note"] = info.trunkAlone ? info.trunkAlone->meta.note : std::string();
        node["pinned"] = info.trunkAlone && info.trunkAlone->meta.pinned;
        node["color"] = info.trunkAlone && info.trunkAlone->meta.color >= 0
                            ? StateNode(static_cast<unsigned>(info.trunkAlone->meta.color))
                            : StateNode();
        reply.body["branch"] = node;
        reply.body["children"] = StateNode::Array();
        reply.body["ancestors"] = StateNode::Array();
        text = "The trunk alone: the history is one line\n";
    }
    else
    {
        const TTDBranchInfo* b = info.branches->Find(id);
        if (!b)
            return Fail(TTDControlError::NotFound, "Unknown branch: " + *Option(request, "branch"));
        StateNode node = BranchNode(*b, info);
        const uint64_t length = node["length"].i;
        reply.body["branch"] = node;
        StateNode children = StateNode::Array();
        std::string childText;
        for (uint32_t c : b->children)
            if (const TTDBranchInfo* child = info.branches->Find(c))
            {
                StateNode ref = BranchRefNode(*child);
                ref["fork"] = TimePointNode({child->fork.frame, static_cast<uint32_t>(child->fork.tInFrame)});
                ref["length"] = BranchListFilter::BranchLength(*child, info);
                children.push(std::move(ref));
                childText += (childText.empty() ? "'" : ", '") + child->meta.name + "'";
            }
        reply.body["children"] = children;
        // From the trunk down to its parent
        StateNode ancestors = StateNode::Array();
        std::vector<const TTDBranchInfo*> chain;
        for (const TTDBranchInfo* up = info.branches->Find(b->parent); up; up = info.branches->Find(up->parent))
            chain.push_back(up);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            ancestors.push(BranchRefNode(**it));
        reply.body["ancestors"] = ancestors;
        const TTDBranchInfo* parent = info.branches->Find(b->parent);
        text = "Branch '" + b->meta.name + "' (" + std::to_string(b->id) + "), " + std::to_string(length) + " frames" +
               (parent ? ", from frame " + std::to_string(b->fork.frame) + " of '" + parent->meta.name + "'"
                       : std::string()) +
               (b->id == info.activeBranch ? " (active)" : "") + (b->meta.pinned ? ", pinned" : "") + "\n";
        if (!b->meta.reason.empty() || !b->meta.createdBy.empty())
            text += "Created by " + (b->meta.createdBy.empty() ? std::string("?") : b->meta.createdBy) +
                    (b->meta.reason.empty() ? std::string() : " (" + b->meta.reason + ")") + "\n";
        if (!childText.empty())
            text += "Children: " + childText + "\n";
        if (!b->meta.note.empty())
            text += "Note: " + b->meta.note + "\n";
    }
    // Its files in the recording's folder (storage.md §4); a loaded session's history is in the file it came from
    StateNode files = StateNode::Array();
    uint64_t fileBytes = 0;
    for (const auto& [name, bytes] : BranchFiles(_manager->ShadowRecordingFolder(), id))
    {
        StateNode f = StateNode::Object();
        f["name"] = name;
        f["bytes"] = bytes;
        files.push(std::move(f));
        fileBytes += bytes;
    }
    reply.body["folder"] = StringOrNull(_manager->ShadowRecordingFolder());
    reply.body["files"] = files;
    reply.body["file_bytes"] = fileBytes;
    if (!files.items.empty())
        text += "Files: " + std::to_string(files.items.size()) + " (" + std::to_string(fileBytes) + " bytes)\n";
    reply.body["active"] = static_cast<uint64_t>(info.activeBranch);
    reply.body["text"] = text;
    return reply;
}

namespace
{
/// One key change of a branch-create run's input script (frames counted from the run's start)
struct ScriptKey
{
    uint64_t frame = 0;
    std::vector<std::string> keys;  ///< keyboard key names, or "joy.<button>" for a joystick button
    bool press = true;
    bool releaseAll = false;        ///< "frame:release_all": every key and button up
};

constexpr const char* kJoystickPrefix = "joy.";

bool IsJoystickToken(const std::string& key)
{
    return key.rfind(kJoystickPrefix, 0) == 0;
}

/// "0:enter,10:caps+5:4,20:space:down,30:space:up,40:joy.fire+joy.up:down,60:release_all" -> press / release
/// changes, by frame (a tap: pressed at its frame, released `hold` frames later, default 2)
bool ParseInputScript(const std::string& text, std::vector<ScriptKey>& out, std::string& err)
{
    for (const std::string& item : SplitList(text))
    {
        const size_t c1 = item.find(':');
        const size_t c2 = c1 == std::string::npos ? std::string::npos : item.find(':', c1 + 1);
        uint64_t frame = 0;
        const std::string keysText = c1 == std::string::npos ? std::string() : item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
        const std::string mode = c2 == std::string::npos ? std::string() : item.substr(c2 + 1);
        std::vector<std::string> keys;
        for (size_t from = 0; from <= keysText.size();)
        {
            const size_t plus = std::min(keysText.find('+', from), keysText.size());
            if (plus > from)
                keys.push_back(keysText.substr(from, plus - from));
            from = plus + 1;
        }
        if (keys.size() == 1 && keys[0] == "release_all" && mode.empty())
        {
            if (!ParseU64(item.substr(0, c1), frame))
            {
                err = "Invalid input '" + item + "' (expected frame:release_all)";
                return false;
            }
            ScriptKey all;
            all.frame = frame;
            all.press = false;
            all.releaseAll = true;
            out.push_back(all);
            continue;
        }
        bool known = !keys.empty();
        for (const std::string& k : keys)
            known = known && (IsJoystickToken(k)
                                  ? DebugJoystickManager::ResolveButtons(k.substr(std::string(kJoystickPrefix).size())) != 0
                                  : DebugKeyboardManager::IsKnownKeyName(k));
        uint64_t hold = 2;
        const bool down = mode == "down";
        const bool up = mode == "up";
        if (c1 == std::string::npos || !ParseU64(item.substr(0, c1), frame) || !known ||
            (!mode.empty() && !down && !up && (!ParseU64(mode, hold) || hold == 0 || hold > 1000)))
        {
            err = "Invalid input '" + item + "' (expected frame:key[+key...][:hold|:down|:up] or frame:release_all, "
                  "keys as the keyboard verbs name them or joy.<button> (up, down, left, right, fire), hold 1..1000 "
                  "frames)";
            return false;
        }
        if (!up)
            out.push_back({frame, keys, true, false});
        if (!down)
            out.push_back({up ? frame : frame + hold, keys, false, false});
    }
    std::stable_sort(out.begin(), out.end(), [](const ScriptKey& a, const ScriptKey& b) { return a.frame < b.frame; });
    return true;
}

/// "#5C00:16,23560" -> CPU-view ranges (address[:length], length 1..256)
bool ParseReads(const std::string& text, std::vector<std::pair<uint16_t, uint16_t>>& out, std::string& err)
{
    for (const std::string& item : SplitList(text))
    {
        const size_t colon = item.find(':');
        uint64_t address = 0;
        uint64_t length = 1;
        if (!ParseU64(item.substr(0, colon), address) || address > 0xFFFF ||
            (colon != std::string::npos && (!ParseU64(item.substr(colon + 1), length) || length == 0 || length > 256)))
        {
            err = "Invalid read '" + item + "' (expected address[:length], length 1..256)";
            return false;
        }
        out.emplace_back(static_cast<uint16_t>(address), static_cast<uint16_t>(length));
    }
    return true;
}

/// "#8100=5,23560=0" -> CPU-view bytes written after the fork, before the run (a tool edit the branch records)
bool ParsePokes(const std::string& text, std::vector<std::pair<uint16_t, uint8_t>>& out, std::string& err)
{
    for (const std::string& item : SplitList(text))
    {
        const size_t eq = item.find('=');
        uint64_t address = 0;
        uint64_t value = 0;
        if (eq == std::string::npos || !ParseU64(item.substr(0, eq), address) || address > 0xFFFF ||
            !ParseU64(item.substr(eq + 1), value) || value > 0xFF)
        {
            err = "Invalid poke '" + item + "' (expected address=byte)";
            return false;
        }
        out.emplace_back(static_cast<uint16_t>(address), static_cast<uint8_t>(value));
    }
    return true;
}

/// "a=#10,pc=#8000" -> CPU registers set after the fork, before the run (the register names of the debugger)
bool ParseRegisters(const std::string& text, std::vector<std::pair<std::string, uint16_t>>& out, std::string& err)
{
    for (const std::string& item : SplitList(text))
    {
        const size_t eq = item.find('=');
        uint64_t value = 0;
        std::string name = eq == std::string::npos ? std::string() : item.substr(0, eq);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const Z80::RegisterInfo* info = name.empty() ? nullptr : Z80::FindRegister(name);
        if (!info || !ParseU64(item.substr(eq + 1), value) || value > (info->is16bit ? 0xFFFFu : 0xFFu) ||
            (info->maxValue && value > info->maxValue))
        {
            err = "Invalid register '" + item + "' (expected name=value, a register name of the debugger)";
            return false;
        }
        out.emplace_back(name, static_cast<uint16_t>(value));
    }
    return true;
}
}  // namespace

TTDReply TTDControlBackend::BranchCreate(const TTDRequest& request)
{
    // The options first: nothing moves for a request that cannot be done
    uint64_t runFrames = 0;
    if (const std::string* r = Option(request, "run_frames"); r && (!ParseU64(*r, runFrames) || runFrames > 10000))
        return Fail(TTDControlError::BadRequest, "run_frames must be 0..10000");
    std::vector<ScriptKey> script;
    std::vector<std::pair<uint16_t, uint16_t>> reads;
    std::string err;
    if (const std::string* input = Option(request, "input"))
    {
        if (runFrames == 0)
            return Fail(TTDControlError::BadRequest, "input needs run_frames (the frames the machine runs fed by it)");
        if (!ParseInputScript(*input, script, err))
            return Fail(TTDControlError::BadRequest, err);
    }
    if (const std::string* read = Option(request, "read"); read && !ParseReads(*read, reads, err))
        return Fail(TTDControlError::BadRequest, err);
    std::vector<std::pair<uint16_t, uint8_t>> pokes;
    if (const std::string* poke = Option(request, "poke"); poke && !ParsePokes(*poke, pokes, err))
        return Fail(TTDControlError::BadRequest, err);
    std::vector<std::pair<std::string, uint16_t>> registers;
    if (const std::string* regs = Option(request, "regs"); regs && !ParseRegisters(*regs, registers, err))
        return Fail(TTDControlError::BadRequest, err);
    bool goBack = false;
    if (const std::string* g = Option(request, "go_back"); g && !ParseBool(*g, goBack))
        return Fail(TTDControlError::BadRequest, "go_back must be true or false");
    bool pinned = false;
    if (const std::string* p = Option(request, "pinned"); p && !ParseBool(*p, pinned))
        return Fail(TTDControlError::BadRequest, "pinned must be true or false");
    if (Option(request, "tinframe") && !Option(request, "frame"))
        return Fail(TTDControlError::BadRequest, "tinframe needs frame");
    if (!_manager->HasHistory())
        return Fail(TTDControlError::Conflict, "branch-create needs a recorded history: start a recording first");
    Emulator* emulator = _context ? _context->pEmulator : nullptr;
    if ((runFrames > 0 || !pokes.empty() || !registers.empty()) && (!emulator || OnMachineThread()))
        return Fail(TTDControlError::Conflict, "run_frames, poke and regs cannot drive the machine from here (its own "
                                               "thread)");

    // Who asks: the option, else the surface the request came through
    TTDBranchMeta meta;
    if (const std::string* name = Option(request, "name"))
        meta.name = *name;
    if (const std::string* by = Option(request, "created_by"); by && !by->empty())
        meta.createdBy = *by;
    else
    {
        const coordinator::OpSource source = coordinator::CurrentSource();
        meta.createdBy = source == coordinator::OpSource::Unknown ? "automation" : coordinator::OpSourceName(source);
    }
    if (const std::string* run = Option(request, "run"))
        meta.run = *run;
    // "create", with the caller's details: an explicit branch stays even before it records (§4.6)
    meta.reason = "create";
    if (const std::string* reason = Option(request, "reason"); reason && !reason->empty())
        meta.reason += ": " + *reason;
    if (const std::string* tags = Option(request, "tags"))
        meta.tags = SplitList(*tags);
    if (const std::string* note = Option(request, "note"))
        meta.note = *note;
    meta.pinned = pinned;

    PauseAndConfirm();
    const TTDSessionInfo before = _manager->ReadSessionInfo();
    const uint32_t returnBranch = before.activeBranch;
    const TTDTimePoint returnTo = _manager->CurrentPosition();
    // The moves below are one step for ttd.branch_prev's trail: the branch left, when the active one changed
    const std::vector<uint32_t> trail = _manager->BranchTrail();

    // On another branch's lineage: stand there first (at frame / tinframe, default where it was last visited)
    TTDRequest resume{"resume", {}};
    if (const std::string* media = Option(request, "media"))
        resume.options["media"] = *media;
    if (Option(request, "branch"))
    {
        uint32_t id = 0;
        if (auto refusal = ResolveBranch(request, id))
            return *refusal;
        TTDRequest sw{"branch-switch", {{"branch", std::to_string(id)}}};
        for (const char* key : {"frame", "tinframe"})
            if (const std::string* v = Option(request, key))
                sw.options[key] = *v;
        const TTDReply switched =
            AsOperation(coordinator::OpKind::TimelineSeek, "branch-create", sw, [&]() { return BranchSwitch(sw); });
        if (!switched.Ok())
            return switched;
    }
    else if (_manager->GetState() == TTDSessionState::Idle)
    {
        // A stopped recording: the machine goes to the moment first (default where it stands, inside the history)
        const TTDTimePoint here = _manager->CurrentPosition();
        TTDRequest seek{"seek", {{"frame", std::to_string(here.frame)}, {"tinframe", std::to_string(here.tInFrame)}}};
        for (const char* key : {"frame", "tinframe"})
            if (const std::string* v = Option(request, key))
                seek.options[key] = *v;
        if (Option(request, "frame") && !Option(request, "tinframe"))
            seek.options["tinframe"] = "0";
        const TTDReply moved =
            AsOperation(coordinator::OpKind::TimelineSeek, "branch-create", seek, [&]() { return Seek(seek); });
        if (!moved.Ok())
            return moved;
        if (const StateNode* reached = moved.body.find("reached"); reached && !reached->b)
        {
            const StateNode* why = moved.body.find("message");
            return Fail(TTDControlError::Conflict,
                        "the moment is outside the recorded history" + (why ? ": " + why->s : std::string()));
        }
        NotifyFrameRefresh();
    }
    else
        for (const char* key : {"frame", "tinframe"})
            if (const std::string* v = Option(request, key))
                resume.options[key] = *v;

    // The fork: a resume that keeps whatever lies after the moment, at the active branch's end too
    std::set<uint32_t> known;
    if (const TTDSessionInfo now = _manager->ReadSessionInfo(); now.branches)
        for (const TTDBranchInfo& b : now.branches->branches)
            known.insert(b.id);
    else
        known.insert(kTTDTrunk);
    _manager->PrepareBranchCreate(std::move(meta));
    TTDReply resumed = Resume(resume);
    _manager->CancelBranchCreate();
    if (!resumed.Ok())
        return resumed;
    if (const StateNode* decision = resumed.body.find("needs_decision"); decision && decision->b)
    {
        resumed.body["created"] = false;
        return resumed;   // media=ask: the slots that need a decision, nothing changed
    }
    TTDSessionInfo info = _manager->ReadSessionInfo();
    const TTDBranchInfo* created = info.branches ? info.branches->Find(info.activeBranch) : nullptr;
    if (!created || known.count(created->id))
        return Fail(TTDControlError::Conflict, "the branch could not be created (the session holds the most branches "
                                               "it can)");
    const uint32_t newId = created->id;
    const TTDTimePoint forkAt = _manager->CurrentPosition();
    const uint32_t parentId = created->parent;
    const TTDBranchInfo* parent = info.branches->Find(parentId);
    std::string text = "Created branch '" + created->meta.name + "' at frame " + std::to_string(forkAt.frame) +
                       (parent ? " of '" + parent->meta.name + "'" : std::string()) + "\n";

    // The edits at the fork (an experiment's pokes and registers): tool edits the new branch records, so a replay
    // of it applies them
    TTDReply reply;
    if (!pokes.empty())
    {
        Memory* memory = _context->pMemory;
        const std::string refused =
            emulator->EditMemoryFromTool(Emulator::ToolEdit::Of("branch-create", "memory", pokes.front().first, pokes.size()),
                                         [&]() {
                                             for (const auto& [address, value] : pokes)
                                                 memory->DirectWriteToZ80Memory(address, value);
                                         });
        if (!refused.empty())
            return Fail(TTDControlError::Conflict, "the branch was created, its pokes refused: " + refused);
        text += "Poked " + std::to_string(pokes.size()) + " byte(s)\n";
    }
    for (const auto& [name, value] : registers)
    {
        std::string refused;
        if (!emulator->SetRegisterFromTool("branch-create", name, value, &refused))
            return Fail(TTDControlError::Conflict, "the branch was created, register " + name + " refused" +
                                                       (refused.empty() ? std::string() : ": " + refused));
    }
    if (!registers.empty())
        text += "Set " + std::to_string(registers.size()) + " register(s)\n";
    reply.body["poked"] = static_cast<uint64_t>(pokes.size());
    reply.body["registers_set"] = static_cast<uint64_t>(registers.size());

    // The run (Q-6: recorded): the machine runs the branch headless, fed by the script; the branch records it
    uint64_t ran = 0;
    bool aborted = false;
    if (runFrames > 0)
    {
        DebugKeyboardManager* keyboard = _context->pDebugManager ? _context->pDebugManager->GetKeyboardManager() : nullptr;
        DebugJoystickManager* joystick = _context->pDebugManager ? _context->pDebugManager->GetJoystickManager() : nullptr;
        bool keys = false;
        bool buttons = false;
        for (const ScriptKey& change : script)
            for (const std::string& key : change.keys)
                (IsJoystickToken(key) ? buttons : keys) = true;
        if (keys && !keyboard)
            return Fail(TTDControlError::NotAvailable, "input: this machine has no keyboard to feed");
        if (buttons && !joystick)
            return Fail(TTDControlError::NotAvailable, "input: this machine has no joystick to feed");
        const size_t prefix = std::string(kJoystickPrefix).size();
        std::set<std::string> held;
        std::string inputError;
        auto press = [&](const std::string& key, bool down) {
            if (IsJoystickToken(key))
            {
                const JoystickInjectResult r = down ? joystick->Press(key.substr(prefix)) : joystick->Release(key.substr(prefix));
                if (!r.ok() && inputError.empty())
                    inputError = r.message;
            }
            else if (down)
                keyboard->PressKey(key);
            else
                keyboard->ReleaseKey(key);
            if (down)
                held.insert(key);
            else
                held.erase(key);
        };
        size_t next = 0;
        for (; ran < runFrames; ++ran)
        {
            for (; next < script.size() && script[next].frame <= ran; ++next)
            {
                if (script[next].releaseAll)
                {
                    const std::set<std::string> all = held;
                    for (const std::string& key : all)
                        press(key, false);
                    continue;
                }
                for (const std::string& key : script[next].keys)
                    press(key, script[next].press);
            }
            if (!inputError.empty())
                return Fail(TTDControlError::Conflict, "the branch was created, its input refused: " + inputError);
            emulator->RunNFrames(1);
            if (emulator->LastDirectRunAborted())
            {
                aborted = true;
                ++ran;
                break;
            }
        }
        const std::set<std::string> still = held;   // nothing stays pressed after the run
        for (const std::string& key : still)
            press(key, false);
        text += "Ran " + std::to_string(ran) + " frames" + (aborted ? " (stopped: control taken back)" : "") + "\n";
    }
    reply.body["ran_frames"] = ran;
    reply.body["aborted"] = aborted;

    // The outcome readouts, where the run ended (or at the fork)
    Memory* memory = _context ? _context->pMemory : nullptr;
    StateNode readNodes = StateNode::Array();
    for (const auto& [address, length] : reads)
    {
        StateNode r = StateNode::Object();
        r["address"] = static_cast<uint64_t>(address);
        r["length"] = static_cast<uint64_t>(length);
        StateNode bytes = StateNode::Array();
        std::string hex;
        char digits[4];
        for (uint16_t i = 0; i < length && memory; ++i)
        {
            const uint8_t v = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(address + i));
            bytes.push(static_cast<uint64_t>(v));
            std::snprintf(digits, sizeof(digits), "%02X", v);
            hex += digits;
        }
        r["bytes"] = bytes;
        r["hex"] = hex;
        readNodes.push(std::move(r));
        char head[16];
        std::snprintf(head, sizeof(head), "#%04X", address);
        text += std::string("Read ") + head + ": " + hex + "\n";
    }
    reply.body["reads"] = readNodes;
    const TTDTimePoint endAt = _manager->CurrentPosition();
    reply.body["end"] = TimePointNode(endAt);

    // Back where the caller stood, when asked
    if (goBack)
    {
        // Asked while recording, the caller stood past what the fork closed its branch at (the frame in progress
        // was never committed): back to that branch's end
        TTDTimePoint back = returnTo;
        if (const TTDSessionInfo now = _manager->ReadSessionInfo(); now.branches)
            if (const TTDBranchInfo* b = now.branches->Find(returnBranch); b)
            {
                const TTDTimePoint end{b->end.frame, static_cast<uint32_t>(b->end.tInFrame)};
                if (end < back)
                    back = end;
            }
        std::string error;
        if (!_manager->SwitchBranch(returnBranch, back, error))
            text += "Could not go back: " + error + "\n";
        else
        {
            reply.body["returned_to"] = TimePointNode(_manager->CurrentPosition());
            text += "Back at frame " + std::to_string(_manager->CurrentPosition().frame) + "\n";
        }
        NotifyFrameRefresh();
    }

    {
        std::vector<uint32_t> after = trail;
        if (_manager->ActiveBranch() != returnBranch)
            after.push_back(returnBranch);
        _manager->SetBranchTrail(std::move(after));
    }
    // A new published copy: the pointers into the old one (created, parent) dangle from here on, look up again
    info = _manager->ReadSessionInfo();
    reply.body["created"] = true;
    if (const TTDBranchInfo* b = info.branches ? info.branches->Find(newId) : nullptr)
        reply.body["branch"] = BranchNode(*b, info);
    if (const TTDBranchInfo* p = info.branches ? info.branches->Find(parentId) : nullptr)
        reply.body["parent"] = BranchRefNode(*p);
    reply.body["at"] = TimePointNode(forkAt);
    if (const StateNode* media = resumed.body.find("media"))
        reply.body["media"] = *media;
    reply.body["state"] = TTDSessionStateToString(info.state);
    reply.body["text"] = text;
    return reply;
}

TTDReply TTDControlBackend::BranchPrune(const TTDRequest& request)
{
    BranchListFilter filter;
    if (auto refusal = ParseBranchListFilter(request, filter))
        return *refusal;
    if (!filter.any)
        return Fail(TTDControlError::BadRequest, "branch-prune needs a filter: created_by, run, tag, name_prefix, "
                                                 "pinned, min_length, max_length, created_after or created_before");
    bool dryRun = true;
    if (const std::string* d = Option(request, "dry_run"); d && !ParseBool(*d, dryRun))
        return Fail(TTDControlError::BadRequest, "dry_run must be true or false");

    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    StateNode deleted = StateNode::Array();
    StateNode kept = StateNode::Array();
    uint64_t frames = 0;
    uint64_t fileBytes = 0;
    std::string text;
    if (info.branches)
    {
        const TTDBranchesView& view = *info.branches;
        std::set<uint32_t> selected;
        for (const TTDBranchInfo& b : view.branches)
            if (b.id != kTTDTrunk && filter.Matches(b, info))
                selected.insert(b.id);
        std::set<uint32_t> lineage;
        for (const TTDLineageSpan& span : view.lineage)
            lineage.insert(span.branch);
        // The folder's files once, by line: a listing per branch made a prune of n branches n listings of n files
        std::map<uint32_t, uint64_t> lineBytes;
        if (const std::string folder = _manager->ShadowRecordingFolder(); !folder.empty())
        {
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(FileHelper::ToFsPath(folder), ec))
            {
                uint32_t number = 0;
                uint32_t fileLine = 0;
                if (!ParseSegmentFileName(entry.path().filename().string(), number, fileLine))
                    continue;
                std::error_code sizeError;
                const uintmax_t size = entry.file_size(sizeError);
                lineBytes[fileLine] += sizeError ? 0 : static_cast<uint64_t>(size);
            }
        }
        struct Doomed
        {
            uint32_t id;
            std::vector<uint32_t> subtree;
            uint64_t frames;
            uint64_t bytes;
        };
        std::vector<Doomed> doomed;
        for (uint32_t id : selected)
        {
            // A selected ancestor takes it with it
            bool underSelected = false;
            for (const TTDBranchInfo* up = view.Find(view.Find(id)->parent); up && !underSelected;
                 up = view.Find(up->parent))
                underSelected = selected.count(up->id) != 0;
            if (underSelected)
                continue;
            const TTDBranchInfo& b = *view.Find(id);
            std::vector<uint32_t> subtree = BranchSubtree(view, id);
            std::string why;
            for (uint32_t s : subtree)
                if (const TTDBranchInfo* d = view.Find(s))
                {
                    if (lineage.count(s) && why.empty())
                        why = s == id ? "on the active lineage" : "holds the active lineage ('" + d->meta.name + "')";
                    else if (d->meta.pinned && why.empty())
                        why = s == id ? "pinned" : "a pinned branch under it ('" + d->meta.name + "')";
                }
            if (!why.empty())
            {
                StateNode k = BranchRefNode(b);
                k["reason"] = why;
                kept.push(std::move(k));
                text += "Kept '" + b.meta.name + "': " + why + "\n";
                continue;
            }
            Doomed d{id, std::move(subtree), 0, 0};
            for (uint32_t s : d.subtree)
                if (const TTDBranchInfo* sub = view.Find(s))
                {
                    d.frames += BranchListFilter::BranchLength(*sub, info);
                    if (const auto it = lineBytes.find(s); it != lineBytes.end())
                        d.bytes += it->second;
                }
            doomed.push_back(std::move(d));
        }

        // One delete for them all: one folder batch, one publish, one event
        std::set<uint32_t> refusedIds;
        if (!dryRun && !doomed.empty())
        {
            std::vector<uint32_t> ids;
            ids.reserve(doomed.size());
            for (const Doomed& d : doomed)
                ids.push_back(d.id);
            std::vector<uint32_t> removed;
            std::vector<TimeTravelController::BranchDeleteRefusal> refused;
            _manager->DeleteBranches(ids, false, removed, refused);
            for (const TimeTravelController::BranchDeleteRefusal& r : refused)
            {
                refusedIds.insert(r.branch);
                if (const TTDBranchInfo* b = view.Find(r.branch))
                {
                    StateNode k = BranchRefNode(*b);
                    k["reason"] = r.error;
                    kept.push(std::move(k));
                    text += "Kept '" + b->meta.name + "': " + r.error + "\n";
                }
            }
        }
        for (const Doomed& d : doomed)
        {
            if (refusedIds.count(d.id))
                continue;
            for (uint32_t s : d.subtree)
                if (const TTDBranchInfo* sub = view.Find(s))
                {
                    StateNode node = BranchRefNode(*sub);
                    node["length"] = BranchListFilter::BranchLength(*sub, info);
                    deleted.push(std::move(node));
                    text += std::string(dryRun ? "Would delete '" : "Deleted '") + sub->meta.name + "'\n";
                }
            frames += d.frames;
            fileBytes += d.bytes;
        }
    }
    reply.body["dry_run"] = dryRun;
    reply.body[dryRun ? "would_delete" : "deleted"] = deleted;
    reply.body["kept"] = kept;
    reply.body["frames"] = frames;
    reply.body["file_bytes"] = fileBytes;
    if (!dryRun && !deleted.items.empty())
    {
        const TTDSessionInfo after = _manager->ReadSessionInfo();
        reply.body["memory_bytes_freed"] =
            info.historyBytes > after.historyBytes ? info.historyBytes - after.historyBytes : 0;
    }
    if (deleted.items.empty() && kept.items.empty())
        text = "No branch matches\n";
    else
        text += std::to_string(deleted.items.size()) + (dryRun ? " would go" : " deleted") + ", " +
                std::to_string(frames) + " frames, " + std::to_string(fileBytes) + " bytes of files" +
                (dryRun ? " (dry run: dry_run=false deletes them)" : "") + "\n";
    reply.body["text"] = text;
    return reply;
}

TTDReply TTDControlBackend::BookmarkExport(const TTDRequest& request)
{
    TTDBookmarkExportFormat format = TTDBookmarkExportFormat::Markdown;
    if (const std::string* f = Option(request, "format"); f && !TTDBookmarkExportFormatByName(*f, format))
        return Fail(TTDControlError::BadRequest, "Invalid format: '" + *f + "' (markdown, profile, json)");
    TTDBookmarkExportInfo info;
    if (const std::string* tag = Option(request, "tag"))
        info.tag = *tag;
    if (const std::string* title = Option(request, "title"))
        info.title = *title;
    if (_context)
        if (const TMemModel* m = Config::FindModelByEnum(_context->config.mem_model))
            info.machine = m->ShortName ? m->ShortName : "";
    const TTDCursor cursor = _manager->PublishedCursor();
    info.first = {cursor.first, 0};
    info.last = {cursor.end, cursor.endTinframe};

    std::vector<TTDBookmark> chosen;
    StateNode list = StateNode::Array();
    for (const TTDBookmark& bm : _manager->GetBookmarks())
        if (info.tag.empty() || bm.HasTag(info.tag))
        {
            chosen.push_back(bm);
            list.push(BookmarkNode(bm));
        }
    std::string text;
    if (format == TTDBookmarkExportFormat::Json)
    {
        StateNode doc = StateNode::Object();
        doc["title"] = info.title;
        doc["machine"] = info.machine;
        doc["count"] = static_cast<uint64_t>(chosen.size());
        doc["bookmarks"] = list;
        text = StateNodeToJsonText(doc) + "\n";
    }
    else
        text = TTDBookmarksExportText(chosen, format, info);

    TTDReply reply;
    reply.body["format"] = std::string(format == TTDBookmarkExportFormat::Markdown  ? "markdown"
                                       : format == TTDBookmarkExportFormat::Profile ? "profile"
                                                                                    : "json");
    reply.body["count"] = static_cast<uint64_t>(chosen.size());
    if (!info.tag.empty())
        reply.body["tag"] = info.tag;
    if (const std::string* path = Option(request, "path"); path && !path->empty())
    {
        // UTF-8 path: FileHelper turns it into the host's form (non-ASCII names on Windows)
        std::ofstream out(FileHelper::ToFsPath(*path), std::ios::binary);
        if (!out.is_open() || !out.write(text.data(), static_cast<std::streamsize>(text.size())))
            return Fail(TTDControlError::Conflict, "Cannot write file: " + *path);
        reply.body["path"] = *path;
        reply.body["bytes"] = static_cast<uint64_t>(text.size());
    }
    reply.body["text"] = text;
    return reply;
}

TTDReply TTDControlBackend::BookmarkDelete(const TTDRequest& request)
{
    const std::string* label = Option(request, "label");
    if (!label || label->empty())
        return Fail(TTDControlError::BadRequest, "Missing required field: label");
    if (!_manager->RemoveBookmark(*label))
        return Fail(TTDControlError::NotFound, "Unknown bookmark label: " + *label);
    TTDReply reply;
    reply.body["removed"] = true;
    reply.body["label"] = *label;
    return reply;
}

// "When did the program ..." over the session's port journals (ttdportsearch.h): no
// replay, works on a loaded file. event + arg build the query; every other option
// is a port query option (ApplyPortQueryOption checks the name); file: a .ttd on
// disk, searched without loading it (the session is untouched). context (D5): each
// hit's registers and stack top at its instruction, replayed (the controller; on by
// default except for a file and a running recording, which it would pause)
TTDReply TTDControlBackend::PortEvents(const TTDRequest& request)
{
    const std::string* event = Option(request, "event");
    if (!event || event->empty())
    {
        std::string names;
        for (const std::string& n : PortEventNames())
            names += (names.empty() ? "" : ", ") + n;
        return Fail(TTDControlError::BadRequest, "'event' is required: one of " + names);
    }
    const std::string* arg = Option(request, "arg");
    TTDPortQuery q;
    std::string err;
    if (!BuildPortEventQuery(*event, arg ? *arg : std::string(), q, err))
        return Fail(TTDControlError::BadRequest, err);
    for (const auto& [name, value] : request.options)
    {
        if (name == "event" || name == "arg" || name == "file" || name == "context")
            continue;
        if (!ApplyPortQueryOption(q, name, value, err))
            return Fail(TTDControlError::BadRequest, err);
    }

    const std::string* file = Option(request, "file");
    const std::string* contextText = Option(request, "context");
    bool context = false;
    if (contextText && !ParseBool(*contextText, context))
        return Fail(TTDControlError::BadRequest, "Invalid context: '" + *contextText + "' (expected true or false)");
    if (!contextText)
        context = !file && !_manager->IsRecording();
    else if (context && file)
        return Fail(TTDControlError::BadRequest, "context replays the session: it cannot read a file on disk");

    const TTDPortSearchResult result = file ? _manager->SearchPortEventsInFile(*file, q) : _manager->SearchPortEvents(q);
    if (!result.ok)
        return Fail(file ? TTDControlError::BadRequest : TTDControlError::Conflict, result.error);
    std::vector<TTDPortContext> contexts;
    if (context)
        contexts = _manager->PortAccessContexts(result.hits);

    TTDReply reply;
    reply.body["event"] = *event;
    reply.body["direction"] = PortDirectionName(q.direction);
    reply.body["count"] = static_cast<uint64_t>(result.hits.size());
    reply.body["truncated"] = result.truncated;
    reply.body["scanned"] = static_cast<uint64_t>(result.scanned);
    reply.body["context"] = context;
    StateNode hits = StateNode::Array();
    // Each hit in words: the device the port map gives the port, its tags, what the access did (a file: the
    // standard Spectrum ports only, the machine that recorded it may not be this one)
    const PortAccessDescriber describer(file || !_context ? nullptr : _context->pPortDecoder);
    const bool out = q.direction == TTDPortJournal::Direction::Write;
    for (size_t i = 0; i < result.hits.size(); ++i)
    {
        const TTDPortHit& h = result.hits[i];
        StateNode hit = StateNode::Object();
        hit["index"] = static_cast<uint64_t>(h.index);
        hit["frame"] = h.record.frame;
        hit["tinframe"] = static_cast<unsigned>(h.record.tInFrame);
        hit["port"] = static_cast<unsigned>(h.record.port);
        hit["value"] = static_cast<unsigned>(h.record.value);
        hit["pc"] = static_cast<unsigned>(h.record.pc);
        if (h.ayRegister >= 0)
            hit["ay_register"] = h.ayRegister;
        const TTDPortAccessText text =
            describer.Describe(out, h.record.port, h.record.value, h.record.pc, h.ayRegister);
        hit["device"] = text.device.empty() ? StateNode() : StateNode(text.device);
        StateNode tags = StateNode::Array();
        for (const std::string& tag : text.tags)
            tags.push(StateNode(tag));
        hit["tags"] = tags;
        hit["what"] = text.what;
        // A read of the ULA: the half-rows its address selects, the keys it saw down (one half-row only)
        if (q.direction == TTDPortJournal::Direction::Read && (h.record.port & 1) == 0)
        {
            hit["rows"] = static_cast<unsigned>(KeyboardRowsRead(h.record.port));
            StateNode keys = StateNode::Array();
            for (const std::string& key : KeysSeenDown(h.record.port, h.record.value))
                keys.push(StateNode(key));
            hit["keys"] = keys;
        }
        if (i < contexts.size())
        {
            const TTDPortContext& c = contexts[i];
            if (c.ok)
            {
                StateNode regs = StateNode::Object();
                regs["af"] = static_cast<unsigned>(c.cpu.af);
                regs["bc"] = static_cast<unsigned>(c.cpu.bc);
                regs["de"] = static_cast<unsigned>(c.cpu.de);
                regs["hl"] = static_cast<unsigned>(c.cpu.hl);
                regs["ix"] = static_cast<unsigned>(c.cpu.ix);
                regs["iy"] = static_cast<unsigned>(c.cpu.iy);
                regs["sp"] = static_cast<unsigned>(c.cpu.sp);
                hit["registers"] = regs;
                hit["stack_top"] = static_cast<unsigned>(c.stackTop);
            }
            else
            {
                hit["context_error"] = c.error;
            }
        }
        hits.push(hit);
    }
    reply.body["hits"] = hits;
    return reply;
}

namespace
{
/// One find-last answer's fields: time, pc, value, page, access and where
void AddFoundAccess(StateNode& body, const TTDSearchResult& found)
{
    body["frame"] = found.time.frame;
    body["tinframe"] = static_cast<unsigned>(found.time.tInFrame);
    body["pc"] = static_cast<unsigned>(found.pc);
    body["value"] = static_cast<unsigned>(found.value);
    // null = the access had no RAM page (ROM, I/O, another memory space)
    const TTDMemorySpace foundSpace = SpaceOfPage(found.physPage);
    body["phys_page"] = found.physPage == kPhysPageNone || foundSpace != TTDMemorySpace::Ram
                            ? StateNode()
                            : StateNode(static_cast<unsigned>(found.physPage));
    body["access"] = TTDAccessTypeToString(found.access);
    // Where: the Z80 address, or the offset in another memory space (space vram / cache)
    body["space"] = SpaceName(foundSpace);
    if (foundSpace == TTDMemorySpace::Ram)
        body["addr"] = static_cast<unsigned>(found.addr);
    else
        body["offset"] = static_cast<unsigned>(SpaceOffset(found.physPage, found.addr));
}

/// A replay barrier that ended a search, as find-last names it
void AddFindMarker(StateNode& body, const TTDExternalEvent& marker)
{
    body["blocked"] = true;
    body["marker_frame"] = marker.time.frame;
    body["marker_tinframe"] = static_cast<unsigned>(marker.time.tInFrame);
    body["marker_kind"] = TTDExternalEventKindToString(marker.kind);
    body["marker_reason"] = std::string(marker.reason);
}
}  // namespace

std::optional<TTDReply> TTDControlBackend::ParseFindLast(const TTDRequest& request, TTDSearchQuery& q,
                                                         TTDFindOptions& find) const
{
    const std::string* addr = Option(request, "addr");
    const std::string* addrFrom = Option(request, "addr_from");
    const std::string* addrTo = Option(request, "addr_to");
    const std::string* value = Option(request, "value");
    const std::string* pcFrom = Option(request, "pc_from");
    const std::string* pcTo = Option(request, "pc_to");
    if (!addr && !addrFrom && !addrTo && !pcFrom && !pcTo && !value)
        return Fail(TTDControlError::BadRequest, "Missing search criteria (must supply 'addr', 'addr_from', 'addr_to', "
                                                 "'pc_from', 'pc_to', or 'value')");

    // Numbers: decimal, or hex as 0x.., #.. or $..
    auto number = [&](const std::string* text, const char* name, uint64_t max, uint64_t& out) -> std::string {
        if (!text || ParseUpTo(*text, max, out))
            return "";
        return std::string("'") + name + "' must be 0.." + std::to_string(max) +
               " (decimal, or hex as \"0x..\", \"#..\" or \"$..\")";
    };
    uint64_t n = 0;
    std::string err;
    // space: the machine's RAM (Z80 addresses, the default) or another memory's own addresses - "vram" (the Sprinter's
    // 256 KB video RAM), "cache" (its 64 KB fast RAM). There addr / addr_from / addr_to are offsets in that memory,
    // a range inside one 16 KB page (time travel keys such a byte by a page of its space and the offset in it)
    TTDMemorySpace space = TTDMemorySpace::Ram;
    if (const std::string spaceError = TrackedSpace(request, space); !spaceError.empty())
        return Fail(TTDControlError::BadRequest, spaceError);
    const uint64_t addrMax = space == TTDMemorySpace::Ram ? 0xFFFF : uint64_t(kSpacePages) * kSpacePageBytes - 1;
    uint64_t from = 0;
    uint64_t to = addrMax;
    if (addr)
    {
        if (!(err = number(addr, "addr", addrMax, n)).empty())
            return Fail(TTDControlError::BadRequest, err);
        from = to = n;
    }
    else
    {
        if (addrFrom)
        {
            if (!(err = number(addrFrom, "addr_from", addrMax, n)).empty())
                return Fail(TTDControlError::BadRequest, err);
            from = n;
        }
        if (addrTo)
        {
            if (!(err = number(addrTo, "addr_to", addrMax, n)).empty())
                return Fail(TTDControlError::BadRequest, err);
            to = n;
        }
    }
    if (space == TTDMemorySpace::Ram)
    {
        q.addrFrom = static_cast<uint16_t>(from);
        q.addrTo = static_cast<uint16_t>(to);
    }
    else
    {
        if (!addr && !addrFrom && !addrTo)
            return Fail(TTDControlError::BadRequest, std::string("space ") + SpaceName(space) + " needs addr, or addr_from and addr_to");
        if (from / kSpacePageBytes != to / kSpacePageBytes)
            return Fail(TTDControlError::BadRequest, std::string("a ") + SpaceName(space) +
                                                         " range must lie inside one 16 KB page (#xx000-#xx3FFF steps)");
        if (Option(request, "phys_page"))
            return Fail(TTDControlError::BadRequest, "phys_page names a RAM page: not with space " + std::string(SpaceName(space)));
        q.physPage = SpacePage(space, static_cast<uint32_t>(from));
        q.hasPhysPageFilter = true;
        q.addrFrom = static_cast<uint16_t>(from % kSpacePageBytes);
        q.addrTo = static_cast<uint16_t>(to % kSpacePageBytes);
    }
    if (const std::string* access = Option(request, "access"))
    {
        if (*access != "write" && *access != "w" && *access != "read" && *access != "execute" && *access != "io")
            return Fail(TTDControlError::BadRequest, "access must be write, read, execute or io");
        q.access = TTDAccessTypeFromString(access->c_str());
    }
    if (value)
    {
        if (!(err = number(value, "value", 0xFF, n)).empty())
            return Fail(TTDControlError::BadRequest, err);
        q.value = static_cast<uint8_t>(n);
        q.hasValueFilter = true;
    }
    if (pcFrom)
    {
        if (!(err = number(pcFrom, "pc_from", 0xFFFF, n)).empty())
            return Fail(TTDControlError::BadRequest, err);
        q.pcFrom = static_cast<uint16_t>(n);
        q.hasPcFilter = true;
    }
    if (pcTo)
    {
        if (!(err = number(pcTo, "pc_to", 0xFFFF, n)).empty())
            return Fail(TTDControlError::BadRequest, err);
        q.pcTo = static_cast<uint16_t>(n);
        q.hasPcFilter = true;
    }
    // Bank-aware search: an address on a banked machine answers for one physical RAM page (or rom: the page-less
    // bucket, for reads and instruction starts)
    if (const std::string* page = Option(request, "phys_page"))
    {
        std::optional<PhysPage> parsed;
        if (!ParsePhysPage(*page, parsed))
            return Fail(TTDControlError::BadRequest, "Invalid phys_page (expected 0..255 or rom)");
        q.physPage = *parsed;
        q.hasPhysPageFilter = true;
    }
    // Only accesses at or before a point: a frame [+ T-state], or a raw machine time; from_frame: not older
    if (std::string bounds = SearchBounds(request, q.beforeGlobalT, find.fromFrame); !bounds.empty())
        return Fail(TTDControlError::BadRequest, bounds);
    // all: the list newest first (up to limit); changes_only: memory writes that changed the byte
    if (std::string flag = FlagOption(request, "all", find.all); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);
    if (std::string flag = FlagOption(request, "changes_only", find.changesOnly); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);
    if (std::string bad = HitLimit(request, find.limit); !bad.empty())
        return Fail(TTDControlError::BadRequest, bad);
    if (find.changesOnly && q.access != TTDAccessType::Write)
        return Fail(TTDControlError::BadRequest, "changes_only compares a memory write with the byte it replaced: access write only");
    return std::nullopt;
}

TTDReply TTDControlBackend::FindLast(const TTDRequest& request)
{
    TTDSearchQuery q;
    TTDFindOptions find;
    if (std::optional<TTDReply> bad = ParseFindLast(request, q, find))
        return *bad;

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    // Run as a job (async=true, RQ-1): the frames walked are its progress, a cancel ends the walk
    jobs::Context* job = jobs::Current();
    if (find.all || find.changesOnly || find.fromFrame)
    {
        find.job = job;
        return FindAll(q, find);
    }
    TTDExternalEvent marker;
    TTDSearchWindow window;
    const auto found = _manager->FindLastAccess(q, &marker, &window, job);
    NotifyFrameRefresh();

    TTDReply reply;
    if (found)
    {
        reply.body["found"] = true;
        AddFoundAccess(reply.body, *found);
    }
    else
    {
        reply.body["found"] = false;
        // A replay barrier stopped the search before any match
        if (marker.reason[0] != '\0')
            AddFindMarker(reply.body, marker);
    }
    // Cancelled as a job: nothing found in the frames walked (covered_from .. covered_to), the machine stayed
    if (window.cancelled)
    {
        reply.body["cancelled"] = true;
        reply.body["next_before"] = window.nextBefore;
    }
    AddSearchWindow(reply.body, window);
    return reply;
}


TTDReply TTDControlBackend::FindAll(const TTDSearchQuery& q, const TTDFindOptions& find)
{
    const TTDFindResult r = _manager->FindAccesses(q, find);
    TTDReply reply;
    reply.body["found"] = !r.hits.empty();
    if (find.all)
    {
        StateNode hits = StateNode::Array();
        for (const TTDFoundAccess& h : r.hits)
        {
            StateNode hit = StateNode::Object();
            AddFoundAccess(hit, h.access);
            hit["t"] = h.globalT;
            if (find.changesOnly)
                hit["old_value"] = h.hasOldValue ? StateNode(static_cast<unsigned>(h.oldValue)) : StateNode();
            hits.push(hit);
        }
        reply.body["hits"] = hits;
        reply.body["count"] = static_cast<uint64_t>(r.hits.size());
        reply.body["truncated"] = r.truncated;
        // The next page: pass it back as `before` (at or before), the oldest hit excluded
        if (r.truncated)
            reply.body["next_before"] = r.hits.back().globalT - 1;
    }
    else if (!r.hits.empty())
    {
        const TTDFoundAccess& h = r.hits.front();
        AddFoundAccess(reply.body, h.access);
        reply.body["t"] = h.globalT;
        if (find.changesOnly)
            reply.body["old_value"] = h.hasOldValue ? StateNode(static_cast<unsigned>(h.oldValue)) : StateNode();
    }
    // Cancelled as a job: the hits of the frames walked (covered_from .. covered_to), the rest from next_before
    if (r.cancelled)
    {
        reply.body["cancelled"] = true;
        if (find.all)
            reply.body["truncated"] = true;
        reply.body["next_before"] = r.nextBefore;
    }
    if (r.blockingMarker.reason[0] != '\0')
        AddFindMarker(reply.body, r.blockingMarker);
    AddSearchWindow(reply.body, r.window);
    return reply;
}

std::string TTDControlBackend::SearchBounds(const TTDRequest& request, uint64_t& beforeGlobalT, uint64_t& fromFrame) const
{
    if (const std::string* beforeFrame = Option(request, "before_frame"))
    {
        uint64_t f = 0;
        uint64_t t = 0;
        const std::string* beforeTin = Option(request, "before_tin");
        if (!ParseU64(*beforeFrame, f) || (beforeTin && (!ParseU64(*beforeTin, t) || t > UINT32_MAX)))
            return "before_frame and before_tin must be non-negative integers";
        beforeGlobalT = _manager->GlobalT({f, static_cast<uint32_t>(t)});
    }
    else if (const std::string* before = Option(request, "before"))
    {
        if (!ParseU64(*before, beforeGlobalT))
            return "before must be a non-negative integer (machine T-states)";
    }
    else if (Option(request, "before_tin"))
        return "before_tin needs before_frame";
    if (const std::string* from = Option(request, "from_frame"); from && !ParseU64(*from, fromFrame))
        return "from_frame must be a non-negative integer";
    return "";
}

std::string TTDControlBackend::HitLimit(const TTDRequest& request, size_t& limit)
{
    if (const std::string* t = Option(request, "limit"))
    {
        uint64_t n = 0;
        if (!ParseUpTo(*t, TimeTravelController::kReverseHitLimitMax, n) || n == 0)
            return "Invalid limit: '" + *t + "' (expected 1.." + std::to_string(TimeTravelController::kReverseHitLimitMax) + ")";
        limit = static_cast<size_t>(n);
    }
    return "";
}

std::optional<TTDReply> TTDControlBackend::ParseReverseContinue(const TTDRequest& request,
                                                                TTDReverseContinueQuery& query) const
{
    const std::string* pcsText = Option(request, "pcs");
    if (!pcsText || pcsText->empty())
        return Fail(TTDControlError::BadRequest, "'pcs' must be a non-empty list of addresses");
    size_t start = 0;
    while (start <= pcsText->size())
    {
        size_t end = pcsText->find(',', start);
        if (end == std::string::npos)
            end = pcsText->size();
        std::string item = pcsText->substr(start, end - start);
        item.erase(0, item.find_first_not_of(" \t"));
        item.erase(item.find_last_not_of(" \t") + 1);
        uint64_t pc = 0;
        if (!ParseUpTo(item, 0xFFFF, pc))
            return Fail(TTDControlError::BadRequest,
                        "'pcs' entries must be 0..65535 (decimal, or hex as \"0x..\", \"#..\" or \"$..\")");
        query.pcs.push_back(static_cast<uint16_t>(pc));
        start = end + 1;
    }
    // phys_page: only runs on that page (a RAM page, or rom); all: every hit up to limit, the machine stays;
    // before / before_frame + before_tin: at or before that point (default: strictly before now); from_frame: not
    // older than that frame
    if (const std::string* t = Option(request, "phys_page"); t && !ParsePhysPage(*t, query.physPage))
        return Fail(TTDControlError::BadRequest, "Invalid phys_page: '" + *t + "' (expected 0..255 or rom)");
    if (std::string err = FlagOption(request, "all", query.all); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    // first_per_pc: the list as all, each PC's newest hit only
    if (std::string err = FlagOption(request, "first_per_pc", query.firstPerPc); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    if (std::string err = HitLimit(request, query.limit); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    if (std::string err = SearchBounds(request, query.beforeGlobalT, query.fromFrame); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    // condition: only hits where it holds at the instruction's start (the breakpoint condition language)
    if (const std::string* t = Option(request, "condition"))
        query.condition = *t;
    return std::nullopt;
}

TTDReply TTDControlBackend::ReverseContinue(const TTDRequest& request)
{
    TTDReverseContinueQuery query;
    if (std::optional<TTDReply> bad = ParseReverseContinue(request, query))
        return *bad;

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    // Run as a job (async=true, RQ-1): the frames walked are its progress, a cancel ends the walk
    query.job = jobs::Current();
    TTDReverseContinueResult r;
    r = _manager->ReverseContinue(query);
    if (!r.error.empty())
        return Fail(TTDControlError::BadRequest, r.error);
    const bool list = query.all || query.firstPerPc;
    if (!list)
        NotifyFrameRefresh();

    TTDReply reply;
    reply.body["matched"] = r.matched;
    reply.body["pc"] = static_cast<unsigned>(r.pc);
    if (list)
    {
        // The hits, newest first; the machine stays where it stood
        StateNode hits = StateNode::Array();
        for (const TTDReverseHit& h : r.hits)
        {
            StateNode hit = StateNode::Object();
            hit["frame"] = h.time.frame;
            hit["tinframe"] = static_cast<unsigned>(h.time.tInFrame);
            hit["t"] = h.globalT;
            hit["pc"] = static_cast<unsigned>(h.pc);
            hit["phys_page"] = PhysPageNode(h.physPage);
            hits.push(hit);
        }
        reply.body["hits"] = hits;
        reply.body["count"] = static_cast<uint64_t>(r.hits.size());
        // first_per_pc: the PCs with no hit in the searched window
        if (query.firstPerPc)
        {
            std::set<uint16_t> missing(query.pcs.begin(), query.pcs.end());
            for (const TTDReverseHit& h : r.hits)
                missing.erase(h.pc);
            StateNode none = StateNode::Array();
            for (uint16_t pc : missing)
                none.push(static_cast<unsigned>(pc));
            reply.body["pcs_without_hit"] = none;
        }
        reply.body["truncated"] = r.truncated || r.cancelled;
        // The next page: pass it back as `before` (at or before), the oldest hit excluded
        if (r.truncated && !r.hits.empty())
            reply.body["next_before"] = r.hits.back().globalT - 1;
    }
    else
    {
        AddPosition(reply.body, r.arrivedAt);
        if (r.matched && !r.hits.empty())
        {
            reply.body["t"] = r.hits.front().globalT;
            reply.body["phys_page"] = PhysPageNode(r.hits.front().physPage);
        }
    }
    if (r.blockingMarker.reason[0] != '\0')
    {
        StateNode m = StateNode::Object();
        m["kind"] = TTDExternalEventKindToString(r.blockingMarker.kind);
        m["reason"] = std::string(r.blockingMarker.reason);
        m["frame"] = r.blockingMarker.time.frame;
        m["tinframe"] = static_cast<unsigned>(r.blockingMarker.time.tInFrame);
        reply.body["blocked_by_marker"] = m;
    }
    // Cancelled as a job: the hits of the frames walked (covered_from .. covered_to; the single form: none, the
    // machine stayed), the rest from next_before
    if (r.cancelled)
    {
        reply.body["cancelled"] = true;
        reply.body["next_before"] = r.nextBefore;
    }
    AddSearchWindow(reply.body, r.window);
    return reply;
}

namespace
{
std::string Hex4(uint16_t v)
{
    char buf[8];
    snprintf(buf, sizeof(buf), "0x%04X", v);
    return buf;
}

/// The coverage queries' shared options: kind, an address range, a physical page.
/// Empty string: all good; otherwise the 400 message
std::string CoverageRange(const TTDRequest& request, TTDCoverageKind& kind, uint16_t& addrFrom, uint16_t& addrTo,
                          std::optional<PhysPage>& page, TTDMemorySpace& space)
{
    uint64_t n = 0;
    if (const std::string* k = Option(request, "kind"); k && !TTDCoverageKindFromString(*k, kind))
        return "Invalid kind: '" + *k + "' (expected executed, written or read)";
    if (std::string err = TrackedSpace(request, space); !err.empty())
        return err;
    if (space != TTDMemorySpace::Ram)
    {
        // Offsets in the space, inside one 16 KB page: its virtual page and the low 14 bits (ttdphyspage.h)
        const uint64_t last = uint64_t(kSpacePages) * kSpacePageBytes - 1;
        uint64_t from = 0;
        uint64_t to = 0;
        const std::string* f = Option(request, "addr_from");
        const std::string* t = Option(request, "addr_to");
        if (!f && !t)
            return std::string("space ") + SpaceName(space) + " needs addr_from and addr_to (offsets in it)";
        if (Option(request, "phys_page"))
            return "phys_page names a RAM page: not with space " + std::string(SpaceName(space));
        if ((f && !ParseUpTo(*f, last, from)) || (t && !ParseUpTo(*t, last, to)))
            return "Invalid addr_from / addr_to: offsets 0.." + std::to_string(last);
        if (!f)
            from = to - to % kSpacePageBytes;
        if (!t)
            to = from - from % kSpacePageBytes + kSpacePageBytes - 1;
        if (from > to || from / kSpacePageBytes != to / kSpacePageBytes)
            return std::string("a ") + SpaceName(space) + " range lies inside one 16 KB page, from <= to";
        page = SpacePage(space, static_cast<uint32_t>(from));
        addrFrom = static_cast<uint16_t>(from % kSpacePageBytes);
        addrTo = static_cast<uint16_t>(to % kSpacePageBytes);
        return "";
    }
    if (const std::string* t = Option(request, "addr_from"))
    {
        if (!ParseUpTo(*t, 0xFFFF, n))
            return "Invalid addr_from: '" + *t + "' (expected 16-bit address)";
        addrFrom = static_cast<uint16_t>(n);
    }
    if (const std::string* t = Option(request, "addr_to"))
    {
        if (!ParseUpTo(*t, 0xFFFF, n))
            return "Invalid addr_to: '" + *t + "' (expected 16-bit address)";
        addrTo = static_cast<uint16_t>(n);
    }
    if (addrFrom > addrTo)
        return "addr_from (" + Hex4(addrFrom) + ") must not exceed addr_to (" + Hex4(addrTo) + ")";
    if (const std::string* t = Option(request, "phys_page"))
    {
        if (!ParsePhysPage(*t, page))
            return "Invalid phys_page: '" + *t + "' (expected 0..255 or rom)";
    }
    return "";
}

/// The page a coverage answer names: a RAM page (phys_page), or the space and its offsets (another memory)
void AddCoverageSpace(StateNode& body, TTDMemorySpace space, const std::optional<PhysPage>& page, uint16_t addrFrom,
                      uint16_t addrTo)
{
    if (!page)
        return;
    if (space == TTDMemorySpace::Ram)
    {
        body["phys_page"] = static_cast<unsigned>(*page);
        return;
    }
    char text[16];
    body["space"] = SpaceName(space);
    std::snprintf(text, sizeof text, "0x%05X", static_cast<unsigned>(SpaceOffset(*page, addrFrom)));
    body["offset_from"] = text;
    std::snprintf(text, sizeof text, "0x%05X", static_cast<unsigned>(SpaceOffset(*page, addrTo)));
    body["offset_to"] = text;
}

/// from_frame / to_frame / limit of scan and summary; to_frame defaults to the session's end
std::string CoverageWindow(const TTDRequest& request, uint64_t& fromFrame, uint64_t& toFrame, size_t& limit)
{
    uint64_t n = 0;
    if (const std::string* t = Option(request, "from_frame"); t && !ParseU64(*t, fromFrame))
        return "Invalid from_frame: '" + *t + "' (expected unsigned integer)";
    if (const std::string* t = Option(request, "to_frame"); t && !ParseU64(*t, toFrame))
        return "Invalid to_frame: '" + *t + "' (expected unsigned integer)";
    if (const std::string* t = Option(request, "limit"))
    {
        if (!ParseU64(*t, n) || n == 0)
            return "Invalid limit: '" + *t + "' (expected integer >= 1)";
        limit = static_cast<size_t>(n);
    }
    return "";
}
}  // namespace

namespace
{
const char* const kProbeKinds[] = {"exec", "read", "write", "port-in", "port-out"};

/// One probe of probe-frames as a game profile writes it (haptics.md §5): `probe` (exec, read, write, port-in,
/// port-out), `address` (a CPU address, or the port), `end` (inclusive, memory), `page` (a RAM page: `address` is
/// then its offset), `port_mask` (ports), `if` (the core condition language). @p field gives a field's text or null.
/// Empty: all good; otherwise the 400 text
std::string ProbeFromFields(const std::function<const std::string*(const char*)>& field, controllers::HapticProbe& probe)
{
    const std::string* kind = field("probe");
    const std::string* address = field("address");
    if (!kind || !address)
        return "a probe needs probe (exec, read, write, port-in, port-out) and address";
    size_t k = 0;
    while (k < std::size(kProbeKinds) && *kind != kProbeKinds[k])
        ++k;
    if (k == std::size(kProbeKinds))
        return "Invalid probe: '" + *kind + "' (expected exec, read, write, port-in or port-out)";
    probe.kind = static_cast<controllers::HapticProbeKind>(k);
    const bool port = probe.kind == controllers::HapticProbeKind::PortIn || probe.kind == controllers::HapticProbeKind::PortOut;
    uint64_t v = 0;
    if (!ParseUpTo(*address, 0xFFFF, v))
        return "Invalid address: '" + *address + "' (expected 0..65535, decimal or hex)";
    probe.address = probe.end = static_cast<uint16_t>(v);
    if (const std::string* t = field("end"))
    {
        if (port)
            return "end is for memory probes (a port probe takes port_mask)";
        if (!ParseUpTo(*t, 0xFFFF, v) || v < probe.address)
            return "Invalid end: '" + *t + "' (expected address..65535)";
        probe.end = static_cast<uint16_t>(v);
    }
    if (const std::string* t = field("page"))
    {
        if (port)
            return "page is for memory probes";
        if (!ParseUpTo(*t, 255, v))
            return "Invalid page: '" + *t + "' (expected a RAM page 0..255)";
        probe.page = static_cast<uint16_t>(v);
    }
    if (const std::string* t = field("port_mask"))
    {
        if (!port)
            return "port_mask is for port probes";
        if (!ParseUpTo(*t, 0xFFFF, v))
            return "Invalid port_mask: '" + *t + "' (expected 0..65535)";
        probe.portMask = static_cast<uint16_t>(v);
    }
    if (const std::string* t = field("if"))
        probe.condition = *t;
    return "";
}

/// `probes`: a JSON array of probe objects (the fields of ProbeFromFields; numbers or strings)
std::string ProbesFromJson(const std::string& text, std::vector<controllers::HapticProbe>& probes)
{
    StateNode list;
    std::string error;
    if (!StateNodeFromJsonText(text, list, &error) || !list.isArray())
        return "Invalid probes: expected a JSON array of probe objects" + (error.empty() ? std::string() : " (" + error + ")");
    for (const StateNode& item : list.items)
    {
        if (!item.isObject())
            return "Invalid probes: every entry is an object such as {\"probe\": \"exec\", \"address\": \"0x8000\"}";
        // One string per field asked: ProbeFromFields holds several pointers at once
        std::deque<std::string> texts;
        auto field = [&](const char* name) -> const std::string* {
            const StateNode* n = item.find(name);
            if (!n || n->kind == StateNode::Kind::Null)
                return nullptr;
            texts.push_back(n->kind == StateNode::Kind::String ? n->s
                      : n->kind == StateNode::Kind::Int  ? std::to_string(n->i)
                      : n->kind == StateNode::Kind::Bool ? std::string(n->b ? "true" : "false")
                                                         : std::to_string(static_cast<int64_t>(n->d)));
            return &texts.back();
        };
        controllers::HapticProbe probe;
        if (std::string err = ProbeFromFields(field, probe); !err.empty())
            return "probes[" + std::to_string(probes.size()) + "]: " + err;
        probes.push_back(std::move(probe));
    }
    return "";
}
}  // namespace

TTDReply TTDControlBackend::ProbeFrames(const TTDRequest& request)
{
    // The probes: `probes` (a JSON list, at most 16), or one probe from the flat fields
    std::vector<controllers::HapticProbe> probes;
    if (const std::string* list = Option(request, "probes"))
    {
        for (const char* flat : {"probe", "address", "end", "page", "port_mask", "if"})
            if (Option(request, flat))
                return Fail(TTDControlError::BadRequest, std::string("give probes or the fields of one probe, not both (") + flat + ")");
        if (std::string err = ProbesFromJson(*list, probes); !err.empty())
            return Fail(TTDControlError::BadRequest, err);
    }
    else
    {
        controllers::HapticProbe probe;
        if (std::string err = ProbeFromFields([&](const char* name) { return Option(request, name); }, probe); !err.empty())
            return Fail(TTDControlError::BadRequest, err);
        probes.push_back(std::move(probe));
    }
    if (probes.empty() || probes.size() > controllers::HapticFrame::kMaxProbes)
        return Fail(TTDControlError::BadRequest,
                    "probe-frames takes 1.." + std::to_string(controllers::HapticFrame::kMaxProbes) + " probes");
    uint64_t fromFrame = 0;
    uint64_t toFrame = UINT64_MAX;
    size_t limit = 1000;
    if (std::string err = CoverageWindow(request, fromFrame, toFrame, limit); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    if (limit > TimeTravelController::kProbeFramesLimitMax)
        return Fail(TTDControlError::BadRequest,
                    "Invalid limit: at most " + std::to_string(TimeTravelController::kProbeFramesLimitMax));

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDProbeFramesResult r = _manager->ProbeFrames(probes, fromFrame, toFrame, limit);
    if (!r.error.empty())
        return Fail(TTDControlError::Conflict, "probe-frames: " + r.error);

    TTDReply reply;
    reply.body["from_frame"] = r.fromFrame;
    reply.body["to_frame"] = r.toFrame;
    reply.body["replayed_frames"] = r.replayedFrames;
    reply.body["pruned_frames"] = r.prunedFrames;
    StateNode list = StateNode::Array();
    for (size_t p = 0; p < probes.size(); ++p)
    {
        const controllers::HapticProbe& probe = probes[p];
        const TTDProbeFrames& found = r.probes[p];
        const bool port = probe.kind == controllers::HapticProbeKind::PortIn || probe.kind == controllers::HapticProbeKind::PortOut;
        StateNode item = StateNode::Object();
        item["probe"] = kProbeKinds[static_cast<size_t>(probe.kind)];
        item["address"] = Hex4(probe.address);
        if (probe.end != probe.address)
            item["end"] = Hex4(probe.end);
        if (probe.page != 0xFFFF)
            item["page"] = static_cast<unsigned>(probe.page);
        if (port)
            item["port_mask"] = Hex4(probe.portMask);
        if (!probe.condition.empty())
            item["if"] = probe.condition;
        if (!found.error.empty())
            item["error"] = found.error;
        item["frame_count"] = found.frameCount;
        item["hit_count"] = found.hitCount;
        StateNode frames = StateNode::Array();
        StateNode hits = StateNode::Array();
        for (size_t i = 0; i < found.frames.size(); ++i)
        {
            frames.push(found.frames[i]);
            hits.push(static_cast<unsigned>(found.hits[i]));
        }
        item["frames"] = frames;
        item["hits"] = hits;
        item["truncated"] = found.frameCount > found.frames.size();
        list.push(item);
    }
    reply.body["probes"] = list;
    StateNode barriers = StateNode::Array();
    for (uint64_t f : r.barrierFrames)
        barriers.push(f);
    reply.body["barrier_frames"] = barriers;
    if (!r.barrierFrames.empty())
    {
        StateNode m = StateNode::Object();
        m["kind"] = TTDExternalEventKindToString(r.firstBarrier.kind);
        m["reason"] = std::string(r.firstBarrier.reason);
        m["frame"] = r.firstBarrier.time.frame;
        m["tinframe"] = static_cast<unsigned>(r.firstBarrier.time.tInFrame);
        reply.body["blocked_by_marker"] = m;
    }
    reply.body["truncated"] = r.truncated;
    // The next page: pass it back as from_frame
    if (r.truncated)
        reply.body["next_from_frame"] = r.nextFromFrame;
    // Run as a job and cancelled: the frames searched so far, the rest from next_from_frame
    if (r.cancelled)
        reply.body["cancelled"] = true;
    return reply;
}

TTDReply TTDControlBackend::CoverageProbe(const TTDRequest& request)
{
    const std::string* frameText = Option(request, "frame");
    uint64_t frame = 0;
    if (!frameText)
        return Fail(TTDControlError::BadRequest, "Missing required parameter: frame");
    if (!ParseU64(*frameText, frame))
        return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *frameText + "' (expected unsigned integer)");
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint16_t addrFrom = 0;
    uint16_t addrTo = 0xFFFF;
    std::optional<PhysPage> page;
    TTDMemorySpace space = TTDMemorySpace::Ram;
    if (const std::string err = CoverageRange(request, kind, addrFrom, addrTo, page, space); !err.empty())
        return Fail(TTDControlError::BadRequest, err);

    TTDReply reply;
    reply.body["frame"] = frame;
    reply.body["kind"] = TTDCoverageKindToString(kind);
    reply.body["addr_from"] = Hex4(addrFrom);
    reply.body["addr_to"] = Hex4(addrTo);
    AddCoverageSpace(reply.body, space, page, addrFrom, addrTo);
    const TTDCoverageProbeResult res = _manager ? _manager->QueryCoverageProbe(frame, kind, addrFrom, addrTo, page)
                                                : TTDCoverageProbeResult{};
    reply.body["touched"] = res.touched;
    reply.body["index_available"] = res.indexAvailable;
    return reply;
}

TTDReply TTDControlBackend::CoverageScan(const TTDRequest& request)
{
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint16_t addrFrom = 0;
    uint16_t addrTo = 0xFFFF;
    std::optional<PhysPage> page;
    // Default window: the session (frames before it hold nothing; a range from 0 was all empty buckets)
    const TTDSessionInfo session = _manager ? _manager->ReadSessionInfo() : TTDSessionInfo{};
    uint64_t fromFrame = session.sessionStartFrame;
    uint64_t toFrame = session.currentEndFrame;
    size_t limit = 200;
    TTDMemorySpace space = TTDMemorySpace::Ram;
    std::string err = CoverageWindow(request, fromFrame, toFrame, limit);
    if (err.empty())
        err = CoverageRange(request, kind, addrFrom, addrTo, page, space);
    // order: the list's first `limit` matches oldest first (the default) or newest first; ranges: runs of
    // consecutive matching frames instead of single frames
    bool newestFirst = false;
    if (const std::string* order = Option(request, "order"); err.empty() && order)
    {
        if (*order == "newest")
            newestFirst = true;
        else if (*order != "oldest")
            err = "Invalid order: '" + *order + "' (expected oldest or newest)";
    }
    bool asRanges = false;
    if (err.empty())
        err = FlagOption(request, "ranges", asRanges);
    if (err.empty() && limit > TimeTravelController::kCoverageScanLimitMax)
        err = "Invalid limit: at most " + std::to_string(TimeTravelController::kCoverageScanLimitMax);
    if (!err.empty())
        return Fail(TTDControlError::BadRequest, err);

    TTDReply reply;
    reply.body["kind"] = TTDCoverageKindToString(kind);
    reply.body["addr_from"] = Hex4(addrFrom);
    reply.body["addr_to"] = Hex4(addrTo);
    AddCoverageSpace(reply.body, space, page, addrFrom, addrTo);
    if (space == TTDMemorySpace::Ram && page == kPhysPageNone)
        reply.body["phys_page"] = "rom";
    TTDCoverageScanResult res;
    if (_manager)
        res = _manager->QueryCoverageScan(fromFrame, toFrame, kind, addrFrom, addrTo, page, limit, newestFirst, asRanges);
    reply.body["scanned_frames"] = res.scannedFrames;
    reply.body["matching_frames"] = res.matchingFrames;
    reply.body["first_match"] = res.firstMatch;
    reply.body["last_match"] = res.lastMatch;
    reply.body["truncated"] = res.truncated;
    reply.body["index_available"] = res.indexAvailable;
    reply.body["order"] = newestFirst ? "newest" : "oldest";
    // exact: a page names the bytes. Without one the offset matches on every page (and every 16 KB window of the
    // Z80 address), so a frame in the list may hold another page's access
    reply.body["exact"] = page.has_value();
    // The covered window shows a request range that was clamped to the index
    if (res.indexAvailable)
    {
        reply.body["covered_from"] = res.coveredFrom;
        reply.body["covered_to"] = res.coveredTo;
    }
    // The cursor: the window the next call scans to go on with the list
    if (res.truncated)
    {
        if (newestFirst)
            reply.body["next_to_frame"] = res.nextTo;
        else
            reply.body["next_from_frame"] = res.nextFrom;
    }
    if (asRanges)
    {
        StateNode ranges = StateNode::Array();
        for (const auto& [from, to] : res.ranges)
        {
            StateNode run = StateNode::Array();
            run.push(from);
            run.push(to);
            ranges.push(run);
        }
        reply.body["ranges"] = ranges;
    }
    else
    {
        StateNode frames = StateNode::Array();
        for (uint64_t f : res.frames)
            frames.push(f);
        reply.body["frames"] = frames;
    }
    return reply;
}

TTDReply TTDControlBackend::CoverageRare(const TTDRequest& request)
{
    TTDCoverageKind kind = TTDCoverageKind::Executed;
    uint16_t addrFrom = 0;
    uint16_t addrTo = 0xFFFF;
    std::optional<PhysPage> page;
    const TTDSessionInfo session = _manager ? _manager->ReadSessionInfo() : TTDSessionInfo{};
    uint64_t fromFrame = session.sessionStartFrame;
    uint64_t toFrame = session.currentEndFrame;
    size_t limit = 200;
    TTDMemorySpace space = TTDMemorySpace::Ram;
    std::string err = CoverageWindow(request, fromFrame, toFrame, limit);
    if (err.empty())
        err = CoverageRange(request, kind, addrFrom, addrTo, page, space);
    uint64_t maxFrames = 1;
    if (const std::string* t = Option(request, "max_frames");
        err.empty() && t && (!ParseU64(*t, maxFrames) || maxFrames == 0 || maxFrames > TimeTravelController::kCoverageRareMaxFrames))
        err = "Invalid max_frames: '" + *t + "' (expected 1.." + std::to_string(TimeTravelController::kCoverageRareMaxFrames) + ")";
    if (err.empty() && limit > TimeTravelController::kCoverageScanLimitMax)
        err = "Invalid limit: at most " + std::to_string(TimeTravelController::kCoverageScanLimitMax);
    if (!err.empty())
        return Fail(TTDControlError::BadRequest, err);

    TTDCoverageRareResult res;
    if (_manager)
        res = _manager->QueryCoverageRare(fromFrame, toFrame, kind, addrFrom, addrTo, page,
                                          static_cast<uint32_t>(maxFrames), limit);

    TTDReply reply;
    reply.body["kind"] = TTDCoverageKindToString(kind);
    reply.body["addr_from"] = Hex4(addrFrom);
    reply.body["addr_to"] = Hex4(addrTo);
    AddCoverageSpace(reply.body, space, page, addrFrom, addrTo);
    if (space == TTDMemorySpace::Ram && page == kPhysPageNone)
        reply.body["phys_page"] = "rom";
    reply.body["max_frames"] = res.maxFrames;
    reply.body["scanned_frames"] = res.scannedFrames;
    reply.body["unindexed_frames"] = res.unindexedFrames;
    reply.body["distinct_keys"] = res.distinctKeys;
    reply.body["rare_keys"] = res.rareKeys;
    reply.body["rare_blocks"] = res.rareBlocks;
    reply.body["truncated"] = res.truncated;
    reply.body["index_available"] = res.indexAvailable;
    if (res.indexAvailable)
    {
        reply.body["covered_from"] = res.coveredFrom;
        reply.body["covered_to"] = res.coveredTo;
    }
    StateNode blocks = StateNode::Array();
    for (const TTDCoverageRareBlock& b : res.blocks)
    {
        StateNode block = StateNode::Object();
        // The page as the queries take it: a RAM page, rom (the no-page bucket), or the space and its offsets
        if (b.pageField == kCoverageNoPageField)
            block["phys_page"] = "rom";
        else if (b.pageField < kCoverageNoPageField)
            block["phys_page"] = b.pageField;
        else
        {
            char text[16];
            block["space"] = SpaceName(SpaceOfPage(static_cast<PhysPage>(b.pageField)));
            std::snprintf(text, sizeof text, "0x%05X",
                          static_cast<unsigned>(SpaceOffset(static_cast<PhysPage>(b.pageField), b.offsetFrom)));
            block["offset_from"] = text;
        }
        block["page_offset_from"] = Hex4(b.offsetFrom);
        block["page_offset_to"] = Hex4(b.offsetTo);
        if (b.z80From)
        {
            block["addr_from"] = Hex4(*b.z80From);
            block["addr_to"] = Hex4(static_cast<uint16_t>(*b.z80From + (b.offsetTo - b.offsetFrom)));
        }
        block["keys"] = b.keys;
        block["frame_count"] = static_cast<uint64_t>(b.frames.size());
        StateNode frames = StateNode::Array();
        for (uint64_t f : b.frames)
            frames.push(f);
        block["frames"] = frames;
        blocks.push(block);
    }
    reply.body["blocks"] = blocks;
    return reply;
}

TTDReply TTDControlBackend::CoverageSummary(const TTDRequest& request)
{
    // Default window: the session (frames before it hold nothing; a range from 0 was all empty buckets)
    const TTDSessionInfo session = _manager ? _manager->ReadSessionInfo() : TTDSessionInfo{};
    uint64_t fromFrame = session.sessionStartFrame;
    uint64_t toFrame = session.currentEndFrame;
    size_t limit = 100;
    if (const std::string err = CoverageWindow(request, fromFrame, toFrame, limit); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    std::optional<TTDCoverageKind> kind;
    if (const std::string* k = Option(request, "kind"))
    {
        TTDCoverageKind parsed;
        if (!TTDCoverageKindFromString(*k, parsed))
            return Fail(TTDControlError::BadRequest, "Invalid kind: '" + *k + "' (expected executed, written or read)");
        kind = parsed;
    }
    uint64_t bucketSize = 0;
    if (const std::string* t = Option(request, "bucket_size"); t && !ParseU64(*t, bucketSize))
        return Fail(TTDControlError::BadRequest, "Invalid bucket_size: '" + *t + "' (expected unsigned integer)");

    TTDReply reply;
    reply.body["from_frame"] = fromFrame;
    reply.body["to_frame"] = toFrame;
    TTDCoverageSummaryResult res;
    if (_manager)
        res = _manager->QueryCoverageSummary(fromFrame, toFrame, kind, bucketSize, limit);
    else
        res.bucketSize = 0;
    reply.body["bucket_size"] = res.bucketSize;
    reply.body["bucket_count"] = static_cast<uint64_t>(res.bucketCount);
    reply.body["index_available"] = res.indexAvailable;
    if (res.indexAvailable)
    {
        reply.body["covered_from"] = res.coveredFrom;
        reply.body["covered_to"] = res.coveredTo;
    }
    StateNode buckets = StateNode::Array();
    for (const TTDCoverageSummaryBucket& b : res.buckets)
    {
        StateNode node = StateNode::Object();
        node["frame_start"] = b.frameStart;
        node["frame_end"] = b.frameEnd;
        node["executed_distinct"] = static_cast<unsigned>(b.executedDistinct);
        node["written_distinct"] = static_cast<unsigned>(b.writtenDistinct);
        node["read_distinct"] = static_cast<unsigned>(b.readDistinct);
        node["has_keyframe"] = b.hasKeyframe;
        buckets.push(node);
    }
    reply.body["buckets"] = buckets;
    return reply;
}

namespace
{
/// A session path as one file: a recording's folder (or one of its segment files) joined into a temporary file,
/// deleted when this goes; any other path as it is
struct JoinedSession
{
    std::string file;
    std::string joined;    ///< the temporary file, when one was written
    std::string error;     ///< non-empty: the join failed
    std::string message;   ///< the reply's text for the failure
    bool internal = false; ///< no temporary folder (500), else the recording could not be joined (400)

    explicit JoinedSession(const std::string& path) : file(path)
    {
        const auto folder = TTDRecordingFolder::Open(path);
        if (!folder)
            return;
        static std::atomic<uint32_t> joins{0};
        std::error_code ec;
        const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
        if (ec)
        {
            error = ec.message();
            message = "no temporary folder to join the recording in: " + error;
            internal = true;
            return;
        }
        joined = FileHelper::FromFsPath(temp / ("unreal-ttd-join-" + std::to_string(platform::CurrentProcessId()) +
                                                "-" + std::to_string(joins++) + ".ttd"));
        if (!folder->SaveAs(joined, /*overwrite=*/true, error))
        {
            if (error.empty())
                error = "the segments could not be joined";
            message = "Cannot join the recording " + folder->Path() + ": " + error;
            return;
        }
        file = joined;
    }
    ~JoinedSession()
    {
        std::error_code ec;
        if (!joined.empty())
            std::filesystem::remove(FileHelper::ToFsPath(joined), ec);
    }
    JoinedSession(const JoinedSession&) = delete;
    JoinedSession& operator=(const JoinedSession&) = delete;
};
}  // namespace

namespace
{
/// A bucket or a phase's facts (design.md §3); devices and media slots only where they were used
StateNode TimelineFactsNode(const TTDTimelineResult& result, const TTDTimelineBucket& b)
{
    StateNode node = StateNode::Object();
    node["frame_start"] = b.frameStart;
    node["frame_end"] = b.frameEnd;
    StateNode tags = StateNode::Array();
    for (const std::string& tag : TimelineTagNames(b.tags))
        tags.push(tag);
    node["tags"] = tags;
    node["executed"] = static_cast<unsigned>(b.executed);
    node["written"] = static_cast<unsigned>(b.written);
    node["read"] = static_cast<unsigned>(b.read);
    node["ram_pieces"] = b.ramPieces;
    node["screen_frames"] = static_cast<unsigned>(b.screenFrames);
    node["halted_frames"] = static_cast<unsigned>(b.haltedFrames);
    node["in"] = b.in;
    node["out"] = b.out;
    node["sectors"] = b.sectors;
    node["vectors"] = b.vectors;
    node["key_events"] = static_cast<unsigned>(b.keyEvents);
    StateNode keys = StateNode::Array();
    for (uint8_t k : b.keys)
        keys.push(DebugKeyboardManager::GetKeyDisplayName(static_cast<ZXKeysEnum>(k)));
    node["keys"] = keys;
    node["input_other"] = static_cast<unsigned>(b.otherInput);
    node["net_events"] = static_cast<unsigned>(b.netEvents);
    node["ula_reads"] = b.ulaReads;
    node["border_outs"] = b.borderOuts;
    node["beeper_toggles"] = b.beeperToggles;
    node["border_changes"] = static_cast<unsigned>(b.borderChanges);
    node["paging_changes"] = static_cast<unsigned>(b.pagingChanges);
    node["length_changes"] = static_cast<unsigned>(b.lengthChanges);
    node["writes"] = b.writes;
    StateNode devices = StateNode::Array();
    for (size_t d = 0; d < result.devices.size(); ++d)
    {
        const uint64_t in = d < b.deviceIn.size() ? b.deviceIn[d] : 0;
        const uint64_t out = d < b.deviceOut.size() ? b.deviceOut[d] : 0;
        if (in + out == 0)
            continue;
        StateNode dev = StateNode::Object();
        dev["device"] = static_cast<uint64_t>(d);
        dev["in"] = in;
        dev["out"] = out;
        devices.push(dev);
    }
    for (size_t m = 0; m < result.media.size() && m < b.mediaSectors.size(); ++m)
        if (b.mediaSectors[m] > 0)
        {
            StateNode dev = StateNode::Object();
            dev["slot"] = result.media[m].name;
            dev["sectors"] = b.mediaSectors[m];
            devices.push(dev);
        }
    for (size_t r = 0; r < result.regions.size() && r < b.regionFrames.size(); ++r)
        if (b.regionFrames[r] > 0)
        {
            StateNode dev = StateNode::Object();
            dev["region"] = result.regions[r].name;
            dev["frames"] = static_cast<uint64_t>(b.regionFrames[r]);
            devices.push(dev);
        }
    // A device's state blob that changed in some frames, not in all of the window (those are states_every_frame)
    for (size_t r = 0; r < result.states.size() && r < b.stateFrames.size(); ++r)
        if (b.stateFrames[r] > 0 && !(r < result.stateEveryFrame.size() && result.stateEveryFrame[r]))
        {
            StateNode dev = StateNode::Object();
            dev["state"] = result.states[r].name;
            dev["frames"] = static_cast<uint64_t>(b.stateFrames[r]);
            devices.push(dev);
        }
    node["devices"] = devices;
    return node;
}
}  // namespace

TTDReply TTDControlBackend::Timeline(const TTDRequest& request)
{
    TTDTimelineOptions options;
    if (const std::string err = CoverageWindow(request, options.fromFrame, options.toFrame, options.limit); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    if (const std::string* t = Option(request, "bucket_size"); t && !ParseU64(*t, options.bucketSize))
        return Fail(TTDControlError::BadRequest, "Invalid bucket_size: '" + *t + "' (expected unsigned integer)");
    if (const std::string* t = Option(request, "buckets"); t && !ParseBool(*t, options.buckets))
        return Fail(TTDControlError::BadRequest, "Invalid buckets: '" + *t + "' (expected true or false)");
    if (const std::string* t = Option(request, "ports"); t && !ParseBool(*t, options.ports))
        return Fail(TTDControlError::BadRequest, "Invalid ports: '" + *t + "' (expected true or false)");
    uint64_t minPhaseMs = options.minPhaseMs;
    if (const std::string* t = Option(request, "min_phase_ms");
        t && (!ParseU64(*t, minPhaseMs) || minPhaseMs == 0 || minPhaseMs > 60000))
        return Fail(TTDControlError::BadRequest, "Invalid min_phase_ms: '" + *t + "' (expected 1..60000)");
    options.minPhaseMs = static_cast<unsigned>(minPhaseMs);

    // file: a .ttd on disk (or a recording's folder), read without loading it - this session is not touched and
    // the machine is not parked; branch picks a line of the file (the live timeline reads the active branch)
    const std::string* file = Option(request, "file");
    const std::string* branch = Option(request, "branch");
    if (file && file->empty())
        return Fail(TTDControlError::BadRequest, "Invalid file: empty path");
    if (branch && !file)
        return Fail(TTDControlError::BadRequest,
                    "branch goes with file: the session's timeline is the active branch's (switch to another first)");
    std::optional<JoinedSession> joined;
    if (file)
    {
        WaitIfLiveFolder(_manager, *file);
        joined.emplace(*file);
        if (!joined->error.empty())
            return Fail(joined->internal ? TTDControlError::Internal : TTDControlError::BadRequest, joined->message);
    }
    const TTDTimelineResult res = file ? _manager->QueryTimelineInFile(joined->file, options, branch ? *branch : "")
                                       : _manager->QueryTimeline(options);
    if (!res.error.empty())
    {
        if (!file)
            return Fail(TTDControlError::NotAvailable, res.error);
        return Fail(res.error.rfind("cannot open", 0) == 0 ? TTDControlError::NotFound
                    : res.error.rfind("Unknown branch", 0) == 0 ? TTDControlError::NotFound
                                                                 : TTDControlError::BadRequest,
                    res.error);
    }
    TTDReply reply;
    if (file)
    {
        reply.body["file"] = *file;
        reply.body["branch"] = static_cast<uint64_t>(res.branch);
        reply.body["model"] = res.model;
    }
    reply.body["from_frame"] = res.fromFrame;
    reply.body["to_frame"] = res.toFrame;
    reply.body["bucket_size"] = res.bucketSize;
    reply.body["bucket_count"] = static_cast<uint64_t>(res.buckets.size());
    reply.body["truncated"] = res.truncated;
    reply.body["fps"] = res.fps;
    StateNode devices = StateNode::Array();
    for (const TTDTimelineDevice& d : res.devices)
    {
        StateNode dev = StateNode::Object();
        dev["name"] = d.name;
        dev["tags"] = static_cast<uint64_t>(d.tags);
        devices.push(dev);
    }
    reply.body["devices"] = devices;
    StateNode everyFrame = StateNode::Array();
    for (size_t r = 0; r < res.states.size() && r < res.stateEveryFrame.size(); ++r)
        if (res.stateEveryFrame[r])
            everyFrame.push(res.states[r].name);
    reply.body["states_every_frame"] = everyFrame;
    StateNode phases = StateNode::Array();
    for (const TTDTimelinePhase& p : res.phases)
    {
        StateNode node = TimelineFactsNode(res, p.facts);
        node["busiest_frame"] = p.busiestFrame;
        phases.push(node);
    }
    reply.body["phases"] = phases;
    if (options.buckets)
    {
        StateNode buckets = StateNode::Array();
        for (const TTDTimelineBucket& b : res.buckets)
            buckets.push(TimelineFactsNode(res, b));
        reply.body["buckets"] = buckets;
    }
    StateNode events = StateNode::Array();
    for (const TTDTimelineEvent& e : res.events)
    {
        StateNode node = StateNode::Object();
        node["frame"] = e.frame;
        node["tinframe"] = static_cast<uint64_t>(e.tInFrame);
        node["kind"] = e.kind;
        node["text"] = e.text;
        events.push(node);
    }
    reply.body["events"] = events;
    StateNode missing = StateNode::Array();
    for (const TTDTimelineMissing& m : res.missing)
    {
        StateNode node = StateNode::Object();
        node["fact"] = m.fact;
        node["reason"] = m.reason;
        missing.push(node);
    }
    reply.body["missing"] = missing;
    StateNode cost = StateNode::Object();
    cost["frames"] = res.toFrame - res.fromFrame + 1;
    cost["port_records"] = res.portRecords;
    cost["ms"] = static_cast<double>(res.elapsedNs) / 1e6;
    reply.body["cost"] = cost;
    return reply;
}

TTDReply TTDControlBackend::CauseChain(const TTDRequest& request)
{
    TTDCauseQuery q;
    const std::string* addr = Option(request, "addr");
    const std::string* reg = Option(request, "reg");
    if (!addr == !reg)
        return Fail(TTDControlError::BadRequest, "cause-chain needs addr (a Z80 address) or reg (A, HL, IX, SP, E'...)");
    uint64_t n = 0;
    if (addr)
    {
        if (!ParseUpTo(*addr, 0xFFFF, n))
            return Fail(TTDControlError::BadRequest, "Invalid addr: '" + *addr + "' (expected 0..0xFFFF)");
        q.memory = true;
        q.address = static_cast<uint16_t>(n);
        if (const std::string* page = Option(request, "phys_page"))
        {
            std::optional<PhysPage> parsed;
            if (!ParsePhysPage(*page, parsed))
                return Fail(TTDControlError::BadRequest, "Invalid phys_page (expected 0..255 or rom)");
            q.hasPage = true;
            q.page = *parsed;
        }
    }
    else
    {
        std::vector<TTDCauseReg> regs;
        if (!TTDCauseRegsByName(*reg, regs))
            return Fail(TTDControlError::BadRequest, "Invalid reg: '" + *reg +
                                                         "' (A F B C D E H L IXH IXL IYH IYL I R, AF BC DE HL IX IY SP, "
                                                         "the primed A' ... L' and AF' ... HL')");
        q.memory = false;
        q.reg = *reg;
    }
    if (const std::string* t = Option(request, "frame"))
    {
        if (!ParseU64(*t, n))
            return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *t + "'");
        q.hasTime = true;
        q.at.frame = n;
        if (const std::string* tin = Option(request, "tinframe"))
        {
            if (!ParseUpTo(*tin, UINT32_MAX, n))
                return Fail(TTDControlError::BadRequest, "Invalid tinframe: '" + *tin + "'");
            q.at.tInFrame = static_cast<uint32_t>(n);
        }
    }
    else if (Option(request, "tinframe"))
        return Fail(TTDControlError::BadRequest, "tinframe goes with frame");
    auto bounded = [&](const char* name, uint32_t max, uint32_t& out) -> std::string {
        const std::string* t = Option(request, name);
        if (!t)
            return "";
        if (!ParseUpTo(*t, max, n) || n == 0)
            return std::string("Invalid ") + name + ": '" + *t + "' (expected 1.." + std::to_string(max) + ")";
        out = static_cast<uint32_t>(n);
        return "";
    };
    for (const auto& [name, max, out] : {std::tuple<const char*, uint32_t, uint32_t*>{"depth", TTDCauseQuery::kMaxDepth, &q.depth},
                                         {"max_links", TTDCauseQuery::kMaxLinks, &q.maxLinks},
                                         {"max_frames", TTDCauseQuery::kMaxFrames, &q.maxFrames}})
        if (std::string bad = bounded(name, max, *out); !bad.empty())
            return Fail(TTDControlError::BadRequest, bad);
    if (std::string flag = FlagOption(request, "flags", q.followFlags); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDCauseResult res = _manager->QueryCauseChain(q);
    if (!res.error.empty())
        return Fail(TTDControlError::NotAvailable, res.error);

    TTDReply reply;
    StateNode target = StateNode::Object();
    target["kind"] = q.memory ? "memory" : "register";
    if (!res.links.empty())
        target["name"] = TTDCauseNameText(res.links.front().name);
    if (q.memory)
    {
        target["addr"] = static_cast<unsigned>(q.address);
        if (!res.links.empty())
            target["phys_page"] = PhysPageNode(res.links.front().name.page);
    }
    else
        target["reg"] = q.reg;
    AddPosition(target, res.at);
    reply.body["target"] = target;
    StateNode links = StateNode::Array();
    uint64_t stops = 0;
    for (size_t i = 0; i < res.links.size(); ++i)
    {
        const TTDCauseLink& l = res.links[i];
        StateNode node = StateNode::Object();
        node["id"] = static_cast<uint64_t>(i);
        node["parent"] = static_cast<int64_t>(l.parent);
        node["depth"] = static_cast<unsigned>(l.depth);
        node["kind"] = TTDCauseKindName(l.kind);
        node["name"] = TTDCauseNameText(l.name);
        node["value"] = static_cast<unsigned>(l.value);
        if (l.hasProducer)
        {
            AddPosition(node, l.time);
            node["pc"] = static_cast<unsigned>(l.pc);
            node["code_page"] = PhysPageNode(l.codePage);
            node["text"] = l.text;
        }
        if (!l.inputs.empty())
        {
            StateNode inputs = StateNode::Array();
            for (const std::string& in : l.inputs)
                inputs.push(StateNode(in));
            node["inputs"] = inputs;
        }
        if (!l.detail.empty())
            node["detail"] = l.detail;
        if (!l.stop.empty())
        {
            node["stop"] = l.stop;
            ++stops;
        }
        links.push(node);
    }
    reply.body["links"] = links;
    reply.body["stops"] = stops;
    reply.body["frames_traced"] = static_cast<uint64_t>(res.framesTraced);
    reply.body["ms"] = res.ms;
    if (text)
        reply.body["text"] = TTDCauseChainText(res);
    return reply;
}

TTDReply TTDControlBackend::Backtrace(const TTDRequest& request)
{
    TTDBacktraceQuery q;
    uint64_t n = 0;
    if (const std::string* t = Option(request, "frame"))
    {
        if (!ParseU64(*t, n))
            return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *t + "'");
        q.hasTime = true;
        q.at.frame = n;
        if (const std::string* tin = Option(request, "tinframe"))
        {
            if (!ParseUpTo(*tin, UINT32_MAX, n))
                return Fail(TTDControlError::BadRequest, "Invalid tinframe: '" + *tin + "'");
            q.at.tInFrame = static_cast<uint32_t>(n);
        }
    }
    else if (Option(request, "tinframe"))
        return Fail(TTDControlError::BadRequest, "tinframe goes with frame");
    for (const auto& [name, max, out] : {std::tuple<const char*, uint32_t, uint32_t*>{"max_depth", TTDBacktraceQuery::kMaxDepth, &q.maxDepth},
                                         {"max_slots", TTDBacktraceQuery::kMaxSlots, &q.maxSlots}})
        if (const std::string* t = Option(request, name))
        {
            if (!ParseUpTo(*t, max, n) || n == 0)
                return Fail(TTDControlError::BadRequest,
                            std::string("Invalid ") + name + ": '" + *t + "' (expected 1.." + std::to_string(max) + ")");
            *out = static_cast<uint32_t>(n);
        }
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDBacktraceResult res = _manager->QueryBacktrace(q);
    if (!res.error.empty())
        return Fail(TTDControlError::NotAvailable, res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    StateNode at = StateNode::Object();
    AddPosition(at, res.at);
    b["at"] = at;
    b["pc"] = static_cast<unsigned>(res.pc);
    b["code_page"] = PhysPageNode(res.codePage);
    b["sp"] = static_cast<unsigned>(res.sp);
    if (!res.frames.empty() && res.frames.front().hasCallee)
        b["routine"] = static_cast<unsigned>(res.frames.front().callee);
    StateNode frames = StateNode::Array();
    for (size_t i = 0; i < res.frames.size(); ++i)
    {
        const TTDBacktraceFrame& f = res.frames[i];
        StateNode node = StateNode::Object();
        node["depth"] = static_cast<uint64_t>(i + 1);
        node["kind"] = TTDBacktraceKindName(f.kind);
        node["slot"] = static_cast<unsigned>(f.slot);
        node["return_address"] = static_cast<unsigned>(f.returnAddress);
        node["caller_pc"] = static_cast<unsigned>(f.callerPc);
        node["caller_page"] = PhysPageNode(f.callerPage);
        node["text"] = f.text;
        AddPosition(node, f.calledAt);
        if (f.hasCallee)
            node["callee"] = static_cast<unsigned>(f.callee);
        // The routine the caller's code is in: what the frame above it entered
        if (i + 1 < res.frames.size() && res.frames[i + 1].hasCallee)
            node["routine"] = static_cast<unsigned>(res.frames[i + 1].callee);
        node["data_words"] = static_cast<unsigned>(f.dataWords);
        frames.push(node);
    }
    b["frames"] = frames;
    b["stop"] = res.stop;
    b["stop_slot"] = static_cast<unsigned>(res.stopSlot);
    b["slots_scanned"] = static_cast<unsigned>(res.slotsScanned);
    b["data_words"] = static_cast<unsigned>(res.dataWords);
    b["frames_traced"] = static_cast<unsigned>(res.framesTraced);
    b["ms"] = res.ms;
    if (text)
        b["text"] = TTDBacktraceText(res);
    return reply;
}

TTDReply TTDControlBackend::FindEvent(const TTDRequest& request)
{
    TTDFindEventQuery q;
    const std::string* kind = Option(request, "kind");
    if (!kind || !TTDFindEventKindByName(*kind, q.kind))
        return Fail(TTDControlError::BadRequest, "find-event needs kind: mem, screen, exec, port, border or key");
    q.cond = q.kind == TTDFindEventKind::Screen ? TTDFindEventCond::Change : TTDFindEventCond::Changed;
    if (const std::string* cond = Option(request, "cond"))
        if (!TTDFindEventCondByName(*cond, q.cond))
            return Fail(TTDControlError::BadRequest, "Invalid cond: '" + *cond +
                                                         "' (mem: changed increased decreased equals becomes differs "
                                                         "bit_set bit_clear; screen: change cleared)");
    uint64_t n = 0;
    auto number = [&](const char* name, uint64_t max, uint64_t& out) -> std::string {
        const std::string* t = Option(request, name);
        if (!t)
            return "";
        if (!ParseUpTo(*t, max, out))
            return std::string("Invalid ") + name + ": '" + *t + "' (expected 0.." + std::to_string(max) + ")";
        return "";
    };
    auto need = [&](const char* name) { return Fail(TTDControlError::BadRequest, std::string("find-event ") + *kind + " needs " + name); };
#define FE_NUMBER(name, max, assign)                                         \
    if (Option(request, name))                                               \
    {                                                                        \
        if (std::string bad = number(name, max, n); !bad.empty())            \
            return Fail(TTDControlError::BadRequest, bad);                   \
        assign;                                                              \
    }
    const bool mem = q.kind == TTDFindEventKind::Mem;
    const bool exec = q.kind == TTDFindEventKind::Exec;
    if (mem || exec)
    {
        if (!Option(request, "addr"))
            return need("addr");
        FE_NUMBER("addr", 0xFFFF, q.address = static_cast<uint16_t>(n));
        q.addressTo = q.address;
        FE_NUMBER("addr_to", 0xFFFF, q.addressTo = static_cast<uint16_t>(n));
        if (const std::string* page = Option(request, "phys_page"))
        {
            std::optional<PhysPage> parsed;
            if (!ParsePhysPage(*page, parsed))
                return Fail(TTDControlError::BadRequest, "Invalid phys_page (expected 0..255 or rom)");
            q.hasPage = true;
            q.page = *parsed;
        }
    }
    if (mem)
    {
        FE_NUMBER("size", 2, q.size = static_cast<uint8_t>(n));
        if (q.size == 0)
            return Fail(TTDControlError::BadRequest, "Invalid size: 1 or 2");
        const bool valued = q.cond == TTDFindEventCond::Equals || q.cond == TTDFindEventCond::Becomes ||
                            q.cond == TTDFindEventCond::Differs;
        const bool bitted = q.cond == TTDFindEventCond::BitSet || q.cond == TTDFindEventCond::BitClear;
        if (valued && !Option(request, "value"))
            return need("value");
        if (bitted && !Option(request, "bit"))
            return need("bit");
        FE_NUMBER("value", q.size == 2 ? 0xFFFF : 0xFF, q.value = static_cast<uint16_t>(n));
        FE_NUMBER("bit", q.size == 2 ? 15 : 7, q.bit = static_cast<uint8_t>(n));
        if (std::string flag = FlagOption(request, "exact", q.exact); !flag.empty())
            return Fail(TTDControlError::BadRequest, flag);
    }
    if (q.kind == TTDFindEventKind::Screen)
        FE_NUMBER("min_changed", 100, q.minChanged = static_cast<uint32_t>(n));
    if (q.kind == TTDFindEventKind::Port)
    {
        if (const std::string* dir = Option(request, "dir"))
        {
            if (*dir != "in" && *dir != "out")
                return Fail(TTDControlError::BadRequest, "Invalid dir: in or out");
            q.portOut = *dir == "out";
        }
        if (!Option(request, "port"))
            return need("port");
        FE_NUMBER("port", 0xFFFF, q.port = static_cast<uint16_t>(n));
        FE_NUMBER("port_mask", 0xFFFF, q.portMask = static_cast<uint16_t>(n));
        FE_NUMBER("value_mask", 0xFF, q.valueMask = static_cast<uint8_t>(n));
    }
    if (q.kind == TTDFindEventKind::Port || q.kind == TTDFindEventKind::Border)
        FE_NUMBER("value", q.kind == TTDFindEventKind::Border ? 7 : 0xFF, (q.value = static_cast<uint16_t>(n), q.hasValue = true));
    if (q.kind == TTDFindEventKind::Key)
    {
        if (const std::string* key = Option(request, "key"))
            q.key = *key;
        // FlagOption reads an absent flag as false; pressed defaults to true
        if (Option(request, "pressed"))
            if (std::string flag = FlagOption(request, "pressed", q.pressed); !flag.empty())
                return Fail(TTDControlError::BadRequest, flag);
    }
    if (const std::string* order = Option(request, "order"))
    {
        if (*order != "first" && *order != "last")
            return Fail(TTDControlError::BadRequest, "Invalid order: first or last");
        q.last = *order == "last";
    }
    FE_NUMBER("from_frame", UINT64_MAX, q.fromFrame = n);
    FE_NUMBER("to_frame", UINT64_MAX, q.toFrame = n);
    FE_NUMBER("limit", TTDFindEventQuery::kMaxLimit, q.limit = static_cast<uint32_t>(n));
    FE_NUMBER("max_frames", TTDFindEventQuery::kMaxFramesReplayed, q.maxFrames = static_cast<uint32_t>(n));
#undef FE_NUMBER
    if (q.limit == 0)
        return Fail(TTDControlError::BadRequest, "Invalid limit: 1.." + std::to_string(TTDFindEventQuery::kMaxLimit));
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDFindEventResult res = _manager->QueryFindEvent(q);
    if (!res.error.empty())
        return Fail(TTDControlError::BadRequest, res.error);

    TTDReply reply;
    StateNode event = StateNode::Object();
    event["kind"] = TTDFindEventKindName(q.kind);
    if (mem || q.kind == TTDFindEventKind::Screen)
        event["cond"] = TTDFindEventCondName(q.cond);
    event["order"] = q.last ? "last" : "first";
    if (mem || exec)
    {
        event["addr"] = static_cast<unsigned>(q.address);
        if (exec)
            event["addr_to"] = static_cast<unsigned>(q.addressTo);
        event["phys_page"] = PhysPageNode(res.page);
    }
    reply.body["event"] = event;
    StateNode hits = StateNode::Array();
    for (const TTDFindEventHit& h : res.hits)
    {
        StateNode node = StateNode::Object();
        AddPosition(node, h.time);
        if (h.hasPc)
        {
            node["pc"] = static_cast<unsigned>(h.pc);
            node["code_page"] = PhysPageNode(h.codePage);
            if (!h.text.empty())
                node["text"] = h.text;
        }
        if (h.hasValues)
        {
            node["before"] = static_cast<unsigned>(h.before);
            node["after"] = static_cast<unsigned>(h.after);
        }
        if (h.device)
            node["device"] = true;
        node["why"] = h.why;
        hits.push(node);
    }
    reply.body["hits"] = hits;
    StateNode window = StateNode::Object();
    window["from_frame"] = res.fromFrame;
    window["to_frame"] = res.toFrame;
    reply.body["window"] = window;
    reply.body["more"] = res.more;
    if (res.more)
        reply.body[q.last ? "next_to_frame" : "next_from_frame"] = q.last ? res.nextToFrame : res.nextFromFrame;
    StateNode barriers = StateNode::Array();
    for (const std::string& b : res.barriers)
        barriers.push(StateNode(b));
    reply.body["barriers"] = barriers;
    if (!res.missing.empty())
    {
        StateNode missing = StateNode::Array();
        for (const std::string& m : res.missing)
            missing.push(StateNode(m));
        reply.body["missing"] = missing;
    }
    reply.body["frames_scanned"] = res.framesScanned;
    reply.body["frames_replayed"] = res.framesReplayed;
    if (res.indexRejected)
        reply.body["index_rejected"] = res.indexRejected;
    reply.body["ms"] = res.ms;
    if (text)
        reply.body["text"] = TTDFindEventText(q, res);
    return reply;
}

namespace
{
std::string InputTime(const TTDTimePoint& t)
{
    return std::to_string(t.frame) + ":" + std::to_string(t.tInFrame);
}

std::string JoinNames(const std::vector<std::string>& names, const char* sign)
{
    std::string out;
    for (const std::string& n : names)
        out += std::string(out.empty() ? "" : " ") + sign + n;
    return out;
}

/// inputs as text (an agent may read only this): the range, then the holds, then the events
std::string InputsText(const TTDInputsResult& r)
{
    constexpr size_t kLines = 100;
    std::string text = "Input " + std::to_string(r.fromFrame) + ".." + std::to_string(r.toFrame) + " on branch " +
                       std::to_string(r.branch) + ": " + std::to_string(r.eventCount) + " event(s), " +
                       std::to_string(r.spans.size()) + (r.moreSpans ? "+" : "") + " hold(s)\n";
    if (!r.spans.empty())
        text += "holds:\n";
    for (size_t i = 0; i < r.spans.size() && i < kLines; ++i)
    {
        const TTDInputsSpan& s = r.spans[i];
        text += "  " + s.device + " " + s.control + "  " + InputTime(s.from) + " .. " +
                (s.held ? std::string("(held)") : InputTime(s.to)) + "\n";
    }
    if (r.spans.size() > kLines)
        text += "  ... " + std::to_string(r.spans.size() - kLines) + " more\n";
    if (!r.events.empty())
        text += "events:\n";
    for (size_t i = 0; i < r.events.size() && i < kLines; ++i)
    {
        const TTDInputsEvent& e = r.events[i];
        std::string what = JoinNames(e.pressed, "+");
        const std::string up = JoinNames(e.released, "-");
        what += (what.empty() || up.empty() ? "" : " ") + up;
        if (e.kind == TTDInputKind::MouseMove || e.kind == TTDInputKind::MouseCounters)
            what = std::to_string(e.dx) + "," + std::to_string(e.dy);
        else if (e.kind == TTDInputKind::MouseWheel)
            what = std::to_string(e.wheel);
        else if (e.hasValue)
            what = "#" + std::string(1, "0123456789ABCDEF"[e.value >> 4]) + "0123456789ABCDEF"[e.value & 15];
        text += "  " + InputTime(e.time) + " " + TTDInputKindName(e.kind) + " " + e.device +
                (what.empty() ? "" : " " + what) + "\n";
    }
    if (r.events.size() > kLines || r.eventCount > r.events.size())
        text += "  ... " + std::to_string(r.eventCount - std::min<uint64_t>(r.events.size(), kLines)) + " more\n";
    return text;
}
}  // namespace

TTDReply TTDControlBackend::Inputs(const TTDRequest& request)
{
    TTDInputsQuery q;
    if (const std::string* t = Option(request, "from_frame"); t && !ParseU64(*t, q.fromFrame))
        return Fail(TTDControlError::BadRequest, "Invalid from_frame: '" + *t + "' (expected unsigned integer)");
    if (const std::string* t = Option(request, "to_frame"); t && !ParseU64(*t, q.toFrame))
        return Fail(TTDControlError::BadRequest, "Invalid to_frame: '" + *t + "' (expected unsigned integer)");
    if (q.toFrame < q.fromFrame)
        return Fail(TTDControlError::BadRequest, "to_frame is before from_frame");
    if (const std::string* t = Option(request, "kinds"))
        for (const std::string& name : SplitList(*t))
        {
            TTDInputKind kind{};
            if (!TTDInputKindByName(name, kind))
            {
                std::string known;
                for (unsigned k = 0; k <= static_cast<unsigned>(kLastTTDInputKind); ++k)
                    known += std::string(known.empty() ? "" : " ") + TTDInputKindName(static_cast<TTDInputKind>(k));
                return Fail(TTDControlError::BadRequest, "Invalid kind: '" + name + "' (kinds: " + known + ")");
            }
            q.kinds |= uint64_t{1} << static_cast<unsigned>(kind);
        }
    if (const std::string* t = Option(request, "limit"))
    {
        uint64_t n = 0;
        if (!ParseUpTo(*t, TTDInputsQuery::kMaxLimit, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid limit: '" + *t + "' (expected 1.." +
                                                         std::to_string(TTDInputsQuery::kMaxLimit) + ")");
        q.limit = static_cast<uint32_t>(n);
    }
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);
    if (Option(request, "branch"))
    {
        if (auto refusal = ResolveBranch(request, q.branch))
            return *refusal;
        q.hasBranch = true;
    }

    const TTDInputsResult res = _manager->QueryInputs(q);
    if (!res.error.empty())
        return Fail(res.error.rfind("Unknown branch", 0) == 0 ? TTDControlError::NotFound
                                                               : TTDControlError::NotAvailable,
                    res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    b["branch"] = static_cast<uint64_t>(res.branch);
    b["from_frame"] = res.fromFrame;
    b["to_frame"] = res.toFrame;
    b["count"] = res.eventCount;
    b["more_events"] = res.eventCount > res.events.size();
    auto names = [](const std::vector<std::string>& list) {
        StateNode a = StateNode::Array();
        for (const std::string& n : list)
            a.push(n);
        return a;
    };
    StateNode events = StateNode::Array();
    for (const TTDInputsEvent& e : res.events)
    {
        StateNode n = TimePointNode(e.time);
        n["kind"] = std::string(TTDInputKindName(e.kind));
        n["device"] = e.device;
        if (!e.pressed.empty())
            n["pressed"] = names(e.pressed);
        if (!e.released.empty())
            n["released"] = names(e.released);
        if (e.hasState)
            n["state"] = static_cast<uint64_t>(e.state);
        if (e.kind == TTDInputKind::MouseMove)
        {
            n["dx"] = static_cast<int64_t>(e.dx);
            n["dy"] = static_cast<int64_t>(e.dy);
        }
        else if (e.kind == TTDInputKind::MouseCounters)
        {
            n["x"] = static_cast<int64_t>(e.dx);
            n["y"] = static_cast<int64_t>(e.dy);
        }
        else if (e.kind == TTDInputKind::MouseWheel)
            n["steps"] = static_cast<int64_t>(e.wheel);
        if (e.hasValue)
            n["value"] = static_cast<unsigned>(e.value);
        if (e.netIndex != 0)
            n["net_index"] = static_cast<uint64_t>(e.netIndex);
        events.push(n);
    }
    b["events"] = events;
    StateNode spans = StateNode::Array();
    for (const TTDInputsSpan& s : res.spans)
    {
        StateNode n = StateNode::Object();
        n["device"] = s.device;
        n["control"] = s.control;
        n["from"] = TimePointNode(s.from);
        if (s.held)
            n["held"] = true;
        else
            n["to"] = TimePointNode(s.to);
        spans.push(n);
    }
    b["spans"] = spans;
    b["more_spans"] = res.moreSpans;
    b["devices"] = names(res.devices);
    b["ms"] = res.ms;
    if (text)
        b["text"] = InputsText(res);
    return reply;
}

namespace
{
const char* const kActivityKinds[] = {"executed", "written", "read"};

std::string HexAddress(uint32_t value)
{
    char text[8];
    std::snprintf(text, sizeof(text), "#%04X", value);
    return text;
}

/// A row's name: its band of CPU addresses, or its page and the offsets in it
std::string ActivityRowLabel(const TTDActivityResult& r, const TTDActivityRow& row)
{
    if (r.space == TTDActivitySpace::Cpu)
        return HexAddress(row.from) + "-" + HexAddress(row.to);
    const std::string page = row.pageField == kCoverageNoPageField ? std::string("ROM") : "RAM " + std::to_string(row.pageField);
    return page + " +" + HexAddress(row.from) + "-" + HexAddress(row.to);
}

/// activity as text (an agent may read only this): per kind the busiest bands, with when they were active
std::string ActivityText(const TTDActivityResult& r)
{
    constexpr size_t kBands = 8;
    const size_t cols = r.columnCount;
    std::string text = "Memory activity " + std::to_string(r.fromFrame) + ".." + std::to_string(r.toFrame) + ", space " +
                       (r.space == TTDActivitySpace::Cpu ? "cpu" : "ram") + ": " + std::to_string(r.rows.size()) +
                       " band(s) x " + std::to_string(cols) + " column(s) of " + std::to_string(r.bucketSize) +
                       " frame(s)\n";
    if (!r.covered)
        return text + "the coverage index holds none of these frames\n";
    if (r.coveredFrom > r.fromFrame || r.coveredTo < r.toFrame)
        text += "indexed: frames " + std::to_string(r.coveredFrom) + ".." + std::to_string(r.coveredTo) + "\n";
    if (r.unmappedFrames > 0)
        text += std::to_string(r.unmappedFrames) + " frame(s) without the CPU's mapping skipped\n";
    for (int k = 0; k < 3; ++k)
    {
        if (r.cells[k].empty())
            continue;
        struct Band
        {
            size_t row;
            uint64_t total;
            size_t first, last;
        };
        std::vector<Band> bands;
        for (size_t row = 0; row < r.rows.size(); ++row)
        {
            Band b{row, 0, cols, 0};
            for (size_t c = 0; c < cols; ++c)
                if (const uint32_t n = r.cells[k][row * cols + c]; n > 0)
                {
                    b.total += n;
                    b.first = std::min(b.first, c);
                    b.last = c;
                }
            if (b.total > 0)
                bands.push_back(b);
        }
        text += std::string(kActivityKinds[k]) + ": " + std::to_string(bands.size()) + " band(s) active\n";
        std::stable_sort(bands.begin(), bands.end(), [](const Band& a, const Band& b) { return a.total > b.total; });
        for (size_t i = 0; i < bands.size() && i < kBands; ++i)
        {
            const Band& b = bands[i];
            const uint64_t from = r.fromFrame + b.first * r.bucketSize;
            const uint64_t to = std::min(r.fromFrame + (b.last + 1) * r.bucketSize - 1, r.toFrame);
            text += "  " + ActivityRowLabel(r, r.rows[b.row]) + "  " + std::to_string(b.total) + " in frames " +
                    std::to_string(from) + ".." + std::to_string(to) + "\n";
        }
    }
    return text;
}
}  // namespace

TTDReply TTDControlBackend::Activity(const TTDRequest& request)
{
    TTDActivityQuery q;
    if (const std::string* t = Option(request, "from_frame"); t && !ParseU64(*t, q.fromFrame))
        return Fail(TTDControlError::BadRequest, "Invalid from_frame: '" + *t + "' (expected unsigned integer)");
    if (const std::string* t = Option(request, "to_frame"); t && !ParseU64(*t, q.toFrame))
        return Fail(TTDControlError::BadRequest, "Invalid to_frame: '" + *t + "' (expected unsigned integer)");
    if (q.toFrame < q.fromFrame)
        return Fail(TTDControlError::BadRequest, "to_frame is before from_frame");
    uint64_t n = 0;
    if (const std::string* t = Option(request, "columns"))
    {
        if (!ParseUpTo(*t, TTDActivityQuery::kMaxColumns, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid columns: '" + *t + "' (expected 1.." +
                                                         std::to_string(TTDActivityQuery::kMaxColumns) + ")");
        q.columns = static_cast<uint32_t>(n);
    }
    for (const char* name : {"rows", "page_rows"})
        if (const std::string* t = Option(request, name))
        {
            if (!ParseUpTo(*t, TTDActivityQuery::kMaxRows, n) || n == 0 || (n & (n - 1)) != 0)
                return Fail(TTDControlError::BadRequest, std::string("Invalid ") + name + ": '" + *t +
                                                             "' (expected a power of two, 1.." +
                                                             std::to_string(TTDActivityQuery::kMaxRows) + ")");
            (std::string(name) == "rows" ? q.rows : q.pageRows) = static_cast<uint32_t>(n);
        }
    if (const std::string* t = Option(request, "space"))
    {
        if (*t == "auto")
            q.space = TTDActivitySpace::Auto;
        else if (*t == "cpu")
            q.space = TTDActivitySpace::Cpu;
        else if (*t == "ram")
            q.space = TTDActivitySpace::Ram;
        else
            return Fail(TTDControlError::BadRequest, "Invalid space: '" + *t + "' (expected auto, cpu or ram)");
    }
    if (const std::string* t = Option(request, "kinds"))
    {
        q.kinds = 0;
        for (const std::string& name : SplitList(*t))
        {
            int k = 0;
            while (k < 3 && name != kActivityKinds[k])
                ++k;
            if (k == 3)
                return Fail(TTDControlError::BadRequest,
                            "Invalid kind: '" + name + "' (kinds: executed written read)");
            q.kinds |= static_cast<uint8_t>(1u << k);
        }
        if (q.kinds == 0)
            return Fail(TTDControlError::BadRequest, "Invalid kinds: empty list (kinds: executed written read)");
    }
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    const TTDActivityResult res = _manager->QueryActivity(q);
    if (!res.error.empty())
        return Fail(TTDControlError::NotAvailable, res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    b["from_frame"] = res.fromFrame;
    b["to_frame"] = res.toFrame;
    b["bucket_size"] = res.bucketSize;
    b["columns"] = static_cast<uint64_t>(res.columnCount);
    b["space"] = std::string(res.space == TTDActivitySpace::Cpu ? "cpu" : "ram");
    b["covered"] = res.covered;
    if (res.covered)
    {
        b["covered_from"] = res.coveredFrom;
        b["covered_to"] = res.coveredTo;
    }
    b["unmapped_frames"] = res.unmappedFrames;
    StateNode rows = StateNode::Array();
    for (const TTDActivityRow& row : res.rows)
    {
        StateNode node = StateNode::Object();
        if (res.space == TTDActivitySpace::Ram)
        {
            if (row.pageField == kCoverageNoPageField)
                node["page"] = std::string("rom");
            else
                node["page"] = static_cast<uint64_t>(row.pageField);
        }
        node["from"] = static_cast<uint64_t>(row.from);
        node["to"] = static_cast<uint64_t>(row.to);
        node["label"] = ActivityRowLabel(res, row);
        rows.push(node);
    }
    b["rows"] = rows;
    // Per kind answered, a list per row of its counts per column; a row with nothing is an empty list
    StateNode grid = StateNode::Object();
    StateNode max = StateNode::Object();
    for (int k = 0; k < 3; ++k)
    {
        if (res.cells[k].empty())
            continue;
        StateNode perRow = StateNode::Array();
        for (size_t row = 0; row < res.rows.size(); ++row)
        {
            StateNode counts = StateNode::Array();
            const uint32_t* cells = res.cells[k].data() + row * res.columnCount;
            if (std::any_of(cells, cells + res.columnCount, [](uint32_t c) { return c != 0; }))
                for (size_t c = 0; c < res.columnCount; ++c)
                    counts.push(static_cast<uint64_t>(cells[c]));
            perRow.push(counts);
        }
        grid[kActivityKinds[k]] = perRow;
        max[kActivityKinds[k]] = static_cast<uint64_t>(res.max[k]);
    }
    b["grid"] = grid;
    b["max"] = max;
    b["ms"] = res.ms;
    if (text)
        b["text"] = ActivityText(res);
    return reply;
}

TTDReply TTDControlBackend::ExplainFrame(const TTDRequest& request)
{
    TTDExplainFrameQuery q;
    if (const std::string* t = Option(request, "frame"))
    {
        if (!ParseUpTo(*t, UINT64_MAX, q.frame))
            return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *t + "'");
        q.hasFrame = true;
    }
    if (const std::string* t = Option(request, "sections"))
    {
        q.sections = 0;
        size_t from = 0;
        while (from <= t->size())
        {
            const size_t comma = std::min(t->find(',', from), t->size());
            const std::string name = t->substr(from, comma - from);
            uint32_t bit = 0;
            if (!name.empty() && !TTDExplainSectionByName(name, bit))
                return Fail(TTDControlError::BadRequest, "Invalid section: '" + name +
                                                             "' (time routines interrupt paging ports memory screen "
                                                             "input markers all)");
            q.sections |= bit;
            from = comma + 1;
        }
        if (q.sections == 0)
            q.sections = kExplainAll;
    }
    if (const std::string* t = Option(request, "limit"))
    {
        uint64_t n = 0;
        if (!ParseUpTo(*t, TTDExplainFrameQuery::kMaxLimit, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid limit: '" + *t + "' (expected 1.." +
                                                         std::to_string(TTDExplainFrameQuery::kMaxLimit) + ")");
        q.limit = static_cast<uint32_t>(n);
    }
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDExplainFrameResult res = _manager->QueryExplainFrame(q);
    if (!res.error.empty())
        return Fail(TTDControlError::BadRequest, res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    b["frame"] = res.frame;
    b["frame_t"] = static_cast<unsigned>(res.frameT);
    b["end_t"] = static_cast<unsigned>(res.endT);
    b["partial"] = res.partial;
    if (!res.barrier.empty())
        b["barrier"] = res.barrier;
    b["instructions"] = res.instructions;
    if (q.sections & kExplainTime)
    {
        StateNode time = StateNode::Object();
        time["isr"] = res.isrT;
        time["halt"] = res.haltT;
        time["code"] = res.codeT;
        b["time"] = time;
    }
    if (q.sections & kExplainRoutines)
    {
        StateNode list = StateNode::Array();
        for (const TTDExplainRoutine& r : res.routines)
        {
            StateNode n = StateNode::Object();
            n["pc"] = static_cast<unsigned>(r.pc);
            n["code_page"] = PhysPageNode(r.codePage);
            if (r.isr)
                n["isr"] = true;
            if (r.start)
                n["start"] = true;
            if (!r.label.empty())
                n["label"] = r.label;
            n["calls"] = r.calls;
            n["t"] = r.t;
            n["own_t"] = r.ownT;
            n["insns"] = r.insns;
            if (r.hasCaller)
                n["caller"] = static_cast<unsigned>(r.caller);
            list.push(n);
        }
        b["routines"] = list;
        b["more_routines"] = res.moreRoutines;
    }
    if (q.sections & kExplainInterrupt)
    {
        b["interrupts_enabled"] = res.interruptsEnabled;
        StateNode list = StateNode::Array();
        for (const TTDExplainInterrupt& i : res.interrupts)
        {
            StateNode n = StateNode::Object();
            n["tinframe"] = static_cast<unsigned>(i.tInFrame);
            n["mode"] = static_cast<unsigned>(i.mode);
            if (i.hasVector)
                n["vector"] = static_cast<unsigned>(i.vectorAddress);
            n["entry"] = static_cast<unsigned>(i.entry);
            n["t"] = i.t;
            if (i.beforeFrame)
                n["before_frame"] = true;
            n["returned"] = i.returned;
            if (i.returned)
                n["returned_to"] = static_cast<unsigned>(i.returnedTo);
            list.push(n);
        }
        b["interrupts"] = list;
    }
    if (q.sections & kExplainPaging)
    {
        StateNode list = StateNode::Array();
        for (const TTDExplainPaging& p : res.paging)
        {
            StateNode n = StateNode::Object();
            n["tinframe"] = static_cast<unsigned>(p.tInFrame);
            n["pc"] = static_cast<unsigned>(p.pc);
            n["bank"] = static_cast<unsigned>(p.bank);
            n["page"] = PhysPageNode(p.page);
            n["was"] = PhysPageNode(p.was);
            list.push(n);
        }
        b["paging"] = list;
        b["more_paging"] = res.morePaging;
    }
    if (q.sections & kExplainPorts)
    {
        StateNode list = StateNode::Array();
        for (const TTDExplainPort& p : res.ports)
        {
            StateNode n = StateNode::Object();
            n["dir"] = p.out ? "out" : "in";
            n["device"] = p.device;
            n["port"] = static_cast<unsigned>(p.port);
            if (p.manyPorts)
                n["many_ports"] = true;
            n["count"] = p.count;
            n["tinframe"] = static_cast<unsigned>(p.tInFrame);
            n["pc"] = static_cast<unsigned>(p.pc);
            StateNode values = StateNode::Array();
            for (uint8_t v : p.values)
                values.push(StateNode(static_cast<unsigned>(v)));
            n["values"] = values;
            if (p.moreValues)
                n["more_values"] = true;
            if (p.rows)
                n["rows"] = static_cast<unsigned>(p.rows);
            if (!p.keys.empty())
            {
                StateNode keys = StateNode::Array();
                for (const std::string& k : p.keys)
                    keys.push(StateNode(k));
                n["keys"] = keys;
            }
            list.push(n);
        }
        b["ports"] = list;
        b["more_ports"] = res.morePorts;
    }
    if (q.sections & kExplainMemory)
    {
        StateNode list = StateNode::Array();
        for (const TTDExplainRange& m : res.memory)
        {
            StateNode n = StateNode::Object();
            n["region"] = TTDExplainRegionName(m.region);
            n["phys_page"] = PhysPageNode(m.page);
            n["offset"] = static_cast<unsigned>(m.offset);
            if (m.hasAddress)
                n["addr"] = static_cast<unsigned>(m.address);
            n["length"] = m.length;
            n["changed"] = m.changed;
            n["written"] = m.written;
            if (m.hasValues)
            {
                n["before"] = static_cast<unsigned>(m.before);
                n["after"] = static_cast<unsigned>(m.after);
            }
            if (m.device)
                n["device"] = true;
            StateNode writers = StateNode::Array();
            for (const TTDExplainWriter& w : m.writers)
            {
                StateNode wn = StateNode::Object();
                wn["pc"] = static_cast<unsigned>(w.pc);
                wn["code_page"] = PhysPageNode(w.codePage);
                wn["text"] = w.text;
                wn["count"] = w.count;
                writers.push(wn);
            }
            n["writers"] = writers;
            if (m.moreWriters)
                n["more_writers"] = true;
            list.push(n);
        }
        b["memory"] = list;
        b["more_memory"] = res.moreMemory;
    }
    if (q.sections & kExplainScreen)
    {
        StateNode screen = StateNode::Object();
        if (res.hasScreen)
        {
            screen["bytes"] = res.screenBytes;
            screen["changed"] = res.screenChanged;
            screen["pixels"] = res.pixelsChanged;
            screen["attributes"] = res.attributesChanged;
            screen["switched"] = res.screenSwitched;
        }
        StateNode border = StateNode::Array();
        for (const TTDExplainBorder& c : res.border)
        {
            StateNode n = StateNode::Object();
            n["colour"] = static_cast<unsigned>(c.colour);
            n["count"] = c.count;
            border.push(n);
        }
        screen["border"] = border;
        b["screen"] = screen;
    }
    if (q.sections & kExplainInput)
    {
        StateNode input = StateNode::Object();
        StateNode held = StateNode::Array();
        for (const std::string& k : res.keysHeld)
            held.push(StateNode(k));
        input["held"] = held;
        StateNode events = StateNode::Array();
        for (const TTDExplainKey& k : res.keys)
        {
            StateNode n = StateNode::Object();
            n["tinframe"] = static_cast<unsigned>(k.tInFrame);
            n["key"] = k.key;
            n["pressed"] = k.pressed;
            events.push(n);
        }
        input["events"] = events;
        b["input"] = input;
    }
    if (q.sections & kExplainMarkers)
    {
        StateNode markers = StateNode::Array();
        for (const std::string& m : res.markers)
            markers.push(StateNode(m));
        b["markers"] = markers;
    }
    b["frames_replayed"] = res.framesReplayed;
    b["ms"] = res.ms;
    if (text)
        b["text"] = TTDExplainFrameText(q, res);
    return reply;
}

TTDReply TTDControlBackend::DiffMoments(const TTDRequest& request)
{
    TTDDiffMomentsQuery q;
    uint64_t n = 0;
    auto moment = [&](const char* frameName, const char* tinName, TTDTimePoint& out, bool& has) -> std::string {
        const std::string* f = Option(request, frameName);
        const std::string* t = Option(request, tinName);
        if (!f)
            return t ? std::string(tinName) + " goes with " + frameName : std::string();
        if (!ParseU64(*f, n))
            return "Invalid " + std::string(frameName) + ": '" + *f + "'";
        out.frame = n;
        out.tInFrame = 0;
        if (t)
        {
            if (!ParseUpTo(*t, UINT32_MAX, n))
                return "Invalid " + std::string(tinName) + ": '" + *t + "'";
            out.tInFrame = static_cast<uint32_t>(n);
        }
        has = true;
        return "";
    };
    bool hasFrom = false;
    if (std::string e = moment("from_frame", "from_tinframe", q.from, hasFrom); !e.empty())
        return Fail(TTDControlError::BadRequest, e);
    if (!hasFrom)
        return Fail(TTDControlError::BadRequest, "diff needs from_frame (from_tinframe, to_frame, to_tinframe optional: "
                                                 "the second moment defaults to the current position)");
    if (std::string e = moment("to_frame", "to_tinframe", q.to, q.hasTo); !e.empty())
        return Fail(TTDControlError::BadRequest, e);
    if (const std::string* t = Option(request, "sections"))
    {
        q.sections = 0;
        size_t from = 0;
        while (from <= t->size())
        {
            const size_t comma = std::min(t->find(',', from), t->size());
            const std::string name = t->substr(from, comma - from);
            uint32_t bit = 0;
            if (!name.empty() && !TTDDiffSectionByName(name, bit))
                return Fail(TTDControlError::BadRequest,
                            "Invalid section: '" + name + "' (cpu paging memory screen devices between all)");
            q.sections |= bit;
            from = comma + 1;
        }
        if (q.sections == 0)
            q.sections = kDiffAll;
    }
    if (const std::string* t = Option(request, "limit"))
    {
        if (!ParseUpTo(*t, TTDDiffMomentsQuery::kMaxLimit, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid limit: '" + *t + "' (expected 1.." +
                                                         std::to_string(TTDDiffMomentsQuery::kMaxLimit) + ")");
        q.limit = static_cast<uint32_t>(n);
    }
    // Default true: parsed only when given (FlagOption sets an absent flag to false)
    if (Option(request, "writers"))
        if (std::string flag = FlagOption(request, "writers", q.writers); !flag.empty())
            return Fail(TTDControlError::BadRequest, flag);
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDDiffMomentsResult res = _manager->QueryDiffMoments(q);
    if (!res.error.empty())
        return Fail(TTDControlError::BadRequest, res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    auto timeNode = [](const TTDTimePoint& t) {
        StateNode n = StateNode::Object();
        n["frame"] = t.frame;
        n["tinframe"] = static_cast<unsigned>(t.tInFrame);
        return n;
    };
    auto values = [](const std::vector<TTDDiffValue>& list) {
        StateNode a = StateNode::Array();
        for (const TTDDiffValue& v : list)
        {
            StateNode n = StateNode::Object();
            n["name"] = v.name;
            n["before"] = v.before;
            n["after"] = v.after;
            a.push(n);
        }
        return a;
    };
    b["from"] = timeNode(res.from);
    b["to"] = timeNode(res.to);
    if (res.backwards)
        b["backwards"] = true;
    if (q.sections & kDiffCpu)
        b["registers"] = values(res.registers);
    if (q.sections & kDiffPaging)
    {
        b["latches"] = values(res.latches);
        StateNode slots = StateNode::Array();
        for (const TTDDiffSlot& s : res.slotMap)
        {
            StateNode n = StateNode::Object();
            n["address"] = static_cast<unsigned>(s.slot * 0x2000u);
            n["before"] = PhysPageNode(s.before);
            n["after"] = PhysPageNode(s.after);
            if (s.beforeHalf)
                n["before_other_half"] = true;
            if (s.afterHalf)
                n["after_other_half"] = true;
            slots.push(n);
        }
        b["slots"] = slots;
    }
    if (q.sections & kDiffMemory)
    {
        StateNode memory = StateNode::Object();
        memory["changed"] = res.ramChanged;
        memory["pages"] = res.pagesChanged;
        StateNode list = StateNode::Array();
        for (const TTDDiffRange& r : res.memory)
        {
            StateNode n = StateNode::Object();
            n["region"] = TTDDiffRegionName(r.region);
            n["page"] = static_cast<unsigned>(r.page);
            n["offset"] = r.offset;
            if (r.hasAddress)
                n["address"] = static_cast<unsigned>(r.address);
            n["length"] = r.length;
            n["changed"] = r.changed;
            if (!r.before.empty())
            {
                StateNode before = StateNode::Array();
                StateNode after = StateNode::Array();
                for (uint8_t v : r.before)
                    before.push(StateNode(static_cast<unsigned>(v)));
                for (uint8_t v : r.after)
                    after.push(StateNode(static_cast<unsigned>(v)));
                n["before"] = before;
                n["after"] = after;
            }
            if (r.hasWriter)
            {
                StateNode w = timeNode(r.writerTime);
                w["pc"] = static_cast<unsigned>(r.writerPc);
                w["address"] = static_cast<unsigned>(r.writerAddress);
                if (!r.writerText.empty())
                    w["text"] = r.writerText;
                n["last_write"] = w;
            }
            else if (r.writerUnknown)
                n["no_cpu_write"] = true;
            list.push(n);
        }
        memory["ranges"] = list;
        memory["more"] = res.moreMemory;
        b["memory"] = memory;
    }
    if ((q.sections & kDiffScreen) && res.hasScreen)
    {
        StateNode s = StateNode::Object();
        s["bytes"] = res.screenBytes;
        s["pixels_changed"] = res.pixelsChanged;
        s["attributes_changed"] = res.attributesChanged;
        s["switched"] = res.screenSwitched;
        s["border_before"] = static_cast<unsigned>(res.borderBefore);
        s["border_after"] = static_cast<unsigned>(res.borderAfter);
        b["screen"] = s;
    }
    if (q.sections & kDiffDevices)
    {
        StateNode list = StateNode::Array();
        for (const TTDDiffDevice& d : res.devices)
        {
            StateNode n = StateNode::Object();
            n["name"] = d.name;
            n["bytes"] = d.bytes;
            n["changed"] = d.changed;
            n["described"] = d.described;
            n["counters_only"] = d.CountersOnly();
            n["fields_changed"] = d.fieldsChanged;
            n["counters_changed"] = d.countersChanged;
            StateNode fields = StateNode::Array();
            for (const TTDDiffField& f : d.fields)
            {
                StateNode field = StateNode::Object();
                field["name"] = f.name;
                field["offset"] = f.offset;
                field["size"] = f.size;
                field["changed"] = f.changed;
                if (f.counter)
                    field["counter"] = true;
                if (f.hasValues)
                {
                    field["before"] = f.before;
                    field["after"] = f.after;
                }
                fields.push(field);
            }
            n["fields"] = fields;
            n["more_fields"] = d.moreFields;
            list.push(n);
        }
        StateNode devices = StateNode::Object();
        devices["changed"] = list;
        devices["more"] = res.moreDevices;
        devices["same"] = res.devicesSame;
        devices["counters_only"] = res.devicesCountersOnly;
        b["devices"] = devices;
    }
    if (q.sections & kDiffBetween)
    {
        StateNode between = StateNode::Object();
        between["frames"] = res.frames;
        between["t"] = res.t;
        StateNode held = StateNode::Array();
        for (const std::string& k : res.keysHeld)
            held.push(StateNode(k));
        between["keys_held"] = held;
        StateNode keys = StateNode::Array();
        for (const TTDDiffKey& k : res.keys)
        {
            StateNode n = timeNode(k.time);
            n["key"] = k.key;
            n["pressed"] = k.pressed;
            keys.push(n);
        }
        between["keys"] = keys;
        between["more_keys"] = res.moreKeys;
        StateNode markers = StateNode::Array();
        for (const std::string& m : res.markers)
            markers.push(StateNode(m));
        between["markers"] = markers;
        if (!res.barrier.empty())
            between["barrier"] = res.barrier;
        b["between"] = between;
    }
    b["writer_searches"] = res.writerSearches;
    b["ms"] = res.ms;
    if (text)
        b["text"] = TTDDiffMomentsText(q, res);
    return reply;
}

TTDReply TTDControlBackend::SeekCheck(const TTDRequest& request)
{
    if (const std::string* value = Option(request, "enabled"))
    {
        bool enabled = false;
        if (!ParseBool(*value, enabled))
            return Fail(TTDControlError::BadRequest, "enabled must be true or false");
        _manager->SetCheckSeeks(enabled);
    }
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    reply.body["enabled"] = _manager->GetCheckSeeks();
    reply.body["seek_checks"] = info.seekChecks;
    reply.body["seek_check_divergences"] = info.seekCheckDivergences;
    reply.body["last_seek_divergence"] = StringOrNull(info.lastSeekDivergence);
    return reply;
}

TTDReply TTDControlBackend::ReplayCheck(const TTDRequest& request)
{
    TTDReplayCheckQuery q;
    uint64_t n = 0;
    if (const std::string* t = Option(request, "from_frame"))
    {
        if (!ParseU64(*t, n))
            return Fail(TTDControlError::BadRequest, "Invalid from_frame: '" + *t + "'");
        q.hasFrom = true;
        q.fromFrame = n;
    }
    if (const std::string* t = Option(request, "to_frame"))
    {
        if (!ParseU64(*t, n))
            return Fail(TTDControlError::BadRequest, "Invalid to_frame: '" + *t + "'");
        q.hasTo = true;
        q.toFrame = n;
    }
    if (const std::string* t = Option(request, "stride"))
    {
        if (!ParseU64(*t, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid stride: '" + *t + "' (expected 1 or more)");
        q.stride = n;
    }
    if (const std::string* t = Option(request, "limit"))
    {
        if (!ParseUpTo(*t, TTDReplayCheckQuery::kMaxLimit, n) || n == 0)
            return Fail(TTDControlError::BadRequest, "Invalid limit: '" + *t + "' (expected 1.." +
                                                         std::to_string(TTDReplayCheckQuery::kMaxLimit) + ")");
        q.limit = static_cast<uint32_t>(n);
    }
    bool text = false;
    if (std::string flag = FlagOption(request, "text", text); !flag.empty())
        return Fail(TTDControlError::BadRequest, flag);

    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    PauseAndConfirm();
    const TTDReplayCheckResult res = _manager->QueryReplayCheck(q);
    if (!res.error.empty())
        return Fail(TTDControlError::BadRequest, res.error);

    TTDReply reply;
    StateNode& b = reply.body;
    b["from_frame"] = res.fromFrame;
    b["to_frame"] = res.toFrame;
    b["checked"] = res.checked;
    b["matched"] = res.matched;
    b["diverged"] = res.diverged;
    StateNode skipped = StateNode::Object();
    skipped["barrier"] = res.skippedBarrier;
    skipped["cut"] = res.skippedCut;
    skipped["no_next_checkpoint"] = res.skippedNoNext;
    b["skipped"] = skipped;
    if (res.stoppedAtLimit)
        b["stopped_after_frame"] = res.stoppedAfterFrame;
    StateNode frames = StateNode::Array();
    for (const TTDReplayCheckFrame& f : res.frames)
    {
        StateNode fn = StateNode::Object();
        fn["frame"] = f.frame;
        StateNode items = StateNode::Array();
        for (const TTDReplayCheckItem& i : f.items)
        {
            StateNode in = StateNode::Object();
            in["section"] = i.section;
            in["name"] = i.name;
            if (i.hasValues)
            {
                in["recorded"] = i.recorded;
                in["replayed"] = i.replayed;
            }
            else
            {
                in["bytes"] = i.size;
                in["differing"] = i.differing;
                in["first_offset"] = i.firstOffset;
                if (!i.fields.empty())
                    in["fields"] = i.fields;
            }
            items.push(in);
        }
        fn["items"] = items;
        if (f.moreItems)
            fn["more_items"] = f.moreItems;
        frames.push(fn);
    }
    b["frames"] = frames;
    b["ms"] = res.ms;
    if (text)
        b["text"] = TTDReplayCheckText(res);
    return reply;
}

StateNode TTDControl::RecordedMachineBody(const TTDRecordedMachine& machine)
{
    return RecordedMachineNodeImpl(machine);
}

StateNode TTDControl::FileInfoBody(const TTDFileInfo& info)
{
    StateNode v = StateNode::Object();
    v["ok"] = true;
    v["path"] = info.path;
    v["file_bytes"] = static_cast<uint64_t>(info.fileBytes);
    v["schema_version"] = static_cast<unsigned>(info.schemaVersion);
    v["flags"] = static_cast<unsigned>(info.flags);
    v["captured_at_unix_ms"] = static_cast<uint64_t>(info.capturedAtUnixMs);
    v["recorded_by"] = StringOrNull(info.emulatorId);
    v["session_state"] = TTDSessionStateToString(static_cast<TTDSessionState>(info.sessionState));
    v["session_start_frame"] = static_cast<uint64_t>(info.startFrame);
    v["session_end_frame"] = static_cast<uint64_t>(info.endFrame);
    v["checkpoint_count"] = static_cast<uint64_t>(info.checkpointCount);
    v["page_slot_count"] = static_cast<uint64_t>(info.pageStoreCount);
    StateNode sections = StateNode::Object();
    sections["write_journal"] = info.hasWriteJournal;
    sections["write_journal_complete"] = info.writeJournalComplete;
    sections["coverage_index"] = info.hasCoverageIndex;
    sections["bookmarks"] = info.hasBookmarks;
    sections["input_journal"] = info.hasInputJournal;
    sections["external_events"] = info.hasExternalEvents;
    sections["port_journals"] = info.hasPortJournals;
    sections["top_clock_time"] = info.topClockTime;
    v["sections"] = sections;
    v["machine"] = RecordedMachineBody(info.machine);
    v["peripherals_from_header"] = info.peripheralsFromHeader;
    return v;
}

TTDReply TTDControlBackend::FileInfo(const TTDRequest& request)
{
    const std::string* path = Option(request, "path");
    if (!path || path->empty())
    {
        StateNode body = StateNode::Object();
        body["ok"] = false;
        return Fail(TTDControlError::BadRequest, "'path' is required", body);
    }
    TTDFileInfo info;
    std::string err;
    if (!ReadTTDFileInfo(*path, info, err))
    {
        StateNode body = StateNode::Object();
        body["ok"] = false;
        body["path"] = *path;
        body["error"] = err;
        return Fail(err.rfind("cannot open", 0) == 0 ? TTDControlError::NotFound : TTDControlError::BadRequest, err,
                    body);
    }
    TTDReply reply;
    reply.body = TTDControl::FileInfoBody(info);
    return reply;
}

TTDReply TTDControlBackend::Dump(const TTDRequest& request)
{
    const std::string* path = Option(request, "path");
    if (!path || path->empty())
        return Fail(TTDControlError::BadRequest, "Missing 'path'");
    bool lineage = false;
    if (const std::string* l = Option(request, "lineage"); l && !ParseBool(*l, lineage))
        return Fail(TTDControlError::BadRequest, "lineage must be true or false");
    // lineage: the active branch's lineage as one linear history; otherwise every branch (Q-9). Written as
    // "<path>.partial" and renamed when complete: a failed dump removes what it wrote and says so (F3)
    const TimeTravelController::DumpResult result = _manager->DumpSession(*path, lineage);
    StateNode body = StateNode::Object();
    body["ok"] = result.ok;
    if (!result.ok)
    {
        // The status by the reason: 409 nothing to dump or the file system refused the file (the system's words
        // in the text), 507 the disk or the quota is full, 500 a limit of the format (the sizes in the text)
        TTDControlError status = TTDControlError::Conflict;
        const char* reason = "io";
        switch (result.failure)
        {
            case TTDWriteFailure::NoSpace: status = TTDControlError::InsufficientStorage; reason = "no_space"; break;
            case TTDWriteFailure::TooLarge: status = TTDControlError::Internal; reason = "too_large"; break;
            case TTDWriteFailure::Layout: reason = "session"; break;
            case TTDWriteFailure::Io:
            case TTDWriteFailure::None: break;
        }
        body["error"] = result.error;
        body["reason"] = reason;
        body["path"] = *path;
        body["partial_removed"] = result.partialRemoved;
        return Fail(status, result.error, body);
    }
    body["path"] = *path;
    body["bytes"] = static_cast<int64_t>(result.bytes);
    TTDReply reply;
    reply.body = body;
    return reply;
}

TTDReply TTDControlBackend::Load(const TTDRequest& request)
{
    const std::string* path = Option(request, "path");
    if (!path || path->empty())
        return Fail(TTDControlError::BadRequest, "Missing 'path'");

    // A recording's folder (or one of its segment files): its segments joined
    // into one file first, a temporary one, deleted after the load
    WaitIfLiveFolder(_manager, *path);
    const JoinedSession session(*path);
    if (!session.error.empty())
    {
        StateNode body = StateNode::Object();
        body["ok"] = false;
        body["error"] = session.error;
        return Fail(session.internal ? TTDControlError::Internal : TTDControlError::BadRequest, session.message, body);
    }
    const std::string& file = session.file;

    std::ifstream in(FileHelper::ToFsPath(file), std::ios::binary);
    if (!in.is_open())
    {
        StateNode body = StateNode::Object();
        body["ok"] = false;
        return Fail(TTDControlError::NotFound, "Cannot open file: " + *path, body);
    }
    // A session loads only into an instance of the model it was recorded on: the reason says so
    std::string err;
    bool loaded = false;
    in.close();   // the engine reads the file where its loader asks
    loaded = _manager->DeserializeSessionFile(file, err);
    if (!loaded)
    {
        StateNode body = StateNode::Object();
        body["ok"] = false;
        body["error"] = err;
        return Fail(TTDControlError::BadRequest, err, body);
    }
    // After the load (a failed one leaves the old session's path): the branch edits kept next to the path apply
    _manager->SetSessionSourcePath(*path);
    const TTDSessionInfo info = _manager->ReadSessionInfo();
    TTDReply reply;
    reply.body["ok"] = true;
    reply.body["path"] = *path;
    reply.body["checkpoint_count"] = static_cast<uint64_t>(info.checkpointCount);
    reply.body["session_start_frame"] = info.sessionStartFrame;
    reply.body["current_end_frame"] = info.currentEndFrame;
    reply.body["state"] = TTDSessionStateToString(info.state);
    return reply;
}

// A frame range as a lossless clip (final picture, plane B when zxdlss is on, frame
// meta), written inside the core: one call instead of a seek and a capture per frame
TTDReply TTDControlBackend::ExportClip(const TTDRequest& request)
{
    const std::string* fromText = Option(request, "from");
    const std::string* toText = Option(request, "to");
    const std::string* path = Option(request, "path");
    if (!fromText || !toText || !path || path->empty())
        return Fail(TTDControlError::BadRequest, "Required fields: from, to, path (an absolute directory: the lossless clip; or a .gif / .mp4 / .mkv / .webm / .mov / .avi file: a video)");
    TTDClipExportOptions options;
    uint64_t chunk = options.chunkFrames;
    const std::string* chunkText = Option(request, "chunk");
    if (!ParseU64(*fromText, options.fromFrame) || !ParseU64(*toText, options.toFrame) ||
        (chunkText && (!ParseU64(*chunkText, chunk) || chunk == 0 || chunk > UINT32_MAX)))
        return Fail(TTDControlError::BadRequest, "from, to and chunk must be non-negative integers (chunk >= 1)");
    options.directory = *path;
    options.chunkFrames = static_cast<uint32_t>(chunk);
    if (TTDReply refusal; RefuseWhileRecording(refusal))
        return refusal;

    // A video file (.gif, .mp4, .mkv, .webm, .mov, .avi) instead of the lossless folder: the frames through the
    // RecordingManager (capture::ExportTtdClip; the engine only)
    std::string extension = FileHelper::GetFileExtension(*path);
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == "gif" || extension == "mp4" || extension == "mkv" || extension == "webm" || extension == "mov" ||
        extension == "avi")
    {
        Emulator* emulator = _context ? _context->pEmulator : nullptr;
        if (emulator == nullptr)
            return Fail(TTDControlError::Conflict, "no emulator");
        uint64_t scale = 1;
        if (const std::string* scaleText = Option(request, "scale"); scaleText && (!ParseU64(*scaleText, scale) || scale < 1 || scale > 4))
            return Fail(TTDControlError::BadRequest, "scale must be 1..4");
        const std::string* codec = Option(request, "codec");
        PauseAndConfirm();
        const capture::RecordingReply video = capture::ExportTtdClip(
            *emulator, options.fromFrame, options.toFrame, *path, codec ? *codec : std::string(), static_cast<uint32_t>(scale));
        NotifyFrameRefresh();
        StateNode body = video.body;
        body["ok"] = video.ok;
        // The fields of the lossless clip's answer too (the CLI prints them)
        body["path"] = *path;
        const StateNode* size = video.body.find("file_size");
        body["bytes"] = size != nullptr ? size->i : int64_t{0};
        body["planeb"] = false;
        if (body.find("seconds") == nullptr)
            body["seconds"] = 0.0;
        if (body.find("width") == nullptr)
            body["width"] = 0u;
        if (body.find("height") == nullptr)
            body["height"] = 0u;
        if (body.find("frames") == nullptr)
            body["frames"] = 0u;
        if (!video.ok)
        {
            body["error"] = video.message;
            return Fail(video.error == "Bad Request" ? TTDControlError::BadRequest : TTDControlError::Conflict,
                        video.message, body);
        }
        TTDReply reply;
        reply.body = body;
        reply.message = video.message;
        return reply;
    }

    PauseAndConfirm();
    const auto result = _manager->ExportClip(options);
    NotifyFrameRefresh();

    StateNode body = StateNode::Object();
    body["ok"] = result.ok;
    body["frames"] = result.frames;
    body["bytes"] = result.bytesWritten;
    body["planeb"] = result.planeB;
    body["width"] = static_cast<unsigned>(result.width);
    body["height"] = static_cast<unsigned>(result.height);
    body["seconds"] = result.seconds;
    body["path"] = options.directory;
    if (!result.ok)
    {
        body["error"] = result.error;
        return Fail(TTDControlError::BadRequest, result.error, body);
    }
    TTDReply reply;
    reply.body = body;
    return reply;
}

/// endregion </Verbs>

/// region <Machine thread discipline>

bool TTDControlBackend::OnMachineThread() const
{
    return _context && _context->pMainLoop && _context->pMainLoop->IsRunThread();
}

void TTDControlBackend::PauseAndConfirm()
{
    // Only a machine whose own loop runs: a stopped one, or a ZX-Poly member stepped by
    // its master, has nothing to park
    Emulator* emulator = _context ? _context->pEmulator : nullptr;
    if (!emulator || OnMachineThread() || !emulator->IsRunning() || emulator->IsPaused())
        return;
    emulator->Pause(execution::Requester{execution::Origin::Ttd, {}}, "ttd");
    emulator->WaitForPauseConfirmation(1000);
}

void TTDControlBackend::NotifyFrameRefresh()
{
    Emulator* emulator = _context ? _context->pEmulator : nullptr;
    if (!emulator)
        return;
    // GetId() (the UUID), not the symbolic id: observers match frames by UUID
    MessageCenter::DefaultMessageCenter().Post(
        NC_VIDEO_FRAME_REFRESH, new EmulatorFramePayload(emulator->GetId(), _context->emulatorState.frame_counter));
}

/// endregion </Machine thread discipline>
/// region <Memory at a checkpoint>

std::optional<TTDReply> TTDControlBackend::ResolveRegionAt(const std::string& name, uint64_t frame, uint32_t& region,
                                                              uint32_t& base, size_t& index)
{
    const TimeTravelEngine& engine = _manager->GetEngine();
    if (engine.CheckpointCount() <= engine.FirstCheckpoint())
        return Fail(TTDControlError::NotFound, "no recorded history");

    // The name: "ram" / "ramN" (machine RAM, page N at N x 16 KB), a region by name or alias (the registry
    // every surface lists), or an engine region's own name (a loaded session's)
    std::string wanted = name;
    std::transform(wanted.begin(), wanted.end(), wanted.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    base = 0;
    std::string engineName = wanted;
    if (wanted.size() > 3 && wanted.compare(0, 3, "ram") == 0 &&
        wanted.find_first_not_of("0123456789", 3) == std::string::npos)
    {
        engineName = "ram";
        base = static_cast<uint32_t>(std::stoul(wanted.substr(3))) * 0x4000u;
    }
    else if (wanted == "cache")
        engineName = "sprinter.fastram";
    else if (IDeviceMemoryRegion* known = DeviceMemory::Find(_context, wanted); known && known->TtdRegion())
        engineName = known->TtdRegion();
    const std::vector<TTDRegionDesc>& regions = engine.Regions();
    std::string names;
    region = UINT32_MAX;
    for (uint32_t r = 0; r < regions.size(); ++r)
    {
        if (regions[r].id >= TTDRegionId::DeviceStateFirst)
            continue;   // device states are not memories
        names += (names.empty() ? "" : ", ") + regions[r].name;
        if (regions[r].name == engineName)
            region = r;
    }
    if (region == UINT32_MAX)
        return Fail(TTDControlError::BadRequest,
                    "space '" + name + "' is not a memory this session records (it records: " + names + ")");
    if (base >= regions[region].bytes)
        return Fail(TTDControlError::BadRequest, "space '" + name + "': past the recorded RAM");

    // The newest checkpoint at or before the frame
    index = SIZE_MAX;
    for (size_t i = engine.FirstCheckpoint(); i < engine.CheckpointCount(); ++i)
        if (const TTDEngineCheckpoint* cp = engine.Checkpoint(i); cp && cp->position.frame <= frame)
            index = i;
    if (index == SIZE_MAX)
        return Fail(TTDControlError::BadRequest,
                    "frame " + std::to_string(frame) + " is before the first checkpoint (frame " +
                        std::to_string(engine.Checkpoint(engine.FirstCheckpoint())->position.frame) + ")");
    return std::nullopt;
}

namespace
{
/// E4 (PLAN #122): the moment a read stands for, as fields (moment: frame_start / inside_frame / now; at_tinframe:
/// where the CPU stood) and in words (moment_text)
void AddMoment(StateNode& body, const std::string& kind, uint64_t frame, uint64_t atFrame, uint64_t atTin)
{
    body["moment"] = kind;
    body["at_tinframe"] = atTin;
    std::string text;
    if (kind == "now")
        text = "the machine now: frame " + std::to_string(atFrame) + ", tinframe " + std::to_string(atTin) +
               " (no history read)";
    else if (kind == "inside_frame")
        text = "inside frame " + std::to_string(atFrame) + " at tinframe " + std::to_string(atTin) +
               " (after every write before that point)";
    else
    {
        text = "the start of frame " + std::to_string(atFrame) + ", before its first instruction";
        if (atFrame != frame)
            text += ": the newest checkpoint at or before frame " + std::to_string(frame) + " (that frame has none of "
                    "its own; seek there for its exact start)";
        if (atTin > 0)
            text += " (the CPU stood " + std::to_string(atTin) +
                    " T in, past the instruction that crossed the boundary; a write it made after the boundary "
                    "counts in this frame and is not in these bytes, a seek here shows it)";
    }
    body["moment_text"] = text;
}
}  // namespace

TTDReply TTDControlBackend::MemoryAt(const TTDRequest& request)
{
    const std::string* space = Option(request, "space");
    const std::string* frameText = Option(request, "frame");
    uint64_t frame = 0;
    uint64_t offset = 0;
    uint64_t length = 256;
    if (!space)
        return Fail(TTDControlError::BadRequest, "memory-at needs space and frame (offset, length optional)");
    std::string lower = *space;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // Space cpu without a frame: the machine now, no history needed
    if (!frameText && lower != "cpu")
        return Fail(TTDControlError::BadRequest,
                    "memory-at needs space and frame (offset, length optional); space cpu without frame reads the machine now");
    if (frameText && !ParseU64(*frameText, frame))
        return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *frameText + "'");
    if (const std::string* t = Option(request, "offset"); t && !ParseUpTo(*t, 0xFFFFFFFFull, offset))
        return Fail(TTDControlError::BadRequest, "Invalid offset: '" + *t + "'");
    if (const std::string* t = Option(request, "length"); t && (!ParseUpTo(*t, 65536, length) || length == 0))
        return Fail(TTDControlError::BadRequest, "Invalid length: 1..65536");
    uint64_t tin = 0;
    if (const std::string* t = Option(request, "tinframe"); t && !ParseUpTo(*t, UINT32_MAX, tin))
        return Fail(TTDControlError::BadRequest, "Invalid tinframe: '" + *t + "'");
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    if (lower == "cpu")
        return MemoryAtCpu(frameText ? std::optional<uint64_t>(frame) : std::nullopt, static_cast<uint32_t>(tin),
                           offset, length);
    // A frame start is read from the store: a running machine goes on, and so does a recording (RQ-2). A point
    // inside a frame may replay the frame for its writes, and a recording that runs pauses for it, as for frames
    // the store cannot give while it records (D8): the machine is parked first and stays parked
    const bool inside = tin > 0;
    if (inside || _manager->StoredFramesPauseRecording(frame, frame))
        PauseAndConfirm();
    TTDReply reply;
    _manager->ReadStoredFrames(frame, frame, inside, [&] { reply = MemoryAtRegion(*space, frame, tin, offset, length); });
    return reply;
}

TTDReply TTDControlBackend::MemoryAtRegion(const std::string& space, uint64_t frame, uint64_t tin, uint64_t offset,
                                             uint64_t length)
{
    uint32_t region = 0;
    uint32_t base = 0;
    size_t index = 0;
    if (std::optional<TTDReply> refused = ResolveRegionAt(space, frame, region, base, index))
        return *refused;
    const TimeTravelEngine& engine = _manager->GetEngine();
    const TTDRegionDesc& desc = engine.Regions()[region];
    const uint64_t at = base + offset;
    if (at >= desc.bytes)
        return Fail(TTDControlError::BadRequest, "offset past the end of " + desc.name + " (" + std::to_string(desc.bytes) + " bytes)");
    length = std::min<uint64_t>(length, desc.bytes - at);
    // A point inside the frame (tinframe): the frame's checkpoint, then the frame's writes up to that point
    // from the write journal (built for this frame by replay when it does not cover it). The memories whose
    // writes are journaled: machine RAM, the Sprinter's video and fast RAM
    const bool inside = tin > 0;
    const TTDMemorySpace journaled = desc.name == "ram"                ? TTDMemorySpace::Ram
                                     : desc.name == "sprinter.vram"    ? TTDMemorySpace::Vram
                                     : desc.name == "sprinter.fastram" ? TTDMemorySpace::Cache
                                                                       : static_cast<TTDMemorySpace>(0xFF);
    if (inside && (static_cast<uint8_t>(journaled) == 0xFF || engine.Checkpoint(index)->position.frame != frame))
        return Fail(TTDControlError::BadRequest,
                    static_cast<uint8_t>(journaled) == 0xFF
                        ? "tinframe: inside a frame memory-at reads ram, vram and cache (their writes are journaled); " +
                              desc.name + " is read at a frame start (or seek there)"
                        : "tinframe: frame " + std::to_string(frame) + " has no checkpoint of its own (history thinned); seek there");
    std::vector<TTDWriteRecord> writes;
    if (inside)
    {
        // From where the frame's checkpoint stands: its CPU may start a little past the frame boundary (the
        // instruction that crossed it belongs to the frame before)
        uint64_t from = _manager->GlobalT({frame, 0});
        for (size_t i = 0; i < _manager->GetCheckpointCount(); ++i)
            if (const TTDCheckpoint* cp = _manager->GetCheckpoint(i); cp && cp->time.frame == frame)
                from = _manager->CheckpointStartT(*cp);
        const uint64_t to = _manager->GlobalT({frame, static_cast<uint32_t>(tin)});
        auto covered = [&] {
            for (const TTDJournalSegment& seg : engine.Writes().Segments())
                if (seg.from <= from && seg.to >= to)
                    return true;
            return false;
        };
        if (!covered())
        {
            const TTDJournalBuildResult built = _manager->BuildWriteJournalFrames(frame, frame, {});
            if (!built.ok || !covered())
                return Fail(TTDControlError::Conflict, "tinframe: the frame's writes could not be rebuilt (" +
                                                           (built.error.empty() ? std::string("a replay barrier") : built.error) +
                                                           "); seek there instead");
        }
        engine.Writes().ForEach([&](const TTDWriteRecord& rec) {
            if (!rec.isIo && rec.globalT > from && rec.globalT <= to)
                writes.push_back(rec);
        });
    }
    std::vector<uint8_t> bytes(size_t(desc.pieces) * kTTDPieceSize);
    std::vector<uint8_t> present;
    const TTDRestoreResult restored = engine.RestoreRegion(index, region, bytes.data(), &present);
    if (!restored.Ok())
        return Fail(TTDControlError::Internal, desc.name + ": " + restored.message);
    for (const TTDWriteRecord& rec : writes)
    {
        const PhysPage page = RecordPage(rec);
        if (page == kPhysPageNone || SpaceOfPage(page) != journaled)
            continue;
        const uint64_t at = journaled == TTDMemorySpace::Ram ? uint64_t(page) * 0x4000 + RecordOffset(rec)
                                                              : SpaceOffset(page, rec.addr);
        if (at < bytes.size())
            bytes[at] = rec.value;
    }
    for (uint64_t p = at / kTTDPieceSize; p <= (at + length - 1) / kTTDPieceSize; ++p)
        if (p < present.size() && !present[p])
            return Fail(TTDControlError::NotFound, desc.name + " offset " + std::to_string(p * kTTDPieceSize) +
                                                       ": the session had not recorded it by then");
    TTDReply reply;
    reply.body["space"] = desc.name;
    reply.body["offset"] = at;
    reply.body["length"] = length;
    reply.body["frame"] = frame;
    reply.body["tinframe"] = tin;
    reply.body["at_frame"] = engine.Checkpoint(index)->position.frame;
    reply.body["exact"] = engine.Checkpoint(index)->position.frame == frame;
    if (inside)
        AddMoment(reply.body, "inside_frame", frame, frame, tin);
    else
    {
        const uint64_t atFrame = engine.Checkpoint(index)->position.frame;
        TTDTimePoint moment{atFrame, 0};
        _manager->CheckpointMoment(atFrame, moment);
        AddMoment(reply.body, "frame_start", frame, atFrame, moment.tInFrame);
    }
    std::string hex;
    hex.reserve(size_t(length) * 2);
    static const char kHex[] = "0123456789ABCDEF";
    for (uint64_t i = 0; i < length; ++i)
    {
        hex += kHex[bytes[at + i] >> 4];
        hex += kHex[bytes[at + i] & 0x0F];
    }
    reply.body["hex"] = hex;
    return reply;
}

TTDReply TTDControlBackend::MemoryAtCpu(std::optional<uint64_t> frame, uint32_t tin, uint64_t offset, uint64_t length)
{
    if (offset > 0xFFFF)
        return Fail(TTDControlError::BadRequest, "space cpu: offset is a Z80 address 0..65535");
    if (offset + length > 0x10000)
        return Fail(TTDControlError::BadRequest, "space cpu: the bytes end at 0xFFFF (offset + length at most 65536)");
    // The machine now: no frame, or its own frame past the recorded history (a stopped recording the machine
    // ran on from, or none at all). Read as it stands, through its mapping
    // (both read without parking: the count as published, the end the recording machine noted)
    auto inHistory = [&] {
        return frame && _manager->ReadSessionInfo().checkpointCount > 0 &&
               !(_manager->SessionEndPosition() < TTDTimePoint{*frame, tin});
    };
    bool recorded = inHistory();
    // A recorded frame start is tried from the store first, the machine left running (RQ-2). The machine now is
    // read as it stands and a point inside a frame is replayed: parked first, and it stays parked
    if (!recorded || tin > 0)
    {
        PauseAndConfirm();
        recorded = inHistory();
    }
    // The position is read from a parked machine only: a recorded frame start is read from the store while the
    // machine runs on, and its position moves under the read. Not recorded means parked above (no frame: never
    // recorded)
    const bool live = !recorded && (!frame || *frame == _manager->CurrentPosition().frame);
    TTDCpuView view;
    if (live)
    {
        Memory* memory = _context ? _context->pMemory : nullptr;
        if (!memory)
            return Fail(TTDControlError::NotAvailable, "space cpu: no memory");
        view.at = _manager->CurrentPosition();
        view.bytes.resize(static_cast<size_t>(length));
        for (size_t i = 0; i < view.bytes.size(); ++i)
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
    else if (!_manager->ReadCpuViewStored({*frame, tin}, static_cast<uint16_t>(offset), static_cast<size_t>(length), view))
    {
        // Only a replay can tell (no stored mapping, a point past the checkpoint), or a recording that runs
        // cannot be read as it is: it pauses for browsing (D8). The machine is parked first and stays parked
        PauseAndConfirm();
        view = _manager->ReadCpuView({*frame, tin}, static_cast<uint16_t>(offset), static_cast<size_t>(length));
    }
    if (!view.ok)
    {
        // Parked: either not recorded, or the stored read failed and the replay parked it
        const TTDTimePoint now = _manager->CurrentPosition();
        const TTDTimePoint end = _manager->SessionEndPosition();
        std::string where = _manager->GetCheckpointCount() == 0
                                ? std::string(" (no recorded history)")
                                : " (history: frames up to " + std::to_string(end.frame) + ")";
        return Fail(TTDControlError::Conflict, "space cpu: " + view.error + where + "; the machine stands at frame " +
                                                   std::to_string(now.frame) + ": without frame it is read now");
    }
    TTDReply reply;
    reply.body["space"] = "cpu";
    reply.body["offset"] = offset;
    reply.body["length"] = static_cast<uint64_t>(view.bytes.size());
    reply.body["frame"] = frame ? *frame : view.at.frame;
    reply.body["tinframe"] = static_cast<uint64_t>(frame ? tin : view.at.tInFrame);
    reply.body["at_frame"] = view.at.frame;
    // live: the machine now (at_tinframe where it stands); exact: the bytes are those of the asked point
    reply.body["live"] = live;
    // A frame start read from the store names {frame, 0}: where the checkpoint's CPU actually stood is its moment
    uint64_t atTin = view.at.tInFrame;
    if (TTDTimePoint moment; !live && tin == 0 && atTin == 0 && _manager->CheckpointMoment(view.at.frame, moment))
        atTin = moment.tInFrame;
    AddMoment(reply.body, live ? "now" : tin > 0 ? "inside_frame" : "frame_start", frame ? *frame : view.at.frame,
              view.at.frame, atTin);
    reply.body["exact"] = !live || !frame || tin == view.at.tInFrame;
    // The mapping the bytes were read through: each 16 KB window's ROM / RAM / cache page
    StateNode banks = StateNode::Array();
    static const char* const kKinds[] = {"rom", "ram", "cache"};
    for (uint8_t w = 0; w < 4; ++w)
    {
        StateNode bank = StateNode::Object();
        bank["window"] = static_cast<unsigned>(w);
        bank["addr"] = Hex4(static_cast<uint16_t>(w * 0x4000));
        bank["kind"] = view.windows[w].kind < 3 ? kKinds[view.windows[w].kind] : "unknown";
        bank["page"] = static_cast<unsigned>(view.windows[w].page);
        bank["name"] = view.windows[w].name;
        banks.push(bank);
    }
    reply.body["banks"] = banks;
    std::string hex;
    hex.reserve(view.bytes.size() * 2);
    static const char kHex[] = "0123456789ABCDEF";
    for (uint8_t b : view.bytes)
    {
        hex += kHex[b >> 4];
        hex += kHex[b & 0x0F];
    }
    reply.body["hex"] = hex;
    return reply;
}

namespace
{
/// memory-series' limits (PLAN #122 S1): ranges per call, bytes per row, rows and bytes per answer, frames listed
constexpr size_t kSeriesMaxRanges = 16;
constexpr uint64_t kSeriesMaxRowBytes = 65536;
constexpr uint64_t kSeriesDefaultRows = 1000;
constexpr uint64_t kSeriesMaxRows = 100000;
constexpr uint64_t kSeriesDefaultBytes = uint64_t(1) << 20;
constexpr uint64_t kSeriesMaxBytes = uint64_t(16) << 20;
constexpr size_t kSeriesMaxFrameList = 100000;

/// One range as asked: a space name ("cpu" when absent), an offset and a length, still as text
struct SeriesRangeText
{
    std::string space = "cpu";
    std::string offset;
    std::string length;
};

/// `ranges`: "[space:]offset:length" items separated by commas, semicolons or spaces (space cpu when absent), or a
/// JSON array of such strings or of {space, address | offset, page, length} objects. Empty: all good; otherwise the
/// 400 text
std::string ParseSeriesRanges(const std::string& text, std::vector<SeriesRangeText>& out)
{
    static const std::string kForm =
        "ranges: \"[space:]offset:length\" items (space cpu when absent: Z80 addresses; ram, ramN or a memory's name), "
        "e.g. \"0x5B00:32, ram7:0x1800:768\", or a JSON array of {space, address | offset, page, length}";
    auto fromItem = [&](const std::string& item) -> std::string {
        std::vector<std::string> parts;
        size_t start = 0;
        for (size_t colon = item.find(':'); colon != std::string::npos; colon = item.find(':', start))
        {
            parts.push_back(item.substr(start, colon - start));
            start = colon + 1;
        }
        parts.push_back(item.substr(start));
        SeriesRangeText r;
        if (parts.size() == 2)
        {
            r.offset = parts[0];
            r.length = parts[1];
        }
        else if (parts.size() == 3)
        {
            r.space = parts[0];
            r.offset = parts[1];
            r.length = parts[2];
        }
        else
            return "Invalid range '" + item + "': " + kForm;
        out.push_back(std::move(r));
        return "";
    };
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && text[first] == '[')
    {
        StateNode list;
        std::string error;
        if (!StateNodeFromJsonText(text, list, &error) || !list.isArray())
            return "Invalid ranges: " + kForm + (error.empty() ? std::string() : " (" + error + ")");
        auto scalar = [](const StateNode* n) -> std::optional<std::string> {
            if (!n || n->kind == StateNode::Kind::Null)
                return std::nullopt;
            if (n->kind == StateNode::Kind::String)
                return n->s;
            if (n->kind == StateNode::Kind::Int)
                return n->i < 0 ? std::string("-") : std::to_string(n->i);
            return std::string("?");
        };
        for (const StateNode& item : list.items)
        {
            if (item.kind == StateNode::Kind::String)
            {
                if (std::string err = fromItem(item.s); !err.empty())
                    return err;
                continue;
            }
            if (!item.isObject())
                return "Invalid ranges: " + kForm;
            SeriesRangeText r;
            const std::optional<std::string> space = scalar(item.find("space"));
            const std::optional<std::string> page = scalar(item.find("page"));
            const std::optional<std::string> address = scalar(item.find("address"));
            const std::optional<std::string> offset = scalar(item.find("offset"));
            const std::optional<std::string> length = scalar(item.find("length"));
            const std::string where = "ranges[" + std::to_string(out.size()) + "]: ";
            if (!length || (!address && !offset) || (address && offset))
                return where + "needs length and one of address / offset";
            if (page && space)
                return where + "page names RAM page N (space ramN): give page or space";
            if (page && address)
                return where + "page takes offset (inside the page), not address";
            r.space = page ? "ram" + *page : space ? *space : "cpu";
            r.offset = address ? *address : *offset;
            r.length = *length;
            out.push_back(std::move(r));
        }
        return out.empty() ? "Invalid ranges: the list is empty" : "";
    }
    std::string item;
    for (size_t i = 0; i <= text.size(); ++i)
    {
        const char c = i < text.size() ? text[i] : ',';
        if (c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\n' || c == '\r')
        {
            if (!item.empty())
            {
                if (std::string err = fromItem(item); !err.empty())
                    return err;
                item.clear();
            }
            continue;
        }
        item += c;
    }
    return out.empty() ? "Invalid ranges: " + kForm : "";
}

/// Bytes as the reply carries them: base64, hex or a list of numbers
StateNode BytesNode(const uint8_t* data, size_t n, const std::string& format)
{
    if (format == "values")
    {
        StateNode list = StateNode::Array();
        for (size_t i = 0; i < n; ++i)
            list.push(static_cast<unsigned>(data[i]));
        return list;
    }
    if (format == "hex")
    {
        static const char kHex[] = "0123456789ABCDEF";
        std::string hex;
        hex.reserve(n * 2);
        for (size_t i = 0; i < n; ++i)
        {
            hex += kHex[data[i] >> 4];
            hex += kHex[data[i] & 0x0F];
        }
        return StateNode(hex);
    }
    return StateNode(Screenshotter::Base64Encode(std::vector<uint8_t>(data, data + n)));
}

/// The 6912 bytes of a ZX screen (bitmap then attributes) as a 256 x 192 RGBA picture in @p palette (FLASH as
/// not inverted)
std::vector<uint8_t> DecodeZxScreen(const std::vector<uint8_t>& screen, const uint32_t palette[16])
{
    std::vector<uint8_t> rgba(size_t(256) * 192 * 4);
    for (uint32_t y = 0; y < 192; ++y)
        for (uint32_t col = 0; col < 32; ++col)
        {
            const uint8_t bits = screen[((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2) | col];
            const uint8_t attr = screen[6144 + (y >> 3) * 32 + col];
            const uint32_t bright = (attr & 0x40) ? 8 : 0;
            const uint32_t ink = palette[(attr & 7) + bright];
            const uint32_t paper = palette[((attr >> 3) & 7) + bright];
            for (uint32_t b = 0; b < 8; ++b)
            {
                const uint32_t c = (bits & (0x80 >> b)) ? ink : paper;
                uint8_t* px = &rgba[(size_t(y) * 256 + col * 8 + b) * 4];
                px[0] = static_cast<uint8_t>(c & 0xFF);
                px[1] = static_cast<uint8_t>((c >> 8) & 0xFF);
                px[2] = static_cast<uint8_t>((c >> 16) & 0xFF);
                px[3] = 0xFF;
            }
        }
    return rgba;
}
}  // namespace

TTDReply TTDControlBackend::MemorySeries(const TTDRequest& request)
{
    const std::string* rangesText = Option(request, "ranges");
    if (!rangesText)
        return Fail(TTDControlError::BadRequest,
                    "memory-series needs ranges (\"[space:]offset:length\", e.g. \"0x5B00:32, ram7:0x1800:768\"); "
                    "frames: from_frame / to_frame / step (default: the whole history) or frames");
    std::vector<SeriesRangeText> asked;
    if (std::string err = ParseSeriesRanges(*rangesText, asked); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    if (asked.size() > kSeriesMaxRanges)
        return Fail(TTDControlError::BadRequest, "ranges: at most " + std::to_string(kSeriesMaxRanges) + " per call (" +
                                                     std::to_string(asked.size()) + " given)");

    TTDSeriesQuery query;
    const std::string* fromText = Option(request, "from_frame");
    const std::string* toText = Option(request, "to_frame");
    const std::string* stepText = Option(request, "step");
    const std::string* listText = Option(request, "frames");
    if (listText && (fromText || toText || stepText))
        return Fail(TTDControlError::BadRequest, "frames lists the frames: it takes no from_frame, to_frame or step");
    if (listText)
    {
        std::string item;
        for (size_t i = 0; i <= listText->size(); ++i)
        {
            const char c = i < listText->size() ? (*listText)[i] : ',';
            if (c == ',' || c == ' ' || c == ';' || c == '[' || c == ']')
            {
                if (item.empty())
                    continue;
                uint64_t f = 0;
                if (!ParseU64(item, f))
                    return Fail(TTDControlError::BadRequest, "Invalid frames: '" + item + "' is not a frame number");
                if (!query.frames.empty() && f <= query.frames.back())
                    return Fail(TTDControlError::BadRequest, "frames: list them in ascending order, each once");
                if (query.frames.size() == kSeriesMaxFrameList)
                    return Fail(TTDControlError::BadRequest, "frames: at most " + std::to_string(kSeriesMaxFrameList) +
                                                                 " listed (use from_frame / to_frame / step)");
                query.frames.push_back(f);
                item.clear();
                continue;
            }
            item += c;
        }
        if (query.frames.empty())
            return Fail(TTDControlError::BadRequest, "frames: the list is empty");
    }
    else
    {
        query.fromStart = !fromText;
        query.toEnd = !toText;
        if (fromText && !ParseU64(*fromText, query.fromFrame))
            return Fail(TTDControlError::BadRequest, "Invalid from_frame: '" + *fromText + "'");
        if (toText && !ParseU64(*toText, query.toFrame))
            return Fail(TTDControlError::BadRequest, "Invalid to_frame: '" + *toText + "'");
        if (stepText && (!ParseU64(*stepText, query.step) || query.step == 0))
            return Fail(TTDControlError::BadRequest, "Invalid step: '" + *stepText + "' (frames between rows, at least 1)");
        if (fromText && toText && query.fromFrame > query.toFrame)
            return Fail(TTDControlError::BadRequest, "from_frame is after to_frame");
    }
    if (std::string err = FlagOption(request, "changes_only", query.changesOnly); !err.empty())
        return Fail(TTDControlError::BadRequest, err);
    std::string format = "base64";
    if (const std::string* t = Option(request, "format"))
    {
        format = *t;
        std::transform(format.begin(), format.end(), format.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (format != "base64" && format != "hex" && format != "values")
            return Fail(TTDControlError::BadRequest, "Invalid format: '" + *t + "' (base64, hex or values)");
    }
    uint64_t rows = kSeriesDefaultRows;
    if (const std::string* t = Option(request, "limit"); t && (!ParseUpTo(*t, kSeriesMaxRows, rows) || rows == 0))
        return Fail(TTDControlError::BadRequest, "Invalid limit: rows 1.." + std::to_string(kSeriesMaxRows));
    uint64_t bytes = kSeriesDefaultBytes;
    if (const std::string* t = Option(request, "max_bytes"); t && (!ParseUpTo(*t, kSeriesMaxBytes, bytes) || bytes == 0))
        return Fail(TTDControlError::BadRequest, "Invalid max_bytes: 1.." + std::to_string(kSeriesMaxBytes) +
                                                     " (bytes of rows per answer, before encoding)");
    query.maxRows = static_cast<size_t>(rows);
    query.maxBytes = static_cast<size_t>(bytes);

    // The ranges' memories, named as memory-at names them: read from the engine inside one read of the session
    const TimeTravelEngine& engine = _manager->GetEngine();
    uint64_t rowBytes = 0;
    StateNode rangesNode = StateNode::Array();
    auto resolveRanges = [&]() -> std::optional<TTDReply> {
        for (size_t i = 0; i < asked.size(); ++i)
        {
            const SeriesRangeText& a = asked[i];
            const std::string where = "ranges[" + std::to_string(i) + "] (" + a.space + ":" + a.offset + ":" + a.length + "): ";
            uint64_t offset = 0;
            uint64_t length = 0;
            if (!ParseUpTo(a.offset, 0xFFFFFFFFull, offset))
                return Fail(TTDControlError::BadRequest, where + "invalid offset '" + a.offset + "'");
            if (!ParseUpTo(a.length, kSeriesMaxRowBytes, length) || length == 0)
                return Fail(TTDControlError::BadRequest, where + "invalid length '" + a.length + "' (1.." +
                                                             std::to_string(kSeriesMaxRowBytes) + ")");
            std::string lower = a.space;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            TTDSeriesRange range;
            range.length = static_cast<uint32_t>(length);
            StateNode node = StateNode::Object();
            if (lower == "cpu")
            {
                if (offset + length > 0x10000)
                    return Fail(TTDControlError::BadRequest,
                                where + "space cpu: Z80 addresses end at 0xFFFF (offset + length at most 65536)");
                range.cpu = true;
                range.offset = offset;
                node["space"] = "cpu";
            }
            else
            {
                uint32_t region = 0;
                uint32_t base = 0;
                size_t index = 0;
                // Only the name is checked here (against the newest checkpoint): the frames are the series' own check
                if (std::optional<TTDReply> refused = ResolveRegionAt(a.space, UINT64_MAX, region, base, index))
                    return Fail(refused->error, where + refused->message);
                const TTDRegionDesc& desc = engine.Regions()[region];
                if (base + offset + length > desc.bytes)
                    return Fail(TTDControlError::BadRequest,
                                where + "past the end of " + desc.name + " (" + std::to_string(desc.bytes) + " bytes)");
                range.region = region;
                range.offset = base + offset;
                node["space"] = desc.name;
            }
            node["offset"] = range.offset;
            node["length"] = length;
            rangesNode.push(node);
            rowBytes += length;
            query.ranges.push_back(range);
        }
        return std::nullopt;
    };
    std::optional<TTDReply> refusedRange;
    _manager->ReadSession([&] { refusedRange = resolveRanges(); });
    if (refusedRange)
        return *refusedRange;
    if (rowBytes > kSeriesMaxRowBytes)
        return Fail(TTDControlError::BadRequest, "ranges: " + std::to_string(rowBytes) + " bytes per frame; at most " +
                                                     std::to_string(kSeriesMaxRowBytes) + " (split the call)");
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    // A restore moves the machine for a while (put back after), and a recording that runs pauses for it, as for
    // frames the store cannot give while it records (D8): a running machine is parked first. Reads from the store
    // alone leave it running, and recording
    if (_manager->MemorySeriesRestores(query))
        PauseAndConfirm();
    const TTDSeriesResult r = _manager->ReadMemorySeries(query);
    if (!r.ok)
    {
        const bool asking = r.error.find("outside the history") != std::string::npos ||
                            r.error.find("no recorded") != std::string::npos;
        return Fail(r.notRecorded ? TTDControlError::NotFound
                    : asking      ? TTDControlError::BadRequest
                                  : TTDControlError::Conflict,
                    "memory-series: " + r.error);
    }

    TTDReply reply;
    reply.body["ranges"] = rangesNode;
    reply.body["format"] = format;
    reply.body["first_frame"] = r.firstFrame;
    reply.body["last_frame"] = r.lastFrame;
    if (query.frames.empty())
    {
        reply.body["from_frame"] = query.fromStart ? r.firstFrame : query.fromFrame;
        reply.body["to_frame"] = query.toEnd ? r.lastFrame : query.toFrame;
        reply.body["step"] = query.step;
    }
    else
        reply.body["frames_asked"] = static_cast<uint64_t>(query.frames.size());
    reply.body["changes_only"] = query.changesOnly;
    reply.body["moment"] = "frame_start";
    reply.body["moment_text"] = "each row: the start of its frame, before its first instruction (memory-at at that "
                                "frame); at_tinframe: where the CPU stood, just past the instruction that crossed the "
                                "frame boundary";
    StateNode list = StateNode::Array();
    for (const TTDSeriesRow& row : r.rows)
    {
        StateNode node = StateNode::Object();
        node["frame"] = row.frame;
        node["exact"] = row.atFrame == row.frame;
        if (row.atFrame != row.frame)
            node["at_frame"] = row.atFrame;
        node["at_tinframe"] = static_cast<uint64_t>(row.atTinframe);
        if (query.changesOnly && row.changed)
        {
            StateNode changed = StateNode::Array();
            for (size_t i = 0; i < query.ranges.size() && i < 32; ++i)
                if (row.changed & (1u << i))
                    changed.push(static_cast<uint64_t>(i));
            node["changed"] = changed;
        }
        StateNode data = StateNode::Array();
        size_t pos = 0;
        for (const TTDSeriesRange& range : query.ranges)
        {
            data.push(BytesNode(row.bytes.data() + pos, range.length, format));
            pos += range.length;
        }
        node["data"] = data;
        list.push(node);
    }
    reply.body["rows"] = list;
    reply.body["row_count"] = static_cast<uint64_t>(r.rows.size());
    reply.body["frames_read"] = r.framesRead;
    reply.body["pieces_decoded"] = r.piecesDecoded;
    reply.body["restored_frames"] = r.restoredFrames;
    reply.body["truncated"] = r.truncated;
    if (r.truncated)
        reply.body["next_from_frame"] = r.nextFrame;
    if (r.cancelled)
        reply.body["cancelled"] = true;
    StateNode limits = StateNode::Object();
    limits["limit"] = rows;
    limits["max_bytes"] = bytes;
    limits["bytes_per_row"] = rowBytes;
    reply.body["limits"] = limits;
    return reply;
}

namespace
{
StateNode WatchNode(const TTDWatch& w)
{
    StateNode node = StateNode::Object();
    node["name"] = w.name;
    node["space"] = w.space;
    node["address"] = static_cast<uint64_t>(w.address);
    node["page"] = w.page >= 0 ? StateNode(static_cast<int64_t>(w.page)) : StateNode();
    node["size"] = static_cast<uint64_t>(w.size);
    node["signed"] = w.isSigned;
    node["format"] = TTDWatchFormatName(w.format);
    node["view"] = TTDWatchViewName(w.view);
    node["range"] = w.SeriesRange();
    return node;
}

/// The fields of a watch from @p field (a name -> its text or nullptr), over @p watch: only those given change.
/// Empty: all good; otherwise the 400 text
template <typename Field>
std::string WatchFromFields(Field field, TTDWatch& watch)
{
    if (const std::string* t = field("space"))
    {
        std::string space = *t;
        std::transform(space.begin(), space.end(), space.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // "ram7": the memory and its page in one word
        size_t digits = space.size();
        while (digits > 0 && std::isdigit(static_cast<unsigned char>(space[digits - 1])))
            --digits;
        if (digits > 0 && digits < space.size() && space != "cpu")
        {
            uint64_t page = 0;
            if (!ParseUpTo(space.substr(digits), 255, page))
                return "Invalid space: '" + *t + "' (cpu, or a memory's name with its page: ram7)";
            watch.page = static_cast<int>(page);
            space.resize(digits);
        }
        else if (space == "cpu")
            watch.page = -1;
        watch.space = space;
    }
    for (const char* name : {"address", "offset"})
        if (const std::string* t = field(name))
        {
            uint64_t address = 0;
            if (!ParseUpTo(*t, 0xFFFFFF, address))
                return std::string("Invalid ") + name + ": '" + *t + "' (decimal, or hex as 0x.., #.. or $..)";
            watch.address = static_cast<uint32_t>(address);
        }
    if (const std::string* t = field("page"))
    {
        uint64_t page = 0;
        if (t->empty() || *t == "none" || *t == "-1")
            watch.page = -1;
        else if (!ParseUpTo(*t, 255, page))
            return "Invalid page: '" + *t + "' (0..255, or none)";
        else
            watch.page = static_cast<int>(page);
    }
    if (const std::string* t = field("size"))
    {
        uint64_t size = 0;
        if (!ParseUpTo(*t, 2, size) || size == 0)
            return "Invalid size: '" + *t + "' (1: a byte, 2: a word)";
        watch.size = static_cast<uint8_t>(size);
    }
    if (const std::string* t = field("signed"); t && !ParseBool(*t, watch.isSigned))
        return "signed must be true or false";
    if (const std::string* t = field("format"); t && !ParseTTDWatchFormat(*t, watch.format))
        return "Invalid format: '" + *t + "' (dec, hex or bin)";
    if (const std::string* t = field("view"); t && !ParseTTDWatchView(*t, watch.view))
        return "Invalid view: '" + *t + "' (values or graph)";
    return {};
}

/// `list`: a JSON array of watch objects {name, space, address | offset, page, size, signed, format, view}
std::string WatchesFromJson(const std::string& text, std::vector<TTDWatch>& out)
{
    StateNode list;
    std::string error;
    if (!StateNodeFromJsonText(text, list, &error) || !list.isArray())
        return "Invalid list: expected a JSON array of watch objects" + (error.empty() ? std::string() : " (" + error + ")");
    for (const StateNode& item : list.items)
    {
        const std::string where = "list[" + std::to_string(out.size()) + "]: ";
        if (!item.isObject())
            return where + "every entry is an object such as {\"name\": \"lives\", \"address\": \"0x5C3A\"}";
        std::deque<std::string> texts;
        auto field = [&](const char* name) -> const std::string* {
            const StateNode* n = item.find(name);
            if (!n || n->kind == StateNode::Kind::Null)
                return nullptr;
            texts.push_back(n->kind == StateNode::Kind::String ? n->s
                            : n->kind == StateNode::Kind::Int  ? std::to_string(n->i)
                            : n->kind == StateNode::Kind::Bool ? std::string(n->b ? "true" : "false")
                                                               : std::to_string(static_cast<int64_t>(n->d)));
            return &texts.back();
        };
        TTDWatch watch;
        const std::string* name = field("name");
        if (!name || (!field("address") && !field("offset")))
            return where + "a watch needs name and address";
        watch.name = *name;
        if (std::string err = WatchFromFields(field, watch); !err.empty())
            return where + err;
        out.push_back(std::move(watch));
    }
    return {};
}
}  // namespace

TTDReply TTDControlBackend::Watches(const TTDRequest& request)
{
    std::string action = "list";
    if (const std::string* a = Option(request, "action"))
    {
        action = *a;
        std::transform(action.begin(), action.end(), action.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    }
    static const std::set<std::string> actions = {"list", "set", "add", "update", "remove", "move", "clear"};
    if (!actions.count(action))
        return Fail(TTDControlError::BadRequest,
                    "Invalid action: '" + action + "' (list, set, add, update, remove, move or clear)");
    auto field = [&](const char* name) { return Option(request, name); };
    std::vector<TTDWatch> list = _manager->Watches();
    const std::string* name = Option(request, "name");
    std::optional<size_t> at;
    if (action == "update" || action == "remove" || action == "move")
    {
        if (!name)
            return Fail(TTDControlError::BadRequest, "watches " + action + " needs name");
        at = FindTTDWatch(list, *name);
        if (!at)
            return Fail(TTDControlError::NotFound, "no watch is named '" + *name + "'");
    }
    // Where an added or moved watch goes: 0 is the first; absent or past the end: the last
    size_t position = list.size();
    if (const std::string* p = Option(request, "position"))
    {
        uint64_t value = 0;
        if (!ParseU64(*p, value))
            return Fail(TTDControlError::BadRequest, "Invalid position: '" + *p + "' (0 is the first)");
        position = static_cast<size_t>(std::min<uint64_t>(value, list.size()));
    }
    else if (action == "move")
        return Fail(TTDControlError::BadRequest, "watches move needs position (0 is the first)");

    std::string done;
    if (action == "set")
    {
        const std::string* text = Option(request, "list");
        if (!text)
            return Fail(TTDControlError::BadRequest,
                        "watches set needs list: a JSON array of {name, space, address, page, size, signed, format, "
                        "view}");
        std::vector<TTDWatch> replaced;
        if (std::string err = WatchesFromJson(*text, replaced); !err.empty())
            return Fail(TTDControlError::BadRequest, err);
        list = std::move(replaced);
        done = "set";
    }
    else if (action == "clear")
    {
        list.clear();
        done = "cleared";
    }
    else if (action == "add")
    {
        if (!name || (!Option(request, "address") && !Option(request, "space")))
            return Fail(TTDControlError::BadRequest,
                        "watches add needs name and address (space cpu, size 1, unsigned, dec, values by default)");
        if (FindTTDWatch(list, *name))
            return Fail(TTDControlError::Conflict, "a watch is already named '" + *name + "'");
        if (list.size() >= kTTDMaxWatches)
            return Fail(TTDControlError::Conflict, "at most " + std::to_string(kTTDMaxWatches) +
                                                       " watches (one memory-series call reads them all): remove one");
        TTDWatch watch;
        watch.name = *name;
        if (std::string err = WatchFromFields(field, watch); !err.empty())
            return Fail(TTDControlError::BadRequest, err);
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(position), std::move(watch));
        done = "added '" + *name + "'";
    }
    else if (action == "update")
    {
        TTDWatch& watch = list[*at];
        if (const std::string* renamed = Option(request, "new_name"))
        {
            if (*renamed != watch.name && FindTTDWatch(list, *renamed))
                return Fail(TTDControlError::Conflict, "a watch is already named '" + *renamed + "'");
            watch.name = *renamed;
        }
        if (std::string err = WatchFromFields(field, watch); !err.empty())
            return Fail(TTDControlError::BadRequest, err);
        done = "updated '" + watch.name + "'";
    }
    else if (action == "remove")
    {
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(*at));
        done = "removed '" + *name + "'";
    }
    else if (action == "move")
    {
        TTDWatch moved = list[*at];
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(*at));
        position = std::min(position, list.size());
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(position), std::move(moved));
        done = "moved '" + *name + "' to " + std::to_string(position);
    }
    if (action != "list")
    {
        std::string error;
        if (!_manager->SetWatches(list, error))
            return Fail(TTDControlError::BadRequest, error);
        list = _manager->Watches();
    }

    TTDReply reply;
    StateNode nodes = StateNode::Array();
    std::string text;
    for (size_t i = 0; i < list.size(); ++i)
    {
        const TTDWatch& w = list[i];
        nodes.push(WatchNode(w));
        text += std::to_string(i) + ". " + w.name + "  " + w.SeriesRange() + (w.isSigned ? " signed" : "") + " " +
                TTDWatchFormatName(w.format) + " " + TTDWatchViewName(w.view) + "\n";
    }
    if (list.empty())
        text = "No watches\n";
    if (!done.empty())
        text = "Watches " + done + "\n" + text;
    reply.body["watches"] = nodes;
    reply.body["count"] = static_cast<uint64_t>(list.size());
    reply.body["max"] = static_cast<uint64_t>(kTTDMaxWatches);
    reply.body["revision"] = _manager->PublishedWatches().revision;
    reply.body["text"] = text;
    reply.created = action == "add";
    return reply;
}

TTDReply TTDControlBackend::ScreenAt(const TTDRequest& request)
{
    const std::string* frameText = Option(request, "frame");
    uint64_t frame = 0;
    if (!frameText)
        return Fail(TTDControlError::BadRequest,
                    "screen-at needs frame (which: shown, normal or shadow; format: png, bitmap, attributes or raw)");
    if (!ParseU64(*frameText, frame))
        return Fail(TTDControlError::BadRequest, "Invalid frame: '" + *frameText + "'");
    auto word = [&](const char* name, const char* fallback, std::initializer_list<const char*> allowed,
                    std::string& out) -> std::string {
        out = fallback;
        if (const std::string* t = Option(request, name))
        {
            out = *t;
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        }
        std::string names;
        for (const char* a : allowed)
        {
            if (out == a)
                return "";
            names += (names.empty() ? "" : ", ") + std::string(a);
        }
        return std::string("Invalid ") + name + ": '" + out + "' (" + names + ")";
    };
    std::string which, format, area, encoding;
    for (const std::string& err : {word("which", "shown", {"shown", "normal", "shadow"}, which),
                                   word("format", "png", {"png", "bitmap", "attributes", "raw"}, format),
                                   word("area", "full", {"full", "screen"}, area),
                                   word("encoding", "base64", {"base64", "hex"}, encoding)})
        if (!err.empty())
            return Fail(TTDControlError::BadRequest, err);
    if (Option(request, "area") && !(which == "shown" && format == "png"))
        return Fail(TTDControlError::BadRequest, "area cuts the shown picture (which shown, format png); a screen's "
                                                 "own picture is its 256 x 192 pixels");
    if (Option(request, "encoding") && format == "png")
        return Fail(TTDControlError::BadRequest, "encoding is for the bytes (format bitmap, attributes or raw); png is base64");
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    // The replay puts the machine back exactly where it stood. A recording pauses for it (D8), so its machine stays
    // parked; otherwise (a machine playing the history, running after a stopped recording) the CPU is held for the
    // replay only and the machine goes on: a filmstrip fills while the history plays
    std::optional<Emulator::CpuHold> hold;
    if (_manager->GetState() == TTDSessionState::Recording)
        PauseAndConfirm();
    else if (Emulator* emulator = _context ? _context->pEmulator : nullptr; emulator && !OnMachineThread())
        hold.emplace(*emulator, "ttd screen-at");
    const TTDScreenAtResult r = _manager->ReadScreenAt(frame);
    hold.reset();
    if (!r.ok)
    {
        const bool asking = r.error.find("no recorded") != std::string::npos ||
                            r.error.find("has not ended") != std::string::npos;
        return Fail(r.barrier ? TTDControlError::Conflict
                    : asking  ? TTDControlError::BadRequest
                              : TTDControlError::Internal,
                    "screen-at: " + r.error);
    }
    if (which == "shadow" && !r.shadowCapable)
        return Fail(TTDControlError::BadRequest, "screen-at: this machine has one screen (RAM page 5): which shadow needs "
                                                 "a 128K-class machine");

    TTDReply reply;
    reply.body["frame"] = frame;
    reply.body["which"] = which;
    reply.body["format"] = format;
    reply.body["shadow_capable"] = r.shadowCapable;
    reply.body["border"] = static_cast<unsigned>(r.border);
    auto shownNode = [](uint8_t screen, uint16_t page, uint8_t p7FFD) {
        StateNode n = StateNode::Object();
        n["screen"] = screen ? "shadow" : "normal";
        n["page"] = static_cast<unsigned>(page);
        n["p7ffd"] = static_cast<unsigned>(p7FFD);
        return n;
    };
    StateNode shown = StateNode::Object();
    shown["at_start"] = shownNode(r.shownAtStart, r.pageAtStart, r.p7FFDAtStart);
    shown["at_end"] = shownNode(r.shownAtEnd, r.pageAtEnd, r.p7FFDAtEnd);
    shown["changed_during_frame"] = r.shownAtStart != r.shownAtEnd || !r.flips.empty();
    StateNode flips = StateNode::Array();
    for (const auto& [tin, screen] : r.flips)
    {
        StateNode f = StateNode::Object();
        f["tinframe"] = static_cast<uint64_t>(tin);
        f["screen"] = screen ? "shadow" : "normal";
        flips.push(f);
    }
    shown["flips"] = flips;
    shown["flip_samples"] = static_cast<uint64_t>(TimeTravelController::kScreenAtSamples);
    reply.body["shown"] = shown;

    if (format == "png" && which == "shown")
    {
        ScreenshotOptions options;
        options.area = area == "screen" ? ScreenshotArea::Screen : ScreenshotArea::Full;
        const ScreenshotResult shot = Screenshotter::Render(*r.picture, options);
        if (!shot.ok)
            return Fail(TTDControlError::Internal, "screen-at: " + shot.errorMessage);
        reply.body["area"] = area;
        reply.body["width"] = static_cast<unsigned>(shot.width);
        reply.body["height"] = static_cast<unsigned>(shot.height);
        reply.body["mime"] = "image/png";
        reply.body["size"] = static_cast<uint64_t>(shot.bytes.size());
        reply.body["data"] = Screenshotter::Base64Encode(shot.bytes);
        reply.body["moment_text"] = "the final picture of frame " + std::to_string(frame) +
                                    ": what the beam drew from its start to its end";
        return reply;
    }
    // A screen's bytes at the frame's end: the one shown then, or the one named
    const bool shadow = which == "shadow" || (which == "shown" && r.shownAtEnd == 1);
    const std::vector<uint8_t>& bytes = shadow ? r.shadow : r.normal;
    if (bytes.size() != 6912)
        return Fail(TTDControlError::Internal, "screen-at: the screen's RAM page could not be read");
    reply.body["screen"] = shadow ? "shadow" : "normal";
    reply.body["page"] = static_cast<unsigned>(shadow ? 7 : 5);
    reply.body["moment_text"] = "RAM page " + std::to_string(shadow ? 7 : 5) + " at the end of frame " +
                                std::to_string(frame) + " (the start of frame " + std::to_string(frame + 1) + ")";
    if (format == "png")
    {
        uint32_t palette[16] = {};
        if (_context && _context->pScreen)
            _context->pScreen->GetRGBAPalette16(palette);
        const std::vector<uint8_t> rgba = DecodeZxScreen(bytes, palette);
        std::vector<uint8_t> png;
        if (lodepng::encode(png, rgba.data(), 256, 192) != 0 || png.empty())
            return Fail(TTDControlError::Internal, "screen-at: the PNG encoder failed");
        reply.body["width"] = 256u;
        reply.body["height"] = 192u;
        reply.body["mime"] = "image/png";
        reply.body["size"] = static_cast<uint64_t>(png.size());
        reply.body["data"] = Screenshotter::Base64Encode(png);
        return reply;
    }
    const size_t from = format == "attributes" ? 6144 : 0;
    const size_t n = format == "bitmap" ? 6144 : format == "attributes" ? 768 : 6912;
    reply.body["offset"] = static_cast<uint64_t>(from);
    reply.body["length"] = static_cast<uint64_t>(n);
    reply.body["encoding"] = encoding;
    reply.body["data"] = BytesNode(bytes.data() + from, n, encoding);
    return reply;
}

TTDReply TTDControlBackend::MemoryDiff(const TTDRequest& request)
{
    const std::string* space = Option(request, "space");
    const std::string* fromText = Option(request, "from_frame");
    const std::string* toText = Option(request, "to_frame");
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    uint64_t limit = 100;
    if (!space || !fromText || !toText)
        return Fail(TTDControlError::BadRequest, "memory-diff needs space, from_frame and to_frame (limit optional)");
    if (!ParseU64(*fromText, fromFrame) || !ParseU64(*toText, toFrame))
        return Fail(TTDControlError::BadRequest, "from_frame and to_frame are frame numbers");
    if (const std::string* t = Option(request, "limit"); t && (!ParseU64(*t, limit) || limit == 0))
        return Fail(TTDControlError::BadRequest, "Invalid limit: '" + *t + "' (expected integer >= 1)");
    if (TTDReply refusal; RefuseWhileRecording(refusal, true))
        return refusal;
    // Two frame starts from the store: a running machine goes on, and so does a recording (RQ-2). A recording that
    // cannot be read as it is pauses for browsing (D8): the machine is parked first and stays parked
    const uint64_t loFrame = std::min(fromFrame, toFrame);
    const uint64_t hiFrame = std::max(fromFrame, toFrame);
    if (_manager->StoredFramesPauseRecording(loFrame, hiFrame))
        PauseAndConfirm();
    TTDReply reply;
    _manager->ReadStoredFrames(loFrame, hiFrame, /*insideFrame=*/false,
                               [&] { reply = MemoryDiffStored(*space, fromFrame, toFrame, limit); });
    return reply;
}

TTDReply TTDControlBackend::MemoryDiffStored(const std::string& space, uint64_t fromFrame, uint64_t toFrame,
                                               uint64_t limit)
{
    uint32_t region = 0;
    uint32_t base = 0;
    size_t fromIndex = 0;
    size_t toIndex = 0;
    if (std::optional<TTDReply> refused = ResolveRegionAt(space, fromFrame, region, base, fromIndex))
        return *refused;
    if (std::optional<TTDReply> refused = ResolveRegionAt(space, toFrame, region, base, toIndex))
        return *refused;
    const TimeTravelEngine& engine = _manager->GetEngine();
    const TTDRegionDesc& desc = engine.Regions()[region];
    // "ramN" compares that page only; any other name the whole memory
    const uint64_t first = base;
    const uint64_t end = base ? std::min<uint64_t>(base + 0x4000, desc.bytes) : desc.bytes;

    // Pieces whose stored versions differ, then their bytes
    std::vector<uint32_t> candidates;
    for (uint32_t p = static_cast<uint32_t>(first / kTTDPieceSize); p < (end + kTTDPieceSize - 1) / kTTDPieceSize; ++p)
        if (engine.VersionAt(fromIndex, region, p) != engine.VersionAt(toIndex, region, p))
            candidates.push_back(p);
    TTDReply reply;
    reply.body["space"] = desc.name;
    reply.body["from_frame"] = fromFrame;
    reply.body["to_frame"] = toFrame;
    reply.body["at_from"] = engine.Checkpoint(fromIndex)->position.frame;
    reply.body["at_to"] = engine.Checkpoint(toIndex)->position.frame;
    uint64_t changed = 0;
    bool truncated = false;
    StateNode ranges = StateNode::Array();
    if (!candidates.empty())
    {
        std::vector<uint8_t> before(size_t(desc.pieces) * kTTDPieceSize);
        std::vector<uint8_t> after(before.size());
        const TTDRestoreResult a = engine.RestoreRegion(fromIndex, region, before.data());
        const TTDRestoreResult b = engine.RestoreRegion(toIndex, region, after.data());
        if (!a.Ok() || !b.Ok())
            return Fail(TTDControlError::Internal, desc.name + ": " + (a.Ok() ? b.message : a.message));
        uint64_t runStart = 0;
        uint64_t runLength = 0;
        auto close = [&]() {
            if (!runLength)
                return;
            if (ranges.items.size() < limit)
            {
                StateNode range = StateNode::Object();
                range["offset"] = runStart - base;
                range["length"] = runLength;
                ranges.push(range);
            }
            else
                truncated = true;
            runLength = 0;
        };
        uint32_t previous = UINT32_MAX;
        for (uint32_t p : candidates)
        {
            if (previous != UINT32_MAX && p != previous + 1)
                close();
            previous = p;
            const uint64_t lo = std::max<uint64_t>(uint64_t(p) * kTTDPieceSize, first);
            const uint64_t hi = std::min<uint64_t>(uint64_t(p + 1) * kTTDPieceSize, end);
            for (uint64_t i = lo; i < hi; ++i)
            {
                if (before[i] == after[i])
                {
                    close();
                    continue;
                }
                ++changed;
                if (!runLength)
                    runStart = i;
                ++runLength;
            }
        }
        close();
    }
    reply.body["changed_bytes"] = changed;
    reply.body["ranges"] = ranges;
    reply.body["truncated"] = truncated;
    return reply;
}

/// endregion </Memory at a checkpoint>

}  // namespace ttd
