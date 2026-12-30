#include "runner.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>

#if defined(_WIN32)
// clang-format off
#include <windows.h>
#include <psapi.h>
// clang-format on
#else
#include <sys/resource.h>
#endif

#include "common/filehelper.h"
#include "common/logger.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "debugger/analyzers/analyzermanager.h"
#include "debugger/analyzers/audiocapture/audiocaptureanalyzer.h"
#include "debugger/analyzers/basic-lang/basicencoder.h"
#include "debugger/analyzers/basic-lang/commandtyper.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/plan/plan.h"
#include "emulator/buildinfo.h"
#include "emulator/config.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/rtc/ds12887.h"
#include "emulator/io/storage/chd/chdutil.h"
#include "emulator/machinenames.h"
#include "emulator/mainloop.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/statenodejson.h"
#include "emulator/video/screen.h"
#include "loaders/snapshot/snapshotlauncher.h"

namespace runner
{

namespace
{

using Clock = std::chrono::steady_clock;

/// The time the CMOS clock reads when the machine starts, the tests' instant (EmulatorTestHelper)
constexpr Ds12887::CivilTime kRtcStart{2026, 1, 1, 12, 0, 0};

double MsSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

/// Peak resident set of this process in KiB (0 when the host does not tell)
uint64_t PeakRssKb()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        return static_cast<uint64_t>(counters.PeakWorkingSetSize) / 1024;
    return 0;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0)
        return 0;
#if defined(__APPLE__)
    return static_cast<uint64_t>(usage.ru_maxrss) / 1024;  // bytes on macOS
#else
    return static_cast<uint64_t>(usage.ru_maxrss);  // KiB on Linux and the BSDs
#endif
#endif
}

std::string Extension(const std::string& path)
{
    const std::filesystem::path p = FileHelper::ToFsPath(path);
    if (!p.has_extension())
        return {};
    return StringHelper::ToLower(FileHelper::FromFsPath(p.extension()).substr(1));
}

bool OneOf(const std::vector<std::string>& list, const std::string& ext)
{
    for (const std::string& item : list)
        if (StringHelper::ToLower(item) == ext || StringHelper::ToLower(item) == "." + ext)
            return true;
    return false;
}

const char* KindName(MediaKind kind)
{
    switch (kind)
    {
        case MediaKind::Snapshot:
            return "snapshot";
        case MediaKind::Tape:
            return "tape";
        case MediaKind::Disk:
            return "disk";
        default:
            return "auto";
    }
}

/// The kind of an Auto argument by its extension; Auto when unknown
MediaKind KindOf(const std::string& path)
{
    const std::string ext = Extension(path);
    if (OneOf(Emulator::SupportedSnapshotExtensions(), ext) || Emulator::IsRzxExtension(ext))
        return MediaKind::Snapshot;
    if (Emulator::IsTapeExtension(ext) || OneOf(Emulator::SupportedTapeExtensions(), ext))
        return MediaKind::Tape;
    if (OneOf(Emulator::SupportedDiskExtensions(), ext))
        return MediaKind::Disk;
    return MediaKind::Auto;
}

/// SHA-1 of a file as hex; "" when it cannot be read (a folder volume)
std::string FileSha1(const std::string& path)
{
    std::ifstream in(FileHelper::ToFsPath(path), std::ios::binary);
    if (!in)
        return {};
    chd::Sha1Builder sha1;
    std::vector<char> buffer(1 << 16);
    while (in)
    {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got > 0)
            sha1.Append(reinterpret_cast<const uint8_t*>(buffer.data()), static_cast<size_t>(got));
    }
    return chd::Sha1Hex(sha1.Finish());
}

/// The machine's log goes to stderr: stdout carries the summary (and a plan's report) only. Without -v the separators
/// (a bare line feed the core prints whatever the level) are dropped
int g_verbosity = 0;
void MachineLog(const char* buffer, size_t len)
{
    if (len == 0 || (g_verbosity == 0 && len == 1 && buffer[0] == '\n'))
        return;
    std::fwrite(buffer, 1, len, stderr);
}

