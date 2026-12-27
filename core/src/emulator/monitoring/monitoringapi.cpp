#include "emulator/monitoring/monitoringapi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>

#include "3rdparty/message-center/messagecenter.h"
#include "debugger/timeline/twintimeline.h"
#include "common/processstats.h"
#include "debugger/analyzers/analysis/analysisjobs.h"
#include "debugger/analyzers/analyzermanager.h"
#include "debugger/analyzers/aylog/ayloganalyzer.h"
#include "debugger/analyzers/coverage/coverageanalyzer.h"
#include "debugger/analyzers/profile/profileanalyzer.h"
#include "debugger/interrupts/irqcontrol.h"
#include "debugger/invariants/invariants.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/symbolcontrol.h"
#include "debugger/markup/memorymarkup.h"
#include "debugger/pchistory/pchistory.h"
#include "debugger/ttd/timetravelhooks.h"
#include "debugger/ttd/ttdsessiontypes.h"
#include "emulator/actions/surfacesapi.h"
#include "emulator/config.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/opcode_profiler.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/jobs/jobcontrol.h"
#include "emulator/execution/companionregistry.h"
#include "emulator/io/controllers/controllermanager.h"
#include "emulator/io/controllers/controllertypes.h"
#include "emulator/ports/deviceaccessnode.h"
#include "emulator/mainloop.h"
#include "emulator/media/mediamanager.h"
#include "emulator/memory/memory.h"
#include "emulator/memory/calltrace.h"
#include "emulator/memory/memoryaccesstracker.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/ports/portdiagrecorder.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "emulator/sound/chips/gs/gsporttrace.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/monitoring/clientstats.h"
#include "emulator/monitoring/hostdevices.h"
#include "emulator/platform.h"
#include "emulator/video/windowview.h"
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#endif

namespace monitoring
{

namespace
{
using Clock = std::chrono::steady_clock;
/// A verb that is not a topic: the groups with their ids
constexpr const char* kBreakpointGroups = "breakpoint_groups";
constexpr const char* kBreakpointHits = "breakpoint_hits";

/// Values a person reads: two decimals (and no churn of the last bits between two equal readings)
double Round2(double value)
{
    return std::round(value * 100.0) / 100.0;
}

/// region <Cache>

/// A value computed from a manager's state, kept while its key (a revision) stays and it is younger than `maxAge`:
/// a 50 Hz reader does not recount a list that did not change
struct Cached
{
    uint64_t key = 0;
    Clock::time_point at{};
    bool have = false;
    StateNode value;
};

struct Cache
{
    std::mutex mutex;
    std::map<std::string, Cached> entries;  ///< "name|instance"
    std::atomic<uint64_t> labelsGeneration{0};
    uint64_t labelsObserver = 0;
};

Cache& TheCache()
{
    static Cache* cache = new Cache();  // never destroyed: read until exit
    return *cache;
}

/// NC_LABEL_CHANGED: any label change makes every instance's `debug.labels` stale (the count is not kept per instance)
void EnsureObservers()
{
    static std::once_flag once;
    std::call_once(once, [] {
        Cache& cache = TheCache();
        cache.labelsObserver = MessageCenter::DefaultMessageCenter().AddObserver(
            NC_LABEL_CHANGED, ObserverCallbackFunc([](int, Message*) {
                TheCache().labelsGeneration.fetch_add(1, std::memory_order_relaxed);
            }));
    });
}

template <typename Compute>
StateNode CachedValue(const std::string& name, const std::string& instance, uint64_t key, double maxAgeSeconds,
                      Compute compute)
{
    Cache& cache = TheCache();
    const std::string slot = name + "|" + instance;
    const Clock::time_point now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto it = cache.entries.find(slot);
        if (it != cache.entries.end() && it->second.have && it->second.key == key &&
            std::chrono::duration<double>(now - it->second.at).count() < maxAgeSeconds)
            return it->second.value;
    }
    StateNode value = compute();  // outside the cache's lock: it may take a manager's
    std::lock_guard<std::mutex> lock(cache.mutex);
    Cached& entry = cache.entries[slot];
    entry.key = key;
    entry.at = now;
    entry.have = true;
    entry.value = value;
    return value;
}

}  // namespace

void ForgetCached(const std::string& instanceId)
{
    Cache& cache = TheCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    for (auto it = cache.entries.begin(); it != cache.entries.end();)
    {
        const size_t bar = it->first.find('|');  // "name|instance"
        const bool mine = bar != std::string::npos && it->first.compare(bar + 1, std::string::npos, instanceId) == 0;
        if (instanceId.empty() || mine)
            it = cache.entries.erase(it);
        else
            ++it;
    }
}