/// The process-wide switches a run sets (the present ring, UNREAL_SYMBOL_BUNDLES), put back when it ends: the
/// tests run many in one process, and a caller's own value must not read as one the runner set
class ProcessSwitches
{
public:
    ProcessSwitches() = default;
    ProcessSwitches(const ProcessSwitches&) = delete;
    ProcessSwitches& operator=(const ProcessSwitches&) = delete;
    ~ProcessSwitches()
    {
        if (_ringOff)
            Screen::SetPresentRing(_ringBefore);
        if (_bundlesOff)
            SetEnv(nullptr);
    }

    void PresentRingOff()
    {
        _ringBefore = Screen::PresentRing();
        _ringOff = true;
        Screen::SetPresentRing(false);
    }

    /// UNREAL_SYMBOL_BUNDLES=0 unless the caller set it
    void SymbolBundlesOff()
    {
        if (std::getenv("UNREAL_SYMBOL_BUNDLES") != nullptr)
            return;
        _bundlesOff = true;
        SetEnv("0");
    }

private:
    static void SetEnv(const char* value)
    {
#if defined(_WIN32)
        _putenv_s("UNREAL_SYMBOL_BUNDLES", value != nullptr ? value : "");
#else
        if (value != nullptr)
            setenv("UNREAL_SYMBOL_BUNDLES", value, 1);
        else
            unsetenv("UNREAL_SYMBOL_BUNDLES");
#endif
    }

    bool _ringBefore = true;
    bool _ringOff = false;
    bool _bundlesOff = false;
};

/// The data folder: --data-dir, else UNREAL_DATA_DIR, else the core's own search (beside the binary)
void ApplyDataDir(const Options& o)
{
    std::string dir = o.dataDir;
    if (dir.empty())
    {
        if (const char* env = std::getenv("UNREAL_DATA_DIR"); env != nullptr && env[0] != '\0')
            dir = env;
    }
    if (!dir.empty())
        FileHelper::SetResourcesPathOverride(dir);
}

/// LOAD "" into a machine that just booted, on this thread: the 128K menu left for 48 BASIC first, then the typer,
/// both advanced by the frames run here. "" when typed, else why not
std::string TypeTapeLoad(Emulator& emulator)
{
    // The ROM's boot (the 128K's RAM test, the menu) before the editor exists
    emulator.RunNFrames(100);
    Memory* memory = emulator.GetMemory();
    if (memory != nullptr && BasicEncoder::detectState(memory) == BasicEncoder::BasicState::Menu128K)
    {
        BasicEncoder::navigateToBasic48K(&emulator);
        emulator.RunNFrames(50);
    }
    DebugManager* debug = emulator.GetDebugManager();
    CommandTyper* typer = debug != nullptr ? debug->GetCommandTyper() : nullptr;
    if (typer == nullptr)
        return "no command typer on this machine";
    if (!typer->Request("LOAD \"\""))
        return "the command typer is busy";
    bool met = false;
    emulator.RunFramesUntil(
        3000, [] { return true; }, [typer] { return typer->GetStatus() == CommandTyper::Status::Done; }, true, met);
    if (!met)
    {
        typer->Abort();
        return "LOAD \"\" was not typed within 3000 frames";
    }
    const CommandTyper::Result result = typer->GetResult();
    if (CommandTyper::Succeeded(result))
        return {};
    return result.message.empty() ? std::string(CommandTyper::FailureName(result.failure)) : result.message;
}

std::string Hex16(uint16_t value)
{
    static const char* digits = "0123456789ABCDEF";
    std::string text = "$0000";
    for (int i = 0; i < 4; ++i)
        text[4 - i] = digits[(value >> (i * 4)) & 0xF];
    return text;
}