namespace
{
/// endregion </Cache>

/// region <The process>

StateNode HostStats()
{
    const ProcessStats stats = ProcessStatsSampler::Instance().Read();
    StateNode node = StateNode::Object();
    node["available"] = stats.sample.ok;
    node["cpu_percent"] = Round2(stats.cpuPercent);
    node["cpu_percent_host"] = Round2(stats.cpuPercentOfHost);
    node["cores"] = static_cast<int64_t>(stats.cores);
    node["rss_bytes"] = static_cast<int64_t>(stats.sample.residentBytes);
    node["peak_rss_bytes"] = static_cast<int64_t>(stats.sample.peakResidentBytes);
    node["virtual_bytes"] = static_cast<int64_t>(stats.sample.virtualBytes);
    node["threads"] = static_cast<int64_t>(stats.sample.threads);
    node["cpu_time_s"] = Round2(static_cast<double>(stats.sample.cpuTimeUs) / 1e6);
    node["uptime_s"] = static_cast<int64_t>(stats.uptimeSeconds);
    node["interval_s"] = Round2(stats.intervalSeconds);
    return node;
}

/// How the GUI window's frames reach the screen, the parts that change with the setup and never per frame (the
/// counters stay in /video/window): a topic message when the presenter turns to VRR or back, the display rate switch
/// acts or a setting changes. From the settings the window published (WindowView::Publish, at most once a second)
StateNode VideoPresent()
{
    StateNode node = StateNode::Object();
    const std::optional<WindowDisplaySettings> settings = WindowView::PublishedSettings();
    node["available"] = settings.has_value();
    if (!settings)
        return node;
    const WindowPresentStats& p = settings->present;
    node["emulator"] = settings->emulatorId;
    node["presenter"] = p.presenter;
    node["renderer"] = settings->rendererActive;  // a fall back from Vulkan to GL is a topic message
    node["present_policy"] = settings->presentPolicy;
    node["fixed_display"] = p.fixedDisplay;
    node["vrr"] = p.vrr;
    StateNode vrrSupport = StateNode::Object();
    vrrSupport["state"] = p.vrrSupport;
    vrrSupport["reason"] = p.vrrReason;
    node["vrr_support"] = vrrSupport;
    StateNode sync = StateNode::Object();
    sync["mode"] = p.sync;
    sync["reason"] = p.syncReason;
    node["sync"] = sync;
    StateNode refresh = StateNode::Object();
    refresh["min"] = Round2(p.minRefreshHz);
    refresh["max"] = Round2(p.maxRefreshHz);
    node["refresh_hz"] = refresh;
    StateNode smooth = StateNode::Object();
    smooth["setting"] = settings->smoothMotion;
    smooth["mode"] = p.smooth;
    smooth["device"] = p.smoothDevice;
    smooth["game"] = p.game;
    node["smooth"] = smooth;
    StateNode display = StateNode::Object();
    display["setting"] = settings->displayRate;
    display["state"] = p.displayState;
    display["reason"] = p.displayReason;
    display["hz"] = Round2(p.displayHz);
    display["original_hz"] = Round2(p.originalHz);
    display["machine_hz"] = Round2(p.machineHz);
    node["display"] = display;
    StateNode delay = StateNode::Object();
    delay["clamped"] = p.delayClamped;
    delay["max_ms"] = Round2(p.maxDelayMs);
    node["delay"] = delay;
    return node;
}

StateNode HostClients()
{
    StateNode node = StateNode::Object();
    for (size_t i = 0; i < static_cast<size_t>(ClientPlane::Count); i++)
    {
        const ClientPlane plane = static_cast<ClientPlane>(i);
        const ClientCounts counts = ClientStats::Instance().Read(plane);
        StateNode& entry = node[ClientPlaneName(plane)];
        entry = StateNode::Object();
        entry["connections"] = std::max<int64_t>(counts.connections, 0);
        entry["opened"] = static_cast<int64_t>(counts.opened);
        entry["requests"] = static_cast<int64_t>(counts.requests);
        entry["dropped"] = static_cast<int64_t>(counts.dropped);
    }
    // MCP calls per tool and action ("" = a call without an action argument)
    StateNode& tools = node[ClientPlaneName(ClientPlane::Mcp)]["tools"];
    tools = StateNode::Object();
    for (const auto& [tool, calls] : ClientStats::Instance().ReadToolCalls())
    {
        StateNode& entry = tools[tool];
        entry = StateNode::Object();
        entry["calls"] = static_cast<int64_t>(calls.calls);
        StateNode& actions = entry["actions"];
        actions = StateNode::Object();
        for (const auto& [action, count] : calls.actions)
            actions[action.empty() ? "(none)" : action] = static_cast<int64_t>(count);
    }
    node["companions"] = static_cast<int64_t>(companion::CompanionRegistry::Instance().List().size());
    node["instances"] = static_cast<int64_t>(EmulatorManager::GetInstance()->GetEmulatorIds().size());
    return node;
}

/// endregion </The process>

/// region <An instance>

const char* RunStateOf(Emulator& emulator)
{
    return !emulator.IsRunning() ? "stopped" : emulator.IsPaused() ? "paused" : "running";
}

StateNode EmulatorStats(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    StateNode node = StateNode::Object();
    node["state"] = RunStateOf(emulator);
    const MainLoop* loop = context->pMainLoop;
    EmulationStats stats = loop != nullptr ? loop->GetEmulationStats().Read() : EmulationStats{};
    if (emulator.IsPaused() || !emulator.IsRunning())
        stats.measuring = false;  // the last window's figures are of the run before the pause
    node["measuring"] = stats.measuring;
    node["fps"] = stats.measuring ? Round2(stats.fps) : 0.0;
    const CONFIG& config = context->config;
    node["nominal_fps"] = Round2(config.frame_duration_us > 0 ? 1e6 / config.frame_duration_us : 0.0);
    node["speed_percent"] = stats.measuring ? Round2(stats.speedPercent) : 0.0;
    StateNode& frame = node["frame_time_us"];
    frame = StateNode::Object();
    frame["avg"] = Round2(stats.frameWorkUsAvg);
    frame["max"] = Round2(stats.frameWorkUsMax);
    node["frame_budget_percent"] = Round2(stats.frameBudgetPercent);
    node["halted_percent"] = Round2(stats.haltedPercent);
    node["interrupts_per_frame"] = Round2(stats.interruptsPerFrame);
    // The machine's counters: while it runs as the meter took them at the window's end (the value changes twice a
    // second, not every frame: a topic sends it at that rate); else the plain fields (they do not move)
    const EmulatorState& state = context->emulatorState;
    node["frame"] = static_cast<int64_t>(stats.measuring ? stats.frame : state.frame_counter);
    node["t_states"] = static_cast<int64_t>(stats.measuring ? stats.tStates : state.t_states);
    node["turbo"] = static_cast<bool>(config.turbo_mode);
    StateNode& cpu = node["cpu"];
    cpu = StateNode::Object();
    cpu["mhz"] = Round2(static_cast<double>(state.current_z80_frequency) / 1e6);
    cpu["base_mhz"] = Round2(static_cast<double>(state.base_z80_frequency) / 1e6);
    cpu["multiplier"] = static_cast<int64_t>(state.current_z80_frequency_multiplier);
    cpu["host_multiplier"] = static_cast<int64_t>(state.next_z80_frequency_multiplier);
    cpu["hw_turbo_ratio"] = static_cast<int64_t>(state.hw_turbo_ratio_applied ? state.hw_turbo_ratio_applied : 1);
    return node;
}

StateNode BreakpointsSummary(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    BreakpointManager* manager = context->pDebugManager ? context->pDebugManager->GetBreakpointsManager() : nullptr;
    if (manager == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    // Recounted when the set changed or another breakpoint became the last hit (the id: an atomic, lock-free)
    const uint16_t last = manager->GetLastTriggeredBreakpointID();
    const uint64_t key = manager->Revision() * 0x10001u + last;
    return CachedValue("debug.breakpoints", emulator.GetId(), key, 2.0, [manager, last] {
        const BreakpointManager::BreakpointSummary summary = manager->GetSummary();
        StateNode node = StateNode::Object();
        node["available"] = true;
        node["total"] = static_cast<int64_t>(summary.total);
        node["active"] = static_cast<int64_t>(summary.active);
        node["inactive"] = static_cast<int64_t>(summary.total - summary.active);
        node["owned"] = static_cast<int64_t>(summary.owned);
        StateNode& kinds = node["by_kind"];
        kinds = StateNode::Object();
        kinds["memory"] = static_cast<int64_t>(summary.memory);
        kinds["exec"] = static_cast<int64_t>(summary.exec);
        kinds["read"] = static_cast<int64_t>(summary.read);
        kinds["write"] = static_cast<int64_t>(summary.write);
        kinds["port"] = static_cast<int64_t>(summary.port);
        kinds["port_in"] = static_cast<int64_t>(summary.portIn);
        kinds["port_out"] = static_cast<int64_t>(summary.portOut);
        kinds["keyboard"] = static_cast<int64_t>(summary.keyboard);
        kinds["nextreg"] = static_cast<int64_t>(summary.nextreg);
        kinds["beam"] = static_cast<int64_t>(summary.beam);
        kinds["copper"] = static_cast<int64_t>(summary.copper);
        kinds["magic"] = static_cast<int64_t>(summary.magic);
        StateNode& groups = node["groups"];
        groups = StateNode::Array();
        for (const BreakpointManager::BreakpointSummary::Group& group : summary.groups)
        {
            StateNode entry = StateNode::Object();
            entry["name"] = group.name;
            entry["total"] = static_cast<int64_t>(group.total);
            entry["active"] = static_cast<int64_t>(group.active);
            groups.push(std::move(entry));
        }
        if (last == BRK_INVALID)
            node["last_hit"] = StateNode();
        else
        {
            const BreakpointManager::BreakpointStatusInfo info = manager->GetLastTriggeredBreakpointInfo();
            StateNode hit = StateNode::Object();
            hit["id"] = static_cast<int64_t>(last);
            if (info.valid)
            {
                hit["type"] = info.type;
                hit["address"] = static_cast<int64_t>(info.address);
                hit["access"] = info.access;
                hit["group"] = info.group;
                hit["note"] = info.note;
            }
            else
                hit["removed"] = true;  // the breakpoint that stopped is gone
            node["last_hit"] = std::move(hit);
        }
        return node;
    });
}

/// Every group of the user breakpoints with its ids (the verb `breakpoint_groups`, GET .../breakpoints/groups) of
/// one CPU's manager (main, gs)
StateNode BreakpointGroups(Emulator& emulator, DebugCpuId cpu)
{
    EmulatorContext* context = emulator.GetContext();
    BreakpointManager* manager = context->pDebugManager ? context->pDebugManager->GetBreakpointsManager(cpu) : nullptr;
    StateNode node = StateNode::Object();
    node["cpu"] = DebugCpuName(cpu);
    StateNode& groups = node["groups"];
    groups = StateNode::Array();
    if (manager == nullptr)
        return node;
    for (const BreakpointManager::BreakpointSummary::Group& group : manager->GetSummary().groups)
    {
        StateNode entry = StateNode::Object();
        entry["name"] = group.name;
        entry["total"] = static_cast<int64_t>(group.total);
        entry["active"] = static_cast<int64_t>(group.active);
        StateNode& ids = entry["ids"];
        ids = StateNode::Array();
        for (uint16_t id : group.ids)
            ids.push(static_cast<int64_t>(id));
        groups.push(std::move(entry));
    }
    return node;
}

/// One breakpoint's hits (the verb `breakpoint_hits`, GET .../breakpoints/{bp}/hits; PLAN #122 V4): the counts and,
/// for a breakpoint that only counts, its per-hit record from index `from` on, at most `limit` hits. Read without
/// holding the CPU
StateNode BreakpointHits(Emulator& emulator, DebugCpuId cpu, uint16_t id, uint64_t from, uint32_t limit,
                         std::string& error)
{
    EmulatorContext* context = emulator.GetContext();
    BreakpointManager* manager = context->pDebugManager ? context->pDebugManager->GetBreakpointsManager(cpu) : nullptr;
    StateNode node = StateNode::Object();
    if (manager == nullptr)
    {
        error = std::string("no breakpoints on cpu ") + DebugCpuName(cpu);
        return node;
    }
    const BreakpointManager::HitLogInfo info = manager->GetHitLog(id, from, limit);
    if (!info.found)
    {
        error = "no breakpoint " + std::to_string(id) + " on cpu " + DebugCpuName(cpu);
        return node;
    }
    node["cpu"] = DebugCpuName(cpu);
    node["id"] = static_cast<int64_t>(id);
    node["stop"] = !info.countOnly;
    node["hit_count"] = static_cast<int64_t>(info.hitCount);
    if (info.hasCondition)
        node["match_count"] = static_cast<int64_t>(info.matchCount);
    if (!info.hasLog)
    {
        node["log"] = StateNode();   // null: a breakpoint that stops, or one that keeps no record
        node["hits"] = StateNode::Array();
        return node;
    }
    const BreakpointHitLog::View& view = info.view;
    StateNode& log = node["log"];
    log = StateNode::Object();
    log["capacity"] = static_cast<int64_t>(view.capacity);
    log["keep"] = BreakpointManager::HitLogKeepName(view.keep);
    log["total"] = static_cast<int64_t>(view.total);
    log["stored"] = static_cast<int64_t>(view.stored);
    log["dropped"] = static_cast<int64_t>(view.dropped);
    log["oldest"] = static_cast<int64_t>(view.oldest);
    StateNode& hits = node["hits"];
    hits = StateNode::Array();
    uint64_t index = view.firstIndex;
    for (const BreakpointHitRecord& r : view.records)
    {
        StateNode hit = StateNode::Object();
        hit["index"] = static_cast<int64_t>(index++);
        hit["hit"] = static_cast<int64_t>(r.hit);
        hit["frame"] = static_cast<int64_t>(r.frame);
        hit["t"] = static_cast<int64_t>(r.t);
        hit["pc"] = static_cast<int64_t>(r.pc);
        hit["address"] = static_cast<int64_t>(r.address);
        if (r.value >= 0)
            hit["value"] = static_cast<int64_t>(r.value);
        hit["kind"] = BreakpointManager::HitKindName(r.kind);
        if (r.cpuTime >= 0)
            hit["cpu_time"] = r.cpuTime;
        hits.push(std::move(hit));
    }
    node["first_index"] = static_cast<int64_t>(view.firstIndex);
    node["more"] = view.more;
    if (view.more)
        node["next_from"] = static_cast<int64_t>(view.firstIndex + view.records.size());
    return node;
}

std::string BaseName(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

StateNode MediaSlots(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    MediaManager* media = context->pMediaManager;
    if (media == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    // The revision moves on insert / eject; the changed units of a disk being written do not move it: 1 s at most
    return CachedValue("media.slots", emulator.GetId(), media->Revision(), 1.0, [media] {
        StateNode node = StateNode::Object();
        node["available"] = true;
        StateNode& slots = node["slots"];
        slots = StateNode::Array();
        bool dirty = false;
        int64_t loaded = 0;
        for (const SlotInfo& info : media->List())
        {
            StateNode slot = StateNode::Object();
            slot["id"] = info.descriptor.id;
            slot["kind"] = info.tags.empty() ? std::string() : info.tags.front();
            slot["present"] = info.present;
            slot["pending"] = info.pending;
            slot["name"] = info.present ? BaseName(info.source) : std::string();
            slot["format"] = info.format;
            slot["dirty"] = info.dirty;
            slot["changed_units"] = static_cast<int64_t>(info.changedUnits);
            slot["protect"] = info.writeProtect;
            dirty = dirty || info.dirty;
            loaded += info.present ? 1 : 0;
            slots.push(std::move(slot));
        }
        node["loaded"] = loaded;
        node["dirty"] = dirty;
        return node;
    });
}

StateNode RecordingState([[maybe_unused]] Emulator& emulator)
{
    StateNode node = StateNode::Object();
#ifdef ENABLE_RECORDING
    RecordingManager* recording = emulator.GetContext()->pRecordingManager;
    if (recording == nullptr)
    {
        node["available"] = false;
        return node;
    }
    // Plain getters (no lock); the stats are written by the emulation thread once a frame: a read may be a frame old
    node["available"] = true;
    node["enabled"] = recording->isFeatureEnabled();
    const bool active = recording->IsRecording() || recording->IsPaused();
    node["recording"] = recording->IsRecording();
    node["paused"] = recording->IsPaused();
    const char* mode = "single_track";
    switch (recording->GetRecordingMode())
    {
        case RecordingMode::SingleTrack:
            mode = "single_track";
            break;
        case RecordingMode::MultiTrack:
            mode = "multi_track";
            break;
        case RecordingMode::ChannelSplit:
            mode = "channel_split";
            break;
        case RecordingMode::AudioOnly:
            mode = "audio_only";
            break;
    }
    node["mode"] = mode;
    const RecordingManager::RecordingStats stats = recording->GetStats();
    node["file"] = active ? recording->GetOutputFilename() : std::string();
    node["frames"] = static_cast<int64_t>(stats.framesRecorded);
    node["duration_s"] = Round2(stats.recordedDuration);
    node["emulated_s"] = Round2(stats.emulatedDuration);
    node["file_bytes"] = static_cast<int64_t>(stats.outputFileSize);
    node["fps"] = Round2(stats.recentFps);
#else
    node["available"] = false;
#endif
    return node;
}

StateNode Labels(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    if (context->pDebugManager == nullptr || context->pDebugManager->GetLabelManager() == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    EnsureObservers();
    // The symbol sets are copied to be counted: only after NC_LABEL_CHANGED, or every 2 s
    return CachedValue("debug.labels", emulator.GetId(),
                       TheCache().labelsGeneration.load(std::memory_order_relaxed), 2.0, [context] {
                           const SymbolReply sets = SymbolControl(context).Execute({"sets", {}});
                           StateNode node = StateNode::Object();
                           node["available"] = true;
                           const StateNode* labels = sets.body.find("labels");
                           node["total"] = labels != nullptr ? *labels : StateNode(static_cast<int64_t>(0));
                           StateNode& out = node["sets"];
                           out = StateNode::Array();
                           if (const StateNode* list = sets.body.find("sets"))
                               for (const StateNode& set : list->items)
                               {
                                   StateNode entry = StateNode::Object();
                                   for (const char* field : {"id", "title", "enabled", "symbols"})
                                       if (const StateNode* value = set.find(field))
                                           entry[field] = *value;
                                   out.push(std::move(entry));
                               }
                           return node;
                       });
}

StateNode TtdStatus(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    const ttd::ITimeTravelHooks* hooks = context->pTimeTravelHooks;
    StateNode node = StateNode::Object();
    if (hooks == nullptr)
    {
        node["available"] = false;
        return node;
    }
    // The cursor: a seqlock, every read. The session's sizes: the published summary, asked at most every 2 s (each
    // ask has the emulation thread publish a fresh one at a frame boundary: never 10 times a second for a monitor)
    const ttd::TTDCursor cursor = hooks->PublishedCursor();
    node["available"] = true;
    node["state"] = ttd::TTDSessionStateToString(cursor.state);
    node["recording"] = cursor.state == ttd::TTDSessionState::Recording;
    node["history"] = cursor.history;
    node["frame"] = static_cast<int64_t>(cursor.frame);
    node["first"] = static_cast<int64_t>(cursor.first);
    node["end"] = static_cast<int64_t>(cursor.end);
    node["frames"] = static_cast<int64_t>(cursor.end >= cursor.first ? cursor.end - cursor.first : 0);
    const StateNode session = CachedValue("ttd.status", emulator.GetId(), 0, 2.0, [hooks] {
        const ttd::TTDSessionInfo info = hooks->GetPublishedSessionInfo();
        StateNode sizes = StateNode::Object();
        sizes["checkpoints"] = static_cast<int64_t>(info.checkpointCount);
        sizes["memory_bytes"] = static_cast<int64_t>(info.sessionHeapBytes);
        sizes["history_bytes"] = static_cast<int64_t>(info.historyBytes);
        sizes["page_store_bytes"] = static_cast<int64_t>(info.pageStoreUsedBytes);
        sizes["bookmarks"] = static_cast<int64_t>(info.bookmarkCount);
        sizes["write_journal_records"] = static_cast<int64_t>(info.writeJournalRecords);
        sizes["input_events"] = static_cast<int64_t>(info.inputEventCount);
        sizes["evicted_checkpoints"] = static_cast<int64_t>(info.evictedCheckpoints);
        sizes["evicted_to_disk_segments"] = static_cast<int64_t>(info.evictedToDiskSegments);
        sizes["evicted_to_disk_checkpoints"] = static_cast<int64_t>(info.evictedToDiskCheckpoints);
        sizes["read_back_segments"] = static_cast<int64_t>(info.readBackSegments);
        sizes["read_back_bytes"] = static_cast<int64_t>(info.readBackBytes);
        sizes["read_back_loads"] = static_cast<int64_t>(info.readBackLoads);
        sizes["read_back_hits"] = static_cast<int64_t>(info.readBackHits);
        return sizes;
    });
    for (const auto& [name, value] : session.members)
        node[name] = value;
    return node;
}

const char* SessionStateName(ProfilerSessionState state)
{
    switch (state)
    {
        case ProfilerSessionState::Stopped:
            return "stopped";
        case ProfilerSessionState::Capturing:
            return "capturing";
        case ProfilerSessionState::Paused:
            return "paused";
    }
    return "unknown";
}

StateNode Analyzers(Emulator& emulator)
{
    // Session states only (atomics or enums the control threads write); never the counters the emulation thread
    // grows, never the PC history's report (that one runs on the emulation thread)
    EmulatorContext* context = emulator.GetContext();
    StateNode node = StateNode::Object();
    Z80* z80 = context->pCore ? context->pCore->GetZ80() : nullptr;
    OpcodeProfiler* opcode = z80 ? z80->GetOpcodeProfiler() : nullptr;
    node["opcode"] = opcode ? SessionStateName(opcode->GetSessionState()) : "unavailable";
    if (context->pMemory != nullptr)
    {
        MemoryAccessTracker& tracker = context->pMemory->GetAccessTracker();
        node["memory"] = SessionStateName(tracker.GetMemorySessionState());
        node["calltrace"] = SessionStateName(tracker.GetCalltraceSessionState());
    }
    else
    {
        node["memory"] = "unavailable";
        node["calltrace"] = "unavailable";
    }
    StateNode& coverage = node["coverage"];
    coverage = StateNode::Object();
    AnalyzerManager* analyzers = context->pDebugManager ? context->pDebugManager->GetAnalyzerManager() : nullptr;
    CoverageAnalyzer* analyzer = analyzers ? analyzers->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr;
    coverage["available"] = analyzer != nullptr;
    coverage["recording"] = analyzer != nullptr && analyzer->isRecording();
    coverage["instructions"] = static_cast<int64_t>(analyzer != nullptr ? analyzer->getInstructionCount() : 0);
    ProfileAnalyzer* cpuProfile = analyzers ? analyzers->getAnalyzer<ProfileAnalyzer>(ProfileAnalyzer::kId) : nullptr;
    node["cpuprofile"] = cpuProfile == nullptr ? "unavailable" : cpuProfile->ReadTotals().active ? "running" : "off";
    PcHistory* history = context->pDebugManager ? context->pDebugManager->GetPcHistory() : nullptr;
    node["pchist"] = history != nullptr && history->IsArmed() ? "armed" : "off";
    return node;
}

// The CPU time profile's totals (relaxed atomics the emulation thread writes: no hold, no copy of the counters)
StateNode CpuProfile(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    AnalyzerManager* analyzers = context->pDebugManager ? context->pDebugManager->GetAnalyzerManager() : nullptr;
    ProfileAnalyzer* analyzer = analyzers ? analyzers->getAnalyzer<ProfileAnalyzer>(ProfileAnalyzer::kId) : nullptr;
    StateNode node = StateNode::Object();
    node["available"] = analyzer != nullptr;
    if (analyzer == nullptr)
        return node;
    const profile::Totals t = analyzer->ReadTotals();
    node["active"] = t.active;
    node["frames"] = t.frames;
    node["tstates"] = t.tstates;
    node["instructions"] = t.instructions;
    node["acknowledges"] = t.acknowledges;
    node["routines"] = static_cast<unsigned>(t.routines);
    node["pages"] = static_cast<unsigned>(t.pages);
    node["depth"] = static_cast<unsigned>(t.depth);
    node["discontinuities"] = t.discontinuities;
    node["frames_kept"] = t.framesKept;
    return node;
}

// The live invariants: the counts and the newest records (at most 8; `dropped` counts those past max_violations)
StateNode Invariants(Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    invariants::Engine* engine = context->pDebugManager ? context->pDebugManager->GetInvariants() : nullptr;
    StateNode node = StateNode::Object();
    node["available"] = engine != nullptr;
    if (engine == nullptr)
        return node;
    const invariants::Counts counts = engine->GetCounts();
    const invariants::RuleSet set = engine->Rules();
    node["armed"] = engine->Armed();
    node["rules"] = static_cast<unsigned>(set.rules.size());
    node["total"] = counts.total;
    node["recorded"] = counts.recorded;
    node["dropped"] = counts.dropped;
    node["failures"] = counts.failures;
    StateNode recent = StateNode::Array();
    const uint64_t from = counts.recorded > 8 ? counts.recorded - 8 : 0;
    for (const invariants::Violation& v : engine->Violations(from, 8))
    {
        StateNode r = StateNode::Object();
        r["index"] = v.index;
        r["rule"] = v.rule < set.rules.size() ? set.rules[v.rule].name : std::string("?");
        r["bug"] = v.rule < set.rules.size() ? invariants::BugName(set.rules[v.rule].kind) : "?";
        r["address"] = static_cast<unsigned>(v.address);
        r["pc"] = static_cast<unsigned>(v.pc);
        r["frame"] = v.frame;
        recent.push(std::move(r));
    }
    node["recent"] = std::move(recent);
    return node;
}

// One trace buffer: {used, capacity} in slots and the same in bytes (slot size x count)
StateNode BufferFill(size_t used, size_t capacity, size_t slotBytes)
{
    StateNode b = StateNode::Object();
    b["used"] = static_cast<int64_t>(std::min(used, capacity));
    b["capacity"] = static_cast<int64_t>(capacity);
    b["slot_bytes"] = static_cast<int64_t>(slotBytes);
    b["used_bytes"] = static_cast<int64_t>(std::min(used, capacity) * slotBytes);
    b["capacity_bytes"] = static_cast<int64_t>(capacity * slotBytes);
    b["percent"] = capacity ? static_cast<double>(std::min(used, capacity)) * 100.0 / static_cast<double>(capacity) : 0.0;
    return b;
}

// How full each trace buffer is: the counters the recorders keep (atomics, a shared lock, the call trace's own lock),
// read at most once a second (the call trace's lock is the one its writer takes per event: never at a monitor's 10 Hz)
StateNode Markup(Emulator& emulator)
{
    // Counts under the markup's lock, no copy of a layer; the runtime layer's feed from the tracker's level
    EmulatorContext* context = emulator.GetContext();
    StateNode node = StateNode::Object();
    markup::MemoryMarkup* markup = context->pDebugManager ? context->pDebugManager->GetMemoryMarkup() : nullptr;
    node["available"] = markup != nullptr;
    if (markup == nullptr)
        return node;
    node["revision"] = markup->Revision();
    node["runtime"] = markup->RuntimeFeed();
    StateNode& layers = node["layers"];
    layers = StateNode::Array();
    for (const markup::LayerSummary& layer : markup->Summary())
    {
        StateNode entry = StateNode::Object();
        entry["layer"] = markup::LayerName(layer.layer);
        entry["source"] = layer.source;
        entry["claims"] = static_cast<uint64_t>(layer.claims);
        entry["entries"] = static_cast<uint64_t>(layer.entries);
        entry["comments"] = static_cast<uint64_t>(layer.comments);
        layers.push(std::move(entry));
    }
    return node;
}

StateNode Watches(Emulator& emulator)
{
    // The totals the emulation thread published at the last frame's end (or a watch change): never the live stats
    EmulatorContext* context = emulator.GetContext();
    StateNode node = StateNode::Object();
    node["available"] = context->pMemory != nullptr;
    node["watches"] = StateNode::Array();  // keeps the key order; filled below
    if (context->pMemory == nullptr)
        return node;
    // A local list, stored at the end: a reference into node would dangle once node gains "session"
    StateNode list = StateNode::Array();
    MemoryAccessTracker& tracker = context->pMemory->GetAccessTracker();
    node["session"] = SessionStateName(tracker.GetMemorySessionState());
    uint64_t revision = 0;
    for (const PublishedWatch& watch : tracker.PublishedWatches(&revision))
    {
        StateNode entry = StateNode::Object();
        entry["name"] = watch.name;
        entry["kind"] = std::string(watch.port ? "port" : "region");
        if (watch.port)
        {
            entry["port"] = static_cast<int64_t>(watch.start);
            entry["mask"] = static_cast<int64_t>(watch.mask);
        }
        else
        {
            entry["start"] = static_cast<int64_t>(watch.start);
            entry["length"] = static_cast<int64_t>(watch.length);
        }
        entry["reads"] = static_cast<int64_t>(watch.readCount);
        entry["writes"] = static_cast<int64_t>(watch.writeCount);
        if (!watch.port)
            entry["executes"] = static_cast<int64_t>(watch.executeCount);
        list.push(std::move(entry));
    }
    node["watches"] = std::move(list);
    node["revision"] = static_cast<int64_t>(revision);
    return node;
}

StateNode Buffers(Emulator& emulator)
{
    return CachedValue("debug.buffers", emulator.GetId(), 0, 1.0, [&emulator] {
        EmulatorContext* context = emulator.GetContext();
        StateNode node = StateNode::Object();
        Z80* z80 = context->pCore ? context->pCore->GetZ80() : nullptr;
        if (OpcodeProfiler* opcode = z80 ? z80->GetOpcodeProfiler() : nullptr)
        {
            const ProfilerStatus status = opcode->GetStatus();
            node["opcode"] = BufferFill(status.traceSize, status.traceCapacity, sizeof(OpcodeTraceEntry));
        }
        if (context->pMemory != nullptr)
        {
            MemoryAccessTracker& tracker = context->pMemory->GetAccessTracker();
            if (CallTraceBuffer* calls = tracker.GetCallTraceBuffer())
            {
                node["calltrace"] = BufferFill(calls->ColdSize(), calls->ColdCapacity(), sizeof(Z80ControlFlowEvent));
                node["calltrace_hot"] = BufferFill(calls->HotSize(), calls->HotCapacity(), sizeof(HotEvent));
            }
        }
        if (PortDiagnosticRecorder* ports = context->pPortDecoder ? context->pPortDecoder->getPortTraceRecorder()
                                                                  : nullptr)
            node["porttrace"] = BufferFill(ports->eventCount(), ports->capacity(), sizeof(PortTraceEvent));
        if (GeneralSoundCard* gs = context->pSoundManager ? context->pSoundManager->getGeneralSound() : nullptr)
            node["gsporttrace"] = BufferFill(gs->getPortTraceEventCount(), GSPortTraceRecorder::kDefaultCapacity,
                                             sizeof(GSTraceEvent));
        if (PcHistory* history = context->pDebugManager ? context->pDebugManager->GetPcHistory() : nullptr)
            node["pchist"] = BufferFill(static_cast<size_t>(history->Total()), PcHistory::kCapacity,
                                        sizeof(PcHistory::Entry));
        AnalyzerManager* analyzers = context->pDebugManager ? context->pDebugManager->GetAnalyzerManager() : nullptr;
        if (AYLogAnalyzer* ay = analyzers ? analyzers->getAnalyzer<AYLogAnalyzer>("aylog") : nullptr)
            node["aylog"] = BufferFill(ay->getEntryCount(), ay->getCapacity(), sizeof(AYLogRecord));
        if (CoverageAnalyzer* coverage = analyzers ? analyzers->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr)
            node["coverage"] = BufferFill(coverage->getExecutedCount(), 65536, 1);  // addresses run (a bitmap)
        if (const ttd::ITimeTravelHooks* hooks = context->pTimeTravelHooks)
        {
            const ttd::TTDSessionInfo info = hooks->GetPublishedSessionInfo();
            StateNode t = StateNode::Object();
            t["limit_frames"] = static_cast<int64_t>(info.historyLimitFrames);
            t["history_bytes"] = static_cast<int64_t>(info.historyBytes);
            t["limit_bytes"] = static_cast<int64_t>(info.historyLimitBytes);
            t["memory_bytes"] = static_cast<int64_t>(info.sessionHeapBytes);
            t["checkpoints"] = static_cast<int64_t>(info.checkpointCount);
            t["write_journal_records"] = static_cast<int64_t>(info.writeJournalRecords);
            t["write_journal_bytes"] = static_cast<int64_t>(info.writeJournalBytes);
            t["evicted_to_disk_segments"] = static_cast<int64_t>(info.evictedToDiskSegments);
            t["read_back_segments"] = static_cast<int64_t>(info.readBackSegments);
            t["read_back_bytes"] = static_cast<int64_t>(info.readBackBytes);
            node["ttd"] = t;
        }
        return node;
    });
}

StateNode Controllers(Emulator& emulator)
{
    controllers::ControllerManager* manager = emulator.GetContext()->pControllerManager;
    if (manager == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    return CachedValue("controllers.state", emulator.GetId(), manager->Revision(), 5.0, [manager] {
        StateNode node = StateNode::Object();
        node["available"] = true;
        StateNode& connectors = node["connectors"];
        connectors = StateNode::Array();
        int64_t plugged = 0;
        for (const controllers::Connector& connector : manager->Connectors())
        {
            StateNode entry = StateNode::Object();
            entry["id"] = connector.id;
            entry["kind"] = controllers::ConnectorKindName(connector.kind);
            entry["device"] = controllers::RetroDeviceKindName(connector.device);
            const bool on = connector.device != controllers::RetroDeviceKind::None;
            entry["plugged"] = on;
            entry["fixed"] = connector.fixed;
            plugged += on ? 1 : 0;
            connectors.push(std::move(entry));
        }
        node["plugged"] = plugged;
        return node;
    });
}

/// The device access watch's evidence (deviceaccesswatch.h): a new value at every folded frame while it counts
StateNode DevicesAccess(Emulator& emulator)
{
    PortDecoder* decoder = emulator.GetContext()->pPortDecoder;
    if (decoder == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    const DeviceAccessWatch& watch = decoder->GetAccessWatch();
    return CachedValue("devices.access", emulator.GetId(), watch.Revision(), 5.0, [&watch] {
        StateNode node = DeviceAccessEvidenceNode(watch.Evidence());
        node["available"] = true;
        node["continuous"] = watch.Continuous();
        return node;
    });
}

/// The twin timeline's published state (twintimeline.h): the density per frame while a client holds its lease. At
/// most 10 values a second (the cache holds one 100 ms, whatever the frames did meanwhile)
StateNode TwinTimeline(Emulator& emulator)
{
    return CachedValue("debug.timeline", emulator.GetId(), 0, 0.1, [&emulator] { return timeline::MonitorNode(emulator); });
}

StateNode GameEvents(Emulator& emulator)
{
    controllers::ControllerManager* manager = emulator.GetContext()->pControllerManager;
    if (manager == nullptr)
    {
        StateNode node = StateNode::Object();
        node["available"] = false;
        return node;
    }
    const controllers::GameEventLog& log = manager->GameEvents();
    return CachedValue("game.events", emulator.GetId(), log.Revision(), 5.0, [&log] {
        const controllers::GameEventLog::Snapshot snapshot = log.Read();
        StateNode node = StateNode::Object();
        node["available"] = snapshot.defined;
        node["profile"] = snapshot.profile;
        node["frame"] = static_cast<int64_t>(snapshot.frame);
        node["seq"] = static_cast<int64_t>(snapshot.seq);
        // By name, so a readout path reaches one (a deck key's `show: {readout: game.events.events.lives.value}`)
        StateNode& events = node["events"];
        events = StateNode::Object();
        for (const controllers::GameEventLog::Event& event : snapshot.events)
        {
            StateNode& entry = events[event.name];
            entry = StateNode::Object();
            entry["kind"] = std::string(event.level ? "level" : "event");
            entry["fires"] = static_cast<int64_t>(event.fires);
            entry["last_frame"] = static_cast<int64_t>(event.lastFrame);
            entry["level"] = std::round(static_cast<double>(event.current) * 1000.0) / 1000.0;
            entry["value"] = event.value >= 0 ? StateNode(static_cast<int64_t>(event.value)) : StateNode();
            if (!event.condition.empty())
            {
                entry["condition"] = event.condition;
                if (!event.conditionError.empty())
                    entry["condition_error"] = event.conditionError;
            }
        }
        StateNode& recent = node["recent"];
        recent = StateNode::Array();
        for (const controllers::GameEventLog::Fired& fired : snapshot.recent)
        {
            StateNode entry = StateNode::Object();
            entry["seq"] = static_cast<int64_t>(fired.seq);
            entry["frame"] = static_cast<int64_t>(fired.frame);
            entry["name"] = fired.name;
            recent.push(std::move(entry));
        }
        return node;
    });
}

/// endregion </An instance>

/// region <Verbs>

Reply Fail(int status, const std::string& error, const std::string& message)
{
    Reply reply;
    reply.status = status;
    reply.body["ok"] = false;
    reply.body["error"] = error;
    reply.body["message"] = message;
    return reply;
}

std::string Text(const StateNode& args, const char* name)
{
    const StateNode* value = args.find(name);
    if (value == nullptr)
        return {};
    if (value->kind == StateNode::Kind::String)
        return value->s;
    if (value->kind == StateNode::Kind::Int)
        return std::to_string(value->i);
    return {};
}

/// An id or an index; "" = the followed instance. "" with `error` when none fits
std::string InstanceOf(const StateNode& args, std::string& error)
{
    const std::string named = Text(args, "instance");
    EmulatorManager* manager = EmulatorManager::GetInstance();
    if (named.empty())
        return actions::surfaces::DefaultInstance(error);
    if (manager->GetEmulator(named))
        return named;
    const std::vector<std::string> ids = manager->GetEmulatorIds();
    if (named.find_first_not_of("0123456789") == std::string::npos && named.size() < 6)
    {
        const size_t index = static_cast<size_t>(std::stoul(named));
        if (index < ids.size())
            return ids[index];
    }
    error = "no instance '" + named + "'";
    return {};
}

StateNode InstanceEntry(const std::string& id, size_t index, Emulator& emulator)
{
    StateNode entry = StateNode::Object();
    entry["instance"] = id;
    entry["index"] = static_cast<int64_t>(index);
    const TMemModel* model = Config::FindModelByEnum(emulator.GetContext()->config.mem_model);
    if (model != nullptr && model->ShortName != nullptr)
        entry["model"] = std::string(model->ShortName);
    else
        entry["model"] = StateNode();
    for (const std::string& name : InstanceNames())
        entry[name] = ReadInstance(name, emulator);
    // The access evidence holds every channel with its code sites: `all` carries how many, the name itself the list
    StateNode& access = entry["devices.access"];
    if (const StateNode* channels = access.find("channels"))
    {
        const auto count = static_cast<int64_t>(channels->items.size());
        access["channel_count"] = count;
        access.members.erase(std::remove_if(access.members.begin(), access.members.end(),
                                            [](const auto& member) { return member.first == "channels"; }),
                             access.members.end());
    }
    return entry;
}

/// endregion </Verbs>
}  // namespace

const std::vector<std::string>& ProcessNames()
{
    static const std::vector<std::string> names = {"host.stats", "host.clients", "video.present", "controllers.devices"};
    return names;
}

const std::vector<std::string>& InstanceNames()
{
    static const std::vector<std::string> names = {"emulator.stats", "debug.breakpoints", "media.slots",
                                                   "recording.state", "debug.labels",     "ttd.status",
                                                   "debug.analyzers", "controllers.state", "debug.buffers",
                                                   "game.events",     "debug.watches",     "analysis.progress",
                                                   "analysis.ready",  "devices.access",    "debug.markup",
                                                   "debug.cpuprofile", "jobs.progress",    "jobs.done",
                                                   "debug.timeline",  "debug.invariants", "debug.irq"};
    return names;
}

bool IsProcessName(const std::string& name)
{
    const std::vector<std::string>& names = ProcessNames();
    return std::find(names.begin(), names.end(), name) != names.end();
}

bool IsInstanceName(const std::string& name)
{
    const std::vector<std::string>& names = InstanceNames();
    return std::find(names.begin(), names.end(), name) != names.end();
}

StateNode ReadProcess(const std::string& name)
{
    if (name == "host.stats")
        return HostStats();
    if (name == "host.clients")
        return HostClients();
    if (name == "video.present")
        return VideoPresent();
    if (name == "controllers.devices")
        return HostDevices::Instance().Read();
    return {};
}

StateNode ReadInstance(const std::string& name, Emulator& emulator)
{
    EmulatorContext* context = emulator.GetContext();
    if (context == nullptr || context->pCore == nullptr)
        return {};
    if (name == "emulator.stats")
        return EmulatorStats(emulator);
    if (name == "debug.breakpoints")
        return BreakpointsSummary(emulator);
    if (name == "media.slots")
        return MediaSlots(emulator);
    if (name == "recording.state")
        return RecordingState(emulator);
    if (name == "debug.labels")
        return Labels(emulator);
    if (name == "ttd.status")
        return TtdStatus(emulator);
    if (name == "debug.analyzers")
        return Analyzers(emulator);
    if (name == "debug.buffers")
        return Buffers(emulator);
    if (name == "controllers.state")
        return Controllers(emulator);
    if (name == "game.events")
        return GameEvents(emulator);
    if (name == "devices.access")
        return DevicesAccess(emulator);
    if (name == "debug.watches")
        return Watches(emulator);
    if (name == "debug.markup")
        return Markup(emulator);
    if (name == "debug.cpuprofile")
        return CpuProfile(emulator);
    if (name == "debug.invariants")
        return Invariants(emulator);
    if (name == "debug.irq")
        return irq::MonitorNode(emulator);
    if (name == "debug.timeline")
        return TwinTimeline(emulator);
    if (name == "analysis.progress")
        return analysis::L1Jobs::Instance().View(emulator.GetId()).ProgressNode();
    if (name == "analysis.ready")
        return analysis::L1Jobs::Instance().View(emulator.GetId()).ReadyNode();
    if (name == "jobs.progress")
        return jobs::ProgressTopic(emulator.GetId());
    if (name == "jobs.done")
        return jobs::DoneTopic(emulator.GetId());
    return {};
}

const std::vector<std::string>& Verbs()
{
    static const std::vector<std::string> verbs = [] {
        std::vector<std::string> all = {"all"};
        all.insert(all.end(), ProcessNames().begin(), ProcessNames().end());
        all.insert(all.end(), InstanceNames().begin(), InstanceNames().end());
        all.push_back(kBreakpointGroups);
        all.push_back(kBreakpointHits);
        return all;
    }();
    return verbs;
}

Reply Call(std::string_view verbView, const StateNode& args)
{
    const std::string verb(verbView.empty() ? std::string_view("all") : verbView);
    Reply reply;
    reply.body["ok"] = true;
    EmulatorManager* manager = EmulatorManager::GetInstance();
    if (verb == "all")
    {
        reply.body["host"] = HostStats();
        reply.body["clients"] = HostClients();
        reply.body["video"] = VideoPresent();
        reply.body["devices"] = HostDevices::Instance().Read();
        StateNode& instances = reply.body["instances"];
        instances = StateNode::Array();
        const std::vector<std::string> ids = manager->GetEmulatorIds();
        std::string only;
        if (!Text(args, "instance").empty())
        {
            std::string error;
            only = InstanceOf(args, error);
            if (only.empty())
                return Fail(404, "Not Found", error);
        }
        for (size_t i = 0; i < ids.size(); i++)
        {
            if (!only.empty() && ids[i] != only)
                continue;
            if (std::shared_ptr<Emulator> emulator = manager->GetEmulator(ids[i]))
                instances.push(InstanceEntry(ids[i], i, *emulator));
        }
        return reply;
    }
    if (IsProcessName(verb))
    {
        for (auto& [name, value] : ReadProcess(verb).members)
            reply.body[name] = std::move(value);
        return reply;
    }
    if (!IsInstanceName(verb) && verb != kBreakpointGroups && verb != kBreakpointHits)
    {
        std::string names;
        for (const std::string& name : Verbs())
            names += (names.empty() ? "" : ", ") + name;
        return Fail(404, "Not Found", "no monitor '" + verb + "' (" + names + ")");
    }
    std::string error;
    const std::string id = InstanceOf(args, error);
    std::shared_ptr<Emulator> emulator = id.empty() ? nullptr : manager->GetEmulator(id);
    if (!emulator)
        return Fail(404, "Not Found", error.empty() ? "no instance" : error);
    DebugCpuId cpu = DebugCpuId::Main;
    const bool breakpointVerb = verb == kBreakpointGroups || verb == kBreakpointHits;
    if (breakpointVerb && !DebugManager::ParseCpuName(Text(args, "cpu"), cpu))
        return Fail(400, "Bad Request", "cpu must be main, gs or ms");
    StateNode read;
    if (verb == kBreakpointHits)
    {
        // id: the breakpoint; from: the first record index (default 0); limit: hits at most (1..10000, default 100)
        auto number = [&](const char* name, uint64_t fallback, uint64_t max, uint64_t& out) {
            const std::string text = Text(args, name);
            if (text.empty())
            {
                out = fallback;
                return true;
            }
            if (text.find_first_not_of("0123456789") != std::string::npos || text.size() > 19)
                return false;
            out = std::stoull(text);
            return out <= max;
        };
        uint64_t bp = 0, from = 0, limit = 0;
        if (Text(args, "id").empty() || !number("id", 0, 0xFFFE, bp))
            return Fail(400, "Bad Request", "id: the breakpoint's id");
        if (!number("from", 0, UINT64_MAX / 2, from))
            return Fail(400, "Bad Request", "from: a record index (0 = the first)");
        if (!number("limit", 100, 10000, limit) || limit == 0)
            return Fail(400, "Bad Request", "limit: 1..10000");
        std::string error;
        read = BreakpointHits(*emulator, cpu, static_cast<uint16_t>(bp), from, static_cast<uint32_t>(limit), error);
        if (!error.empty())
            return Fail(404, "Not Found", error);
    }
    else
        read = verb == kBreakpointGroups ? BreakpointGroups(*emulator, cpu) : ReadInstance(verb, *emulator);
    reply.body["instance"] = id;
    for (auto& [name, value] : read.members)
        reply.body[name] = std::move(value);
    return reply;
}

}  // namespace monitoring