/// The budget as plan steps (input first)
StateNode BudgetPlan(const Options& o, const EmulatorContext& context)
{
    StateNode root = StateNode::Object();
    root["version"] = 1;
    StateNode steps = StateNode::Array();
    if (!o.keys.empty())
    {
        StateNode events = StateNode::Array();
        for (const KeyEvent& k : o.keys)
        {
            StateNode e = StateNode::Object();
            e["frame"] = static_cast<uint64_t>(k.frame);
            e["key"] = k.key;
            e["hold"] = static_cast<uint64_t>(k.hold);
            events.push(std::move(e));
        }
        StateNode step = StateNode::Object();
        step["op"] = "input";
        step["events"] = std::move(events);
        steps.push(std::move(step));
    }
    // A counted budget past one step's limit: a repeat of whole steps, then the rest. Runs on the plan's timeline, so
    // the split ends where one run of the whole length would
    auto counted = [&steps](const char* op, const char* field, uint64_t total, uint64_t limit) {
        auto one = [&](uint64_t amount) {
            StateNode run = StateNode::Object();
            run["op"] = op;
            run["name"] = "budget";
            run[field] = amount;
            return run;
        };
        if (total > limit)
        {
            StateNode repeat = StateNode::Object();
            repeat["op"] = "repeat";
            repeat["count"] = total / limit;
            StateNode inner = StateNode::Array();
            inner.push(one(limit));
            repeat["steps"] = std::move(inner);
            steps.push(std::move(repeat));
        }
        if (total % limit != 0 || total <= limit)
            steps.push(one(total > limit ? total % limit : total));
    };
    if (o.frames || o.seconds)
    {
        uint64_t frames = o.frames ? *o.frames : 0;
        if (o.seconds)
        {
            const double rate = context.config.intfq != 0 ? static_cast<double>(context.config.intfq) : 50.0;
            frames = static_cast<uint64_t>(std::llround(std::ceil(*o.seconds * rate)));
        }
        counted("run_frames", "frames", std::max<uint64_t>(1, frames), plan::kMaxRunFrames);
    }
    else if (o.tstates)
        counted("run", "tstates", *o.tstates, plan::kMaxRunTStates);
    else
    {
        StateNode run = StateNode::Object();
        run["name"] = "budget";
        if (o.untilPc)
        {
            run["op"] = "run";
            run["tstates"] =
                std::min<uint64_t>(plan::kMaxRunTStates, static_cast<uint64_t>(o.maxFrames) *
                                                             std::max<uint64_t>(1, context.GetFrameTStates()));
            run["until_pc"] = Hex16(*o.untilPc);
            if (o.untilPage)
                run["until_page"] = static_cast<uint64_t>(*o.untilPage);
        }
        else
        {
            run["op"] = "run_until";
            if (!o.untilText.empty())
                run["text"] = o.untilText;
            if (o.untilStable)
            {
                run["screen"] = "stable";
                run["stable_frames"] = static_cast<uint64_t>(*o.untilStable);
            }
            if (!o.untilIf.empty())
                run["if"] = o.untilIf;
            run["max_frames"] = static_cast<uint64_t>(o.maxFrames);
        }
        steps.push(std::move(run));
    }
    root["steps"] = std::move(steps);
    return root;
}

/// The end: the state as an observation, then the asked-for picture and snapshot
StateNode EndPlan(const std::string& screenshot, const std::string& checkpoint)
{
    StateNode root = StateNode::Object();
    root["version"] = 1;
    StateNode steps = StateNode::Array();
    StateNode state = StateNode::Object();
    state["op"] = "read_state";
    state["name"] = "end";
    steps.push(std::move(state));
    if (!screenshot.empty())
    {
        StateNode capture = StateNode::Object();
        capture["op"] = "capture";
        capture["path"] = screenshot;
        steps.push(std::move(capture));
    }
    if (!checkpoint.empty())
    {
        StateNode save = StateNode::Object();
        save["op"] = "checkpoint";
        save["path"] = checkpoint;
        steps.push(std::move(save));
    }
    root["steps"] = std::move(steps);
    return root;
}

bool ReadText(const std::string& path, std::string& text, std::string& error)
{
    std::ifstream in(FileHelper::ToFsPath(path), std::ios::binary);
    if (!in)
    {
        error = "cannot read '" + path + "'";
        return false;
    }
    std::ostringstream all;
    all << in.rdbuf();
    text = all.str();
    return true;
}

bool EnsureParent(const std::string& path, std::string& error)
{
    const std::filesystem::path parent = FileHelper::ToFsPath(path).parent_path();
    if (parent.empty())
        return true;
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec && !std::filesystem::is_directory(parent))
    {
        error = "cannot create the folder of '" + path + "': " + ec.message();
        return false;
    }
    return true;
}

/// What the run did, for the status document
struct Outcome
{
    int code = kExitOk;
    std::string reason;  ///< budget, condition, not_met, halt_di, plan_passed, plan_failed, io, ...
    std::string message;
    StateNode plan;   ///< the plan's report (ReportNode) when one ran
    StateNode state;  ///< the end state (read_state)
};

}  // namespace

bool CheckOutputPaths(const std::vector<std::string>& inputs, const std::vector<std::string>& outputs,
                      std::string& error)
{
    namespace fs = std::filesystem;
    auto key = [](const std::string& path) {
        std::error_code ec;
        const fs::path canonical = fs::weakly_canonical(FileHelper::ToFsPath(path), ec);
        return ec ? FileHelper::ToFsPath(path).lexically_normal() : canonical;
    };
    std::set<fs::path> seen;
    for (const std::string& output : outputs)
    {
        if (output.empty())
            continue;
        const fs::path k = key(output);
        if (!seen.insert(k).second)
        {
            error = "two outputs are written to '" + output + "'";
            return false;
        }
        for (const std::string& input : inputs)
        {
            if (input.empty())
                continue;
            std::error_code ec;
            const bool same =
                key(input) == k || fs::equivalent(FileHelper::ToFsPath(input), FileHelper::ToFsPath(output), ec);
            if (same)
            {
                error = "the output '" + output + "' would overwrite the input '" + input + "'";
                return false;
            }
        }
    }
    return true;
}

int Run(const Options& o, std::ostream& out, std::ostream& err)
{
    const Clock::time_point started = Clock::now();
    auto refuse = [&](int code, const std::string& message) {
        err << "unreal-runner: " << message << "\n";
        return code;
    };

    // Inputs and outputs, before the core starts
    std::vector<MediaArg> media = o.media;
    for (MediaArg& m : media)
    {
        if (!FileHelper::FileExists(m.path) && !FileHelper::FolderExists(m.path))
            return refuse(kExitIo, "no such file: " + m.path);
        if (m.kind == MediaKind::Auto)
        {
            m.kind = KindOf(m.path);
            if (m.kind == MediaKind::Auto)
                return refuse(kExitUsage, "unknown file type '" + m.path + "': give --snapshot, --tape or --disk");
        }
    }
    const std::string status = o.noStatus ? std::string() : ResolveOutput(o.outDir, o.status);
    const std::string screenshot = ResolveOutput(o.outDir, o.screenshot);
    const std::string checkpoint = ResolveOutput(o.outDir, o.checkpoint);
    const std::string audio = ResolveOutput(o.outDir, o.audio);
    const std::string planOut = ResolveOutput(o.outDir, o.planOut);
    std::vector<std::string> inputs;
    for (const MediaArg& m : media)
        inputs.push_back(m.path);
    inputs.insert(inputs.end(), o.labels.begin(), o.labels.end());
    if (!o.plan.empty())
        inputs.push_back(o.plan);
    const std::vector<std::string> outputs = {status, screenshot, checkpoint, audio, planOut};
    std::string error;
    if (!CheckOutputPaths(inputs, outputs, error))
        return refuse(kExitUsage, error);
    std::string planText;
    if (!o.plan.empty() && !ReadText(o.plan, planText, error))
        return refuse(kExitIo, error);
    for (const std::string& output : outputs)
        if (!output.empty() && !EnsureParent(output, error))
            return refuse(kExitIo, error);

    // The core: logging, data, symbols
    ApplyDataDir(o);
    const LoggerLevel level = o.verbosity >= 2   ? LoggerLevel::LogInfo
                              : o.verbosity == 1 ? LoggerLevel::LogWarning
                                                 : LoggerLevel::LogError;
    if (o.verbosity == 0)
        Logger::MuteSilent();
    // The ROM symbol bundles serve symbolic plans and conditions; a plain run does not read them (UNREAL_SYMBOL_BUNDLES
    // given by the caller wins)
    ProcessSwitches switches;  // declared before the machine: put back after it is removed
    if (o.plan.empty() && o.untilIf.empty())
        switches.SymbolBundlesOff();

    // The model: --model, the snapshot's, PENTAGON for a disk, else the config default
    std::string model = o.model;
    uint32_t ramKb = o.ramKb;
    for (const MediaArg& m : media)
    {
        if (!model.empty())
            break;
        if (m.kind == MediaKind::Snapshot)
        {
            uint32_t snapshotRam = 0;
            if (!SnapshotLauncher::RequiredModel(m.path, model, snapshotRam, error))
                return refuse(kExitIo, error);
            if (ramKb == 0)
                ramKb = snapshotRam;
        }
        else if (m.kind == MediaKind::Disk)
            model = "PENTAGON";
    }
    // Nobody presents frames here: no present ring (12 frame copies and a copy at every frame end); the captures read
    // the frame as drawn, which is the finished frame at the run's frame-end stops
    switches.PresentRingOff();
    // Deterministic runs: the RAM starts zeroed (the shipped configs randomize it)
    // No sound synthesis unless someone listens (--audio, --sound): [SOUND] Enabled = 0. The chips' state is still
    // tracked, so the program sees the same machine and the pictures and snapshots are the same
    const bool sound = o.sound || !audio.empty();
    const std::function<void(CONFIG&)> configOverride = [sound](CONFIG& config) {
        config.ramPowerOn = RamPowerOn::Zero;
        if (!sound)
            config.sound.enabled = 0;
    };
    EmulatorManager& manager = *EmulatorManager::GetInstance();
    std::shared_ptr<Emulator> emulator;
    std::string modelName;
    if (model.empty())
        emulator = manager.CreateEmulator("runner", level, configOverride);
    else
    {
        machines::ResolvedName found;
        if (!machines::Resolve(model, ramKb, found, error))
        {
            // The planes' hint names their route; here the names are in the reference
            const size_t hint = error.find(" (GET /api/");
            if (hint != std::string::npos)
                error = error.substr(0, hint) + " (unreal-runner --help names them)";
            return refuse(kExitUsage, error);
        }
        if (found.kind == machines::NameKind::ZxPoly)
            return refuse(kExitUsage, "ZX-Poly configurations are not run by unreal-runner");
        modelName = found.name;
        const uint32_t ram = found.kind == machines::NameKind::Model ? found.ramKb : 0;
        emulator = ram > 0
                       ? manager.CreateEmulatorWithModelAndRAM("runner", found.name, ram, level, &error, configOverride)
                       : manager.CreateEmulatorWithModel("runner", found.name, level, &error, configOverride);
    }
    if (!emulator)
        return refuse(kExitIo, "the machine did not start: " + (error.empty() ? std::string("see the log") : error));
    const double startupMs = MsSince(started);
    EmulatorContext* context = emulator->GetContext();
    // Every frame drawn: a turbo stretch (turbo tape warping a load) would draw one frame in N, N from the host's
    // speed, and the screenshot would show whichever frame the host's load let through (docs §13)
    if (MainLoop* loop = emulator->GetMainLoop())
        loop->SetRenderEveryFrame(true);
    // The CMOS clock (ZX-Evo, Gluk and the other DS12887 boards) in emulated time from one fixed instant, not the
    // host's clock: the ZX-Evo firmware reads it while it boots and laid out its RAM differently on every run (§13)
    if (PortDecoder* ports = context->pPortDecoder; ports != nullptr && ports->RtcChip() != nullptr)
        ports->RtcChip()->AnchorEmulatedTime(Ds12887::ToMicros(kRtcStart));
    g_verbosity = o.verbosity;
    if (context->pModuleLogger != nullptr)
        context->pModuleLogger->SetLoggerOut(&MachineLog);

    StateNode mediaNode = StateNode::Array();
    Outcome outcome;
    // The files written, in order: the plan's captures and checkpoints (by the path written: a checkpoint without an
    // extension gets the format's), the audio, the plan's report
    std::vector<std::pair<std::string, std::string>> artifacts;
    auto noteArtifacts = [&artifacts](const plan::Report& report) {
        for (const plan::Artifact& artifact : report.artifacts)
            artifacts.emplace_back(artifact.kind == "capture" ? std::string("screenshot") : artifact.kind,
                                   artifact.path);
    };
    auto finish = [&]() -> int {
        // The status reads the machine, so it is written first; the machine is removed after it
        StateNode doc = StateNode::Object();
        doc["schema"] = "unreal-runner-status";
        doc["schema_version"] = 1;
        StateNode tool = StateNode::Object();
        tool["name"] = "unreal-runner";
        tool["version"] = buildinfo::kVersion;
        tool["git"] = std::string(buildinfo::kGitBranch) + "@" + buildinfo::kGitCommit;
        doc["tool"] = std::move(tool);
        StateNode in = StateNode::Object();
        const TMemModel* current = Config::FindModelByEnum(context->config.mem_model);
        in["model"] = current != nullptr && current->ShortName != nullptr ? std::string(current->ShortName) : modelName;
        in["ram_kb"] = static_cast<uint64_t>(context->config.ramsize);
        in["sound"] = sound;
        in["media"] = std::move(mediaNode);
        if (!o.plan.empty())
            in["plan"] = o.plan;
        doc["inputs"] = std::move(in);
        StateNode exit = StateNode::Object();
        exit["code"] = outcome.code;
        exit["reason"] = outcome.reason;
        if (!outcome.message.empty())
            exit["message"] = outcome.message;
        doc["exit"] = std::move(exit);
        StateNode time = StateNode::Object();
        time["frames"] = static_cast<uint64_t>(context->emulatorState.frame_counter);
        time["tstates"] = static_cast<uint64_t>(context->emulatorState.t_states);
        if (context->config.intfq != 0)
            time["emulated_ms"] = static_cast<double>(context->emulatorState.frame_counter) * 1000.0 /
                                  static_cast<double>(context->config.intfq);
        time["startup_ms"] = startupMs;
        time["wall_ms"] = MsSince(started);
        doc["time"] = std::move(time);
        if (Z80* z80 = context->pCore != nullptr ? context->pCore->GetZ80() : nullptr)
        {
            StateNode ints = StateNode::Object();
            ints["accepted"] = static_cast<uint64_t>(z80->interruptsAccepted);
            ints["missed"] = static_cast<uint64_t>(z80->PulseStats().missed);
            doc["interrupts"] = std::move(ints);
        }
        if (outcome.state.kind != StateNode::Kind::Null)
            doc["state"] = outcome.state;
        if (outcome.plan.kind != StateNode::Kind::Null)
            doc["plan"] = outcome.plan;
        StateNode written = StateNode::Array();
        for (const auto& [kind, path] : artifacts)
        {
            std::error_code ec;
            if (path.empty() || !std::filesystem::exists(FileHelper::ToFsPath(path), ec))
                continue;
            StateNode file = StateNode::Object();
            file["kind"] = kind;
            // Absolute, whoever wrote it (a plan reports its artifacts resolved, the runner's own paths are as given)
            const std::filesystem::path absolute = std::filesystem::weakly_canonical(FileHelper::ToFsPath(path), ec);
            file["path"] = ec ? path : FileHelper::FromFsPath(absolute);
            ec.clear();
            file["size"] = static_cast<uint64_t>(std::filesystem::file_size(FileHelper::ToFsPath(path), ec));
            written.push(std::move(file));
        }
        doc["outputs"] = std::move(written);
        StateNode process = StateNode::Object();
        process["peak_rss_kb"] = PeakRssKb();
        doc["process"] = std::move(process);
        int code = outcome.code;
        if (!status.empty())
        {
            std::ofstream file(FileHelper::ToFsPath(status), std::ios::binary | std::ios::trunc);
            file << StateNodeToJsonText(doc) << "\n";
            if (!file)
            {
                err << "unreal-runner: cannot write '" << status << "'\n";
                if (code == kExitOk)
                    code = kExitIo;
            }
        }
        out << "unreal-runner: " << outcome.reason << " (exit " << code << "), " << context->emulatorState.frame_counter
            << " frames, startup " << static_cast<int>(startupMs) << " ms, wall " << static_cast<int>(MsSince(started))
            << " ms" << (outcome.message.empty() ? std::string() : ": " + outcome.message) << "\n";
        manager.RemoveEmulator(emulator->GetId());
        emulator.reset();
        return code;
    };
    auto fail = [&](int code, const std::string& reason, const std::string& message) {
        outcome.code = code;
        outcome.reason = reason;
        outcome.message = message;
        err << "unreal-runner: " << message << "\n";
        return finish();
    };

    // Labels, then media in the order given
    for (const std::string& labels : o.labels)
    {
        DebugManager* debug = emulator->GetDebugManager();
        if (debug == nullptr || !debug->GetLabelManager()->LoadLabels(labels))
            return fail(kExitIo, "io", "cannot load labels '" + labels + "'");
    }
    for (const MediaArg& m : media)
    {
        StateNode entry = StateNode::Object();
        entry["kind"] = KindName(m.kind);
        entry["path"] = m.path;
        const std::string sha1 = FileSha1(m.path);
        if (!sha1.empty())
            entry["sha1"] = sha1;
        std::string why;
        bool ok = true;
        if (m.kind == MediaKind::Snapshot)
        {
            ok = emulator->LoadSnapshot(m.path);
            if (!ok)
                why = emulator->LastSnapshotReport().reason;
        }
        else if (m.kind == MediaKind::Disk)
        {
            if (o.autostart && m.drive == 0)
            {
                const Emulator::DiskAutostartResult result = emulator->AutostartDisk(m.path, 0);
                ok = result.mounted;
                why = result.message;
                entry["autostarted"] = result.started;
            }
            else
                ok = emulator->LoadDisk(m.path, m.drive, &why);
            entry["drive"] = std::string(1, static_cast<char>('A' + m.drive));
        }
        else
        {
            ok = emulator->LoadTape(m.path, &why);
            if (ok && o.autostart)
            {
                const std::string typed = TypeTapeLoad(*emulator);
                entry["autostarted"] = typed.empty();
                if (!typed.empty())
                    entry["autostart_message"] = typed;
            }
        }
        mediaNode.push(std::move(entry));
        if (!ok)
            return fail(kExitIo, "io",
                        std::string("cannot load the ") + KindName(m.kind) + " '" + m.path + "'" +
                            (why.empty() ? std::string() : ": " + why));
    }

    // Audio: the master mix of the whole run into a WAV
    AudioCaptureAnalyzer* capture = nullptr;
    if (!audio.empty())
    {
        AnalyzerManager* analyzers =
            context->pDebugManager != nullptr ? context->pDebugManager->GetAnalyzerManager() : nullptr;
        capture = analyzers != nullptr ? analyzers->getAnalyzer<AudioCaptureAnalyzer>("audiocapture") : nullptr;
        if (capture == nullptr || context->pSoundManager == nullptr)
            return fail(kExitIo, "io", "audio capture is not available on this machine");
        analyzers->activate("audiocapture");
        if (!capture->startStreamCapture(audio, static_cast<uint32_t>(context->pSoundManager->getCoreRate()), 0, AudioSourceType::MasterMix,
                                         error))
            return fail(kExitIo, "io", "cannot write '" + audio + "': " + error);
    }

    // The run: the plan given, or the budget as one
    StateNode budget;
    if (o.plan.empty())
    {
        budget = BudgetPlan(o, *context);
        planText = StateNodeToJsonText(budget);
    }
    plan::Plan plan;
    std::vector<std::string> planInputs = inputs;
    std::vector<std::string> planOutputs;
    for (const std::string& path : {status, audio, planOut})
        if (!path.empty())
            planOutputs.push_back(path);
    std::vector<std::string> runOutputs = planOutputs;  // the end plan writes these two after the run
    for (const std::string& path : {screenshot, checkpoint})
        if (!path.empty())
            runOutputs.push_back(path);
    if (!plan::ParseText(planText, plan, error) || !plan::Validate(plan, *emulator, error, planInputs, runOutputs))
    {
        if (capture != nullptr)
            capture->stopCapture();
        return fail(kExitUsage, "invalid", (o.plan.empty() ? std::string() : std::string("plan: ")) + error);
    }
    const plan::Report report = plan::Execute(plan, *emulator);
    noteArtifacts(report);
    if (capture != nullptr)
    {
        capture->stopCapture();
        if (capture->hasStreamFailed())
            return fail(kExitIo, "io", "cannot write '" + audio + "'");
        artifacts.emplace_back("audio", audio);
    }
    if (!o.plan.empty())
    {
        outcome.plan = plan::ReportNode(report);
        out << plan::ReportText(report) << "\n";
        if (!planOut.empty())
        {
            std::ofstream file(FileHelper::ToFsPath(planOut), std::ios::binary | std::ios::trunc);
            file << StateNodeToJsonText(outcome.plan) << "\n";
            if (!file)
                return fail(kExitIo, "io", "cannot write '" + planOut + "'");
            artifacts.emplace_back("plan_out", planOut);
        }
        outcome.code = report.ok ? kExitOk : kExitPlanFailed;
        outcome.reason = report.ok ? "plan_passed" : "plan_failed";
        if (!report.ok)
            outcome.message = report.error.empty() ? report.failure.message : report.error;
    }
    else if (report.ok)
    {
        outcome.code = kExitOk;
        outcome.reason = o.HasUntil() ? "condition" : "budget";
    }
    else if (!report.error.empty())
        return fail(kExitIo, "io", report.error);
    else if (report.failure.op == "input")  // --keys names a key the machine does not have: a usage error
        return fail(kExitUsage, "invalid", "--keys: " + report.failure.message);
    else if (report.failure.op == "run_until" || (report.failure.op == "run" && o.untilPc))
    {
        outcome.code = kExitNotMet;
        outcome.reason = "not_met";
        outcome.message = report.failure.message;
    }
    else
    {
        outcome.code = kExitPlanFailed;
        outcome.reason = "stopped";
        outcome.message = report.failure.message;
    }

    // HALT with interrupts off: the CPU stopped for good. A budget run's verdict only: a plan judges its own end
    if (o.plan.empty() && outcome.code == kExitOk && context->pCore != nullptr)
    {
        const Z80* z80 = context->pCore->GetZ80();
        if (z80 != nullptr && z80->halted && !z80->iff1)
        {
            outcome.code = kExitCpuStopped;
            outcome.reason = "halt_di";
            outcome.message = "HALT with interrupts off at PC " + Hex16(z80->pc);
        }
    }

    // The end state and the asked-for picture / snapshot
    plan::Plan end;
    if (!plan::ParseText(StateNodeToJsonText(EndPlan(screenshot, checkpoint)), end, error) ||
        !plan::Validate(end, *emulator, error, planInputs, planOutputs))
        return fail(kExitIo, "io", error);
    const plan::Report endReport = plan::Execute(end, *emulator);
    noteArtifacts(endReport);
    if (!endReport.observations.empty())
        outcome.state = endReport.observations.front().data;
    if (!endReport.ok)
        return fail(kExitIo, "io", endReport.error.empty() ? endReport.failure.message : endReport.error);
    return finish();
}

}  // namespace runner
