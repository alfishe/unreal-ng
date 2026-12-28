#pragma once

#include "common/base64.h"
#include "emulator/io/network/networkmanager.h"
#include "emulator/execution/companionregistry.h"
#include "emulator/execution/runpacer.h"
#include "emulator/execution/runcontrol.h"
#include "debugger/debugerror.h"
#include "debugger/watch/framewatch.h"
#include "emulator/execution/scriptsession.h"
#include "emulator/preset/machinepreset.h"
#include "emulator/zxpoly/zxpolygroup.h"
#include "debugger/memory/memorycounters.h"
#include "debugger/memory/memoryread.h"
#include "debugger/memory/memorywatch.h"
#include "debugger/media/sectorwrite.h"
#include "debugger/pchistory/pchistory.h"
#include "debugger/timeline/twintimeline.h"
#include "debugger/ports/portwrite.h"
#include "debugger/snapshot/debugsnapshot.h"
#include "debugger/search/memorysearch.h"
#include "debugger/boards/debugboards.h"
#include "debugger/targets/cpuview.h"
#include "emulator/state/statenodejson.h"
#include "emulator/io/keyboard/pckey.h"
#include "emulator/machinecatalog.h"
#include "emulator/ports/models/profiboard.h"
#include <algorithm>
#include <functional>
#include <optional>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <debugger/plan/plancontrol.h>
#include <debugger/analyzers/peephole/peepholecontrol.h>
#include <debugger/interrupts/irqcontrol.h>
#include <debugger/waits/waitscontrol.h>
#include <emulator/platforms/tsconf/displaylogcontrol.h>
#include <debugger/invariants/invariantcontrol.h>
#include <emulator/emulator.h>
#include <emulator/state/statenodejson.h>
#include <emulator/io/ide/cdaudiocontrol.h>
#include <emulator/io/controllers/controllercontrol.h>
#include <emulator/actions/actionregistry.h>
#include <emulator/actions/contextstate.h>
#include <emulator/actions/surfacesapi.h>
#include <emulator/companions/streamdeckapi.h>
#include <emulator/monitoring/monitoringapi.h>
#include <emulator/execution/automationgate.h>
#ifdef ENABLE_CONTROLLERS
#include "hostinputcontrol.h"
#endif
#ifdef ENABLE_SWSIGNATURE
#include "signaturecontrol.h"
#endif
#include <emulator/media/mediacontrol.h>
#include <emulator/slots/slotcontrol.h>
#include <emulator/sound/midi/midicontrol.h>
#include <emulator/emulatormanager.h>
#include <emulator/rzx/rzxlauncher.h>
#include <loaders/snapshot/snapshotlauncher.h>
#include <loaders/snapshot/statetransfercontrol.h>
#include <emulator/memory/memory.h>
#include <emulator/memory/memoryaccesstracker.h>
#include <emulator/memory/memorymap.h>  // TD-3 sparse map + hexdump
#include <emulator/cpu/z80.h>
#include <emulator/io/fdc/fdd.h>
#include <emulator/io/fdc/diskimage.h>
#include <emulator/io/tape/tape.h>
#include <tapeaudio/tapeaudioimporter.h>
#include <tapeaudio/tapeaudiorenderer.h>
#include <emulator/video/screen.h>
#include <emulator/video/next/nextlayerimage.h>
#include <emulator/sound/soundcharactersettings.h>
#include <emulator/sound/chips/neogs/neogsmedia.h>
#include <emulator/memory/atm/evoflashrequest.h>
#include <emulator/sound/soundmanager.h>
#include <emulator/sound/chips/soundchip_ay8910.h>
#include <emulator/sound/chips/gs/firmware/gsfirmwareobjects.h>
#include <emulator/sound/chips/gs/gszxdmatrace.h>
#include <emulator/sound/chips/gs/gsprofilereport.h>
#include <emulator/sound/chips/gs/gsanalysisreport.h>
#include <emulator/sound/chips/gs/gsslotstats.h>
#include <emulator/sound/chips/gs/soundchip_gs.h>
#include <base/featuremanager.h>
#include <debugger/disassembler/z80disasm.h>
#include <debugger/debugmanager.h>
#include <debugger/ttd/ttdcontrol.h>
#include <debugger/breakpoints/breakpointmanager.h>
#include <debugger/breakpoints/breakpointcondition.h>
#include <debugger/callbacks/scriptcallbacks.h>
#include <set>
#include <debugger/breakpoints/breakpointio.h>
#include <debugger/breakpoints/breakpointselection.h>
#include <debugger/breakpoints/eventkinds.h>
#include "debugger/tracecontrol/tracecontrol.h"
#include "debugger/analyzers/analysis/analysiscontrol.h"
#include "emulator/jobs/jobcontrol.h"
#include "debugger/markup/markupcontrol.h"
#include "debugger/analyzers/profile/profilecontrol.h"
#include <debugger/labels/labelmanager.h>
#include "debugger/labels/symbolcontrol.h"
#include "debugger/asm/asmcontrol.h"
#include <debugger/analyzers/analyzermanager.h>
#include <debugger/analyzers/osaware/osaware_event.h>
#include <debugger/analyzers/trdos/trdosanalyzer.h>
#include <debugger/analyzers/rom-print/screenocr.h>
#include <emulator/video/screenshotter.h>
#include <emulator/cpu/opcode_profiler.h>
#include <debugger/keyboard/debugkeyboardmanager.h>
#include <debugger/mouse/debugmousemanager.h>
#include <debugger/joystick/debugjoystickmanager.h>
#include <debugger/ttd/timetravelcontroller.h>
#include <debugger/ttd/machinestatehash.h>
#include <debugger/ttd/ttdfileinfo.h>
#include <debugger/ttd/ttdprobe.h>
#include <debugger/analyzers/audiocapture/audiocaptureanalyzer.h>
#include <debugger/analyzers/sectiontimer/sectiontimeranalyzer.h>
#include <debugger/analyzers/aylog/ayloganalyzer.h>
#include <debugger/analyzers/coverage/coverageanalyzer.h>
#include <debugger/analyzers/coverage/coverageexport.h>
#include <debugger/assembler/z80textassembler.h>
#include <debugger/listing/listingparser.h>
#include <debugger/listing/sourcecontrol.h>
#include <emulator/platform.h>
#include <emulator/ports/portdecoder.h>
#include <emulator/config.h>
#include <emulator/memory/devicememory.h>
#include <emulator/sound/audiomixer.h>
#include <emulator/video/framebufferexport.h>
#include <emulator/ports/models/sprinter/sprinterbios.h>
#include <emulator/video/screendigest.h>
#include <emulator/capture/recordingcontrol.h>
#include <emulator/media/recentfiles.h>
#include <filesystem>
#include <map>
#include <system_error>
#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#include "recordingrequest.h"
#include <atomic>
#include <ctime>
#include <filesystem>
#endif
#include <3rdparty/tinywav/tinywav.h>
#include <cctype>
#include <cmath>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <thread>
#include <debugger/ttd/ttdexternalevents.h>
#include "../../../automation.h"
#include "../../../temporalstatus.h"
#include "emulator/video/viewportcontrol.h"
#include "emulator/video/windowrecording.h"
#include "../../../windowdisplay.h"
#include "../../../common/guicall.h"
#include "../../../operationsstatus.h"
#include <emulator/io/rtc/rtcaccess.h>
#include <emulator/io/sprinter/isa/isaaccess.h>
#include <emulator/io/network/traffic/trafficaccess.h>
#include <emulator/io/network/vnet/ethernetaccess.h>
#include <emulator/state/devicecatalog.h>
#include <emulator/state/devicestate.h>
#include <common/stringhelper.h>
#include <debugger/ports/nextregwrite.h>
#include <emulator/io/z80n/nextregjournal.h>
#include <emulator/io/z80n/nextdivmmcjournal.h>
#include <emulator/io/z80n/nextintjournal.h>
#include <emulator/io/z80n/nextsdjournal.h>
#include <emulator/bus/bustrace.h>
#include <emulator/io/z80n/nextreportquery.h>
#include <debugger/history/historycontrol.h>
#include "../bindings/python_porttrace.h"
#include "../bindings/python_vdac2.h"
#include "../bindings/python_vdac4.h"

namespace py = pybind11;


/// Shared page-index validation for the page_* bindings: an invalid index
/// must raise instead of silently returning zeros or touching memory outside
/// the page (a negative cache/misc page reads before the buffer)

/// How a direct run ended, for emu.step / emu.steps
inline py::dict StepOutcome(const Emulator& emulator, unsigned executed)
{
    const Emulator::BreakpointStop& stop = emulator.LastDirectStop();
    py::dict result;
    result["executed"] = executed;
    result["stopped"] = stop.hit;
    if (stop.hit)
    {
        result["breakpoint_id"] = stop.breakpointId;
        result["address"] = stop.address;
        result["access"] = BreakpointHitKindName(stop.kind);
    }
    return result;
}

/// The breakpoints of a CPU by its name ("main" or "", "gs": the sound card's CPU); ValueError for another name
inline BreakpointManager* PythonBreakpoints(Emulator& self, const std::string& cpuName)
{
    DebugCpuId cpu = DebugCpuId::Main;
    if (!DebugManager::ParseCpuName(cpuName, cpu))
        throw py::value_error("cpu must be 'main', 'gs' or 'ms'");
    EmulatorContext* ctx = self.GetContext();
    return ctx && ctx->pDebugManager ? ctx->pDebugManager->GetBreakpointsManager(cpu) : nullptr;
}

/// The CPU a register, memory or disassembly call names ("" or "main": the main CPU; "gs" / "ms": a sound card's,
/// cpuview.h): ValueError for an unknown name, RuntimeError for a card CPU that is not there
inline DebugCpuId PythonCpu(Emulator& self, const std::string& name)
{
    DebugCpuId cpu = DebugCpuId::Main;
    if (name.empty())
        return cpu;
    if (!DebugManager::ParseCpuName(name, cpu))
        throw py::value_error(DebugError::WithCode("cpu must be 'main', 'gs' or 'ms'", DebugError::kInvalidArgument));
    const std::string error = CpuView::Select(self.GetContext(), name, cpu);
    if (!error.empty())
        throw std::runtime_error(DebugError::WithCode(error, CpuView::SelectCode(name)));
    return cpu;
}

/// `length` bytes of a card CPU's own page (CpuView::PageRead); ValueError with the code when refused
inline std::vector<uint8_t> PythonCardPage(Emulator& self, DebugCpuId cpu, const std::string& type, int page,
                                           int offset, int length)
{
    std::vector<uint8_t> bytes;
    if (page < 0 || offset < 0 || length < 0)
        throw py::value_error(DebugError::WithCode("page, offset and len must be >= 0", DebugError::kInvalidArgument));
    const std::string error = CpuView::PageRead(self.GetContext(), cpu, type, static_cast<uint32_t>(page),
                                                static_cast<uint32_t>(offset), static_cast<uint32_t>(std::max(length, 1)),
                                                bytes);
    if (!error.empty())
        throw py::value_error(DebugError::WithCode(error, DebugError::kInvalidArgument));
    if (length == 0)
        bytes.clear();
    return bytes;
}

/// A page write by number on a card CPU: ValueError not_supported (its view is written instead: mem_write)
inline void PythonRefuseCardPageWrite(Emulator& self, const std::string& cpu)
{
    if (IsCardCpu(PythonCpu(self, cpu)))
        throw py::value_error(DebugError::WithCode(CpuView::kCardPageWriteRefusal, DebugError::kNotSupported));
}

/// A capability only the main CPU has (the PC history, the call trace, a machine page's disassembly): ValueError
/// not_supported for a card CPU
inline void PythonMainOnly(Emulator& self, const std::string& cpu, const std::string& what)
{
    if (const std::string refused = CpuView::MainOnly(PythonCpu(self, cpu), what); !refused.empty())
        throw py::value_error(DebugError::WithCode(refused, DebugError::kNotSupported));
}

/// The labels of the CPU a label call names ("" or "main": the main CPU's; "gs" / "ms": the sound card CPU's own store,
/// gs-debugger design §6.2); the errors of PythonCpu
inline LabelManager* PythonLabels(Emulator& self, const std::string& cpu)
{
    auto* ctx = self.GetContext();
    if (!ctx || !ctx->pDebugManager)
        return nullptr;
    return ctx->pDebugManager->GetLabelManager(PythonCpu(self, cpu));
}

inline pybind11::object StateNodeToPy(const StateNode& node);

/// A card CPU's step or run (`run`: the RunControl call): the reply's body and ok = True, or ok = False and error. The
/// machine runs until the card ends it, then is paused; the GIL is free meanwhile
inline py::dict PythonCardRun(Emulator& self,
                              const std::function<execution::RunReply(execution::RunControl&, const execution::Requester&)>& run)
{
    py::dict d;
    std::shared_ptr<Emulator> shared = EmulatorManager::GetInstance()->GetEmulator(self.GetId());
    if (!shared)
    {
        d["ok"] = false;
        d["error"] = "no emulator";
        return d;
    }
    // The automation gate as every step of a script: its session, or an implicit one
    execution::script::Check(self, execution::Origin::Python);
    const execution::Requester requester = execution::script::RequesterOf(self, execution::Origin::Python);
    execution::RunReply reply;
    {
        py::gil_scoped_release release;  // the card runs until its step ends (up to 5 s)
        execution::RunControl control(shared);
        reply = run(control, requester);
    }
    if (reply.status == execution::RunReply::Status::Revoked)
        throw std::runtime_error(reply.message);
    if (!reply.Ok())
    {
        d["ok"] = false;
        d["error"] = reply.message;
        return d;
    }
    d = StateNodeToPy(reply.body).cast<py::dict>();
    d["ok"] = true;
    return d;
}

/// A sound card CPU's step (RunControl::CardStep; `kind` in, over, out, to `address`)
inline py::dict PythonCardStep(Emulator& self, DebugCpuId cpu, const char* kind, unsigned count, uint16_t address = 0)
{
    return PythonCardRun(self, [&](execution::RunControl& control, const execution::Requester& requester) {
        return control.CardStep(requester, cpu, kind, count, address);
    });
}

/// bp / bp_read / bp_write / bp_port_in / bp_port_out: the options as keyword arguments (BreakpointManager::
/// ApplyScriptOptions). The breakpoint id, or -1 when refused
/// `condition` (empty: none) in `dialect` ("unreal", "c"); a condition that does not compile raises ValueError with
/// the reason and its column, the other refusals answer -1. `cpu` "gs": the sound card CPU's breakpoint. `stop` false:
/// it only counts its hits (BreakpointSpec::stop); `hitLog` the hits its per-hit record keeps (-1: the default, 1000;
/// 0: none), `hitLogKeep` "first" (default) or "last" (ValueError when it is neither)
inline int PythonScriptBreakpoint(Emulator& self, BreakpointTypeEnum type, uint8_t access, uint16_t address,
                                  const std::string& page, int32_t to, bool slotOnly, int32_t mask, const std::string& hits,
                                  const std::string& condition = "", const std::string& dialect = "",
                                  const std::string& cpu = "", bool stop = true, int64_t hitLog = -1,
                                  const std::string& hitLogKeep = "")
{
    BreakpointManager* bpm = PythonBreakpoints(self, cpu);
    if (!bpm)
        return -1;
    BreakpointSpec spec;
    spec.type = type;
    spec.access = access;
    spec.address = address;
    std::string error;
    if (!BreakpointManager::ApplyScriptOptions(spec, page, to, slotOnly, mask, hits, error))
        return -1;
    spec.condition = condition;
    spec.stop = stop;
    if (hitLog > static_cast<int64_t>(BreakpointHitLog::kMaxCapacity))
        throw py::value_error("hit_log must be 0.." + std::to_string(BreakpointHitLog::kMaxCapacity));
    if (hitLog >= 0)
        spec.hitLog = static_cast<uint32_t>(hitLog);
    if (!hitLogKeep.empty() && !BreakpointManager::ParseHitLogKeep(hitLogKeep, spec.hitLogKeep))
        throw py::value_error("hit_log_keep must be 'first' or 'last'");
    if (!BreakpointConditionProgram::ParseDialect(dialect, spec.conditionDialect))
        throw py::value_error("dialect must be 'unreal' or 'c'");
    const uint16_t id = bpm->AddBreakpoint(spec, error);
    if (id == BRK_INVALID && !condition.empty() && error.rfind("condition", 0) == 0)
        throw py::value_error(error);
    return id == BRK_INVALID ? -1 : static_cast<int>(id);
}

/// bp_nextreg_write / bp_nextreg_read / bp_nextreg: a ZX Next register breakpoint (BreakpointManager::ApplyNextRegOptions).
/// The breakpoint id, or -1 when refused
inline int PythonScriptNextRegBreakpoint(Emulator& self, uint8_t access, uint16_t reg, int32_t to, const std::string& doors,
                                         int32_t value, int32_t vmask, const std::string& hits)
{
    BreakpointManager* bpm = self.GetBreakpointManager();
    if (!bpm)
        return -1;
    BreakpointSpec spec;
    spec.type = BRK_NEXTREG;
    spec.access = access;
    spec.address = reg;
    std::string error;
    if (!BreakpointManager::ApplyNextRegOptions(spec, to, doors, value, vmask, hits, error))
        return -1;
    const uint16_t id = bpm->AddBreakpoint(spec, error);
    return id == BRK_INVALID ? -1 : static_cast<int>(id);
}

/// bp_beam / bp_copper (ZX Next): a place of the beam, or a copper list instruction. The breakpoint id, or -1 when refused
inline int PythonScriptPositionBreakpoint(Emulator& self, BreakpointTypeEnum type, uint16_t position, int32_t hc, int32_t to,
                                          const std::string& hits)
{
    BreakpointManager* bpm = self.GetBreakpointManager();
    if (!bpm)
        return -1;
    BreakpointSpec spec;
    spec.type = type;
    spec.access = BRK_IO_OUT;
    spec.address = position;
    if (hc > 0)
        spec.beamHc = static_cast<uint16_t>(hc);
    if (to >= 0)
    {
        spec.hasEnd = true;
        spec.addressEnd = static_cast<uint16_t>(to);
    }
    std::string error;
    if (!BreakpointManager::ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error))
        return -1;
    const uint16_t id = bpm->AddBreakpoint(spec, error);
    return id == BRK_INVALID ? -1 : static_cast<int>(id);
}

inline void ValidatePageIndex(const char* api, const std::string& type, int page, int offset)
{
    int maxPage;
    if (type == "ram") maxPage = MAX_RAM_PAGES - 1;
    else if (type == "rom") maxPage = MAX_ROM_PAGES - 1;
    else if (type == "cache") maxPage = MAX_CACHE_PAGES - 1;
    else if (type == "misc") maxPage = MAX_MISC_PAGES - 1;
    else
        throw std::invalid_argument(std::string(api) + ": unknown page type '" + type + "' (use ram, rom, cache, misc)");

    if (page < 0 || page > maxPage)
        throw std::invalid_argument(std::string(api) + ": page " + std::to_string(page) +
                                    " out of range for '" + type + "' (0-" + std::to_string(maxPage) + ")");
    if (offset < 0 || offset >= PAGE_SIZE)
        throw std::invalid_argument(std::string(api) + ": offset " + std::to_string(offset) +
                                    " out of range (0-" + std::to_string(PAGE_SIZE - 1) + ")");
}

/// @brief Python bindings for Emulator class and related functionality
/// Provides comprehensive emulator control matching CLI and WebAPI interfaces
/// StateNode -> Python object (dict / list / scalars). The one converter
/// Python needs for every DeviceState report.
inline pybind11::object StateNodeToPy(const StateNode& node)
{
    namespace py = pybind11;
    switch (node.kind)
    {
        case StateNode::Kind::Bool: return py::bool_(node.b);
        case StateNode::Kind::Int: return py::int_(node.i);
        case StateNode::Kind::Double: return py::float_(node.d);
        case StateNode::Kind::String: return py::str(node.s);
        case StateNode::Kind::Object:
        {
            py::dict d;
            for (const auto& m : node.members)
                d[py::str(m.first)] = StateNodeToPy(m.second);
            return d;
        }
        case StateNode::Kind::Array:
        {
            py::list l;
            for (const auto& item : node.items)
                l.append(StateNodeToPy(item));
            return l;
        }
        default: return py::none();
    }
}

/// None / a value as the text the shared query parsers read
inline std::string PyText(const pybind11::object& value)
{
    if (value.is_none())
        return std::string();
    return pybind11::str(value);
}

/// A bus analyzer report; an unknown bus (available: false) raises ValueError with the ids the machine has
/// A RunPacer reply: the body (with the pace); a refusal raises RuntimeError with its message
inline pybind11::object PaceReplyPy(const execution::RunReply& reply)
{
    if (!reply.Ok())
        throw std::runtime_error(reply.error + ": " + reply.message);
    return StateNodeToPy(reply.body);
}

/// The instance's pacer (made on first use)
inline std::shared_ptr<execution::RunPacer> PacerOfPy(Emulator& self)
{
    const std::shared_ptr<execution::RunPacer> pacer =
        execution::RunPacer::For(EmulatorManager::GetInstance()->GetEmulator(self.GetId()));
    if (!pacer)
        throw std::runtime_error("no emulator");
    return pacer;
}

inline pybind11::object BusReplyToPy(const StateNode& node)
{
    const StateNode* available = node.find("available");
    if (available && available->kind == StateNode::Kind::Bool && !available->b)
    {
        const StateNode* description = node.find("description");
        throw pybind11::value_error(description ? description->s : "bus not available");
    }
    return StateNodeToPy(node);
}

/// One time-travel verb through TTDControl, the layer every surface shares (Phase 5, Step 1)
inline ttd::TTDReply TtdRunPy(Emulator& self, const std::string& verb, std::map<std::string, std::string> options = {})
{
    return ttd::TTDControl(self.GetContext()).Execute({verb, std::move(options)});
}

/// A card move's reply as a script sees it: the body; a refusal with ok False and error; a bad request raises
inline pybind11::object TtdCardReplyPy(const ttd::TTDReply& reply)
{
    if (reply.error == ttd::TTDControlError::BadRequest)
        throw pybind11::value_error(reply.message);
    StateNode value = reply.body;
    if (!reply.Ok())
    {
        value["ok"] = false;
        value["error"] = reply.message;
    }
    return StateNodeToPy(value);
}

/// The reply's body; a failure raises RuntimeError with the message, as the bindings always did
inline const StateNode& TtdBodyOrThrow(const ttd::TTDReply& reply)
{
    if (!reply.Ok())
        throw std::runtime_error(reply.message);
    return reply.body;
}

/// A Python value as option text: True / False, an integer, a string; a list or tuple as its items joined by commas
/// (tags, watched addresses)
inline std::string TtdOptionTextPy(const pybind11::handle& o)
{
    namespace py = pybind11;
    if (py::isinstance<py::bool_>(o))
        return o.cast<bool>() ? "true" : "false";
    if (py::isinstance<py::list>(o) || py::isinstance<py::tuple>(o))
    {
        std::string text;
        for (const auto& item : o)
            text += (text.empty() ? "" : ",") + TtdOptionTextPy(item);
        return text;
    }
    return py::str(o).cast<std::string>();
}

/// Keyword arguments as TTD options (True / False, a number, a string), over the named ones
inline void TtdKwargsPy(std::map<std::string, std::string>& options, const pybind11::kwargs& kwargs)
{
    namespace py = pybind11;
    for (const auto& [key, value] : kwargs)
        if (!value.is_none())
            options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
}

/// Keyword arguments as frame watch options (docs/inprogress/2026-11-03-run-until-watches); `condition` stands for
/// `if` (a Python keyword)
inline std::vector<std::pair<std::string, std::string>> WatchKwargsPy(const pybind11::kwargs& kwargs)
{
    namespace py = pybind11;
    std::vector<std::pair<std::string, std::string>> options;
    for (const auto& [key, value] : kwargs)
        if (!value.is_none())
            options.emplace_back(py::str(key).cast<std::string>(), TtdOptionTextPy(value));
    return options;
}

/// A watch verb's outcome as a dict: the body with ok and text (error on a refusal)
inline pybind11::dict WatchOutcomePy(const framewatch::Outcome& outcome)
{
    namespace py = pybind11;
    py::dict d = StateNodeToPy(outcome.body).cast<py::dict>();
    d["ok"] = outcome.status < 400;
    if (outcome.status >= 400)
        d["error"] = outcome.text;
    d["text"] = outcome.text;
    return d;
}

/// run_until(**rules): whole frames until the rules hold at a frame end (RunControl::RunUntil); the GIL is free meanwhile
inline pybind11::dict PythonRunUntil(Emulator& self, const pybind11::kwargs& kwargs)
{
    namespace py = pybind11;
    py::dict d;
    std::shared_ptr<Emulator> shared = EmulatorManager::GetInstance()->GetEmulator(self.GetId());
    framewatch::Spec spec;
    unsigned maxFrames = 0;
    bool breakpoints = false;
    framewatch::RunSetup setup;
    std::string error;
    if (!shared)
        error = "no emulator";
    else if (!framewatch::RunOptions(WatchKwargsPy(kwargs), spec, maxFrames, breakpoints, setup, error) && error.empty())
        error = "bad options";
    if (!error.empty())
    {
        d["ok"] = false;
        d["error"] = error;
        return d;
    }
    execution::script::Check(self, execution::Origin::Python);
    const execution::Requester requester = execution::script::RequesterOf(self, execution::Origin::Python);
    execution::RunReply reply;
    {
        py::gil_scoped_release release;
        reply = execution::RunControl(shared).RunUntil(requester, spec, maxFrames, breakpoints, setup);
    }
    if (reply.status == execution::RunReply::Status::Revoked)
        throw std::runtime_error(reply.message);
    if (!reply.Ok())
    {
        d["ok"] = false;
        d["error"] = reply.message;
        return d;
    }
    d = StateNodeToPy(reply.body).cast<py::dict>();
    d["ok"] = true;
    return d;
}

/// A SourceControl reply: the body, ok = True; a refusal: ok = False, error = the message (and the hint)
inline pybind11::object SourceReplyPy(const SourceReply& reply)
{
    namespace py = pybind11;
    py::dict d = StateNodeToPy(reply.body).cast<py::dict>();
    d["ok"] = reply.Ok();
    if (!reply.Ok())
        d["error"] = reply.message;
    return std::move(d);
}

/// A source-level run (step_line, run_to_line) through RunControl, the GIL released while it runs; the body, ok
inline pybind11::object ListingRunPy(
    Emulator& self, const std::function<execution::RunReply(execution::RunControl&, const execution::Requester&)>& run)
{
    namespace py = pybind11;
    py::dict d;
    std::shared_ptr<Emulator> shared = EmulatorManager::GetInstance()->GetEmulator(self.GetId());
    if (!shared)
    {
        d["ok"] = false;
        d["error"] = "no emulator";
        return std::move(d);
    }
    execution::script::Check(self, execution::Origin::Python);
    const execution::Requester requester = execution::script::RequesterOf(self, execution::Origin::Python);
    execution::RunReply reply;
    {
        py::gil_scoped_release release;
        execution::RunControl control(shared);
        reply = run(control, requester);
    }
    if (reply.status == execution::RunReply::Status::Revoked)
        throw std::runtime_error(reply.message);
    d = StateNodeToPy(reply.body).cast<py::dict>();
    d["ok"] = reply.Ok();
    if (!reply.Ok())
        d["error"] = reply.message;
    return std::move(d);
}

/// One symbol verb through SymbolControl: keyword arguments as options (a list as a comma list), the reply's body; a
/// refusal adds ok = False and error = the message
inline pybind11::object SymbolsPy(Emulator& emulator, const std::string& verb, std::map<std::string, std::string> options,
                                  const pybind11::kwargs& kwargs)
{
    namespace py = pybind11;
    for (const auto& [key, value] : kwargs)
    {
        std::string text;
        if (py::isinstance<py::list>(value) || py::isinstance<py::tuple>(value))
        {
            for (const auto& item : value)
                text += (text.empty() ? "" : ",") + py::str(item).cast<std::string>();
        }
        else
            text = TtdOptionTextPy(value);
        options[py::str(key).cast<std::string>()] = text;
    }
    const SymbolReply reply = SymbolControl(emulator.GetContext()).Execute({verb, std::move(options)});
    StateNode value = reply.body;
    if (!reply.Ok())
    {
        value["ok"] = false;
        value["error"] = reply.message;
    }
    return StateNodeToPy(value);
}

/// One assembler-source verb through AsmControl: keyword arguments as options; a refusal adds ok = False and error
inline pybind11::object AsmPy(Emulator& emulator, const std::string& verb, std::map<std::string, std::string> options,
                              const pybind11::kwargs& kwargs)
{
    namespace py = pybind11;
    for (const auto& [key, value] : kwargs)
        options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
    const AsmReply reply = AsmControl(emulator.GetContext()).Execute({verb, std::move(options)});
    StateNode value = reply.body;
    if (!reply.Ok())
    {
        value["ok"] = false;
        value["error"] = reply.message;
    }
    return StateNodeToPy(value);
}

/// One signature verb through SignatureControl (core/swsignature: file, media, compare): keyword arguments as options;
/// the reply as a dict ({ok, ...} as WebAPI /api/v1/signature)
inline pybind11::object SignaturePy(Emulator* emulator, const std::string& verb, std::map<std::string, std::string> options,
                                    const pybind11::kwargs& kwargs)
{
#ifdef ENABLE_SWSIGNATURE
    for (const auto& [key, value] : kwargs)
        options[pybind11::str(key).cast<std::string>()] = TtdOptionTextPy(value);
    unrealng::swsignature::SignatureReply reply;
    {
        pybind11::gil_scoped_release release;  // hashing a disk image takes a while; the media verb reads slots only
        reply = unrealng::swsignature::SignatureControl(emulator != nullptr ? emulator->GetContext() : nullptr)
                    .Execute({verb, std::move(options)});
    }
    return StateNodeToPy(reply.ToValue());
#else
    (void)emulator;
    (void)verb;
    (void)options;
    (void)kwargs;
    pybind11::dict reply;
    reply["ok"] = false;
    reply["error"] = "unavailable";
    reply["message"] = "built without the signature library (ENABLE_SWSIGNATURE)";
    return reply;
#endif
}

/// A coverage query's answer; a bad argument raises ValueError
inline pybind11::object TtdCoveragePy(const ttd::TTDReply& reply)
{
    if (reply.error == ttd::TTDControlError::BadRequest)
        throw pybind11::value_error(reply.message);
    return StateNodeToPy(reply.body);
}

/// A seek's answer as a dict: the reply's fields; a refused seek has reached = False and
/// error = the message (seeks never raised: scripts read reached)
inline pybind11::object TtdSeekPy(const ttd::TTDReply& reply)
{
    StateNode value = reply.body;
    if (!reply.Ok())
    {
        if (!value.find("error"))
            value["error"] = reply.message;
        if (!value.find("reached"))
            value["reached"] = false;
    }
    return StateNodeToPy(value);
}

/// One media verb through MediaControl (media-control-design.md): the options
/// come as keyword arguments, the reply is the dict every surface returns
/// (ok, error, message, slot, pending, revision, report and the verb's fields)
/// One ISA action through IsaAccess (every interface's call): reads return the byte, the rest True
inline pybind11::object PyIsaCycle(Emulator& self, const std::string& action, int slot, pybind11::object address, int value)
{
    uint32_t addr = 0;
    if (pybind11::isinstance<pybind11::int_>(address))
        addr = address.cast<uint32_t>();
    else if (!pybind11::isinstance<pybind11::str>(address) || !IsaAccess::ParseAddress(address.cast<std::string>(), addr))
        throw pybind11::value_error("address: an int or '#..' / '0x..' text");
    StateNode result;
    std::string error;
    if (!IsaAccess::Execute(self.GetContext(), action, slot, addr, value, "Python isa", result, error))
        throw pybind11::value_error(error);
    const StateNode* v = result.find("value");
    if (v && (action == "io_read" || action == "mem_read" || action == "io_peek" || action == "mem_peek"))
        return pybind11::int_(std::strtol(v->s.c_str() + 1, nullptr, 16));
    return pybind11::bool_(true);
}

inline pybind11::object MediaCallPy(Emulator& self, const std::string& verb, const std::string& slot,
                                    const std::string& path, const pybind11::kwargs& options)
{
    namespace py = pybind11;
    MediaRequest request;
    request.verb = verb;
    request.selector = slot;
    request.path = path;
    for (const auto& item : options)
    {
        std::string name = py::str(item.first);
        if (name == "async_")
            name = "async";  // "async" is a Python keyword: media_eject("A", async_=True)
        else if (name == "in_")
            name = "in";     // so is "in": media_write("A", "PROG.C", in_="prog.bin")
        const py::handle value = item.second;
        if (py::isinstance<py::bool_>(value))
            request.options[name] = value.cast<bool>() ? "true" : "false";
        else if (value.is_none())
            request.options[name] = "";
        else
            request.options[name] = py::str(value);
    }
    return StateNodeToPy(MediaControl(self.GetContext()).Execute(request).ToValue());
}

/// The host actions (core ActionRegistry, control surfaces actions.md §6) as Python sees them: actions() lists the
/// catalogue with whether each can run now; action(id, value, **params) runs one on the instance's actions worker and
/// waits for it (the GIL released), the dict every surface returns. A changing action passes the script gate as the
/// script's own control calls
inline pybind11::object ActionsPy(Emulator& self)
{
    actions::ActionOrigin origin;
    origin.origin = execution::Origin::Python;
    origin.identity = "python|script";
    StateNode body = StateNode::Object();
    body["instance"] = self.GetId();
    body["rev"] = static_cast<int64_t>(actions::ActionRegistry::Instance().Revision());
    StateNode& rows = body["actions"];
    rows = StateNode::Array();
    for (const actions::ActionStatus& status : actions::ActionRegistry::Instance().Statuses(self.GetId(), origin))
    {
        StateNode row = StateNode::Object();
        row["id"] = status.info.id;
        row["label"] = status.info.label;
        row["group"] = status.info.group;
        row["kind"] = actions::ValueKindName(status.info.kind);
        row["held"] = status.info.held;
        row["scope"] = automation_gate::CompanionScopeName(status.scope);
        row["needs_pause"] = status.needsPause;
        row["toggle"] = status.info.toggle;
        row["description"] = status.info.description;
        if (!status.info.params.empty())
            row["params"] = status.info.params;
        row["available"] = status.available;
        if (!status.available)
        {
            row["error"] = status.error;
            row["reason"] = status.reason;
        }
        rows.push(std::move(row));
    }
    return StateNodeToPy(body);
}

/// The instance's surface context (actions::ContextState, control surfaces architecture §6): {ok, instance, context,
/// set, by, default}; set it with action("ctx.set", "ttd")
inline pybind11::object ContextPy(Emulator& self)
{
    const actions::ContextInfo info = actions::ContextState::Instance().Get(self.GetId(), &self);
    StateNode out = StateNode::Object();
    out["ok"] = true;
    out["instance"] = self.GetId();
    out["context"] = info.context;
    out["set"] = info.set;
    out["by"] = info.by;
    out["default"] = info.fallback;
    return StateNodeToPy(out);
}

/// A Python value as a StateNode (a bool, a number, a string, a list or a dict of them)
inline StateNode PyToStateNode(const pybind11::handle& value)
{
    namespace py = pybind11;
    if (value.is_none())
        return StateNode();
    if (py::isinstance<py::bool_>(value))
        return StateNode(value.cast<bool>());
    if (py::isinstance<py::int_>(value))
        return StateNode(value.cast<int64_t>());
    if (py::isinstance<py::float_>(value))
        return StateNode(value.cast<double>());
    if (py::isinstance<py::dict>(value))
    {
        StateNode object = StateNode::Object();
        for (const auto& item : value.cast<py::dict>())
            object[py::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
        return object;
    }
    if (py::isinstance<py::list>(value) || py::isinstance<py::tuple>(value))
    {
        StateNode array = StateNode::Array();
        for (const auto& item : value)
            array.push(PyToStateNode(item));
        return array;
    }
    return StateNode(py::str(value).cast<std::string>());
}

namespace python_history
{
/// HistoryControl for the instance; a refusal raises (ValueError: bad request, KeyError: no such history)
inline StateNode Run(Emulator& self, const HistoryRequest& request)
{
    HistoryReply reply = HistoryControl::Execute(self.GetContext(), request);
    if (reply.httpStatus != 200)
    {
        const StateNode* error = reply.body.find("error");
        const std::string message = error ? error->s : "history request failed";
        if (reply.httpStatus == 404)
            throw pybind11::key_error(message);
        throw pybind11::value_error(message);
    }
    return std::move(reply.body);
}
}  // namespace python_history


/// A surface verb (actions::surfaces::Call: views, target, sessions, pin, readouts, activity, ...) with its args as
/// keywords; the reply every plane returns
inline pybind11::object SurfacesPy(const std::string& verb, const pybind11::kwargs& options)
{
    StateNode args = StateNode::Object();
    for (const auto& item : options)
        args[pybind11::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
    return StateNodeToPy(actions::surfaces::Call(verb, args).body);
}

/// A Stream Deck daemon verb (companion::streamdeck::Call: status, start, stop, restart, settings, pairing, pair,
/// pair_cancel, revoke, brightness, packs, pack, udev) with its args as keywords; the reply every plane returns
inline pybind11::object StreamDeckPy(const std::string& verb, const pybind11::kwargs& options)
{
    StateNode args = StateNode::Object();
    for (const auto& item : options)
        args[pybind11::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
    return StateNodeToPy(companion::streamdeck::Call(verb, args).body);
}

/// A monitoring verb (monitoring::Call: all, host.stats, host.clients, video.present, controllers.devices, emulator.stats,
/// debug.breakpoints, media.slots, recording.state, debug.labels, ttd.status, debug.analyzers, controllers.state,
/// game.events, devices.access) with its args as keywords (instance= an id or an index; default this emulator for an
/// instance's name); the reply every plane returns
inline pybind11::object MonitorPy(Emulator& self, const std::string& verb, const pybind11::kwargs& options)
{
    StateNode args = StateNode::Object();
    for (const auto& item : options)
        args[pybind11::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
    if (args.find("instance") == nullptr && verb != "all")
        args["instance"] = self.GetId();
    return StateNodeToPy(monitoring::Call(verb, args).body);
}

inline pybind11::object ActionPy(Emulator& self, const std::string& id, const pybind11::object& raw,
                                 const pybind11::kwargs& params)
{
    namespace py = pybind11;
    StateNode out = StateNode::Object();
    out["action"] = id;
    actions::ActionRegistry& registry = actions::ActionRegistry::Instance();
    const std::optional<actions::ActionInfo> info = registry.Find(id);
    actions::ActionValue value;
    std::string error;
    bool ok = info.has_value();
    if (!info)
        error = "unknown action '" + id + "'";
    else
    {
        value.kind = info->kind;
        if (raw.is_none())
        {
            // a press, or no steps
        }
        else if (py::isinstance<py::bool_>(raw))
        {
            value.pressed = raw.cast<bool>();
            value.level = value.pressed ? 1.0 : 0.0;
        }
        else if (py::isinstance<py::int_>(raw) || py::isinstance<py::float_>(raw))
        {
            value.delta = raw.cast<double>();
            value.level = std::clamp(value.delta, 0.0, 1.0);
            value.pressed = value.level > 0;
        }
        else if (py::isinstance<py::str>(raw))
            ok = actions::ValueFromText(info->kind, raw.cast<std::string>(), value, error);
        else
        {
            ok = false;
            error = "value: None, a bool, a number or a string";
        }
    }
    if (!ok)
    {
        out["ok"] = false;
        out["error"] = info ? "Bad Request" : "Not Found";
        out["message"] = error;
        return StateNodeToPy(out);
    }
    for (const auto& item : params)
    {
        const std::string name = py::str(item.first);
        const py::handle param = item.second;
        if (py::isinstance<py::bool_>(param))
            value.params[name] = param.cast<bool>();
        else if (py::isinstance<py::int_>(param))
            value.params[name] = param.cast<int64_t>();
        else if (py::isinstance<py::float_>(param))
            value.params[name] = param.cast<double>();
        else
            value.params[name] = py::str(param).cast<std::string>();
    }
    actions::ActionOrigin origin;
    origin.origin = execution::Origin::Python;
    origin.identity = "python|script";
    actions::ActionResult result;
    {
        py::gil_scoped_release release;  // the action runs on the instance's actions worker
        result = registry.Run(id, std::move(value), self.GetId(), origin);
    }
    out["ok"] = result.ok;
    if (!result.ok)
        out["error"] = result.error;
    out["message"] = result.message;
    out["result"] = result.body;
    return StateNodeToPy(out);
}

/// One controllers verb through ControllerControl (controller manager surfaces.md §2): the options as keyword
/// arguments (a list is joined: press=["up", "fire"]), the reply the dict every surface returns
inline pybind11::object ControllerCallPy(Emulator& self, const std::string& verb, const std::string& connector,
                                         const std::string& device, const pybind11::kwargs& options)
{
    namespace py = pybind11;
    controllers::ControllerRequest request;
    request.verb = verb;
    request.selector = connector;
    request.device = device;
    for (const auto& item : options)
    {
        std::string name = py::str(item.first);
        if (name == "async_")
            name = "async";
        if (name == "im2_leak")
            name = "im2-leak";
        const py::handle value = item.second;
        if (py::isinstance<py::bool_>(value))
            request.options[name] = value.cast<bool>() ? "true" : "false";
        else if (value.is_none())
            request.options[name] = "";
        else if (py::isinstance<py::list>(value) || py::isinstance<py::tuple>(value))
        {
            std::string list;
            for (const py::handle entry : value)
                list += (list.empty() ? "" : ",") + py::str(entry).cast<std::string>();
            request.options[name] = list.empty() ? "none" : list;
        }
        else
            request.options[name] = py::str(value);
    }
    controllers::ControllerReply reply;
    {
        py::gil_scoped_release release;  // a sync plug waits for the frame boundary
        reply = controllers::ControllerControl(self.GetContext()).Execute(request);
    }
    return StateNodeToPy(reply.ToValue());
}

/// One host controllers verb through HostInputControl (surfaces.md §2: profiles, bindings, devices; the process's,
/// not the machine's): the options as keyword arguments (a dict spec becomes its JSON), the reply as a dict
inline pybind11::object HostControllerCallPy(const std::string& verb, const pybind11::kwargs& options)
{
    namespace py = pybind11;
#ifdef ENABLE_CONTROLLERS
    controllers::HostRequest request;
    request.verb = verb;
    const py::module_ json = py::module_::import("json");
    for (const auto& item : options)
    {
        const std::string name = py::str(item.first);
        const py::handle value = item.second;
        if (py::isinstance<py::dict>(value))
            request.options[name] = json.attr("dumps")(value).cast<std::string>();
        else if (py::isinstance<py::bool_>(value))
            request.options[name] = value.cast<bool>() ? "true" : "false";
        else if (!value.is_none())
            request.options[name] = py::str(value);
    }
    std::string text;
    {
        py::gil_scoped_release release;  // runs on the host input owner's (the GUI) thread
        text = controllers::HostInputControl::Process(request).ToJson();
    }
    return json.attr("loads")(text);
#else
    (void)verb;
    (void)options;
    py::dict reply;
    reply["ok"] = false;
    reply["error"] = "unavailable";
    reply["message"] = "built without host game controllers (ENABLE_CONTROLLERS=OFF)";
    return reply;
#endif
}

/// RZX playback helpers for the bindings below
namespace python_rzx
{
    /// The RZX playback status as a dict (the WebAPI rzx/status fields)
    inline pybind11::dict StatusDict(const rzx::SessionStatus& status)
    {
        pybind11::dict d;
        d["loaded"] = status.loaded;
        d["active"] = status.active;
        d["summary"] = rzx::RzxLauncher::StatusLine(status);
        // The recording (in progress, or the last one)
        d["recording"] = status.recording;
        if (!status.recordPath.empty())
        {
            d["record_path"] = status.recordPath;
            d["record_frames"] = status.recorder.frames;
            d["record_summary"] = rzx::RzxLauncher::RecordLine(status);
        }
        if (!status.loaded)
            return d;
        const rzx::PlayerStatus& player = status.player;
        d["path"] = status.path;
        d["creator"] = status.creator;
        d["version"] = status.version;
        d["snapshot"] = status.snapshot;
        d["state"] = std::string(rzx::StateName(player.state));
        d["frame"] = player.frame;
        d["total_frames"] = player.totalFrames;
        d["block"] = player.block + 1;
        d["blocks"] = player.blocks;
        d["interrupts"] = player.interrupts;
        d["desyncs"] = player.desyncs;
        d["drift"] = player.drift;
        d["max_drift"] = player.maxDrift;
        d["snapshots_applied"] = player.snapshotsApplied;
        d["keyframes"] = player.keyframes;
        d["keyframe_bytes"] = player.keyframeBytes;
        d["keyframe_interval"] = player.keyframeInterval;
        d["reason"] = player.stopReason;
        if (player.desyncs > 0)
        {
            pybind11::dict first;
            first["kind"] = std::string(rzx::DesyncName(player.firstDesync.kind));
            first["frame"] = player.firstDesync.frame;
            first["expected"] = player.firstDesync.expected;
            first["actual"] = player.firstDesync.actual;
            first["pc"] = player.firstDesync.pc;
            d["first_desync"] = first;
        }
        return d;
    }

    inline std::string ResolveId(const std::string& id)
    {
        return id.empty() ? EmulatorManager::GetInstance()->GetSelectedEmulatorId() : id;
    }
}  // namespace python_rzx

namespace python_slots
{
    /// A kwargs value as option text: bool -> true / false, a list -> "a,b"
    inline std::string Text(const pybind11::handle& value)
    {
        if (pybind11::isinstance<pybind11::bool_>(value))
            return value.cast<bool>() ? "true" : "false";
        if (pybind11::isinstance<pybind11::list>(value) || pybind11::isinstance<pybind11::tuple>(value))
        {
            std::string list;
            for (const pybind11::handle item : value)
                list += (list.empty() ? "" : ",") + pybind11::str(item).cast<std::string>();
            return list.empty() ? "none" : list;
        }
        return pybind11::str(value).cast<std::string>();
    }

    /// One slots verb through SlotControl (ZX-bus slots architecture.md §9) on the emulator `emulatorId` ("" = the
    /// selected one); every keyword argument is a card option (dip="ym,saa" or dip=["ym", "saa"]). The reply dict
    /// every surface returns: ok, status, message and the verb's fields (a change: plan, restart.emulatorId, media)
    inline pybind11::object Call(SlotControlRequest request, const std::string& emulatorId, const pybind11::kwargs& options)
    {
        for (const auto& [key, value] : options)
            request.options += (request.options.empty() ? "" : " ") + pybind11::str(key).cast<std::string>() + "=" + Text(value);
        request.emulatorId = python_rzx::ResolveId(emulatorId);
        SlotControlReply reply;
        {
            pybind11::gil_scoped_release release;   // a restart stops and builds a machine
            reply = SlotControl::Execute(request);
        }
        return StateNodeToPy(reply.ToValue());
    }
}  // namespace python_slots

namespace PythonBindings
{
    /// The CPU held around every mutating tape / media operation of this surface (Emulator::CpuHold). RAII, so
    /// an early return cannot leave it held.
    class EmulatorPauseBracket
    {
    public:
        // The CPU held for the operation (Emulator::CpuHold, execution arbiter): nothing executes meanwhile, the
        // pause is left as it was, nothing is broadcast. Before: Pause() + a 10 ms sleep + Resume(), which lifted a
        // pause somebody else asked for meanwhile
        explicit EmulatorPauseBracket(Emulator* emulator)
        {
            if (emulator)
                _hold.emplace(*emulator, "python");
        }

    private:
        std::optional<Emulator::CpuHold> _hold;
    };

    /// General Sound host-port stimulus. These step the card's Z80, so they go
    /// through the live-input path: applied on the machine's thread at an
    /// instruction boundary and journaled for TTD replay. True when submitted;
    /// false when no card is fitted, the byte is out of range or TTD replay
    /// owns input
    inline bool SubmitGSInput(Emulator& self, ttd::TTDInputKind kind, int value = 0)
    {
        auto* ctx = self.GetContext();
        if (!ctx || !ctx->pTimeTravelHooks || value < 0 || value > 255)
            return false;
        if (!ctx->pSoundManager || !ctx->pSoundManager->getGeneralSound())
            return false;
        ttd::TTDInputEvent ev;
        ev.kind = kind;
        ev.value = static_cast<uint8_t>(value);
        return ctx->pTimeTravelHooks->SubmitLiveInput(ev);
    }

    /// region <Kempston Mouse helpers (automation-interfaces §4.6)>

    /// Manager of the emulator, or RuntimeError when there is none
    inline DebugMouseManager& MouseManagerOrThrow(Emulator& self)
    {
        auto* ctx = self.GetContext();
        DebugMouseManager* mgr = (ctx && ctx->pDebugManager) ? ctx->pDebugManager->GetMouseManager() : nullptr;
        if (!mgr)
            throw std::runtime_error("mouse manager not available");
        return *mgr;
    }

    /// Resolve a button name or raise ValueError
    inline MouseButton MouseButtonOrThrow(const std::string& name)
    {
        const auto button = DebugMouseManager::ResolveButtonName(name);
        if (!button)
            throw py::value_error("Unknown mouse button '" + name + "'. Valid: left, right, middle (or l, r, m)");
        return *button;
    }

    /// One mouse device of the machine: same keys as the WebAPI `device` object
    inline py::dict MouseDeviceDict(const MouseDeviceStatus& device)
    {
        auto hexRow = [](const uint8_t* bytes, size_t count) {
            py::list row;
            for (size_t i = 0; i < count; i++)
            {
                char text[4];
                std::snprintf(text, sizeof(text), "%02X", bytes[i]);
                row.append(std::string(text));
            }
            return row;
        };
        py::dict d;
        d["id"] = device.id;
        d["name"] = device.name;
        d["kind"] = MouseDeviceStatus::KindName(device.kind);
        d["fitted"] = device.fitted;
        d["in_use"] = device.inUse;
        d["wheel"] = device.wheel;
        d["buttons"] = static_cast<int>(device.buttons);
        d["x"] = static_cast<int>(device.x);
        d["y"] = static_cast<int>(device.y);
        d["button_mask"] = static_cast<int>(device.buttonMask);
        if (device.hasPorts)
        {
            py::dict ports;
            ports["FADF"] = static_cast<int>(device.portButtons);
            ports["FBDF"] = static_cast<int>(device.portX);
            ports["FFDF"] = static_cast<int>(device.portY);
            d["ports"] = ports;
        }
        if (device.hasSerial)
        {
            const MouseDeviceStatus::Serial& serial = device.serial;
            py::dict line;
            line["baud"] = serial.baud;
            line["receiver_baud"] = serial.receiverBaud;
            line["receiver_in_tune"] = serial.receiverInTune;
            line["receiver_enabled"] = serial.receiverEnabled;
            line["packet_in_flight"] = serial.packetInFlight;
            line["packet"] = hexRow(serial.packet, 3);
            line["packet_bytes_sent"] = static_cast<int>(serial.packetBytesSent);
            py::dict pending;
            pending["dx"] = serial.pendingDx;
            pending["dy"] = serial.pendingDy;
            line["pending"] = pending;
            line["packets_sent"] = serial.packetsSent;
            line["bytes_received"] = serial.bytesReceived;
            line["framing_errors"] = serial.framingErrors;
            line["receiver_fifo"] = hexRow(serial.fifo, serial.fifoCount);
            line["receiver_overrun"] = serial.overrun;
            d["serial"] = line;
        }
        if (device.hasPs2)
        {
            py::dict ps2;
            ps2["connected"] = device.ps2.connected;
            ps2["resolution"] = static_cast<int>(device.ps2.resolution);
            ps2["counts_per_mm"] = 1 << device.ps2.resolution;
            d["ps2"] = ps2;
        }
        if (device.hasPio)
        {
            const MouseDeviceStatus::Pio& pio = device.pio;
            py::dict out;
            for (int axis = 0; axis < 2; axis++)
            {
                const MouseDeviceStatus::Pio::Port& port = pio.port[axis];
                py::dict p;
                p["mode"] = static_cast<int>(port.mode);
                p["vector"] = static_cast<int>(port.vector);
                p["data"] = static_cast<int>(port.data);
                p["interrupt_enabled"] = port.ie;
                p["interrupt_pending"] = port.ip;
                p["under_service"] = port.ius;
                out[axis == 0 ? "a" : "b"] = p;
            }
            py::dict pending;
            pending["dx"] = pio.pendingDx;
            pending["dy"] = pio.pendingDy;
            out["pending"] = pending;
            out["buttons_port"] = static_cast<int>(pio.buttonsPort);
            out["strobes"] = pio.strobes;
            d["pio"] = out;
        }
        return d;
    }

    /// State dict: same keys as the WebAPI state object
    inline py::dict MouseStateDict(const MouseStateSnapshot& state, const std::string& warning = "")
    {
        py::dict buttons;
        buttons["left"] = state.IsPressed(MouseButton::Left);
        buttons["right"] = state.IsPressed(MouseButton::Right);
        buttons["middle"] = state.IsPressed(MouseButton::Middle);

        auto hex = [](uint8_t value) {
            char text[8];
            std::snprintf(text, sizeof(text), "0x%02X", value);
            return std::string(text);
        };
        py::dict ports;
        ports["FADF"] = static_cast<int>(state.portButtons);  // integers, same as the WebAPI
        ports["FBDF"] = static_cast<int>(state.portX);  // integers, same as the WebAPI
        ports["FFDF"] = static_cast<int>(state.portY);  // integers, same as the WebAPI

        py::dict d;
        d["x"] = state.x;
        d["y"] = state.y;
        d["buttons"] = buttons;
        d["button_mask"] = state.buttonMask;
        d["wheel"] = state.wheel;
        d["wheel_enabled"] = state.wheelEnabled;
        d["present"] = state.present;
        d["ports"] = ports;
        if (state.pendingClickButton.has_value())
        {
            py::dict pending;
            pending["button"] = DebugMouseManager::GetButtonName(*state.pendingClickButton);
            pending["frames_left"] = state.pendingClickFramesLeft;
            d["pending_click"] = pending;
        }
        else
        {
            d["pending_click"] = py::none();
        }
        d["ttd_journal"] = state.journalSupported ? "supported" : "unsupported";
        // The machine's mouse (design 2026-10-03)
        d["mouse_fitted"] = state.mouseFitted;
        d["device"] = state.device ? py::object(MouseDeviceDict(*state.device)) : py::object(py::none());
        py::list devices;
        for (const MouseDeviceStatus& device : state.devices)
            devices.append(MouseDeviceDict(device));
        d["devices"] = devices;
        py::dict queue;
        queue["ops"] = state.queuedOps;
        py::dict remaining;
        remaining["dx"] = state.glideRemainingDx;
        remaining["dy"] = state.glideRemainingDy;
        queue["glide_remaining"] = remaining;
        d["queue"] = queue;
        if (!warning.empty())
            d["warning"] = warning;
        return d;
    }

    /// Raise for a failed result (ValueError / RuntimeError), else return the state dict
    inline py::dict MouseResultOrThrow(DebugMouseManager& mgr, const MouseInjectResult& result)
    {
        switch (result.status)
        {
            case MouseInjectStatus::Ok:
                return MouseStateDict(mgr.GetState(), result.warning);
            case MouseInjectStatus::InvalidArgument:
                throw py::value_error(result.message);
            case MouseInjectStatus::NoDevice:
            case MouseInjectStatus::ReplayActive:
            case MouseInjectStatus::NoMouseFitted:
            default:
                throw std::runtime_error(result.message.empty() ? "mouse manager not available" : result.message);
        }
    }

    /// endregion </Kempston Mouse helpers>

    /// region <Kempston joystick helpers (joystick TDD §5)>

    inline DebugJoystickManager& JoystickManagerOrThrow(Emulator& self)
    {
        auto* ctx = self.GetContext();
        DebugJoystickManager* mgr = (ctx && ctx->pDebugManager) ? ctx->pDebugManager->GetJoystickManager() : nullptr;
        if (!mgr)
            throw std::runtime_error("joystick manager not available");
        return *mgr;
    }

    /// State dict: same keys as the WebAPI state object
    inline py::dict JoystickStateDict(const JoystickStateSnapshot& state, const std::string& warning = "")
    {
        py::dict buttons;
        for (const std::string& name : DebugJoystickManager::GetAllButtonNames())
            buttons[py::str(name)] = false;
        py::list pressed;
        for (const std::string& name : state.buttons)
        {
            buttons[py::str(name)] = true;
            pressed.append(name);
        }

        py::dict d;
        d["available"] = state.available;
        d["present"] = state.present;
        d["wired"] = state.wired;
        d["fit"] = state.fit;
        d["port_decoded"] = state.portDecoded;
        d["port_source"] = state.portSource;
        d["kempston_mouse_feature"] = state.mouseFeatureOn;
        d["kempston_mouse_fitted"] = state.mouseFitted;
        d["ports_text"] = DebugJoystickManager::DescribePorts(state);
        d["state"] = static_cast<int>(state.state);
        d["port_value"] = static_cast<int>(state.portValue);
        d["buttons"] = buttons;
        d["pressed"] = pressed;
        d["button_names"] = DebugJoystickManager::GetAllButtonNames();
        d["keys"] = state.keys;
        if (state.hasPads)
        {
            d["left_extras"] = state.leftExtraButtons;
            py::dict rightPad;
            rightPad["state"] = static_cast<int>(state.rightPad);
            rightPad["buttons"] = state.rightButtons;
            d["right_pad"] = rightPad;
        }
        if (state.pendingTapMask != 0)
        {
            py::dict pending;
            pending["mask"] = static_cast<int>(state.pendingTapMask);
            pending["frames_left"] = static_cast<int>(state.pendingTapFramesLeft);
            d["pending_tap"] = pending;
        }
        else
        {
            d["pending_tap"] = py::none();
        }
        if (!warning.empty())
            d["warning"] = warning;
        return d;
    }

    /// Raise for a failed result (ValueError / RuntimeError), else return the state dict
    inline py::dict JoystickResultOrThrow(DebugJoystickManager& mgr, const JoystickInjectResult& result)
    {
        switch (result.status)
        {
            case JoystickInjectStatus::Ok:
                return JoystickStateDict(mgr.GetState(), result.warning);
            case JoystickInjectStatus::InvalidArgument:
                throw py::value_error(result.message);
            case JoystickInjectStatus::NoDevice:
            case JoystickInjectStatus::ReplayActive:
            default:
                throw std::runtime_error(result.message.empty() ? "joystick manager not available" : result.message);
        }
    }

    /// Button list: a string ("up+fire", "up,fire") or a list / tuple of names -> one list string
    inline std::string JoystickNamesOrThrow(const py::object& buttons)
    {
        if (py::isinstance<py::str>(buttons))
            return buttons.cast<std::string>();
        if (py::isinstance<py::list>(buttons) || py::isinstance<py::tuple>(buttons))
        {
            std::string names;
            for (const py::handle& item : buttons)
            {
                if (!py::isinstance<py::str>(item))
                    throw py::value_error("buttons must be a string or a list of button names");
                names += (names.empty() ? "" : ",") + item.cast<std::string>();
            }
            return names;
        }
        throw py::value_error("buttons must be a string or a list of button names");
    }

    /// Python int -> long long; beyond 64 bits saturates so the manager reports it out of range
    inline long long JoystickIntOrThrow(const py::object& value, const char* name)
    {
        if (!py::isinstance<py::int_>(value))
            throw py::value_error(std::string(name) + " must be an integer");
        try
        {
            return value.cast<long long>();
        }
        catch (const py::cast_error&)
        {
            return value.cast<py::int_>() > py::int_(0) ? std::numeric_limits<long long>::max()
                                                        : std::numeric_limits<long long>::min();
        }
    }
    /// endregion </Kempston joystick helpers>

    /// Script callbacks of the Python thread (docs/features/script-callbacks.md): the functions by (emulator id, callback
    /// id). Under the GIL; emptied by PythonForgetCallbacks before the interpreter ends
    inline std::map<std::pair<std::string, uint32_t>, py::object>& PythonCallbackFunctions()
    {
        static auto* functions = new std::map<std::pair<std::string, uint32_t>, py::object>();
        return *functions;
    }
    constexpr const char* kPythonCallbackOwner = "python";
    /// Emulators the Python state gave a frame or sync callback (a chunk: no function here to keep)
    inline std::set<std::string>& PythonHookEmulators()
    {
        static auto* emulators = new std::set<std::string>();
        return *emulators;
    }

    inline ScriptCallbackManager* PythonCallbacksOf(Emulator* emulator)
    {
        EmulatorContext* context = emulator ? emulator->GetContext() : nullptr;
        return context && context->pDebugManager ? context->pDebugManager->GetScriptCallbacks() : nullptr;
    }

    inline py::dict PythonCallbackHit(const CallbackHit& hit, const CallbackInfo& info)
    {
        py::dict d;
        d["frame"] = hit.frame;
        d["t"] = hit.t;
        d["pc"] = hit.pc;
        d["address"] = hit.address;
        d["value"] = hit.value >= 0 ? py::object(py::int_(hit.value)) : py::object(py::none());
        d["breakpoint"] = hit.breakpointId;
        d["kind"] = CallbackHitKindName(hit.kind);
        d["cpu"] = DebugCpuName(static_cast<DebugCpuId>(hit.cpu));
        if (!info.event.empty())
            d["event"] = info.event;
        if (hit.arg >= 0)
            d["arg"] = hit.arg;
        py::dict regs;
        regs["af"] = hit.af; regs["bc"] = hit.bc; regs["de"] = hit.de; regs["hl"] = hit.hl;
        regs["af_"] = hit.af2; regs["bc_"] = hit.bc2; regs["de_"] = hit.de2; regs["hl_"] = hit.hl2;
        regs["ix"] = hit.ix; regs["iy"] = hit.iy; regs["sp"] = hit.sp; regs["pc"] = hit.pc;
        regs["i"] = hit.i; regs["r"] = hit.r; regs["a"] = hit.af >> 8; regs["f"] = hit.af & 0xFF;
        d["regs"] = regs;
        return d;
    }

    inline py::dict PythonCallbackInfo(const CallbackInfo& info)
    {
        py::dict d;
        d["id"] = info.id;
        d["on"] = CallbackTriggerName(info.trigger);
        d["mode"] = CallbackModeName(info.mode);
        d["owner"] = info.owner;
        d["label"] = info.label;
        d["target"] = info.target;
        d["cpu"] = DebugCpuName(info.cpu);
        d["breakpoint"] = info.breakpointId;
        if (!info.event.empty())
            d["event"] = info.event;
        d["policy"] = CallbackPolicyName(info.policy);
        d["state"] = CallbackStateName(info.state);
        if (!info.reason.empty())
            d["reason"] = info.reason;
        d["budget_us"] = info.budgetUs;
        d["ring"] = info.ring;
        d["pending"] = info.pending;
        const CallbackStats& s = info.stats;
        d["hits"] = s.hits; d["dropped"] = s.dropped; d["calls"] = s.calls; d["errors"] = s.errors;
        d["overruns"] = s.overruns; d["total_us"] = s.totalUs; d["max_us"] = s.maxUs; d["p99_us"] = s.p99Us;
        if (s.overruns > 0)
        {
            d["last_overrun_frame"] = s.lastOverrunFrame;
            d["last_overrun_us"] = s.lastOverrunUs;
        }
        if (info.mode != CallbackMode::Deferred)
        {
            d["aborted"] = s.aborted;
            d["instructions"] = info.instructions;
            d["role"] = CallbackRoleName(info.role);
        }
        if (!s.lastError.empty())
            d["last_error"] = s.lastError;
        return d;
    }

    /// on_tap / on_breakpoint / on_game_event: the id; ValueError with the reason when refused. A callable runs
    /// deferred on the Python thread; a str is a chunk of Lua source for the hook state (mode frame, the default, or
    /// sync; docs/features/script-callbacks.md "Hook state")
    inline int PythonRegisterCallback(Emulator& self, CallbackSpec spec, const py::object& fn, const std::string& policy,
                                      uint32_t budgetUs, uint32_t ring, const std::string& label,
                                      const std::string& mode, uint64_t instructions, const std::string& role)
    {
        ScriptCallbackManager* callbacks = PythonCallbacksOf(&self);
        if (!callbacks)
            throw py::value_error("no debugger on this emulator");
        const bool chunk = py::isinstance<py::str>(fn);
        if (!chunk && !PyCallable_Check(fn.ptr()))
            throw py::value_error("a function, or a chunk (Lua source that returns one) for the hook state");
        spec.owner = kPythonCallbackOwner;
        spec.mode = chunk ? CallbackMode::Frame : CallbackMode::Deferred;
        if (!mode.empty())
        {
            if (!ParseCallbackMode(mode, spec.mode))
                throw py::value_error("mode must be deferred, frame or sync, not '" + mode + "'");
            if (chunk == (spec.mode == CallbackMode::Deferred))
                throw py::value_error(chunk ? "a chunk runs in the hook state: mode frame or sync"
                                            : "a function runs deferred: frame and sync take a chunk (Lua source)");
        }
        if (chunk)
            spec.chunk = fn.cast<std::string>();
        if (!ParseCallbackPolicy(policy, spec.policy))
            throw py::value_error("policy must be suspend, disable, ignore or unpaced, not '" + policy + "'");
        spec.budgetUs = budgetUs;
        spec.ring = ring;
        spec.instructions = instructions;
        if (!ParseCallbackRole(role, spec.role))
            throw py::value_error("role must be view or logic, not '" + role + "'");
        spec.label = label.empty() && !chunk ? py::str(py::getattr(fn, "__name__", py::str(""))).cast<std::string>()
                                             : label;
        std::string error;
        const uint32_t id = callbacks->Register(spec, error);
        if (id == 0)
            throw py::value_error(error);
        if (chunk)
            PythonHookEmulators().insert(self.GetId());
        else
            PythonCallbackFunctions()[{self.GetId(), id}] = fn;
        return static_cast<int>(id);
    }

    /// The Python thread, the GIL held: run every callback with hits waiting and report each call's time
    /// True when a ring still holds hits (more than one drain takes)
    inline bool PythonDrainCallbacks()
    {
        constexpr size_t kBatch = 64;
        auto& functions = PythonCallbackFunctions();
        if (functions.empty())
            return false;
        bool more = false;
        auto* manager = EmulatorManager::GetInstance();
        std::vector<CallbackHit> hits;
        for (auto it = functions.begin(); it != functions.end();)
        {
            std::shared_ptr<Emulator> emulator = manager ? manager->GetEmulator(it->first.first) : nullptr;
            ScriptCallbackManager* callbacks = PythonCallbacksOf(emulator.get());
            CallbackInfo info;
            const uint32_t id = it->first.second;
            if (!callbacks || !callbacks->Get(id, info))
            {
                it = functions.erase(it);
                continue;
            }
            hits.clear();
            more |= callbacks->Drain(id, hits, kBatch) == kBatch;
            py::object fn = it->second;
            ++it;
            for (const CallbackHit& hit : hits)
            {
                const auto start = std::chrono::steady_clock::now();
                bool failed = false;
                std::string error;
                try
                {
                    fn(PythonCallbackHit(hit, info));
                }
                catch (py::error_already_set& raised)
                {
                    failed = true;
                    error = raised.what();
                }
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                callbacks->Report(id, static_cast<uint32_t>(std::min<int64_t>(us, 0xFFFF'FFFF)), failed, error);
            }
        }
        return more;
    }

    /// The interpreter ends: every Python callback on every emulator. The GIL held
    inline void PythonForgetCallbacks()
    {
        auto& functions = PythonCallbackFunctions();
        auto* manager = EmulatorManager::GetInstance();
        std::set<std::string> emulators = std::move(PythonHookEmulators());
        PythonHookEmulators().clear();
        for (const auto& [key, fn] : functions)
            emulators.insert(key.first);
        for (const std::string& id : emulators)
            if (std::shared_ptr<Emulator> emulator = manager ? manager->GetEmulator(id) : nullptr)
                if (ScriptCallbackManager* callbacks = PythonCallbacksOf(emulator.get()))
                    callbacks->RemoveOwner(kPythonCallbackOwner);
        functions.clear();
    }

    /// @brief Register all emulator bindings with the Python module
    /// @param m The pybind11 module to register bindings with
    inline void registerEmulatorBindings(py::module_& m)
    {
        // EmulatorManager singleton access
        m.def("emu_list", []() -> std::vector<std::string> {
            auto* mgr = EmulatorManager::GetInstance();
            return mgr->GetEmulatorIds();
        }, "List all emulator instance IDs");

        m.def("emu_count", []() -> int {
            auto* mgr = EmulatorManager::GetInstance();
            return static_cast<int>(mgr->GetEmulatorIds().size());
        }, "Get count of emulator instances");

        // The machines grouped family -> machine -> RAM size (MachineCatalog, as GET /emulator/machines):
        // machines(all=False, id="") -> {"families": [...], "current"?: {...}}
        m.def("machines", [](bool all, const std::string& id) -> py::object {
            std::string current;
            uint32_t ramKb = 0;
            if (!id.empty())
                if (auto emulator = EmulatorManager::GetInstance()->GetEmulator(id))
                {
                    current = MachineCatalog::NameOf(*emulator);
                    ramKb = EmulatorManager::GetMachineIdentity(*emulator).RamKb;
                }
            return StateNodeToPy(all ? MachineCatalog::ToState(MachineCatalog::All(), current, ramKb)
                                     : MachineCatalog::ToState(MachineCatalog::Creatable(), current, ramKb));
        }, py::arg("all") = false, py::arg("id") = "",
           "Machines by family (creatable ones unless all); with id that instance's machine is 'current'");

        // Companion clients (docs/inprogress/2026-10-16-companion-client): devices the user paired at the GUI to act
        // as the user's hands. A script lists and revokes them; it never pairs, approves or acts as one
        m.def("companions", []() -> py::object {
            return StateNodeToPy(companion::CompanionRegistry::Instance().Report());
        }, "Companion clients and pending pairings: {companions: [...], pairings: [...], approval_available, pairing_allowed}");
        // The GUI control plane's methods the program registered (gui-control-plane design §4.10), as `unreal-gui`,
        // the CLI `gui`, WebAPI /api/v1/gui. Each answers the plane's result {ok, body} or {ok: False, error, message};
        // waits up to 15 s with the GIL released (the GUI thread may want it)
        m.def("gui_list", []() -> py::object {
            StateNode result;
            {
                py::gil_scoped_release release;
                result = gui_call::CallAndWait("list", {}, StateNode::Object());
            }
            return StateNodeToPy(result);
        }, "The GUI programs on this machine: hosts[{program, windows[{id, interfaces, state, views[...]}], focus}]");
        m.def("gui_catalogue", []() -> py::object {
            StateNode catalogue;
            if (!StateNodeFromJsonText(GuiPlane::Catalogue(), catalogue))
                return StateNodeToPy(gui_call::Parse(GuiPlane::Failure(GuiPlane::kNoGui, "no GUI catalogue")));
            return StateNodeToPy(catalogue);
        }, "The GUI interfaces: interfaces[{name, level, description, state, commands[{method, params}]}]");
        m.def("gui_state", [](const std::string& target) -> py::object {
            StateNode params = StateNode::Object();
            params["target"] = target;
            StateNode result;
            {
                py::gil_scoped_release release;
                result = gui_call::CallAndWait("state", {}, params);
            }
            return StateNodeToPy(result);
        }, "A node's state, interfaces and machine: gui_state('main/screen')", py::arg("target"));
        m.def("gui_call", [](const std::string& method, const std::string& target, const py::kwargs& kwargs) -> py::object {
            StateNode params = StateNode::Object();
            for (const auto& item : kwargs)
                params[py::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
            StateNode result;
            {
                py::gil_scoped_release release;
                result = gui_call::CallAndWait(method, target, params);
            }
            return StateNodeToPy(result);
        }, "Run a GUI command: gui_call('memory.goto', addr='0x6000'), gui_call('screen.zoom', 'main/screen', factor=2)",
           py::arg("method"), py::arg("target") = "");
        m.def("companion_revoke", [](const std::string& idOrName) -> size_t {
            return companion::CompanionRegistry::Instance().Revoke(idOrName);
        }, "Revoke a companion by id or name ('all': every one); the number revoked", py::arg("id"));

        // ZX-Poly machines (EmulatorManager::CreateZXPolyMachine - the entry point
        // every surface uses): four synchronized instances of one model
        m.def("zxpoly_start", [](const std::string& model, const std::string& file,
                                 const std::string& ramPowerOn) -> std::string {
            auto* mgr = EmulatorManager::GetInstance();
            std::function<void(CONFIG&)> configOverride;
            if (!ramPowerOn.empty())
            {
                RamPowerOn mode = RamPowerOn::Random;
                if (!Config::ParseRamPowerOn(ramPowerOn, mode))
                    throw std::invalid_argument("ram_power_on must be 'random' or 'zero'");
                configOverride = Config::RamPowerOnOverride(mode);
            }
            std::string error;
            auto master = mgr->CreateZXPolyMachine("", model, file, &error, configOverride);
            if (!master)
                throw std::runtime_error("cannot start ZX-Poly: " + error);
            mgr->StartEmulatorAsync(master->GetId());
            mgr->SetSelectedEmulatorId(master->GetId());
            return master->GetId();
        }, py::arg("model") = "PENTAGON", py::arg("file") = "", py::arg("ram_power_on") = "",
           "Start a ZX-Poly machine (file: .zxp, .prom or multiloader disk); returns the master's id. "
           "ram_power_on: 'random' or 'zero' (RAM contents of all four modules; default: the model's unreal.ini)");

        // A preset machine in one call (MachinePreset, core/src/emulator/preset/machinepreset.h)
        m.def("machine_preset", [](const std::string& model, py::kwargs kwargs) -> py::object {
            MachinePresetCaller caller;
            caller.surface = "python";
            caller.takeControl = [](Emulator& emulator, const std::string& client, uint32_t, std::string&,
                                    std::string& reason) {
                return execution::script::TakeControl(emulator, execution::Origin::Python,
                                                      client.empty() ? "python" : client, reason);
            };
            caller.holdsControl = [](Emulator& emulator) {
                const unreal::UUID owner = execution::script::detail::Owner(emulator, execution::Origin::Python);
                return !owner.isNil() && emulator.GetContext() && emulator.GetContext()->HasRunControl(owner);
            };
            StateNode args = StateNode::Object();
            args["model"] = model;
            for (const auto& item : kwargs)
                args[py::str(item.first).cast<std::string>()] = PyToStateNode(item.second);
            MachinePresetReply reply;
            {
                // The verb waits for the machine to park: other Python threads run meanwhile
                py::gil_scoped_release release;
                reply = MachinePreset::Execute(args, caller);
            }
            if (!reply.Ok())
            {
                if (reply.httpStatus == 400)
                    throw std::invalid_argument(reply.message);
                throw std::runtime_error(reply.message);
            }
            return StateNodeToPy(reply.ToValue());
        }, py::arg("model"),
           "A preset machine in one call: machine_preset('48K', cards=['edge.1=kempston'], features={'kempstonmouse': False}) "
           "-> dict (id, model, ram, cards, features, muted, paused, fast_tape, control, position, text). Defaults: "
           "ram='zero', muted=True, paused=True (at power-on), fast_tape=False, take_control=True (this "
           "script's session), replace=False, select=False (True: the new machine becomes the selected one). A bad "
           "argument raises ValueError naming the valid values, a refused slot plan / feature / session "
           "RuntimeError; nothing is left behind");

        m.def("zxpoly_status", [](const std::string& id) -> py::object {
            ZXPolyGroup* group = EmulatorManager::GetInstance()->GetZXPolyGroup(id);
            if (!group)
                return py::none();
            const ZXPolyGroup::Status status = group->GetStatus();
            py::dict out;
            out["master_id"] = status.memberIds[0];
            out["locked"] = status.locked;
            out["slaves_running"] = status.slavesRunning;
            out["parallel_slaves"] = status.parallelSlaves;
            out["pipelined_slaves"] = status.pipelinedSlaves;
            out["port_3d00"] = status.port3D00;
            out["video_mode"] = status.videoMode;
            py::list modules;
            for (size_t m = 0; m < ZXPolyGroup::MODULES; m++)
            {
                py::dict module;
                module["module"] = m;
                module["id"] = status.memberIds[m];
                module["registers"] = std::vector<int>(status.registers[m].begin(), status.registers[m].end());
                modules.append(module);
            }
            out["modules"] = modules;
            out["diverged"] = status.divergence.diverged;
            out["divergence"] = status.divergence.what;
            return std::move(out);
        }, py::arg("id"), "ZX-Poly group status of any member id (None if not a ZX-Poly machine)");

        m.def("emu_get", [](const std::string& id) -> Emulator* {
            auto* mgr = EmulatorManager::GetInstance();
            auto emu = mgr->GetEmulator(id);
            return emu.get();
        }, py::return_value_policy::reference, "Get emulator by ID");

        m.def("emu_get_selected", []() -> Emulator* {
            auto* mgr = EmulatorManager::GetInstance();
            std::string selectedId = mgr->GetSelectedEmulatorId();
            if (selectedId.empty()) return nullptr;
            auto emu = mgr->GetEmulator(selectedId);
            return emu.get();
        }, py::return_value_policy::reference, "Get currently selected emulator");

        // Snapshots by emulator id (default: the selected one). A file that
        // needs another model (an SPG: TS-Conf) switches it: emulator_id is the new one
        m.def("snapshot_load", [](const std::string& path, const std::string& emulatorId, std::optional<bool> switchModel,
                                  const std::string& commit) -> py::dict {
            SnapshotLoadRequest request;
            request.emulatorId = python_rzx::ResolveId(emulatorId);
            request.path = path;
            request.switchModel = switchModel;
            request.commit = commit;
            const SnapshotLoadResult result = SnapshotLauncher::Load(request);
            py::dict d;
            d["ok"] = result.ok;
            d["message"] = result.message;
            d["emulator_id"] = result.emulator ? result.emulator->GetId() : std::string();
            d["model_switched"] = result.modelSwitched;
            d["previous_emulator_id"] = result.previousEmulatorId;
            d["required_model"] = result.requiredModel;
            // What the snapshot pipeline did: the commit that ran, or the refusal and why
            d["report"] = result.report.format.empty() ? py::none() : StateNodeToPy(result.report.ToStateNode());
            return d;
        }, "Load a snapshot; a file for another model: .spg (TSL) switches the model unless switch_model is False, an .szx saved on "
           "another model, or a .z80 / .sna the machine cannot hold (a 128K file on a 48K), is refused unless switch_model is True (or the configuration says [SNAPSHOT] SwitchModel=1). "
           "commit chooses who writes the machine: '' = the plan decides (the machine's own policy, else the legacy "
           "commit), 'legacy', or a registered policy name; the answer's report says what was done or why not",
           py::arg("path"), py::arg("emulator_id") = "", py::arg("switch_model") = py::none(), py::arg("commit") = "");

        // What loading a file would do on the machine (default: the selected one), nothing written: the file's image
        // (format, banks as size + hash, CPU, paging, extensions) and the plan (who would commit, or the refusal)
        m.def("snapshot_inspect", [](const std::string& path, const std::string& emulatorId,
                                     const std::string& commit) -> py::object {
            StateNode result;
            std::string error;
            if (!SnapshotLauncher::Inspect(python_rzx::ResolveId(emulatorId), path, commit, result, error))
                throw std::runtime_error(error);
            return StateNodeToPy(result);
        }, "Inspect a snapshot file against a machine without loading it (RuntimeError when it cannot be read)",
           py::arg("path"), py::arg("emulator_id") = "", py::arg("commit") = "");

        // The snapshot pipeline's report of the last load (None before the first)
        m.def("snapshot_report", [](const std::string& emulatorId) -> py::object {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator || emulator->LastSnapshotReport().format.empty())
                return py::none();
            return StateNodeToPy(emulator->LastSnapshotReport().ToStateNode());
        }, "What the snapshot pipeline did with the last load: commit, verdicts, per-block outcomes, warnings, refusal",
           py::arg("emulator_id") = "");

        // The machine state transfer (StateTransferControl, as WebAPI POST /snapshot/transfer, MCP transfer_state, CLI
        // snapshot transfer, Lua transfer_state): the source's (default: the selected one) running state into an
        // existing instance (to; check=True only says what would move) or a new one of a model. Returns the WebAPI's
        // report dict (ok False: refused, nothing changed); RuntimeError when there is no report (no such target, the
        // machine state coordinator refuses, a bad request)
        m.def("transfer_state", [](const std::string& to, const std::string& model, uint32_t ramSize,
                                   const std::string& symbolicId, bool check, std::optional<bool> keepFramePosition,
                                   std::optional<bool> start, const std::string& emulatorId) -> py::object {
            StateTransferRequest request;
            request.sourceId = python_rzx::ResolveId(emulatorId);
            request.to = to;
            request.model = model;
            request.ramSizeKB = ramSize;
            request.symbolicId = symbolicId;
            request.check = check;
            request.keepFramePosition = keepFramePosition;
            request.start = start;
            if (std::shared_ptr<Emulator> source = EmulatorManager::GetInstance()->GetEmulator(request.sourceId))
                execution::script::Check(*source, execution::Origin::Python, !check);   // a check only reads
            StateTransferReply reply;
            {
                py::gil_scoped_release release;   // pauses both machines, or builds a new one
                reply = StateTransferControl::Execute(request);
            }
            if (!reply.hasReport)
                throw std::runtime_error(reply.error + ": " + reply.message);
            return StateNodeToPy(reply.body);
        }, "Move a machine's running state into another instance, in memory: to='<id>' (an existing one; check=True "
           "only reports) or model='PENTAGON' (a new one; ram_size, symbolic_id, start). Returns the report: ok, mode "
           "(clone / cross-model), items (name, status copied / dropped / refused / note, detail), counts, summary, "
           "target_id; RuntimeError when no report could be made (unknown target, coordinator refusal, bad request)",
           py::arg("to") = "", py::arg("model") = "", py::arg("ram_size") = 0, py::arg("symbolic_id") = "",
           py::arg("check") = false, py::arg("keep_frame_position") = py::none(), py::arg("start") = py::none(),
           py::arg("emulator_id") = "");

        // The last save: {ok, message, format, path, machine, reason, needs, warnings} (None before the first)
        m.def("snapshot_save_report", [](const std::string& emulatorId) -> py::object {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator || emulator->LastSaveResult().path.empty())
                return py::none();
            return StateNodeToPy(emulator->LastSaveResult().ToStateNode());
        }, "What the last snapshot save did: the format, the machine the file names, the refusal reason with what would work",
           py::arg("emulator_id") = "");

        // Which formats the machine can be saved in right now, and why not
        m.def("snapshot_formats", [](const std::string& emulatorId) -> py::object {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator)
                return py::none();
            return StateNodeToPy(emulator->SnapshotSaveFormats().ToStateNode());
        }, "Which snapshot formats this machine can be saved in right now (reason and what would work for each it cannot)",
           py::arg("emulator_id") = "");

        // The files opened lately (RecentFiles; open one: emu.action("media.open_recent", index=0, kind="tape"))
        m.def("recent_files", [](const std::string& kind) -> py::object {
            if (kind != "all" && !kind.empty() && !RecentFiles::IsKind(kind))
                throw std::invalid_argument("kind '" + kind + "': all, snapshot, tape, disk, rzx, image or cd");
            return StateNodeToPy(RecentFiles::Instance().ToValue(kind));
        }, "The files opened lately, newest first ({kinds: {...}, all: [...]} or, with a kind, {kind, files})",
           py::arg("kind") = "all");
        m.def("recent_clear", [](const std::string& kind) {
            if (kind != "all" && !kind.empty() && !RecentFiles::IsKind(kind))
                throw std::invalid_argument("kind '" + kind + "': all, snapshot, tape, disk, rzx, image or cd");
            RecentFiles::Instance().Clear(kind);
        }, "Forget the recent files (one kind, or all)", py::arg("kind") = "all");
        // The core's recording presets (video_record("start", {"preset": "gameplay"}))
        m.def("recording_presets", []() -> py::object {
            return StateNodeToPy(capture::RecordingPresetsValue());
        }, "The recording presets: id, title, mode, format, container, audio, bitrates, fps, scale");

        // RZX input recordings, by emulator id (default: the selected one). A
        // model switch replaces the machine: the answer's emulator_id is the new one
        m.def("rzx_play", [](const std::string& path, const std::string& emulatorId, const std::string& desyncMode,
                             bool eiShortFrame, bool ldAirQuirk, bool ignoreLaterSnapshots, bool switchModel) -> py::dict {
            rzx::LaunchRequest request;
            request.emulatorId = python_rzx::ResolveId(emulatorId);
            request.path = path;
            if (!rzx::RzxLauncher::ParseDesyncMode(desyncMode, request.options.desyncMode))
                throw std::invalid_argument("desync_mode '" + desyncMode + "': expected strict or tolerant");
            request.options.eiShortFrameBlocksInt = eiShortFrame;
            request.options.ldAirParityQuirk = ldAirQuirk;
            request.options.ignoreLaterSnapshots = ignoreLaterSnapshots;
            request.switchModel = switchModel;
            const rzx::LaunchResult result = rzx::RzxLauncher::Play(request);
            py::dict d;
            d["ok"] = result.play.Ok();
            d["error"] = std::string(rzx::PlayErrorName(result.play.error));
            d["message"] = result.play.message;
            d["emulator_id"] = result.emulator ? result.emulator->GetId() : std::string();
            d["model_switched"] = result.modelSwitched;
            d["previous_emulator_id"] = result.previousEmulatorId;
            d["required_model"] = result.play.requiredModel;
            d["model"] = result.switchedToModel;
            if (result.emulator)
                d["status"] = python_rzx::StatusDict(result.emulator->GetRzxStatus());
            return d;
        }, "Play an RZX recording; switches to the recording's model unless switch_model is False",
           py::arg("path"), py::arg("emulator_id") = "", py::arg("desync_mode") = "strict",
           py::arg("ei_short_frame_blocks_int") = false, py::arg("ld_air_parity_quirk") = false,
           py::arg("ignore_later_snapshots") = false, py::arg("switch_model") = true);

        m.def("rzx_record", [](const std::string& path, const std::string& emulatorId) -> py::dict {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator)
                throw std::invalid_argument("no emulator '" + emulatorId + "'");
            const rzx::RecordResult result = emulator->StartRzxRecording(path);
            py::dict d;
            d["ok"] = result.ok;
            d["message"] = result.message;
            d["path"] = result.path;
            return d;
        }, "Record an RZX from the machine's state now; rzx_stop() (or a reset, a snapshot load) writes it",
           py::arg("path"), py::arg("emulator_id") = "");

        m.def("rzx_stop", [](const std::string& emulatorId) -> bool {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator)
                return false;
            if (emulator->IsRzxRecording())
                return emulator->StopRzxRecording().ok;
            return emulator->StopRzx();
        }, "Stop the RZX recording (True: written) or playback; the machine runs live", py::arg("emulator_id") = "");

        m.def("rzx_seek", [](uint64_t frame, const std::string& emulatorId) -> bool {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator)
                throw std::invalid_argument("no emulator '" + emulatorId + "'");
            std::string error;
            if (!emulator->SeekRzx(frame, &error))
                throw std::runtime_error(error);
            return true;
        }, "Move the RZX playback to the boundary after `frame` frames (RuntimeError with the reason)",
           py::arg("frame"), py::arg("emulator_id") = "");

        m.def("rzx_status", [](const std::string& emulatorId) -> py::dict {
            auto emulator = EmulatorManager::GetInstance()->GetEmulator(python_rzx::ResolveId(emulatorId));
            if (!emulator)
                throw std::invalid_argument("no emulator '" + emulatorId + "'");
            return python_rzx::StatusDict(emulator->GetRzxStatus());
        }, "RZX playback status (frame, progress, desyncs, drift)", py::arg("emulator_id") = "");

        // ZX-bus slots through SlotControl (ZX-bus slots architecture.md §9): the machine's buses, slots and cards.
        // A change (plug / remove / set / gs) restarts the machine: the reply's restart.emulatorId is the new id
        // (the selection follows it); emulator_id "" = the selected machine
        m.def("slots_state", [](const std::string& emulatorId) {
            SlotControlRequest request;
            request.verb = "list";
            return python_slots::Call(request, emulatorId, py::kwargs());
        }, "The slot report: buses, slots, fitted cards, built-in devices", py::arg("emulator_id") = "");
        m.def("slots_catalog", [](const std::string& emulatorId, const std::string& slot) {
            SlotControlRequest request;
            request.verb = "catalog";
            request.slot = slot;
            return python_slots::Call(request, emulatorId, py::kwargs());
        }, "Every card with its options and how it fits this machine (slot, fit, outcome); slot: each card planned into "
           "that slot (another bus refused, the card there now in_slot)", py::arg("emulator_id") = "", py::arg("slot") = "");
        m.def("slots_matrix", [](const std::string& table) {
            SlotControlRequest request;
            request.verb = "matrix";
            request.table = table;
            return python_slots::Call(request, "", py::kwargs());
        }, "The compatibility tables as markdown (one table, or all)", py::arg("table") = "");
        m.def("slots_plug", [](const std::string& slot, const std::string& card, const std::string& options, bool replace,
                               bool dryRun, const std::string& media, const std::string& adapter,
                               const std::string& emulatorId, const py::kwargs& cardOptions) {
            SlotControlRequest request;
            request.verb = "plug";
            request.slot = slot == "auto" ? std::string() : slot;
            request.card = card;
            request.options = options;
            request.replaceIfIncompatible = replace;
            request.dryRun = dryRun;
            request.media = media;
            request.adapter = adapter;
            return python_slots::Call(request, emulatorId, cardOptions);
        }, "Plug a card into a slot (zxbus.next, ay-socket, auto); options 'dip=ym,saa' or keywords dip='ym,saa'. "
           "Refused with the plan when it would remove a card unless replace=True; dry_run=True: the plan only; "
           "media='save'|'discard' for unsaved media of removed cards. Applied by a machine restart",
           py::arg("slot"), py::arg("card"), py::arg("options") = "", py::arg("replace") = false,
           py::arg("dry_run") = false, py::arg("media") = "", py::arg("adapter") = "", py::arg("emulator_id") = "");
        m.def("slots_remove", [](const std::string& slot, bool replace, bool dryRun, const std::string& media,
                                 const std::string& emulatorId) {
            SlotControlRequest request;
            request.verb = "remove";
            request.slot = slot;
            request.replaceIfIncompatible = replace;
            request.dryRun = dryRun;
            request.media = media;
            return python_slots::Call(request, emulatorId, py::kwargs());
        }, "Remove the card from a slot (a machine restart)", py::arg("slot"), py::arg("replace") = false,
           py::arg("dry_run") = false, py::arg("media") = "", py::arg("emulator_id") = "");
        m.def("slots_set", [](const std::string& slot, const std::string& options, bool replace, bool dryRun,
                              const std::string& media, const std::string& emulatorId, const py::kwargs& cardOptions) {
            SlotControlRequest request;
            request.verb = "set";
            request.slot = slot;
            request.options = options;
            request.replaceIfIncompatible = replace;
            request.dryRun = dryRun;
            request.media = media;
            return python_slots::Call(request, emulatorId, cardOptions);
        }, "Change a slot card's options ('dip=ym,gs' or keywords), merged over the current ones (a machine restart)",
           py::arg("slot"), py::arg("options") = "", py::arg("replace") = false, py::arg("dry_run") = false,
           py::arg("media") = "", py::arg("emulator_id") = "");
        m.def("slots_gs", [](const std::string& card, bool replace, bool dryRun, const std::string& media,
                             const std::string& emulatorId) {
            SlotControlRequest request;
            request.verb = "gs";
            request.card = card;
            request.replaceIfIncompatible = replace;
            request.dryRun = dryRun;
            request.media = media;
            return python_slots::Call(request, emulatorId, py::kwargs());
        }, "The General Sound personality (gs, gs-lw, neogs): the card in the GS slot replaced (a machine restart)",
           py::arg("card"), py::arg("replace") = false, py::arg("dry_run") = false, py::arg("media") = "",
           py::arg("emulator_id") = "");

        m.def("emu_select", [](const std::string& id) -> bool {
            auto* mgr = EmulatorManager::GetInstance();
            return mgr && mgr->SetSelectedEmulatorId(id);
        }, "Set emulator as currently selected by ID", py::arg("id"));

        // The user took control back from this script's automation session (execution arbiter design §6a)
        py::register_exception<execution::script::ControlRevoked>(m, "ControlRevoked");

        // Emulator class bindings
        m.def("callbacks_run", []() {
                  while (PythonDrainCallbacks())
                  {
                  }
              },
              "Run the callbacks with hits now (a script looping on the Python thread calls it; the idle loop does)");

        auto emulatorClass = py::class_<Emulator>(m, "Emulator")
            // Lifecycle control
            .def("start", &Emulator::Start, "Start emulator execution")
            .def("on_tap", [](Emulator& self, const py::object& fn, const std::string& kind, uint16_t address,
                              int32_t to, const std::string& page, int32_t mask, const std::string& condition,
                              const std::string& dialect, const std::string& policy, uint32_t budget_us, uint32_t ring,
                              const std::string& label, const std::string& mode, uint64_t instructions,
                              const std::string& role, const std::string& cpu, const std::string& event,
                              const std::string& chip, int32_t unit, int32_t value, int32_t vmask) -> int {
                CallbackSpec spec;
                spec.trigger = CallbackTrigger::Tap;
                if (!DebugManager::ParseCpuName(cpu, spec.cpu))
                    throw py::value_error("cpu must be 'main', 'gs' or 'ms'");
                // An event's or a register's byte: value= the bits to match, vmask= which (0xFF with value alone)
                if (value >= 0)
                {
                    spec.tap.nrValue = static_cast<uint8_t>(value);
                    spec.tap.nrMask = 0xFF;
                }
                if (vmask >= 0)
                    spec.tap.nrMask = static_cast<uint8_t>(vmask);
                if ((value >= 0 || vmask >= 0) && kind != "event" && kind != "chipreg")
                    throw py::value_error("value and vmask apply to event and chipreg taps");
                GSCardEvent cardEvent = GSCardEvent::Count;
                if (kind == "event")
                {
                    if (!ParseGSCardEvent(event.c_str(), cardEvent))
                        throw py::value_error("unknown event '" + event + "'");
                    // The machine's events are the main CPU's, the card's its CPU's
                    if (cpu.empty())
                        spec.cpu = GSCardEventIsHostSide(cardEvent) ? DebugCpuId::Main : DebugCpuId::GS;
                    spec.tap.type = BRK_EVENT;
                    spec.tap.access = 0;
                    spec.tap.address = static_cast<uint16_t>(cardEvent);
                    return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions,
                                                  role);
                }
                if (kind == "chipreg")
                {
                    SoundChipKind chipKind = SoundChipKind::Count;
                    if (!ParseSoundChipKind(chip.c_str(), chipKind))
                        throw py::value_error("chip must be ay, fm, saa, opl4, opl4wave, dac or cbl, not '" + chip + "'");
                    spec.tap.type = BRK_CHIPREG;
                    spec.tap.access = 0;
                    spec.tap.chip = static_cast<uint8_t>(chipKind);
                    spec.tap.address = address;
                    if (to >= 0)
                    {
                        spec.tap.hasEnd = true;
                        spec.tap.addressEnd = static_cast<uint16_t>(to);
                    }
                    if (unit >= 0)
                        spec.tap.chipUnit = static_cast<uint8_t>(unit);
                    spec.tap.condition = condition;
                    if (!BreakpointConditionProgram::ParseDialect(dialect, spec.tap.conditionDialect))
                        throw py::value_error("dialect must be 'unreal' or 'c'");
                    return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions,
                                                  role);
                }
                if (kind == "exec") { spec.tap.type = BRK_MEMORY; spec.tap.access = BRK_MEM_EXECUTE; }
                else if (kind == "read") { spec.tap.type = BRK_MEMORY; spec.tap.access = BRK_MEM_READ; }
                else if (kind == "write") { spec.tap.type = BRK_MEMORY; spec.tap.access = BRK_MEM_WRITE; }
                else if (kind == "port_in") { spec.tap.type = BRK_IO; spec.tap.access = BRK_IO_IN; }
                else if (kind == "port_out") { spec.tap.type = BRK_IO; spec.tap.access = BRK_IO_OUT; }
                else
                    throw py::value_error("kind must be exec, read, write, port_in, port_out, event or chipreg, not '" +
                                          kind + "'");
                spec.tap.address = address;
                spec.tap.condition = condition;
                if (!BreakpointConditionProgram::ParseDialect(dialect, spec.tap.conditionDialect))
                    throw py::value_error("dialect must be 'unreal' or 'c'");
                std::string error;
                if (!BreakpointManager::ApplyScriptOptions(spec.tap, page, to, false, mask, "", error))
                    throw py::value_error(error);
                return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions, role);
            }, "Call fn(hit) on the Python thread at every access the tap sees (kind exec / read / write / port_in / "
               "port_out; condition: only when it holds). hit: frame, t, pc, address, value, kind, regs. fn as a str: "
               "Lua source returning the function, run by the hook state (mode frame or sync, instructions per call, role "
               "view or logic: logic writes are recorded by time travel). cpu 'gs': the sound card CPU's accesses "
               "(its registers in hit.regs); kind 'event' with event= a card event (int, nmi, reset, page, "
               "card_command, card_data, card_reply, dac_fetch, clock_change, dma_start, dma_done, gscfg0: cpu 'gs' "
               "by default) or a machine event (cpu_int, cpu_nmi, machine_reset, divmmc_map, zxndma_done, tsdma_done, "
               "pld_write, fdc_command, fdc_done, fdc_step, fdc_rnf, tape_block_start, tape_end, border_change, video_mode, bus_finding, int_accept, int_return, host_command, ...: the main CPU's), hit['arg'] its detail; kind "
               "'chipreg' with chip= (ay, fm, saa, opl4, opl4wave, dac, cbl), address the register, to=, unit=: the "
               "main CPU's write of a sound chip's register (hit['arg'] the unit). value= / vmask= match an event's "
               "or a register's byte. A sync chunk on a card read or port_in may return a byte: the "
               "card sees it. The id; ValueError when refused. docs/features/script-callbacks.md",
               py::arg("fn"), py::arg("kind"), py::arg("address") = 0, py::arg("to") = -1, py::arg("page") = "",
               py::arg("mask") = -1, py::arg("condition") = "", py::arg("dialect") = "", py::arg("policy") = "suspend",
               py::arg("budget_us") = 1000, py::arg("ring") = 256, py::arg("label") = "", py::arg("mode") = "",
               py::arg("instructions") = 0, py::arg("role") = "view", py::arg("cpu") = "", py::arg("event") = "",
               py::arg("chip") = "", py::arg("unit") = -1, py::arg("value") = -1, py::arg("vmask") = -1)
            .def("on_breakpoint", [](Emulator& self, const py::object& fn, uint16_t id, const std::string& policy,
                                     uint32_t budget_us, uint32_t ring, const std::string& label,
                                     const std::string& mode, uint64_t instructions,
                              const std::string& role) -> int {
                CallbackSpec spec;
                spec.trigger = CallbackTrigger::Breakpoint;
                spec.breakpointId = id;
                return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions, role);
            }, "Call fn(hit) on the Python thread each time breakpoint id stops the machine (it still stops); a str: "
               "a chunk for the hook state. The id; ValueError when refused",
               py::arg("fn"), py::arg("id"), py::arg("policy") = "suspend", py::arg("budget_us") = 1000,
               py::arg("ring") = 256, py::arg("label") = "", py::arg("mode") = "", py::arg("instructions") = 0,
               py::arg("role") = "view")
            .def("on_game_event", [](Emulator& self, const py::object& fn, const std::string& event,
                                     const std::string& policy, uint32_t budget_us, uint32_t ring,
                                     const std::string& label, const std::string& mode, uint64_t instructions,
                              const std::string& role) -> int {
                CallbackSpec spec;
                spec.trigger = CallbackTrigger::GameEvent;
                spec.event = event;
                return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions, role);
            }, "Call fn(hit) on the Python thread on each frame the game event fires (game.events; hit.value: its "
               "value); a str: a chunk for the hook state. The id; ValueError when refused",
               py::arg("fn"), py::arg("event"), py::arg("policy") = "suspend", py::arg("budget_us") = 1000,
               py::arg("ring") = 256, py::arg("label") = "", py::arg("mode") = "", py::arg("instructions") = 0,
               py::arg("role") = "view")
            .def("callbacks", [](Emulator& self) -> py::list {
                py::list list;
                if (ScriptCallbackManager* callbacks = PythonCallbacksOf(&self))
                    for (const CallbackInfo& info : callbacks->List())
                        list.append(PythonCallbackInfo(info));
                return list;
            }, "Every script callback of this emulator with its state and statistics")
            .def("callback_resume", [](Emulator& self, uint32_t id) -> bool {
                ScriptCallbackManager* callbacks = PythonCallbacksOf(&self);
                return callbacks && callbacks->Resume(id);
            }, "Resume a suspended callback (fresh statistics); False for an unknown or disabled one", py::arg("id"))
            .def("callback_remove", [](Emulator& self, uint32_t id) -> bool {
                ScriptCallbackManager* callbacks = PythonCallbacksOf(&self);
                if (!callbacks || !callbacks->Remove(id))
                    return false;
                PythonCallbackFunctions().erase({self.GetId(), id});
                return true;
            }, "Remove a callback (any script's); False for an unknown id", py::arg("id"))
            .def("callback_policy", [](Emulator& self, uint32_t id, const std::string& policy) -> bool {
                CallbackPolicy parsed;
                if (!ParseCallbackPolicy(policy, parsed))
                    throw py::value_error("policy must be suspend, disable, ignore or unpaced, not '" + policy + "'");
                ScriptCallbackManager* callbacks = PythonCallbacksOf(&self);
                return callbacks && callbacks->SetPolicy(id, parsed);
            }, "Set a callback's over-budget policy; False for an unknown id (or unpaced on a deferred one)",
               py::arg("id"), py::arg("policy"))
            .def("callback_hooks", [](Emulator& self) -> py::dict {
                py::dict d;
                if (ScriptCallbackManager* callbacks = PythonCallbacksOf(&self))
                {
                    const CallbackHookStatus status = callbacks->HookStatus();
                    d["unpaced"] = status.unpaced;
                    d["unpaced_spans"] = status.unpacedSpans;
                    d["last_frame_us"] = status.lastFrameUs;
                    d["max_frame_us"] = status.maxFrameUs;
                    d["frames_over_share"] = status.framesOverShare;
                }
                return d;
            }, "The hooks' time per frame and the unpaced state")
            .def("shared_get", [](Emulator& self, const std::string& key) -> py::object {
                ScriptCallbackManager* callbacks = PythonCallbacksOf(&self);
                const CallbackValue value = callbacks ? callbacks->SharedGet(key) : CallbackValue{};
                switch (value.kind)
                {
                    case CallbackValue::Kind::Boolean: return py::bool_(value.b);
                    case CallbackValue::Kind::Integer: return py::int_(value.i);
                    case CallbackValue::Kind::Number: return py::float_(value.n);
                    case CallbackValue::Kind::String: return py::str(value.s);
                    case CallbackValue::Kind::Nil: break;
                }
                return py::none();
            }, "A value the scripts and the hooks share (None: not set)", py::arg("key"))
            .def("shared_set", [](Emulator& self, const std::string& key, const py::object& value) {
                CallbackValue shared;
                if (value.is_none())
                    shared.kind = CallbackValue::Kind::Nil;
                else if (py::isinstance<py::bool_>(value))
                {
                    shared.kind = CallbackValue::Kind::Boolean;
                    shared.b = value.cast<bool>();
                }
                else if (py::isinstance<py::int_>(value))
                {
                    shared.kind = CallbackValue::Kind::Integer;
                    shared.i = value.cast<int64_t>();
                }
                else if (py::isinstance<py::float_>(value))
                {
                    shared.kind = CallbackValue::Kind::Number;
                    shared.n = value.cast<double>();
                }
                else if (py::isinstance<py::str>(value))
                {
                    shared.kind = CallbackValue::Kind::String;
                    shared.s = value.cast<std::string>();
                }
                else
                    throw py::value_error("shared_set: '" + key + "' takes None, a bool, a number or a str");
                if (ScriptCallbackManager* callbacks = PythonCallbacksOf(&self))
                    callbacks->SharedSet(key, shared);
            }, "Share a value with the hooks and the other scripts (None removes it)", py::arg("key"), py::arg("value"))
            .def("start_async", &Emulator::StartAsync, "Start emulator asynchronously")
            .def("stop", &Emulator::Stop, "Stop emulator")
            .def("pause", [](Emulator& self) -> std::string {
                execution::script::Check(self, execution::Origin::Python, false);   // a pause opens no session
                const execution::Result r =
                    self.Pause(execution::script::RequesterOf(self, execution::Origin::Python), "python");
                return execution::script::PauseStatus(r);
            }, "Pause emulator; returns 'paused', 'queued: <behind what>' (applies when that ends) or 'refused: <why>'")
            .def("resume", [](Emulator& self) {
                execution::script::Check(self, execution::Origin::Python);
                self.Resume(execution::script::RequesterOf(self, execution::Origin::Python));
            }, "Resume emulator")
            // Automation session (execution arbiter design §6a): the GUI shows it and locks its controls; when the user
            // takes control back, control calls raise ControlRevoked - stop, do not retry, do not take control again
            // without asking the user
            .def("take_control", [](Emulator& self, const std::string& client) {
                std::string reason;
                if (!execution::script::TakeControl(self, execution::Origin::Python, client, reason))
                    throw std::runtime_error("take_control refused: " + reason + " (do not retry)");
            }, "Open an automation session: hold run control (the user sees it and can take it back)",
               py::arg("client") = "python")
            .def("release_control", [](Emulator& self) { execution::script::ReleaseControl(self, execution::Origin::Python); },
                 "End the automation session")
            .def("reset", [](Emulator& self, bool hard) { self.ResetFromHost(hard); }, py::arg("hard") = false,
                 "Reset emulator: soft (the reset button) by default; hard=True is a power cycle (the ZX Next runs its "
                 "boot ROM and firmware again)")
            .def("request_nmi", &Emulator::RequestNMI, "Pulse the Z80 NMI line (vector #0066)")
            .def("request_mni", &Emulator::RequestMNI,
                 "Scorpion magic button: page the Shadow Monitor, then NMI (plain NMI on other models)")
            .def("get_switch", [](Emulator& self, const std::string& name) -> py::object {
                FrontPanelSwitch sw;
                if (!ParseFrontPanelSwitch(name, sw))
                    return py::none();
                const int value = self.GetFrontPanelSwitch(sw);
                if (value < 0)
                    return py::none();
                return py::bool_(value != 0);
            }, py::arg("name"), "Front-panel switch position (Profi 'turbo'); None when the machine has no such switch")
            .def("set_switch", [](Emulator& self, const std::string& name, bool on) {
                FrontPanelSwitch sw;
                return ParseFrontPanelSwitch(name, sw) && self.SetFrontPanelSwitch(sw, on);
            }, py::arg("name"), py::arg("on"), "Flip a front-panel switch (recorded by TTD like a key); True when done")

            // Legacy __main__-compatible aliases: the startup registration in
            // automation-python.cpp aliases this class into __main__ (instead
            // of registering a second pybind11 type for the same C++ class),
            // so every legacy method must live on this binding
            .def("init", &Emulator::Init, "Initialize emulator")
            .def("get_uuid", &Emulator::GetUUID, "Get emulator UUID (legacy alias of get_id)")
            .def("read_memory", [](Emulator& self, uint16_t address) {
                return self.GetMemory()->DirectReadFromZ80Memory(address);
            }, "Read a byte from Z80 memory (legacy alias of mem_read)", py::arg("address"))
            .def("get_breakpoint_manager", &Emulator::GetBreakpointManager, "Get the breakpoint manager",
                 py::return_value_policy::reference)
            .def("run_until_condition", [](Emulator& self, py::function predicate, unsigned maxTStates) {
                self.RunUntilCondition([&predicate](const Z80State& state) -> bool {
                    return predicate(state.pc, state.af, state.bc, state.de, state.hl).cast<bool>();
                }, maxTStates);
            }, "Run until the Python predicate returns True", py::arg("predicate"), py::arg("max_tstates") = 0)
            
            // State queries
            .def("is_running", &Emulator::IsRunning, "Check if emulator is running")
            .def("is_paused", &Emulator::IsPaused, "Check if emulator is paused")
            .def("get_id", &Emulator::GetId, "Get emulator UUID")
            .def("get_symbolic_id", &Emulator::GetSymbolicId, "Get symbolic ID")
            .def("set_symbolic_id", &Emulator::SetSymbolicId, "Set symbolic ID")
            .def("get_state", [](Emulator& self) -> std::string {
                switch (self.GetState()) {
                    case StateRun: return "running";
                    case StatePaused: return "paused";
                    case StateStopped: return "stopped";
                    case StateInitialized: return "initialized";
                    case StateResumed: return "resumed";
                    case StateRetired: return "retired";
                    default: return "unknown";
                }
            }, "Get emulator state as string")
            .def("ram_power_on", [](Emulator& self) -> std::string {
                EmulatorContext* context = self.GetContext();
                return context ? Config::RamPowerOnName(context->config.ramPowerOn) : "";
            }, "RAM contents the machine was created with: 'random' or 'zero'")
            
            // Register access
            .def("get_pc", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->pc : 0;
            }, "Get program counter")
            .def("get_sp", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->sp : 0;
            }, "Get stack pointer")
            .def("get_af", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->af : 0;
            }, "Get AF register")
            .def("get_bc", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->bc : 0;
            }, "Get BC register")
            .def("get_de", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->de : 0;
            }, "Get DE register")
            .def("get_hl", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->hl : 0;
            }, "Get HL register")
            .def("get_ix", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->ix : 0;
            }, "Get IX register")
            .def("get_iy", [](Emulator& self) -> uint16_t {
                Z80State* z80 = self.GetZ80State();
                return z80 ? z80->iy : 0;
            }, "Get IY register")
            // cpu "gs" / "ms": the sound card CPU's, the same keys with card_time for t (cpuview.h)
            .def("get_registers", [](Emulator& self, const std::string& cpu) -> py::dict {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return StateNodeToPy(CpuView::FlatRegisters(self.GetContext(), card)).cast<py::dict>();
                py::dict regs;
                Z80State* z80 = self.GetZ80State();
                if (z80) {
                    regs["pc"] = z80->pc;
                    regs["sp"] = z80->sp;
                    regs["af"] = z80->af;
                    regs["bc"] = z80->bc;
                    regs["de"] = z80->de;
                    regs["hl"] = z80->hl;
                    regs["ix"] = z80->ix;
                    regs["iy"] = z80->iy;
                    regs["af_"] = z80->alt.af;
                    regs["bc_"] = z80->alt.bc;
                    regs["de_"] = z80->alt.de;
                    regs["hl_"] = z80->alt.hl;
                    regs["i"] = z80->i;
                    regs["r"] = Z80::RegisterR(z80);
                    regs["memptr"] = z80->memptr;
                    regs["im"] = z80->im;
                    regs["iff1"] = z80->iff1 != 0;
                    regs["iff2"] = z80->iff2 != 0;
                    regs["halted"] = z80->halted != 0;
                    regs["q"] = z80->q;
                    regs["boundary"] = Z80::BoundaryName(z80->boundary);
                    regs["t"] = static_cast<uint32_t>(z80->t);  // CPU T-states since the frame's start
                }
                return regs;
            }, "Get all registers as dictionary (cpu: 'main', 'gs', 'ms')", py::arg("cpu") = "")
            .def("get_register", [](Emulator& self, const std::string& name, const std::string& cpu) -> py::object {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    uint16_t value = 0;
                    return CpuView::GetRegister(self.GetContext(), card, name, value) ? py::cast(value) : py::none();
                }
                Z80State* z80 = self.GetZ80State();
                if (!z80)
                    return py::none();
                uint16_t value = 0;
                bool is16bit = false;
                if (!Z80::GetRegisterValue(z80, name, value, is16bit))
                    return py::none();
                return py::cast(value);
            }, "Get register value by name", py::arg("name"), py::arg("cpu") = "")
            .def("set_register", [](Emulator& self, const std::string& name, uint16_t value, const std::string& cpu) -> bool {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    // An unknown register or a value out of range is false, as for the main CPU; the past refuses
                    const std::string refused = CpuView::SetRegister(&self, card, "python register", name, value);
                    if (refused.rfind("unknown register", 0) == 0)
                        return false;
                    if (!refused.empty())
                        throw std::runtime_error(refused);
                    return true;
                }
                // A tool edit (TTD records it; in the recorded past it forks a branch); a refusal is a script error
                std::string refused;
                const bool set = self.SetRegisterFromTool("python register", name, value, &refused);
                if (!refused.empty())
                    throw std::runtime_error(refused);
                return set;
            }, "Set register value by name", py::arg("name"), py::arg("value"), py::arg("cpu") = "")

            // Memory access: direct (non-mutating) reads so inspecting
            // memory never drives the ProfROM quadrant machine
            // cpu "gs" / "ms": the sound card CPU's view (cpuview.h)
            .def("mem_read", [](Emulator& self, uint16_t addr, const std::string& cpu) -> uint8_t {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    std::vector<uint8_t> byte;
                    CpuView::Read(self.GetContext(), card, addr, 1, byte);
                    return byte.empty() ? 0xFF : byte[0];
                }
                Memory* mem = self.GetMemory();
                return mem ? mem->DirectReadFromZ80Memory(addr) : 0;
            }, "Read byte from memory", py::arg("addr"), py::arg("cpu") = "")
            .def("mem_write", [](Emulator& self, uint16_t addr, uint8_t value, const std::string& cpu) {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    const std::string refused = CpuView::Write(&self, card, "Python memory write", addr, {value});
                    if (!refused.empty())
                        throw std::runtime_error(refused);
                    return;
                }
                Memory* mem = self.GetMemory();
                if (!mem) return;
                self.EditMemoryFromToolOrThrow(Emulator::ToolEdit::Of("Python memory write", "memory", addr, 1),
                                              [&] { mem->ToolWriteToZ80Memory(addr, value); });
            }, "Write byte to memory", py::arg("addr"), py::arg("value"), py::arg("cpu") = "")
            .def("mem_read_word", [](Emulator& self, uint16_t addr, const std::string& cpu) -> uint16_t {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    std::vector<uint8_t> bytes;
                    CpuView::Read(self.GetContext(), card, addr, 2, bytes);
                    return bytes.size() == 2 ? static_cast<uint16_t>(bytes[0] | (bytes[1] << 8)) : 0;
                }
                Memory* mem = self.GetMemory();
                if (!mem) return 0;
                return mem->DirectReadFromZ80Memory(addr) | (mem->DirectReadFromZ80Memory(static_cast<uint16_t>(addr + 1)) << 8);
            }, "Read 16-bit word from memory (cpu 'gs' / 'ms': the sound card CPU's view)", py::arg("addr"),
               py::arg("cpu") = "")
            .def("mem_write_word", [](Emulator& self, uint16_t addr, uint16_t value, const std::string& cpu) {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    const std::string refused =
                        CpuView::Write(&self, card, "Python memory write", addr,
                                       {static_cast<uint8_t>(value & 0xFF), static_cast<uint8_t>(value >> 8)});
                    if (!refused.empty())
                        throw std::runtime_error(refused);
                    return;
                }
                Memory* mem = self.GetMemory();
                if (!mem) return;
                self.EditMemoryFromToolOrThrow(Emulator::ToolEdit::Of("Python memory write", "memory", addr, 2), [&] {
                    mem->ToolWriteToZ80Memory(addr, value & 0xFF);
                    mem->ToolWriteToZ80Memory(static_cast<uint16_t>(addr + 1), (value >> 8) & 0xFF);
                });
            }, "Write 16-bit word to memory (cpu 'gs' / 'ms': the sound card CPU's view)", py::arg("addr"),
               py::arg("value"), py::arg("cpu") = "")
            .def("debug_wait", [](Emulator& self, std::optional<uint64_t> since, uint32_t timeoutMs) -> py::object {
                const uint64_t from = since ? *since : self.DebugSeq();
                StateNode answer;
                {
                    py::gil_scoped_release release;  // other Python threads keep running while this one waits
                    answer = DebugSnapshot::Wait(&self, from, std::min<uint32_t>(timeoutMs, 60000));
                }
                return StateNodeToPy(answer);
            }, "Long-poll: block until the debugger snapshot's seq moves past `since` (default: the current one) or "
               "timeout_ms (at most 60000) passes -> dict {seq, changed, state, pause}",
               py::arg("since") = py::none(), py::arg("timeout_ms") = 10000)
            .def("pc_history", [](Emulator& self, unsigned depth) -> py::object {
                const PcHistory::Result result = PcHistory::Report(&self, depth);
                if (result.busy)
                    throw std::runtime_error(result.error);
                if (!result.error.empty())
                    throw py::value_error(result.error);
                return StateNodeToPy(result.report);
            }, "PC history (debugger additions tdd §7): the newest instructions the CPU started with their window's page "
               "-> dict {armed, started_now, total, capacity, entries [{address, kind, page}]}; the first call starts "
               "recording (costs nothing until then)", py::arg("depth") = 32)
            .def("pc_history_arm", [](Emulator& self, bool on) {
                const std::string error = PcHistory::SetArmed(&self, on);
                if (!error.empty())
                    throw std::runtime_error(error);
            }, "Start (empty) or stop the PC history", py::arg("on"))
            .def("timeline", [](Emulator& self, const std::string& cpu, double span, unsigned recent,
                                unsigned leaseMs) -> py::object {
                timeline::Query query;
                query.cpu = cpu;
                query.spanT = span;
                query.recent = recent;
                query.client = "python";
                query.leaseMs = leaseMs;
                timeline::Reply reply;
                {
                    py::gil_scoped_release release;  // a paused read waits for a coherent moment
                    reply = timeline::Read(&self, query);
                }
                if (reply.status == 503)
                    throw std::runtime_error(reply.error);
                if (reply.status != 200)
                    throw py::value_error(reply.error);
                return StateNodeToPy(reply.body);
            }, "The GS debugger's twin timeline (gs-debugger design §5.4): the main CPU and a sound card's CPU on one "
               "clock -> dict {state, armed, cpu, lanes, now {frame, t, gap_t}, position, window, recent {main, gs}, "
               "next, markers, density, text}; paused: the blocks (pc, at, duration_t, kind, text) around NOW; running: "
               "the density per frame. A call takes or renews the script's lease (lease_ms; 0: until "
               "timeline_arm(False)), arming the histories it reads",
               py::arg("cpu") = "", py::arg("span") = timeline::kDefaultSpanT, py::arg("recent") = 64,
               py::arg("lease_ms") = 0)
            .def("timeline_arm", [](Emulator& self, bool on, unsigned leaseMs) -> py::object {
                const timeline::Reply reply = timeline::SetArmed(&self, "python", on, leaseMs);
                if (reply.status != 200)
                    throw std::runtime_error(reply.error);
                return StateNodeToPy(reply.body);
            }, "Take (lease_ms; 0: until released) or end the script's twin timeline lease -> dict {armed, started_now, "
               "leases}", py::arg("on"), py::arg("lease_ms") = 0)
            .def("debug_snapshot", [](Emulator& self, unsigned disasm, unsigned stack, const std::vector<std::string>& memory,
                                      unsigned pchist, const std::string& cpu) -> py::object {
                DebugSnapshot::Options options;
                options.cpu = PythonCpu(self, cpu);
                options.disasm = std::min(disasm, 100u);
                options.stack = stack;
                options.pchist = pchist;
                options.memory = memory;
                options.rawBytes = true;
                DebugSnapshot::Result result = DebugSnapshot::Build(&self, options);
                if (!result.error.empty())
                    throw py::value_error(DebugError::WithCode(result.error, result.code));
                // The raw bytes are no text: take them out before the dict conversion, put them back as bytes
                std::vector<std::string> raw;
                if (StateNode* windows = const_cast<StateNode*>(result.snapshot.find("memory")))
                    for (StateNode& window : windows->items)
                        for (auto it = window.members.begin(); it != window.members.end(); ++it)
                            if (it->first == "bytes")
                            {
                                raw.push_back(std::move(it->second.s));
                                window.members.erase(it);
                                break;
                            }
                py::object dict = StateNodeToPy(result.snapshot);
                if (!raw.empty())
                {
                    py::list windows = dict["memory"];
                    size_t next = 0;
                    for (auto item : windows)
                    {
                        py::dict window = item.cast<py::dict>();
                        if (!window.contains("error") && next < raw.size())
                            window["bytes"] = py::bytes(raw[next++]);
                    }
                }
                return dict;
            }, "One coherent debugger snapshot (core DebugSnapshot, GET /debug/snapshot): seq, state, pause, consistency, "
               "regs, prev_regs, pages, stack, time, disasm, memory windows ('cpu:0x8000:256', 'ram5:0:6912') with their "
               "bytes; cpu 'gs' / 'ms': the sound card CPU's (debug_cpu names it; pchist refused); ValueError with the "
               "error code when refused",
               py::arg("disasm") = 0, py::arg("stack") = 8, py::arg("memory") = std::vector<std::string>(),
               py::arg("pchist") = 0, py::arg("cpu") = "")
            .def("mem_read_bytes", [](Emulator& self, uint32_t addr, uint32_t len, const std::string& space) -> py::bytes {
                const MemoryRead::Result read = MemoryRead::Bytes(self.GetContext(), space, addr, len);
                if (!read.error.empty())
                    throw py::value_error(read.error);
                return py::bytes(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
            }, "Read raw bytes (MemoryRead): the CPU view (wraps at 0xFFFF, up to 65536), a page 'ram5' / 'rom2' / "
               "'cache0' (stops at the page's end) or 'ram' (every RAM page back to back); ValueError with the reason",
               py::arg("addr"), py::arg("len"), py::arg("space") = "cpu")
            .def("memory_counters", [](Emulator& self, const std::string& space, uint32_t start, uint32_t length,
                                       const py::object& addresses, const std::string& view, const std::string& kinds,
                                       uint32_t min, uint32_t limit) -> py::dict {
                MemoryCounters::Request request;
                request.space = space;
                request.start = start;
                request.length = length;
                request.min = min;
                request.limit = limit;
                std::string error;
                if (!MemoryCounters::ParseMode(view, request.mode, error) || !MemoryCounters::ParseKinds(kinds, request.kinds, error))
                    throw py::value_error(error);
                if (py::isinstance<py::str>(addresses))
                {
                    if (!MemoryCounters::ParseAddresses(addresses.cast<std::string>(), request.addresses, error))
                        throw py::value_error(error);
                }
                else if (!addresses.is_none())
                {
                    for (auto item : addresses)
                        request.addresses.push_back(item.cast<uint32_t>());
                }
                const MemoryCounters::Result result = MemoryCounters::Read(self.GetContext(), request);
                if (!result.error.empty())
                    throw py::value_error(result.error);
                py::dict dict;
                dict["space"] = result.space;
                dict["space_size"] = result.spaceSize;
                dict["session"] = result.session;
                dict["allocated"] = result.allocated;
                dict["start"] = result.start;
                dict["length"] = result.length;
                dict["reads"] = result.reads;
                dict["writes"] = result.writes;
                dict["executes"] = result.executes;
                dict["matched"] = result.matched;
                dict["truncated"] = result.truncated;
                py::list cells;
                for (const MemoryCounters::Cell& cell : result.cells)
                    cells.append(py::make_tuple(cell.address, cell.reads, cell.writes, cell.executes));
                dict["cells"] = cells;
                return dict;
            }, "Per-address memory access counters (MemoryCounters; start the session with trace('memory', 'start')): "
               "space 'cpu' (the CPU's 64K), 'phys' (every physical page: cell // 0x4000 is the page, ram 0..255, cache, "
               "misc, rom), 'ram' or a page 'ram5' / 'rom2' / 'cache0'; a window start + length (0: to the end) or "
               "addresses (a list, or '0x5C00,0x8000-0x80FF'); view 'top' (heaviest first), 'sparse' or 'dense'; kinds "
               "'r' / 'w' / 'x' mixed for the weight; min, limit. Returns {space, session, allocated, reads, writes, "
               "executes (window totals), matched, truncated, cells [(address, reads, writes, executes)]}; ValueError "
               "with the reason",
               py::arg("space") = "cpu", py::arg("start") = 0, py::arg("length") = 0, py::arg("addresses") = py::none(),
               py::arg("view") = "top", py::arg("kinds") = "rwx", py::arg("min") = 1, py::arg("limit") = 4096)
            .def("memory_counter", [](Emulator& self, uint32_t address, const std::string& space) -> py::tuple {
                const MemoryCounters::Result result = MemoryCounters::ReadCell(self.GetContext(), space, address);
                if (!result.error.empty())
                    throw py::value_error(result.error);
                const MemoryCounters::Cell& cell = result.cells[0];
                return py::make_tuple(cell.reads, cell.writes, cell.executes);
            }, "One cell's (reads, writes, executes) in space ('cpu', 'phys', 'ram', 'ram5'); ValueError with the reason",
               py::arg("address"), py::arg("space") = "cpu")
            .def("memory_watch_add", [](Emulator& self, const std::string& name, uint32_t start, uint32_t length, bool callers,
                                        bool values) {
                MemoryWatch::Options options;
                options.callers = callers;
                options.values = values;
                const MemoryWatch::Result result = MemoryWatch::AddRegion(&self, name, start, length, options);
                if (!result.ok)
                    throw std::runtime_error(result.error);
            }, "Watch CPU addresses start..start+length-1 (MemoryWatch): reads, writes, executes, and with callers / values "
               "the PCs and the values; counts while the memory session captures. RuntimeError with the reason",
               py::arg("name"), py::arg("start"), py::arg("length"), py::arg("callers") = false, py::arg("values") = false)
            .def("memory_watch_port", [](Emulator& self, const std::string& name, uint32_t port, uint32_t mask, bool callers,
                                         bool values) {
                MemoryWatch::Options options;
                options.callers = callers;
                options.values = values;
                const MemoryWatch::Result result = MemoryWatch::AddPort(&self, name, port, mask, options);
                if (!result.ok)
                    throw std::runtime_error(result.error);
            }, "Watch the ports whose address lines in mask equal port's (mask 0x00FF with port 0x1F: every Kempston read): "
               "reads, writes, callers, values. RuntimeError with the reason",
               py::arg("name"), py::arg("port"), py::arg("mask") = 0xFFFF, py::arg("callers") = false, py::arg("values") = false)
            .def("memory_watch_remove", [](Emulator& self, const std::string& name) {
                const MemoryWatch::Result result = MemoryWatch::Remove(&self, name);
                if (!result.ok)
                    throw std::runtime_error(result.error);
            }, "Remove the memory watch of that name", py::arg("name"))
            .def("memory_watch_clear", [](Emulator& self) {
                const MemoryWatch::Result result = MemoryWatch::Clear(&self);
                if (!result.ok)
                    throw std::runtime_error(result.error);
            }, "Remove every memory watch")
            .def("memory_watches", [](Emulator& self) -> py::list {
                const MemoryWatch::Result result = MemoryWatch::List(&self);
                if (!result.ok)
                    throw std::runtime_error(result.error);
                py::list list;
                for (const MemoryWatch::Watch& watch : result.watches)
                {
                    py::dict entry;
                    entry["name"] = watch.name;
                    entry["kind"] = watch.port ? "port" : "region";
                    if (watch.port)
                    {
                        entry["port"] = watch.start;
                        entry["mask"] = watch.mask;
                    }
                    else
                    {
                        entry["start"] = watch.start;
                        entry["length"] = watch.length;
                        entry["executes"] = watch.executes;
                    }
                    entry["reads"] = watch.reads;
                    entry["writes"] = watch.writes;
                    py::dict callers;
                    for (const auto& [pc, count] : watch.callers)
                        callers[py::int_(pc)] = count;
                    py::dict values;
                    for (const auto& [value, count] : watch.values)
                        values[py::int_(value)] = count;
                    entry["callers"] = callers;
                    entry["values"] = values;
                    list.append(entry);
                }
                return list;
            }, "Every memory watch: [{name, kind, start + length + executes or port + mask, reads, writes, callers "
               "{pc: count}, values {value: count}}]")
            .def("port_out", [](Emulator& self, int64_t port, int64_t value) {
                uint16_t p = 0;
                uint8_t v = 0;
                std::string error;
                if (port < 0 || value < 0)
                    throw py::value_error("port and value must not be negative");
                if (!PortWrite::Parse(std::to_string(port), std::to_string(value), p, v, error))
                    throw py::value_error(error);
                const PortWrite::Result result = PortWrite::Write(&self, p, v, "python");
                if (!result.ok)
                    throw std::runtime_error(result.error);
            }, "Write a port through the machine's decoder like a CPU OUT (PortWrite: paging, TS-Conf registers, AY, "
               "border), without breakpoints or device waits, as a TTD tool edit; paused, stopped or running. "
               "ValueError for a bad port (0..0xFFFF) / value (0..0xFF), RuntimeError when no coherent moment came",
               py::arg("port"), py::arg("value"))
            .def("mem_read_block", [](Emulator& self, uint16_t addr, uint16_t len, const std::string& cpu) -> py::bytes {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    std::vector<uint8_t> bytes;
                    CpuView::Read(self.GetContext(), card, addr, len, bytes);
                    return py::bytes(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                }
                Memory* mem = self.GetMemory();
                if (!mem) return py::bytes("");
                std::string data;
                data.reserve(len);
                for (uint16_t i = 0; i < len; i++) {
                    data.push_back(static_cast<char>(mem->DirectReadFromZ80Memory(static_cast<uint16_t>(addr + i))));
                }
                return py::bytes(data);
            }, "Read block of bytes from memory (cpu 'gs' / 'ms': the sound card CPU's view)", py::arg("addr"),
               py::arg("len"), py::arg("cpu") = "")
            // TD-3 Phase 1: sparse non-zero block overview (same core source
            // as GET /memory/map and MCP inspect_state 'memory_map')
            .def("memory_map", [](Emulator& self, const std::string& viewName, int minRun, int maxBlocks) -> py::dict {
                // view "gs" / "ms": the sound card CPU's four windows {cpu, windows: [{start, size, kind, page,
                // offset}]} (cpuview.h)
                if (viewName == "gs" || viewName == "ms")
                    return StateNodeToPy(CpuView::Windows(self.GetContext(), PythonCpu(self, viewName))).cast<py::dict>();
                Memory* mem = self.GetMemory();
                EmulatorContext* ctx = self.GetContext();
                py::dict result;
                if (!mem || !ctx) return result;

                const MemoryMapView view = (viewName == "ram" || viewName == "pages")
                                               ? MemoryMapView::RamPages
                                               : MemoryMapView::AddressSpace;
                const uint32_t minRunClamped = minRun > 0 ? static_cast<uint32_t>(minRun) : kMemoryMapDefaultMinRun;
                const uint32_t maxBlocksClamped = maxBlocks > 0 ? static_cast<uint32_t>(maxBlocks) : kMemoryMapDefaultMaxBlocks;

                const MemoryMapReport report = BuildMemoryMap(*mem, ctx->config, view, minRunClamped, maxBlocksClamped);
                result["model"] = report.model;
                result["view"] = report.ramView ? "ram" : "address";
                result["total_size"] = report.totalSize;
                result["non_zero_bytes"] = report.nonZeroBytes;
                result["min_run"] = report.minRun;
                result["truncated"] = report.truncated;

                py::list blocks;
                for (const MemoryMapBlock& block : report.blocks) {
                    py::dict item;
                    item["address"] = block.address;
                    item["size"] = block.size;
                    item["type"] = block.typeName;
                    item["bank"] = block.bank == 0xFF ? -1 : static_cast<int>(block.bank);
                    item["page"] = block.page;
                    item["rom"] = block.isRom;
                    item["status"] = block.IsZeroFill() ? "zeros" : "data";
                    item["non_zero"] = block.nonZero;
                    if (!block.IsZeroFill())
                        item["hash"] = block.hash;  // FNV-1a 64 (format with f"{h:016x}")
                    blocks.append(item);
                }
                result["blocks"] = blocks;
                return result;
            }, "Sparse non-zero memory block overview (view: 'address'|'ram'; 'gs'|'ms': a sound card CPU's windows)",
               py::arg("view") = "address", py::arg("min_run") = 64, py::arg("max_blocks") = 48)
            .def("mem_hexdump", [](Emulator& self, uint16_t addr, int len, const std::string& cpu) -> std::string {
                const DebugCpuId card = PythonCpu(self, cpu);
                Memory* mem = self.GetMemory();
                if (!mem) return "";
                if (len < 1) len = 64;
                if (len > 4096) len = 4096;
                if (IsCardCpu(card))
                {
                    std::vector<uint8_t> bytes;
                    CpuView::Read(self.GetContext(), card, addr, static_cast<uint32_t>(len), bytes);
                    return FormatHexDump(bytes.data(), bytes.size(), addr);
                }
                std::vector<uint8_t> buffer(static_cast<size_t>(len));
                for (size_t i = 0; i < buffer.size(); i++)
                    buffer[i] = mem->DirectReadFromZ80Memory(static_cast<uint16_t>(addr + i));
                return FormatHexDump(buffer.data(), buffer.size(), addr);
            }, "Classic 16B/line hexdump with ASCII sidebar (cpu 'gs' / 'ms': the sound card CPU's view)",
               py::arg("addr"), py::arg("len") = 64, py::arg("cpu") = "")
            .def("mem_write_block", [](Emulator& self, uint16_t addr, py::bytes data, const std::string& cpu) {
                std::string bytes = data;
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    const std::string refused = CpuView::Write(&self, card, "Python memory write", addr,
                                                               std::vector<uint8_t>(bytes.begin(), bytes.end()));
                    if (!refused.empty())
                        throw std::runtime_error(refused);
                    return;
                }
                Memory* mem = self.GetMemory();
                if (!mem) return;
                self.EditMemoryFromToolOrThrow(Emulator::ToolEdit::Of("Python memory write", "memory", addr, bytes.size()), [&] {
                    for (size_t i = 0; i < bytes.size(); i++)
                        mem->ToolWriteToZ80Memory(static_cast<uint16_t>((addr + i) & 0xFFFF), static_cast<uint8_t>(bytes[i]));
                });
            }, "Write block of bytes to memory (cpu 'gs' / 'ms': the sound card CPU's view)", py::arg("addr"),
               py::arg("data"), py::arg("cpu") = "")
            
            // Physical page access (ram/rom/cache/misc)
            .def("page_read", [](Emulator& self, const std::string& type, int page, int offset, const std::string& cpu) -> int {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return PythonCardPage(self, card, type, page, offset, 1).at(0);
                Memory* mem = self.GetMemory();
                if (!mem) return 0;
                ValidatePageIndex("page_read", type, page, offset);
                uint8_t* pagePtr = nullptr;
                if (type == "ram")
                    pagePtr = mem->RAMPageAddress(static_cast<uint16_t>(page));
                else if (type == "rom")
                    pagePtr = mem->ROMPageHostAddress(static_cast<uint8_t>(page));
                else if (type == "cache")
                    pagePtr = mem->CacheBase() + (page * PAGE_SIZE);
                else
                    pagePtr = mem->MiscBase() + (page * PAGE_SIZE);
                return pagePtr[offset];
            }, "Read byte from physical page (cpu 'gs' / 'ms': the sound card CPU's own rom / ram page)",
               py::arg("type"), py::arg("page"), py::arg("offset"), py::arg("cpu") = "")
            .def("page_write", [](Emulator& self, const std::string& type, int page, int offset, uint8_t value,
                                  const std::string& cpu) {
                PythonRefuseCardPageWrite(self, cpu);
                Memory* mem = self.GetMemory();
                if (!mem) return;
                ValidatePageIndex("page_write", type, page, offset);
                uint8_t* pagePtr = nullptr;
                if (type == "ram")
                    pagePtr = mem->RAMPageAddress(static_cast<uint16_t>(page));
                else if (type == "rom")
                    pagePtr = mem->ROMPageHostAddress(static_cast<uint8_t>(page));  // Allows ROM patching
                else if (type == "cache")
                    pagePtr = mem->CacheBase() + (page * PAGE_SIZE);
                else
                    pagePtr = mem->MiscBase() + (page * PAGE_SIZE);
                Emulator::ToolEdit what = Emulator::ToolEdit::Of("Python page write", "page", offset, 1);
                what.page = type + std::to_string(page);
                self.EditMemoryFromToolOrThrow(what, [&] {
                    pagePtr[offset] = value;
                    if (type == "ram")
                        mem->MarkRamPageEdited(static_cast<uint16_t>(page));
                });
            }, "Write byte to physical page (a card CPU's page is refused: not_supported)", py::arg("type"),
               py::arg("page"), py::arg("offset"), py::arg("value"), py::arg("cpu") = "")
            .def("page_read_block", [](Emulator& self, const std::string& type, int page, int offset, int len,
                                       const std::string& cpu) -> py::bytes {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                {
                    const std::vector<uint8_t> bytes = PythonCardPage(self, card, type, page, offset, len);
                    return py::bytes(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                }
                Memory* mem = self.GetMemory();
                if (!mem) return py::bytes("");
                ValidatePageIndex("page_read_block", type, page, offset);
                if (len < 0)
                    throw std::invalid_argument("page_read_block: len must be >= 0");
                uint8_t* pagePtr = nullptr;
                if (type == "ram")
                    pagePtr = mem->RAMPageAddress(static_cast<uint16_t>(page));
                else if (type == "rom")
                    pagePtr = mem->ROMPageHostAddress(static_cast<uint8_t>(page));
                else if (type == "cache")
                    pagePtr = mem->CacheBase() + (page * PAGE_SIZE);
                else
                    pagePtr = mem->MiscBase() + (page * PAGE_SIZE);
                // Clamp to page boundary
                if (len > PAGE_SIZE - offset) len = PAGE_SIZE - offset;
                return py::bytes(reinterpret_cast<char*>(pagePtr + offset), len);
            }, "Read block from physical page (cpu 'gs' / 'ms': the sound card CPU's own rom / ram page)",
               py::arg("type"), py::arg("page"), py::arg("offset"), py::arg("len"), py::arg("cpu") = "")
            .def("page_write_block", [](Emulator& self, const std::string& type, int page, int offset, py::bytes data,
                                        const std::string& cpu) {
                PythonRefuseCardPageWrite(self, cpu);
                Memory* mem = self.GetMemory();
                if (!mem) return;
                ValidatePageIndex("page_write_block", type, page, offset);
                uint8_t* pagePtr = nullptr;
                if (type == "ram")
                    pagePtr = mem->RAMPageAddress(static_cast<uint16_t>(page));
                else if (type == "rom")
                    pagePtr = mem->ROMPageHostAddress(static_cast<uint8_t>(page));
                else if (type == "cache")
                    pagePtr = mem->CacheBase() + (page * PAGE_SIZE);
                else
                    pagePtr = mem->MiscBase() + (page * PAGE_SIZE);
                std::string bytes = data;
                // Clamp to page boundary
                size_t maxLen = PAGE_SIZE - offset;
                size_t writeLen = std::min(bytes.size(), maxLen);
                Emulator::ToolEdit what = Emulator::ToolEdit::Of("Python page write", "page", offset, writeLen);
                what.page = type + std::to_string(page);
                self.EditMemoryFromToolOrThrow(what, [&] {
                    std::memcpy(pagePtr + offset, bytes.data(), writeLen);
                    if (type == "ram")
                        mem->MarkRamPageEdited(static_cast<uint16_t>(page));
                });
            }, "Write block to physical page (a card CPU's page is refused: not_supported)", py::arg("type"),
               py::arg("page"), py::arg("offset"), py::arg("data"), py::arg("cpu") = "")
            .def("memory_info", [](Emulator& self, const std::string& cpu) -> py::dict {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return StateNodeToPy(CpuView::MemoryInfo(self.GetContext(), card)).cast<py::dict>();
                py::dict info;
                Memory* mem = self.GetMemory();
                if (!mem) return info;
                
                py::dict pages;
                pages["ram_count"] = MAX_RAM_PAGES;
                pages["rom_count"] = MAX_ROM_PAGES;
                pages["cache_count"] = MAX_CACHE_PAGES;
                pages["misc_count"] = MAX_MISC_PAGES;
                info["pages"] = pages;
                
                py::list banks;
                for (int bank = 0; bank < 4; bank++) {
                    py::dict bankInfo;
                    bankInfo["bank"] = bank;
                    bankInfo["start"] = bank * 0x4000;
                    bankInfo["end"] = (bank + 1) * 0x4000 - 1;
                    bankInfo["mapping"] = mem->GetCurrentBankName(bank);
                    banks.append(bankInfo);
                }
                info["z80_banks"] = banks;
                return info;
            }, "Get memory configuration info (cpu 'gs' / 'ms': the sound card CPU's {cpu, pages, windows})",
               py::arg("cpu") = "")
            
            // Feature management (using correct FeatureManager API)
            .def("feature_get", [](Emulator& self, const std::string& name) -> bool {
                FeatureManager* fm = self.GetFeatureManager();
                return fm ? fm->isEnabled(name) : false;
            }, "Get feature state")
            .def("feature_set", [](Emulator& self, const std::string& name, bool enabled) -> bool {
                FeatureManager* fm = self.GetFeatureManager();
                if (!fm) return false;
                if (fm->setFeature(name, enabled)) return true;
                if (fm->hasFeature(name))
                    throw std::runtime_error(fm->refusalReason(name, enabled));  // TTD holds it: why
                return false;  // unknown feature
            }, "Set feature state (RuntimeError when TTD holds the feature; False for an unknown one); "
               "feature_detail tells the effect on this machine")
            .def("feature_detail", [](Emulator& self, const std::string& name) -> std::string {
                FeatureManager* fm = self.GetFeatureManager();
                return fm ? fm->detail(name).text : std::string();
            }, "The feature's effect on this machine as one line, e.g. which opcode markers the section timer took "
               "(empty for most features)")
            .def("feature_list", [](Emulator& self) -> py::dict {
                py::dict features;
                FeatureManager* fm = self.GetFeatureManager();
                if (fm) {
                    // Same listFeatures() enumeration the CLI `feature` table
                    // and the WebAPI /features endpoint use — keyed by feature
                    // id, so scripts keep working as new features register
                    for (const FeatureManager::FeatureInfo& feature : fm->listFeatures())
                        features[feature.id.c_str()] = feature.enabled;
                }
                return features;
            }, "List all features and states")
            
            // Disk operations
            .def("disk_is_inserted", [](Emulator& self, int drive) -> bool {
                if (drive < 0 || drive > 3) return false;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->coreState.diskDrives[drive]) return false;
                return ctx->coreState.diskDrives[drive]->isDiskInserted();
            }, "Check if disk is inserted")
            .def("disk_get_path", [](Emulator& self, int drive) -> std::string {
                if (drive < 0 || drive > 3) return "";
                auto* ctx = self.GetContext();
                if (!ctx) return "";
                return ctx->coreState.diskFilePaths[drive];
            }, "Get disk image path")
            .def("disk_eject", [](Emulator& self, int drive) -> bool {
                if (drive < 0 || drive > 3) return false;
                return self.EjectDisk(static_cast<uint8_t>(drive), /*force*/ true);
            }, "Eject disk from drive (the disk is freed; unsaved writes are lost)")
            // Media: every slot through MediaControl. slot: fdd.b, "B", "b:", "sd", "floppy:1",
            // "tag:sd+neogs" ("auto" for insert); options as keywords (access="readonly", save=True,
            // export="x.trd", discard=True, async_=True - "async" is a Python keyword)
            .def("media", [](Emulator& self, const std::string& verb, const std::string& slot, const std::string& path,
                             const py::kwargs& options) { return MediaCallPy(self, verb, slot, path, options); },
                 py::arg("verb"), py::arg("slot") = "", py::arg("path") = "",
                 "Any media verb: list, info, formats, targets, insert, swap, eject, save, export, discard, rescan, create, protect, "
                 "compose, layers, changes, flatten, volumes, files, read, write")
            .def("media_list", [](Emulator& self) { return MediaCallPy(self, "list", "", "", py::kwargs()); },
                 "Every media slot and the detached media")
            .def("media_info", [](Emulator& self, const std::string& slot) { return MediaCallPy(self, "info", slot, "", py::kwargs()); },
                 py::arg("slot"), "One slot and its medium")
            .def("media_formats", [](Emulator& self, const py::kwargs& options) { return MediaCallPy(self, "formats", "", "", options); },
                 "Accepted formats per kind (kind='floppy' to filter)")
            .def("media_targets", [](Emulator& self, const std::string& path) { return MediaCallPy(self, "targets", "", path, py::kwargs()); },
                 py::arg("path"), "Where a file can go: what it is, the slots that take it in order, the default, or why nothing does")
            .def("media_compose", [](Emulator& self, const std::string& descriptor, const py::kwargs& options) {
                     return MediaCallPy(self, "compose", "", descriptor, options);
                 }, py::arg("descriptor"), "Build a composition descriptor (*.ucompose.yaml, or its JSON text) without inserting it "
                 "(fs, codepage, free)")
            .def("media_layers", [](Emulator& self, const std::string& slot) { return MediaCallPy(self, "layers", slot, "", py::kwargs()); },
                 py::arg("slot"), "A composite medium's layers and layout")
            .def("media_changes", [](Emulator& self, const std::string& slot) { return MediaCallPy(self, "changes", slot, "", py::kwargs()); },
                 py::arg("slot"), "The guest's unsaved writes as file operations, with the layer each touched")
            // The files on a slot's disk (DiskFs): TR-DOS, +3DOS, iS-DOS / TASiS, ATM CP/M, MB-02 / MB-01, MDOS, FAT (DSS, NedoOS); write, delete, rename, mkdir, attrib, label
            .def("media_volumes", [](Emulator& self, const std::string& slot) { return MediaCallPy(self, "volumes", slot, "", py::kwargs()); },
                 py::arg("slot"), "The file systems on the disk in a slot (floppy, hard disk, SD card)")
            .def("media_files", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "files", slot, path, options);
                 }, py::arg("slot"), py::arg("path") = "", "A directory's entries on the disk (volume='p1', recursive=True)")
            .def("media_read", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "read", slot, path, options);
                 }, py::arg("slot"), py::arg("path"), "A file on the disk: the reply with its bytes in base64 (volume=, out='host file')")
            .def("media_read_bytes", [](Emulator& self, const std::string& slot, const std::string& path, const std::string& volume) {
                     MediaRequest request{"read", slot, path, {}};
                     if (!volume.empty())
                         request.options["volume"] = volume;
                     const MediaReply reply = MediaControl(self.GetContext()).Execute(request);
                     if (!reply.result.Ok())
                         throw std::runtime_error(reply.result.message);
                     std::vector<uint8_t> bytes;
                     base64::Decode(reply.body.find("data")->s, bytes);
                     return py::bytes(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                 }, py::arg("slot"), py::arg("path"), py::arg("volume") = "", "A file on the disk as bytes (RuntimeError when it does not read)")
            .def("media_write", [](Emulator& self, const std::string& slot, const std::string& path, const py::object& data,
                                   const py::kwargs& options) {
                     // The bytes as `data`, or a host file as in_='path'
                     py::kwargs all;
                     for (const auto& item : options)
                         all[item.first] = item.second;
                     if (!data.is_none())
                     {
                         const std::string bytes = data.cast<py::bytes>();
                         all["data"] = base64::Encode(std::vector<uint8_t>(bytes.begin(), bytes.end()));
                     }
                     return MediaCallPy(self, "write", slot, path, all);
                 }, py::arg("slot"), py::arg("path"), py::arg("data") = py::none(),
                 "A file onto the disk in a slot (TR-DOS NAME.T, +3DOS NAME.TYP, iS-DOS, FAT): data=bytes or "
                 "in_='host file' (start=0x8000, header=False, type='program' | 'numbers' | 'chars' | 'code', param2=, "
                 "attributes='RA' | '+R-H', volume=)")
            .def("media_delete", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "delete", slot, path, options);
                 }, py::arg("slot"), py::arg("path"),
                 "Delete a file or an empty iS-DOS / FAT directory on the disk (volume=, recursive=True: a directory with its contents)")
            .def("media_mkdir", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "mkdir", slot, path, options);
                 }, py::arg("slot"), py::arg("path"), "A new directory on the disk: FAT, iS-DOS catalogue, MB-02 / MB-01 (volume=, parents=True; iS-DOS: continuous=True, blocks=1-16)")
            .def("media_attrib", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "attrib", slot, path, options);
                 }, py::arg("slot"), py::arg("path"), "A file's attributes and time: attributes='+R-H' or 'RA', time='2026-10-26 14:30' (volume=)")
            .def("media_label", [](Emulator& self, const std::string& slot, const std::string& label, const py::kwargs& options) {
                     py::kwargs all;
                     for (auto item : options)
                         all[item.first] = item.second;
                     all["label"] = label;
                     return MediaCallPy(self, "label", slot, "", all);
                 }, py::arg("slot"), py::arg("label"), "The volume's name: FAT label ('' removes it), TR-DOS title, iS-DOS device name (volume=)")
            .def("media_rename", [](Emulator& self, const std::string& slot, const std::string& path, const std::string& to,
                                    const py::kwargs& options) {
                     py::kwargs all;
                     for (const auto& item : options)
                         all[item.first] = item.second;
                     all["to"] = to;
                     return MediaCallPy(self, "rename", slot, path, all);
                 }, py::arg("slot"), py::arg("path"), py::arg("to"),
                 "Rename a file or directory on the disk: a bare name stays in its directory, a path from the root moves it (iS-DOS, FAT) "
                 "(volume=)")
            .def("media_insert", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "insert", slot, path, options);
                 }, py::arg("slot"), py::arg("path"), "Insert a file or a folder ('auto' picks the slot)")
            .def("media_swap", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "swap", slot, path, options);
                 }, py::arg("slot"), py::arg("path"), "Eject + insert in one step (save=True / export=path / discard=True for a dirty medium)")
            .def("controllers_list", [](Emulator& self) { return ControllerCallPy(self, "list", "", "", py::kwargs()); },
                 "The joystick connectors, the retro devices in them, what is held")
            .def("controllers_get", [](Emulator& self, const std::string& connector) {
                     return ControllerCallPy(self, "get", connector, "", py::kwargs());
                 }, py::arg("connector"), "One connector (id, alias or kind:index)")
            .def("controllers_plug", [](Emulator& self, const std::string& connector, const std::string& device,
                                        const py::kwargs& options) {
                     return ControllerCallPy(self, "plug", connector, device, options);
                 }, py::arg("connector"), py::arg("device"),
                 "Plug a retro device ('auto' = the first free connector that takes it); port=2, shift=True, "
                 "keys='up:q,...', extended=True, async_=True")
            .def("controllers_unplug", [](Emulator& self, const std::string& connector, const py::kwargs& options) {
                     return ControllerCallPy(self, "unplug", connector, "", options);
                 }, py::arg("connector"), "Free a connector")
            .def("controllers_options", [](Emulator& self, const std::string& connector, const py::kwargs& options) {
                     return ControllerCallPy(self, "options", connector, "", options);
                 }, py::arg("connector"), "Change the options of the device a connector holds")
            .def("controllers_targets", [](Emulator& self, const std::string& device) {
                     return ControllerCallPy(self, "targets", "", device, py::kwargs());
                 }, py::arg("device"), "The connectors that take a retro device, in order, and the default")
            .def("controllers_auto", [](Emulator& self, bool apply) {
                     py::kwargs options;
                     if (apply)
                         options["apply"] = true;
                     return ControllerCallPy(self, "auto", "", "", options);
                 }, py::arg("apply") = false, "The port-read evidence and the joystick it points to; apply=True re-runs it")
            .def("controllers_input", [](Emulator& self, const std::string& connector, const py::kwargs& options) {
                     return ControllerCallPy(self, "input", connector, "", options);
                 }, py::arg("connector"), "Live input on a connector: press='up+fire', release='fire', set='none'")
            .def("controllers_host", [](Emulator&, const std::string& verb, const py::kwargs& options) {
                     return HostControllerCallPy(verb, options);
                 }, py::arg("verb"), "A host controllers verb (devices, context, profiles, profile, save, delete, apply, "
                 "bindings, bind, unbind, scheme, haptics, rumble, output, light, haptics_trial, role, pin, identify, "
                 "player, probe, reports, database, database_save, database_delete, database_import, learn, aliases, "
                 "unalias, match) with its options as keywords")
            .def("streamdeck", [](Emulator&, const std::string& verb, const py::kwargs& options) {
                     return StreamDeckPy(verb, options);
                 }, py::arg("verb") = "status",
                 "A Stream Deck daemon verb (status, start, stop, restart, settings, pairing, pair, pair_cancel, "
                 "revoke, brightness, packs, pack, udev) with its args as keywords: streamdeck('settings', "
                 "mode='always'), streamdeck('pack', deck='A1B2C3', pack='os4'); "
                 "{ok, ...} as WebAPI /api/v1/streamdeck")
            .def("monitor", [](Emulator& self, const std::string& verb, const py::kwargs& options) {
                     return MonitorPy(self, verb, options);
                 }, py::arg("verb") = "all",
                 "Monitoring (all, host.stats, host.clients, video.present, controllers.devices, emulator.stats, "
                 "debug.breakpoints, media.slots, "
                 "recording.state, debug.labels, ttd.status, debug.analyzers, controllers.state, game.events, devices.access): "
                 "monitor('emulator.stats') -> {ok, instance, fps, speed_percent, ...} as WebAPI /api/v1/monitor")
            .def("surfaces", [](Emulator&, const std::string& verb, const py::kwargs& options) {
                     return SurfacesPy(verb, options);
                 }, py::arg("verb") = "views",
                 "A control surfaces verb (views, target, sessions, session, pin, readouts, activity, view_add, "
                 "view_update, view_remove, session_open, session_close) with its args as keywords: "
                 "surfaces('pin', session='s1', target='view:v1'); {ok, ...} as WebAPI /api/v1/surfaces")
            .def("actions", [](Emulator& self) { return ActionsPy(self); },
                 "The host actions: {instance, actions: [{id, label, group, kind, held, scope, needs_pause, "
                 "available, error, reason}]} (the CLI `action list`, WebAPI GET /controllers/actions, MCP actions)")
            .def("action", [](Emulator& self, const std::string& id, const py::object& value, const py::kwargs& params) {
                     return ActionPy(self, id, value, params);
                 }, py::arg("id"), py::arg("value") = py::none(),
                 "Run a host action and wait for it: value None (a press), True / False, steps (delta), 0..1 "
                 "(level) or text; keyword params (line=, count=). {ok, action, error, message, result}")
            .def("controllers_match", [](Emulator&, const py::kwargs& options) {
                     return HostControllerCallPy("match", options);
                 },
                 "The game profiles a program's signatures choose (path='game.trd', or signatures= / file_sha256= / "
                 "file_set= comma lists; none: the loaded program): {matches: [{id, how}], profile, next, "
                 "haptics_reason}")
            .def("signature", [](Emulator&, const std::string& path, const py::kwargs& options) {
                     return SignaturePy(nullptr, "file", {{"path", path}}, options);
                 }, py::arg("path"),
                 "The signatures of a file (details=True: blocks / files; external=True: SHA-1, MD5): {signature: "
                 "{kind, format, sha256, content, keys, file_set, ...}}")
            .def("signature_media", [](Emulator& self, const py::kwargs& options) {
                     return SignaturePy(&self, "media", {}, options);
                 }, "The signatures of the tapes and disks loaded in this machine: {media: [{slot, source, dirty, signature}]}")
            .def("signature_compare", [](Emulator&, const std::string& path, const std::string& candidate) {
                     return SignaturePy(nullptr, "compare", {{"path", path}, {"with", candidate}}, py::kwargs());
                 }, py::arg("path"), py::arg("candidate"),
                 "A known title against a candidate: {match: {level: exact|content|fuzzy|memory|none, score, reason}}")
            .def("controllers_haptics", [](Emulator&, const std::string& device) {
                     py::kwargs options;
                     if (!device.empty())
                         options["device"] = device;
                     return HostControllerCallPy("haptics", options);
                 }, py::arg("device") = "",
                 "Per host device: whether the emulator drives its motors ('available', else 'reason'), its "
                 "'actuators' and the test 'effects' controllers_rumble plays")
            .def("controllers_rumble", [](Emulator&, const std::string& device, const std::string& effect) {
                     py::kwargs options;
                     options["device"] = device;
                     options["effect"] = effect;
                     return HostControllerCallPy("rumble", options);
                 }, py::arg("device"), py::arg("effect") = "identify",
                 "Play a test effect on a host device: identify, low, high, clicks, left-trigger, right-trigger, swell")
            .def("controllers_haptics_trial", [](Emulator&, const std::string& text, bool clear) {
                     py::kwargs all;
                     if (clear)
                         all["clear"] = "true";
                     else if (!text.empty())
                         all["text"] = text;
                     return HostControllerCallPy("haptics_trial", all);
                 }, py::arg("text") = "", py::arg("clear") = false,
                 "Try events and haptics rules on the loaded game for this session, never written: text = a play "
                 "profile's events: / haptics: (YAML or JSON), laid over its haptics at once (game.events shows them); "
                 "clear=True drops it; neither reads it. {ok, active, sources, trial, haptics_profile, haptics_reason}")
            .def("controllers_output", [](Emulator&, const std::string& device, const py::kwargs& options) {
                     py::kwargs all = options;
                     all["device"] = device;
                     return HostControllerCallPy("output", all);
                 }, py::arg("device"),
                 "A control surface's outputs (the Surface Dial): pattern='tick'|'double'|'buzz', or steps=36 / "
                 "clicks='on'|'off' (its feel until the context changes), or marks='second,edge' (what its layer "
                 "plays for a seek's marks)")
            .def("controllers_light", [](Emulator&, const std::string& device, const std::string& color) {
                     py::kwargs options;
                     options["device"] = device;
                     options["color"] = color;
                     return HostControllerCallPy("light", options);
                 }, py::arg("device"), py::arg("color"),
                 "A pad's light colour (a DualSense / DualShock 4 light bar): color='#RRGGBB', 'r,g,b' or 'off'; "
                 "unavailable with the reason where the OS does not let the emulator set it (controllers_host('devices') "
                 "names each device's battery, light and notice)")
            .def("controllers_role", [](Emulator&, const std::string& device, const std::string& role) {
                     py::kwargs options;
                     options["device"] = device;
                     options["role"] = role;
                     return HostControllerCallPy("role", options);
                 }, py::arg("device"), py::arg("role"),
                 "A host device's role: 'player', 'debugger-remote' (its debug bindings only) or 'disabled'")
            .def("controllers_pin", [](Emulator&, const std::string& device, const std::string& pin) {
                     py::kwargs options;
                     options["device"] = device;
                     options["pin"] = pin;
                     return HostControllerCallPy("pin", options);
                 }, py::arg("device"), py::arg("pin"),
                 "Which instance a host device drives: 'follow-focus', 'all' or 'pinned:<emulator id>'")
            .def("controllers_identify", [](Emulator&, const std::string& device) {
                     py::kwargs options;
                     options["device"] = device;
                     return HostControllerCallPy("identify", options);
                 }, py::arg("device"), "Rumble a host device for 300 ms and blink its light where it has them")
            .def("controllers_player", [](Emulator&, const std::string& device, const py::object& connector) {
                     py::kwargs options;
                     options["device"] = device;
                     if (!connector.is_none())
                         options["connector"] = connector;
                     return HostControllerCallPy("player", options);
                 }, py::arg("device"), py::arg("connector") = py::none(),
                 "The connector a host pad's auto: targets drive (connector='kempston'; 'auto' = the automatic "
                 "choice again, 'none' = no connector; None = only read it)")
            .def("controllers_probe", [](Emulator&, const py::kwargs& options) {
                     return HostControllerCallPy("probe", options);
                 },
                 "The host input backends (running, devices, reason) and the devices each found with their database "
                 "step; device='usb:...' adds its endpoints and what each gives (role, controls, driver, rumble, "
                 "light, battery)")
            .def("controllers_reports", [](Emulator&, const std::string& device) {
                     py::kwargs options;
                     options["device"] = device;
                     return HostControllerCallPy("reports", options);
                 }, py::arg("device"),
                 "A host device's newest raw HID input reports in hex (macOS IOHID); reading starts the tap, which "
                 "stops 3 s after the last read")
            .def("controllers_database", [](Emulator&, const py::kwargs& options) {
                     return HostControllerCallPy("database", options);
                 },
                 "The device database with the user's devices.user.json on top: vidpid='045e:0b00' (bus='usb'|'bt', "
                 "name=, version=), guid='<SDL GUID>', device='<id>' or family='dualsense' answers the match (family, "
                 "layout, images, map, step, score, user); always the ids of the user entries ('user') and the file "
                 "('user_file')")
            .def("controllers_database_save", [](Emulator&, const std::string& text) {
                     py::kwargs options;
                     options["text"] = text;
                     return HostControllerCallPy("database_save", options);
                 }, py::arg("text"),
                 "Put an entry into devices.user.json (JSON: {\"id\": \"xbox-elite-2\", \"images\": \"my-elite\"} "
                 "changes the fields it names of a known family; a new family needs its match list)")
            .def("controllers_database_delete", [](Emulator&, const std::string& id) {
                     py::kwargs options;
                     options["id"] = id;
                     return HostControllerCallPy("database_delete", options);
                 }, py::arg("id"), "Remove an entry of devices.user.json (the built-in family comes back)")
            .def("controllers_database_import", [](Emulator&, const std::string& text, bool save) {
                     py::kwargs options;
                     options["text"] = text;
                     options["save"] = save ? "true" : "false";
                     return HostControllerCallPy("database_import", options);
                 }, py::arg("text"), py::arg("save") = true,
                 "Import a gamecontrollerdb.txt line or a RetroArch autoconfig file as the user family "
                 "user-<vid><pid> with its control map (save=False: parse and show only)")
            .def("controllers_learn", [](Emulator&, const std::string& device, const std::string& step,
                                         const py::kwargs& options) {
                     py::kwargs all = options;
                     all["device"] = device;
                     all["step"] = step;
                     return HostControllerCallPy("learn", all);
                 }, py::arg("device"), py::arg("step") = "status",
                 "The learn wizard of an unknown device: step='start' (controls='dpad.up,south,..'), 'status', "
                 "'sample' (control='button.3', value=1), 'skip', 'back', 'finish' (name=, save=), 'cancel'")
            .def("controllers_aliases", [](Emulator&) { return HostControllerCallPy("aliases", py::kwargs()); },
                 "The device aliases: {aliases: [{from, to, connected, name}]}; a pad first seen through "
                 "GameController alone (gc:...) and later matched to its HID device keeps its profiles under the new id")
            .def("controllers_unalias", [](Emulator&, const std::string& id) {
                     py::kwargs options;
                     options["id"] = id;
                     return HostControllerCallPy("unalias", options);
                 }, py::arg("id"), "Forget a device alias (the old id): saved and applied at once; {from, to}")
            .def("controllers_profiles", [](Emulator&, const py::kwargs& options) {
                     return HostControllerCallPy("profiles", options);
                 }, "Every controller profile (set='game' / 'play' / 'debug' / 'scheme', machine='next')")
            .def("controllers_profile", [](Emulator&, const std::string& id) {
                     py::kwargs options;
                     options["id"] = id;
                     return HostControllerCallPy("profile", options);
                 }, py::arg("id"), "One profile: 'profile' (the tree) and 'yaml' (the file)")
            .def("controllers_save_profile", [](Emulator&, const std::string& text) {
                     py::kwargs options;
                     options["text"] = text;
                     return HostControllerCallPy("save", options);
                 }, py::arg("text"), "Save a profile (YAML or JSON) into the user's profiles and apply it")
            .def("controllers_delete_profile", [](Emulator&, const std::string& id) {
                     py::kwargs options;
                     options["id"] = id;
                     return HostControllerCallPy("delete", options);
                 }, py::arg("id"), "Delete a user profile")
            .def("controllers_apply_profile", [](Emulator&, const std::string& id) {
                     py::kwargs options;
                     options["id"] = id;
                     return HostControllerCallPy("apply", options);
                 }, py::arg("id"), "The game profile by hand ('none': by the loaded file)")
            .def("controllers_bindings", [](Emulator&, const py::kwargs& options) {
                     return HostControllerCallPy("bindings", options);
                 }, "The effective bindings (device=..., layer='play'): each with its profile and rule, and what it drives now "
                    "down to the matrix keys (connector, menu keys, mouse button), with the machine's input state")
            .def("controllers_bind", [](Emulator&, const std::string& control, const py::object& spec,
                                        const py::kwargs& options) {
                     py::kwargs all = options;
                     all["control"] = control;
                     all["spec"] = spec;
                     return HostControllerCallPy("bind", all);
                 }, py::arg("control"), py::arg("spec"), "Bind a control in a user profile: spec={'key': 'ENTER'} "
                 "(family=..., device=..., profile=..., layer=...)")
            .def("controllers_unbind", [](Emulator&, const std::string& control, const py::kwargs& options) {
                     py::kwargs all = options;
                     all["control"] = control;
                     return HostControllerCallPy("unbind", all);
                 }, py::arg("control"), "Remove a control's binding from a user profile")
            .def("media_eject", [](Emulator& self, const std::string& slot, const py::kwargs& options) {
                     return MediaCallPy(self, "eject", slot, "", options);
                 }, py::arg("slot"), "Take the medium out (save=True / export=path / discard=True for a dirty medium)")
            .def("media_save", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "save", slot, path, options);
                 }, py::arg("slot"), py::arg("path") = "", "Floppies: write the disk back (or to path)")
            .def("media_flatten", [](Emulator& self, const std::string& slot, const std::string& path, const py::kwargs& options) {
                     return MediaCallPy(self, "flatten", slot, path, options);
                 }, py::arg("slot"), py::arg("path") = "", "A composite by a named strategy (strategy='flat' with a path, 'delta', "
                 "'commit'; plan=True, force=True)")
            .def("media_export", [](Emulator& self, const std::string& slot, const std::string& path) {
                     return MediaCallPy(self, "export", slot, path, py::kwargs());
                 }, py::arg("slot"), py::arg("path"), "A copy of the medium as it is now")
            .def("media_discard", [](Emulator& self, const std::string& slot, const py::kwargs& options) {
                     return MediaCallPy(self, "discard", slot, "", options);
                 }, py::arg("slot"), "Drop the unsaved writes")
            .def("media_rescan", [](Emulator& self, const std::string& slot, const py::kwargs& options) {
                     return MediaCallPy(self, "rescan", slot, "", options);
                 }, py::arg("slot"), "Build a folder medium again from its folder")
            .def("media_create", [](Emulator& self, const std::string& slot, const py::kwargs& options) {
                     return MediaCallPy(self, "create", slot, "", options);
                 }, py::arg("slot"), "A blank floppy (format, cylinders, sides) or card (size)")
            .def("media_protect", [](Emulator& self, const std::string& slot, bool on) {
                     py::kwargs options;
                     options["on"] = on;
                     return MediaCallPy(self, "protect", slot, "", options);
                 }, py::arg("slot"), py::arg("on"), "The slot's write-protect switch")
            .def("disk_create", [](Emulator& self, int drive, int cylinders, int sides, const std::string& format) -> bool {
                Emulator::BlankDiskFormat parsed = Emulator::BlankDiskFormat::Auto;
                if (drive < 0 || drive > 3 || !Emulator::ParseBlankDiskFormat(format, parsed)) return false;
                if (cylinders < 0 || cylinders > 255 || sides < 0 || sides > 255) return false;
                if (std::string refusal = self.AskMediaChange(Emulator::MediaChange::CreateDisk, static_cast<uint8_t>(drive)); !refusal.empty())
                    throw std::runtime_error(refusal);  // TTD is recording: RuntimeError with the reason
                return self.CreateBlankDisk(static_cast<uint8_t>(drive), parsed, static_cast<uint8_t>(cylinders),
                                            static_cast<uint8_t>(sides));
            }, "Create blank disk (format: auto = plus3 on a +3, unformatted elsewhere; unformatted / raw, plus3, trdos (formatted, empty catalogue); 0 = the format's geometry)",
               py::arg("drive"), py::arg("cylinders") = 0, py::arg("sides") = 0, py::arg("format") = "auto")
            .def("disk_load", [](Emulator& self, const std::string& path, int drive, bool autostart, const std::string& basic) -> py::dict {
                py::dict result;
                if (drive < 0 || drive > 3)
                {
                    result["success"] = false;
                    result["message"] = "invalid drive " + std::to_string(drive) + " (valid range: 0-3 / A-D)";
                    return result;
                }
                if (autostart)
                {
                    // Drive A (0) only - a TR-DOS/Beta 128 hardware convention: requesting it for another
                    // drive is a hard failure (result["success"]=False, message explains why), never
                    // silently ignored or redirected to drive A.
                    Emulator::DiskAutostartResult r = self.AutostartDisk(path, static_cast<uint8_t>(drive), basic);
                    result["success"] = r.mounted;
                    result["started"] = r.started;
                    result["ttd_session_ended"] = r.ttdSessionEnded;
                    result["message"] = r.message;
                    if (!r.plan.empty())
                    {
                        // An MGT disk on the +D: the steps go on after the call (state fdc -> autostart)
                        result["plan"] = r.plan;
                        result["command"] = r.command;
                        result["dos"] = r.dos;
                        result["basic"] = r.basic;
                    }
                }
                else
                {
                    std::string error;
                    bool ok = self.LoadDisk(path, static_cast<uint8_t>(drive), &error);
                    result["success"] = ok;
                    result["started"] = false;
                    result["message"] = ok ? "mounted" : error;
                }
                return result;
            }, "Insert a disk image (.trd/.scl/.fdi/.udi/...) into the requested drive (0-3 / A-D), optionally "
               "quick-resetting into TR-DOS to run it (autostart, drive A only - same as the Qt UI's "
               "drag-and-drop autostart). An .mgt on the MGT +D runs its plan; basic = '48' / '128' picks the BASIC of "
               "its reset ('' = the machine's own, '128' refused on a 48K)",
               py::arg("path"), py::arg("drive") = 0, py::arg("autostart") = false, py::arg("basic") = "")
            .def("disk_list", [](Emulator& self) -> py::list {
                py::list drives;
                auto* ctx = self.GetContext();
                if (ctx) {
                    for (int i = 0; i < 4; i++) {
                        py::dict drive;
                        drive["id"] = i;
                        drive["letter"] = std::string(1, 'A' + i);
                        drive["inserted"] = ctx->coreState.diskDrives[i] && 
                                           ctx->coreState.diskDrives[i]->isDiskInserted();
                        drive["path"] = ctx->coreState.diskFilePaths[i];
                        drives.append(drive);
                    }
                }
                return drives;
            }, "List all disk drives")
            
            // Execution control
            // step / steps return how the run ended: {executed, stopped, breakpoint_id, address, access}
            // (stopped: a breakpoint ended it - an execution one before its instruction)
            // cpu="gs" / "ms": the sound card CPU's step (PythonCardStep): the machine runs until the card ends it
            .def("step", [](Emulator& self, bool skipBreakpoints, const std::string& cpu) {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return PythonCardStep(self, card, "in", 1);
                execution::script::Check(self, execution::Origin::Python);
                self.RunSingleCPUCycle(skipBreakpoints);
                const Emulator::BreakpointStop& stop = self.LastDirectStop();
                return StepOutcome(self, (stop.hit && stop.kind == BreakpointHitKind::Execute) ? 0u : 1u);
            }, "Execute single CPU instruction; returns {executed, stopped, breakpoint_id, address, access}. cpu='gs' / "
               "'ms': one instruction of the sound card CPU; returns {ok, stop, pc, sp, main_pc, main_sp, state}",
               py::arg("skip_breakpoints") = true, py::arg("cpu") = "")
            .def("steps", [](Emulator& self, unsigned count, bool skipBreakpoints, const std::string& cpu) {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return PythonCardStep(self, card, "in", count);
                execution::script::Check(self, execution::Origin::Python);
                return StepOutcome(self, self.RunNCPUCycles(count, skipBreakpoints));
            }, "Execute N CPU instructions; returns {executed, stopped, breakpoint_id, address, access}. cpu='gs' / "
               "'ms': N (1-10000) instructions of the sound card CPU",
               py::arg("count"), py::arg("skip_breakpoints") = false, py::arg("cpu") = "")
            .def("stepover", [](Emulator& self, const std::string& cpu) -> py::object {
                if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                    return PythonCardStep(self, card, "over", 1);
                execution::script::Check(self, execution::Origin::Python);
                self.StepOver();
                return py::none();
            }, "Step over call instructions; cpu='gs' / 'ms': the sound card CPU's (returns its step's reply)",
               py::arg("cpu") = "")
            // The CPU the front-ends show (CpuView::SetSelected): a card shown follows the main CPU's steps
            .def("select_cpu", [](Emulator& self, const std::string& cpu) -> py::object {
                if (const std::string error = CpuView::SetSelected(self.GetContext(), cpu); !error.empty())
                    throw py::value_error(error);
                return StateNodeToPy(CpuView::Selected(self.GetContext()));
            }, "Show a CPU in the debugger front-ends ('main', 'gs', 'ms'): a card shown follows the main CPU's steps of "
               "the paused machine in tight mode, so its state is the one at the main CPU's moment; returns {cpu, follows}",
               py::arg("cpu"))
            .def("debug_targets", [](Emulator& self) -> py::object {
                return StateNodeToPy(CpuView::Targets(self.GetContext()));
            }, "The CPUs a debugger can name now: {selected, targets: [{cpu, available, card}]}")
            .def("selected_cpu", [](Emulator& self) -> py::object {
                return StateNodeToPy(CpuView::Selected(self.GetContext()));
            }, "The CPU the debugger front-ends show: {cpu, follows}")

            // Frame stepping
            .def("run_frame", [](Emulator& self, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                self.RunFrame(skipBreakpoints);
            }, "Execute one frame", py::arg("skip_breakpoints") = true)
            .def("run_frames", [](Emulator& self, unsigned count, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                const Emulator::DirectRunResult r = self.RunNFrames(count, skipBreakpoints);
                return StateNodeToPy(execution::RunOutcomeNode(
                    self, execution::RunOutcomeOf("frames", count, r.frames, r.tstates, r.reached)));
            }, "Execute N frames on the direct-run timeline (split-independent: 30 + 70 == 100); dict with count, "
               "frames_run, tstates_run, frame, t, stop, message", py::arg("count"), py::arg("skip_breakpoints") = true)

            // Frame watches (docs/inprogress/2026-11-03-run-until-watches): run_until(text="PRESS", max_frames=500)
            // (condition= for if=), watch_add(condition="...", then="notify"), watches(), watch_remove(id | "all")
            .def("run_until", [](Emulator& self, py::kwargs kwargs) { return PythonRunUntil(self, kwargs); },
                 "Run whole frames until the rules hold at a frame end: condition / text / screen / stable_frames / "
                 "event / match / max_frames / breakpoints; dict with met, outcome, frames, frame, hit, text")
            // Test plans (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): plan_run(dict | json |
            // path, out="") -> the report dict; plan_validate(...) parses and checks it, runs nothing. The GIL is free
            // while the plan runs
            .def("plan_run", [](Emulator& self, py::object planArg, const std::string& out) {
                execution::script::Check(self, execution::Origin::Python);
                const std::string text = py::isinstance<py::str>(planArg) ? planArg.cast<std::string>()
                                                                           : StateNodeToJsonText(PyToStateNode(planArg));
                plan::ControlOutcome outcome;
                {
                    py::gil_scoped_release release;
                    outcome = plan::Control(&self, text, false, out);
                }
                return StateNodeToPy(outcome.body);
            }, "Run a test plan (a dict, JSON text or a file path) on the paused machine: dict with ok, completed_steps, "
               "tstates, frames, observations, artifacts, failed_step and failure on a failure, or ok False and error",
               py::arg("plan"), py::arg("out") = "")
            .def("plan_validate", [](Emulator& self, py::object planArg) {
                const std::string text = py::isinstance<py::str>(planArg) ? planArg.cast<std::string>()
                                                                           : StateNodeToJsonText(PyToStateNode(planArg));
                return StateNodeToPy(plan::Control(&self, text, true).body);
            }, "Parse a test plan and check it against the machine; runs nothing: dict with ok, valid, steps, "
               "expanded_steps, or ok False and error", py::arg("plan"))
            .def("watch_add", [](Emulator& self, py::kwargs kwargs) {
                return WatchOutcomePy(framewatch::AddWatch(self.GetContext(), WatchKwargsPy(kwargs)));
            }, "Arm a frame watch on the running machine (the run_until rules plus label, then=pause|notify, once)")
            .def("watches", [](Emulator& self) { return WatchOutcomePy(framewatch::ListWatches(self.GetContext())); },
                 "The armed frame watches")
            .def("watch_remove", [](Emulator& self, py::object id) {
                return WatchOutcomePy(framewatch::RemoveWatch(self.GetContext(), TtdOptionTextPy(id)));
            }, "Remove a frame watch by id, or \"all\"", py::arg("id"))

            // T-state and scanline stepping
            .def("run_tstates", [](Emulator& self, uint64_t count, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                const Emulator::DirectRunResult r = self.RunTStates(count, skipBreakpoints, /*onTimeline=*/true);
                return StateNodeToPy(execution::RunOutcomeNode(
                    self, execution::RunOutcomeOf("tstates", count, r.frames, r.tstates, r.reached)));
            }, "Execute N T-states on the run_frames timeline (slices end where one run ends); the run_frames dict",
               py::arg("count"), py::arg("skip_breakpoints") = true)
            .def("run_to_scanline", [](Emulator& self, unsigned scanline, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                self.RunUntilScanline(scanline, skipBreakpoints);
            }, "Run until specific scanline", py::arg("scanline"), py::arg("skip_breakpoints") = true)
            .def("run_scanlines", [](Emulator& self, unsigned count, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                self.RunNScanlines(count, skipBreakpoints);
            }, "Run N scanlines", py::arg("count"), py::arg("skip_breakpoints") = true)
            .def("run_to_pixel", [](Emulator& self, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                self.RunUntilNextScreenPixel(skipBreakpoints);
            }, "Run until next screen pixel", py::arg("skip_breakpoints") = true)
            .def("run_to_interrupt", [](Emulator& self, bool skipBreakpoints) {
                execution::script::Check(self, execution::Origin::Python);
                self.RunUntilInterrupt(skipBreakpoints);
            }, "Run until next interrupt", py::arg("skip_breakpoints") = true)

            // The paced run (core execution::RunPacer; the same pacer as WebAPI /run_pace, the actions run.pace_* and
            // the Qt speed control). A refusal raises RuntimeError with its message
            .def("pace", [](Emulator& self) -> py::object {
                const auto pacer = execution::RunPacer::Find(self.GetId());
                return StateNodeToPy(pacer ? pacer->StateBody(true) : execution::RunPacer::DefaultStateBody(true));
            }, "The paced run: {preset, label, unit, count, interval_ms, effective_ms, running, ticks, stop_reason, presets}")
            .def("pace_set", [](Emulator& self, const std::string& preset, py::object interval) -> py::object {
                size_t index = 0;
                if (!execution::RunPacer::PresetIndex(preset, index))
                    throw std::invalid_argument("preset: full, 25fps, 5fps, 1fps, frame, 100lines, 10lines, 1line or 1op");
                execution::script::Check(self, execution::Origin::Python);
                std::optional<int> ms;
                if (!interval.is_none())
                    ms = interval.cast<int>();
                return PaceReplyPy(PacerOfPy(self)->Set(execution::script::RequesterOf(self, execution::Origin::Python),
                                                        index, ms));
            }, "Choose the pace (full, 25fps, 5fps, 1fps, frame, 100lines, 10lines, 1line, 1op) and the interval (ms)",
               py::arg("preset"), py::arg("interval_ms") = py::none())
            .def("pace_interval", [](Emulator& self, int intervalMs) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Set(execution::script::RequesterOf(self, execution::Origin::Python),
                                                        std::nullopt, intervalMs));
            }, "The interval of the presets frame .. 1op, 1..5000 ms", py::arg("interval_ms"))
            .def("pace_next", [](Emulator& self) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Shift(execution::script::RequesterOf(self, execution::Origin::Python), 1));
            }, "A finer pace (one preset down the ladder)")
            .def("pace_prev", [](Emulator& self) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Shift(execution::script::RequesterOf(self, execution::Origin::Python), -1));
            }, "A coarser pace (one preset up the ladder)")
            .def("pace_start", [](Emulator& self) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Start(execution::script::RequesterOf(self, execution::Origin::Python)));
            }, "Run at the pace (it steps on its own and stops at a breakpoint)")
            .def("pace_stop", [](Emulator& self) -> py::object {
                return PaceReplyPy(PacerOfPy(self)->Stop());
            }, "Stop the paced run; the machine stays paused")
            .def("pace_toggle", [](Emulator& self) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Toggle(execution::script::RequesterOf(self, execution::Origin::Python)));
            }, "Run at the pace or stop it; at full speed pause or continue")
            .def("pace_step", [](Emulator& self) -> py::object {
                execution::script::Check(self, execution::Origin::Python);
                return PaceReplyPy(PacerOfPy(self)->Step(execution::script::RequesterOf(self, execution::Origin::Python)));
            }, "One step at the pace")

            // Tape operations
            .def("tape_load", [](Emulator& self, const std::string& path) -> bool {
                if (std::string refusal = self.AskMediaChange(Emulator::MediaChange::LoadTape, 0, path); !refusal.empty())
                    throw std::runtime_error(refusal);  // refused: RuntimeError with the reason
                return self.LoadTape(path);
            }, "Load tape file (while TTD records: an event of the recording at the next frame boundary; "
               "RuntimeError when the change is refused, with the reason)", py::arg("path"))
            .def("tape_is_inserted", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                return ctx && ctx->pTape && !ctx->coreState.tapeFilePath.empty();
            }, "Check if tape is inserted")
            .def("tape_get_path", [](Emulator& self) -> std::string {
                auto* ctx = self.GetContext();
                return ctx ? ctx->coreState.tapeFilePath : "";
            }, "Get tape file path")
            .def("tape_play", [](Emulator& self, bool report) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape) return report ? py::object(py::none()) : py::object(py::bool_(false));

                EmulatorPauseBracket bracket(&self);

                // Parse-once (idempotent); frozen in a block -> resume in place, playing -> left as it is,
                // otherwise start at the first block with a signal from the consumption cursor on - the same
                // semantics as `tape play` / POST /tape/play
                // A tape still on its way (a load while a TTD recording runs) plays once it lands
                const TapePlayReport played = ctx->pTape->PlayWithReport();
                if (!report)
                    return py::bool_(played.Ok());
                return StateNodeToPy(played.ToNode());
            }, "Start (or resume in place) tape playback. Returns True unless there is no tape with loadable "
               "blocks; with report=True the deck after the call as a dict (result, playing, state, reason, "
               "position, block, skipped_blocks, text), None without a tape subsystem",
               py::arg("report") = false)
            .def("tape_stop", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (ctx && ctx->pTape) {
                    ctx->pTape->stopTape();
                    return true;
                }
                return false;
            }, "Stop tape playback")
            .def("tape_rewind", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape) return false;

                EmulatorPauseBracket bracket(&self);

                // Rewind keeps the image and catalog — unlike stop/eject
                // (same semantics as `tape rewind` / POST /tape/rewind)
                ctx->pTape->EnsureImageLoaded();
                ctx->pTape->RewindToStart();
                return true;
            }, "Rewind tape to beginning (image kept)")
            .def("tape_eject", [](Emulator& self) -> bool {
                return self.EjectTape();
            }, "Eject tape (the media manager's tape slot)")
            .def("tape_pause", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape) return false;

                EmulatorPauseBracket bracket(&self);

                const TapePlaybackState state = ctx->pTape->GetPlaybackState();
                if (state == TapePlaybackState::Paused)
                    return true;  // idempotent, mirrors "Tape already paused"
                if (state != TapePlaybackState::Playing)
                    return false;
                ctx->pTape->pausePlayback();  // play resumes in place afterwards
                return true;
            }, "Pause tape playback; the next tape_play resumes in place")
            .def("tape_seek", [](Emulator& self, int blockIndex) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape || blockIndex < 0) return false;

                EmulatorPauseBracket bracket(&self);

                // A tape still on its way (loaded while a TTD recording runs) takes the seek when it lands
                return ctx->pTape->Seek(static_cast<size_t>(blockIndex)) != TapeSeekResult::OutOfRange;
            }, "Position the tape at block <block_index>", py::arg("block_index"))
            .def("tape_pos", [](Emulator& self) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape || !ctx->pTape->EnsureImageLoaded()) return py::none();

                EmulatorPauseBracket bracket(&self);

                py::dict pos;
                pos["state"] = getTapePlaybackStateName(ctx->pTape->GetPlaybackState());

                std::optional<TapePosition> position = ctx->pTape->GetPosition();
                if (position.has_value())
                {
                    pos["block"] = position->blockIndex;
                    pos["pulse"] = position->pulseIndex;
                    pos["seconds_into_block"] = position->secondsIntoBlock;
                    pos["block_total_seconds"] = position->blockTotalSeconds;
                }

                pos["cursor"] = ctx->pTape->GetConsumptionCursor();
                pos["block_count"] = ctx->pTape->GetBlockCatalog().size();
                return pos;
            }, "One-line playback position (dict) or None when no tape is loaded")
            .def("tape_blocks", [](Emulator& self) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape || !ctx->pTape->EnsureImageLoaded()) return py::none();

                EmulatorPauseBracket bracket(&self);

                const std::vector<TapeBlockDescriptor>& catalog = ctx->pTape->GetBlockCatalog();
                const TapeFastLoadPlan& plan = ctx->pTape->GetFastLoadPlan();

                py::list blocks;
                for (const TapeBlockDescriptor& descriptor : catalog)
                {
                    py::dict block;
                    block["index"] = descriptor.index;
                    block["kind"] = getTapeBlockKindName(descriptor.kind);

                    if (descriptor.kind == TapeBlockKindEnum::Header || descriptor.kind == TapeBlockKindEnum::Data ||
                        descriptor.kind == TapeBlockKindEnum::Custom)
                    {
                        block["headerless"] = descriptor.headerless;
                    }

                    if (descriptor.headerValid)
                    {
                        block["name"] = descriptor.name;
                        block["type"] = getTapeBlockTypeName(descriptor.headerType);
                        block["declared_length"] = descriptor.declaredLength;
                        block["param1"] = descriptor.param1;
                        block["param2"] = descriptor.param2;
                    }

                    if (descriptor.pairedDataIndex != SIZE_MAX)
                        block["paired_data_index"] = descriptor.pairedDataIndex;
                    if (descriptor.pairedHeaderIndex != SIZE_MAX)
                        block["paired_header_index"] = descriptor.pairedHeaderIndex;

                    py::dict speed;
                    speed["profile"] = getTapeSpeedProfileName(descriptor.timing.profile);
                    if (descriptor.baudEstimate > 0)
                        speed["baud"] = descriptor.baudEstimate;
                    block["speed"] = speed;

                    block["checksum_valid"] = descriptor.checksumValid;
                    block["checksum_applicable"] = descriptor.rawSize > 0;
                    block["seconds"] = descriptor.estimatedSeconds;
                    if (descriptor.rawSize > 0)
                        block["raw_size"] = descriptor.rawSize;
                    block["playable"] = descriptor.playable;

                    if (descriptor.kind != TapeBlockKindEnum::Control && plan.perBlock.size() > descriptor.index)
                    {
                        block["fast_load"] = plan.perBlock[descriptor.index] == FastLoadRejectEnum::None
                                                 ? "yes"
                                                 : getFastLoadRejectName(plan.perBlock[descriptor.index]);
                    }

                    blocks.append(block);
                }
                return blocks;
            }, "Block catalog as a list of dicts (mirrors GET /tape blocks[]) or None")
            .def("tape_info", [](Emulator& self) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pTape) return py::none();

                EmulatorPauseBracket bracket(&self);

                const std::string& path = ctx->coreState.tapeFilePath;
                const bool loaded = !path.empty() && ctx->pTape->EnsureImageLoaded();

                py::dict info;
                info["status"] = loaded ? "loaded" : (path.empty() ? "empty" : "error");
                info["file"] = path;
                info["state"] = loaded ? getTapePlaybackStateName(ctx->pTape->GetPlaybackState()) : "idle";
                if (!loaded) return info;

                const TapeFastLoadPlan& plan = ctx->pTape->GetFastLoadPlan();
                info["format"] = ctx->pTape->GetLoadedFormatId();
                info["cursor"] = ctx->pTape->GetConsumptionCursor();
                info["block_count"] = ctx->pTape->GetBlockCatalog().size();
                info["total_seconds"] = plan.totalSeconds;

                FeatureManager* fm = self.GetFeatureManager();
                info["fast_tape"] = fm && fm->isEnabled(Features::kFastTape);
                info["turbo_tape"] = fm && fm->isEnabled(Features::kTurboTape);

                py::dict fastLoad;
                fastLoad["verdict"] = getFastLoadVerdictName(plan.verdict);
                fastLoad["eligible_blocks"] = plan.eligibleBlocks;
                fastLoad["accelerated_seconds"] = plan.acceleratedSeconds;
                fastLoad["total_seconds"] = plan.totalSeconds;
                fastLoad["summary"] = plan.summary;
                info["fast_load"] = fastLoad;
                return info;
            }, "Detailed tape status (dict, mirrors GET /tape) or None")
            // Tape audio bridge: pure path-to-path conversions through the same
            // engine as `tape render` / POST /tape/render — no emulator state involved
            .def("tape_render", [](Emulator&, const std::string& source, const std::string& output, py::dict options) -> py::dict {
                TapeRenderRequest request;
                request.sourcePath = source;
                request.outputPath = output;
                if (options.contains("first_block")) request.firstBlock = options["first_block"].cast<size_t>();
                if (options.contains("last_block")) request.lastBlock = options["last_block"].cast<size_t>();
                if (options.contains("sample_rate")) request.sampleRate = options["sample_rate"].cast<uint32_t>();
                if (options.contains("amplitude")) request.amplitude = options["amplitude"].cast<double>();
                if (options.contains("invert_level")) request.invertLevel = options["invert_level"].cast<bool>();

                TapeRenderResult result = RenderTapeToAudio(request);

                py::dict ret;
                ret["ok"] = result.ok;
                ret["error"] = result.errorText;
                ret["duration_sec"] = result.durationSec;
                ret["samples"] = result.samplesWritten;
                ret["blocks"] = result.blocksRendered;
                ret["encoder"] = result.encoderUsed;
                py::list warnings;
                for (const std::string& warning : result.warnings)
                    warnings.append(warning);
                ret["warnings"] = warnings;
                return ret;
            }, "Render a tape image to WAV/FLAC audio (pure file conversion)",
               py::arg("source"), py::arg("output"), py::arg("options") = py::dict())
            // Same engine as `tape import` / POST /tape/import: decode + extract
            // + recognize, then an extension-dispatched save (.tzx exact, .tap gated)
            .def("tape_import", [](Emulator&, const std::string& source, const std::string& output, py::object hysteresis) -> py::dict {
                TapeImportRequest request;
                request.sourcePath = source;
                if (!hysteresis.is_none())
                    request.hysteresis = hysteresis.cast<double>();

                TapeImportResult imported = ImportAudioToTape(request);
                TapeSaveResult saved;
                if (imported.ok)
                    saved = SaveTapeImage(imported.image, output);

                py::dict ret;
                ret["ok"] = imported.ok && saved.ok;
                ret["error"] = !imported.ok ? imported.errorText : saved.errorText;
                ret["decoder"] = imported.decoderUsed;
                ret["sample_rate"] = imported.sampleRate;
                ret["samples_decoded"] = imported.samplesDecoded;
                ret["signal_edges"] = imported.signalEdges;
                ret["blocks_recognized"] = imported.blocksRecognized;
                ret["blocks_written"] = saved.blocksWritten;
                ret["output_path"] = output;
                py::list warnings;
                for (const std::string& warning : imported.warnings)
                    warnings.append(warning);
                ret["warnings"] = warnings;
                return ret;
            }, "Import WAV/FLAC/MP3 audio as a .tzx/.tap image",
               py::arg("source"), py::arg("output"), py::arg("hysteresis") = py::none())
            
            // Snapshot operations
            .def("snapshot_load", [](Emulator& self, const std::string& path, const std::string& commit) -> bool {
                // This object is one machine: a file for another model (an SPG:
                // TS-Conf) is refused; unreal.snapshot_load switches the model
                SnapshotLoadRequest request;
                request.emulatorId = self.GetId();
                request.path = path;
                request.switchModel = false;
                request.commit = commit;
                const SnapshotLoadResult result = SnapshotLauncher::Load(request);
                if (result.modelMismatch)
                    throw std::runtime_error(result.message + " (unreal.snapshot_load switches it)");
                if (!result.ok && result.report.refused)
                    throw std::runtime_error(result.message);  // the pipeline refused: RuntimeError with the reason
                return result.ok;
            }, "Load snapshot file (ends a TTD recording session; RuntimeError when the file needs another model, or when the "
               "snapshot pipeline refuses it; commit as in unreal.snapshot_load)",
               py::arg("path"), py::arg("commit") = "")
            .def("snapshot_inspect", [](Emulator& self, const std::string& path, const std::string& commit) -> py::object {
                StateNode result;
                std::string error;
                if (!SnapshotLauncher::Inspect(self.GetId(), path, commit, result, error))
                    throw std::runtime_error(error);
                return StateNodeToPy(result);
            }, "What loading the file would do on this machine, nothing written (RuntimeError when it cannot be read)",
               py::arg("path"), py::arg("commit") = "")
            .def("snapshot_report", [](Emulator& self) -> py::object {
                if (self.LastSnapshotReport().format.empty())
                    return py::none();
                return StateNodeToPy(self.LastSnapshotReport().ToStateNode());
            }, "What the snapshot pipeline did with the last load (None before the first)")
            .def("snapshot_save", &Emulator::SaveSnapshot,
                 "Save snapshot file (.sna, .z80, .szx; .nex on the Next); False = refused or failed, snapshot_save_report() says why", py::arg("path"))
            .def("snapshot_save_report", [](Emulator& self) -> py::object {
                if (self.LastSaveResult().path.empty())
                    return py::none();
                return StateNodeToPy(self.LastSaveResult().ToStateNode());
            }, "What the last snapshot save did (None before the first)")
            .def("snapshot_formats", [](Emulator& self) { return StateNodeToPy(self.SnapshotSaveFormats().ToStateNode()); },
                 "Which snapshot formats this machine can be saved in right now, with the reason for each it cannot")
            // RZX playback on this machine (unreal.rzx_play plays, switching the model when needed)
            .def("rzx_record", [](Emulator& self, const std::string& path) {
                const rzx::RecordResult result = self.StartRzxRecording(path);
                py::dict d;
                d["ok"] = result.ok;
                d["message"] = result.message;
                d["path"] = result.path;
                return d;
            }, "Record an RZX from now: {ok, message, path}; rzx_stop() writes it", py::arg("path"))
            .def("rzx_stop", [](Emulator& self) {
                return self.IsRzxRecording() ? self.StopRzxRecording().ok : self.StopRzx();
            }, "Stop the RZX recording (written) or playback")
            .def("rzx_status", [](Emulator& self) { return python_rzx::StatusDict(self.GetRzxStatus()); },
                 "RZX playback status")
            
            // Breakpoint management
            .def("bp", [](Emulator& self, uint16_t addr, const std::string& page, int32_t to, bool slot_only,
                             const std::string& hits, const std::string& condition, const std::string& dialect,
                             const std::string& cpu, bool stop, int64_t hit_log, const std::string& hit_log_keep) -> int {
                return PythonScriptBreakpoint(self, BRK_MEMORY, BRK_MEM_EXECUTE, addr, page, to, slot_only, -1, hits, condition,
                                              dialect, cpu, stop, hit_log, hit_log_keep);
            }, "Add a breakpoint (bp); page 'ram32' / 'rom3' / 'cache0' (the Next: also 'bank8k33', 'divmmc3', "
               "'divmmcrom', 'mfrom', 'mfram'): physical, through any slot that shows it (slot_only: only through the slot of addr); to: range end; hits '5' / '>=5' / '%5'; condition: stop "
               "only when it holds (Unreal language; dialect 'c': C precedence, decimal numbers; ValueError with the "
               "reason when it does not compile); cpu 'gs': the sound card CPU's; stop=False: only count the hits (hit_count), never stop, and record the first hit_log of them (frame, t, pc; default 1000, 0 none; hit_log_keep 'last': the newest), bp_hit_log reads them. -1 when refused",
               py::arg("addr"), py::arg("page") = "", py::arg("to") = -1, py::arg("slot_only") = false,
               py::arg("hits") = "", py::arg("condition") = "", py::arg("dialect") = "", py::arg("cpu") = "", py::arg("stop") = true,
               py::arg("hit_log") = -1, py::arg("hit_log_keep") = "")
            .def("bp_read", [](Emulator& self, uint16_t addr, const std::string& page, int32_t to, bool slot_only,
                             const std::string& hits, const std::string& condition, const std::string& dialect,
                             const std::string& cpu, bool stop, int64_t hit_log, const std::string& hit_log_keep) -> int {
                return PythonScriptBreakpoint(self, BRK_MEMORY, BRK_MEM_READ, addr, page, to, slot_only, -1, hits, condition,
                                              dialect, cpu, stop, hit_log, hit_log_keep);
            }, "Add a breakpoint (bp_read); page 'ram32' / 'rom3' / 'cache0' (the Next: also 'bank8k33', 'divmmc3', "
               "'divmmcrom', 'mfrom', 'mfram'): physical, through any slot that shows it (slot_only: only through the slot of addr); to: range end; hits '5' / '>=5' / '%5'; condition: stop "
               "only when it holds (Unreal language; dialect 'c': C precedence, decimal numbers; ValueError with the "
               "reason when it does not compile); cpu 'gs': the sound card CPU's; stop=False: only count the hits (hit_count), never stop, and record the first hit_log of them (frame, t, pc; default 1000, 0 none; hit_log_keep 'last': the newest), bp_hit_log reads them. -1 when refused",
               py::arg("addr"), py::arg("page") = "", py::arg("to") = -1, py::arg("slot_only") = false,
               py::arg("hits") = "", py::arg("condition") = "", py::arg("dialect") = "", py::arg("cpu") = "", py::arg("stop") = true,
               py::arg("hit_log") = -1, py::arg("hit_log_keep") = "")
            .def("bp_write", [](Emulator& self, uint16_t addr, const std::string& page, int32_t to, bool slot_only,
                             const std::string& hits, const std::string& condition, const std::string& dialect,
                             const std::string& cpu, bool stop, int64_t hit_log, const std::string& hit_log_keep) -> int {
                return PythonScriptBreakpoint(self, BRK_MEMORY, BRK_MEM_WRITE, addr, page, to, slot_only, -1, hits, condition,
                                              dialect, cpu, stop, hit_log, hit_log_keep);
            }, "Add a breakpoint (bp_write); page 'ram32' / 'rom3' / 'cache0' (the Next: also 'bank8k33', 'divmmc3', "
               "'divmmcrom', 'mfrom', 'mfram'): physical, through any slot that shows it (slot_only: only through the slot of addr); to: range end; hits '5' / '>=5' / '%5'; condition: stop "
               "only when it holds (Unreal language; dialect 'c': C precedence, decimal numbers; ValueError with the "
               "reason when it does not compile); cpu 'gs': the sound card CPU's; stop=False: only count the hits (hit_count), never stop, and record the first hit_log of them (frame, t, pc; default 1000, 0 none; hit_log_keep 'last': the newest), bp_hit_log reads them. -1 when refused",
               py::arg("addr"), py::arg("page") = "", py::arg("to") = -1, py::arg("slot_only") = false,
               py::arg("hits") = "", py::arg("condition") = "", py::arg("dialect") = "", py::arg("cpu") = "", py::arg("stop") = true,
               py::arg("hit_log") = -1, py::arg("hit_log_keep") = "")
            .def("bp_port_in", [](Emulator& self, uint16_t port, int32_t mask, const std::string& hits,
                             const std::string& condition, const std::string& dialect, const std::string& cpu, bool stop, int64_t hit_log, const std::string& hit_log_keep) -> int {
                return PythonScriptBreakpoint(self, BRK_IO, BRK_IO_IN, port, "", -1, false, mask, hits, condition, dialect,
                                              cpu, stop, hit_log, hit_log_keep);
            }, "Add a port breakpoint (bp_port_in); mask: matches every port with (port & mask) == (port & mask); "
               "hits '5' / '>=5' / '%5'; condition as for bp; cpu 'gs': the sound card CPU's; stop=False: only count the hits (hit_count), never stop, and record the first hit_log of them (frame, t, pc; default 1000, 0 none; hit_log_keep 'last': the newest), bp_hit_log reads them. -1 when refused",
               py::arg("port"), py::arg("mask") = -1, py::arg("hits") = "", py::arg("condition") = "",
               py::arg("dialect") = "", py::arg("cpu") = "", py::arg("stop") = true,
               py::arg("hit_log") = -1, py::arg("hit_log_keep") = "")
            .def("bp_port_out", [](Emulator& self, uint16_t port, int32_t mask, const std::string& hits,
                             const std::string& condition, const std::string& dialect, const std::string& cpu, bool stop, int64_t hit_log, const std::string& hit_log_keep) -> int {
                return PythonScriptBreakpoint(self, BRK_IO, BRK_IO_OUT, port, "", -1, false, mask, hits, condition, dialect,
                                              cpu, stop, hit_log, hit_log_keep);
            }, "Add a port breakpoint (bp_port_out); mask: matches every port with (port & mask) == (port & mask); "
               "hits '5' / '>=5' / '%5'; condition as for bp; cpu 'gs': the sound card CPU's; stop=False: only count the hits (hit_count), never stop, and record the first hit_log of them (frame, t, pc; default 1000, 0 none; hit_log_keep 'last': the newest), bp_hit_log reads them. -1 when refused",
               py::arg("port"), py::arg("mask") = -1, py::arg("hits") = "", py::arg("condition") = "",
               py::arg("dialect") = "", py::arg("cpu") = "", py::arg("stop") = true,
               py::arg("hit_log") = -1, py::arg("hit_log_keep") = "")
            .def("bp_nextreg_write", [](Emulator& self, uint16_t reg, int32_t to, const std::string& doors, int32_t value,
                             int32_t vmask, const std::string& hits) -> int {
                return PythonScriptNextRegBreakpoint(self, BRK_IO_OUT, reg, to, doors, value, vmask, hits);
            }, "Add a ZX Next register breakpoint on writes; to: register range end; doors 'nextreg,port,copper' a write "
               "comes through (default all); value: stop only on it, vmask: the compared bits; hits '5' / '>=5' / '%5'. "
               "-1 when refused",
               py::arg("reg"), py::arg("to") = -1, py::arg("doors") = "", py::arg("value") = -1, py::arg("vmask") = -1,
               py::arg("hits") = "")
            .def("bp_nextreg_read", [](Emulator& self, uint16_t reg, int32_t to, const std::string& doors, int32_t value,
                             int32_t vmask, const std::string& hits) -> int {
                return PythonScriptNextRegBreakpoint(self, BRK_IO_IN, reg, to, doors, value, vmask, hits);
            }, "Add a ZX Next register breakpoint on reads (through #253B); to: register range end; doors 'nextreg,port,copper' a write "
               "comes through (default all); value: stop only on it, vmask: the compared bits; hits '5' / '>=5' / '%5'. "
               "-1 when refused",
               py::arg("reg"), py::arg("to") = -1, py::arg("doors") = "", py::arg("value") = -1, py::arg("vmask") = -1,
               py::arg("hits") = "")
            .def("bp_nextreg", [](Emulator& self, uint16_t reg, int32_t to, const std::string& doors, int32_t value,
                             int32_t vmask, const std::string& hits) -> int {
                return PythonScriptNextRegBreakpoint(self, BRK_IO_IN | BRK_IO_OUT, reg, to, doors, value, vmask, hits);
            }, "Add a ZX Next register breakpoint on reads and writes; to: register range end; doors 'nextreg,port,copper' a write "
               "comes through (default all); value: stop only on it, vmask: the compared bits; hits '5' / '>=5' / '%5'. "
               "-1 when refused",
               py::arg("reg"), py::arg("to") = -1, py::arg("doors") = "", py::arg("value") = -1, py::arg("vmask") = -1,
               py::arg("hits") = "")
            .def("bp_beam", [](Emulator& self, uint16_t line, int32_t hc, const std::string& hits) -> int {
                return PythonScriptPositionBreakpoint(self, BRK_BEAM, line, hc, -1, hits);
            }, "Add a beam breakpoint: stops when the beam passes line 'line' of the copper's counter at pixel clock 'hc' (ZX Next), or raster line 'line' at CPU tact 'hc' (TS-Conf). -1 when refused",
               py::arg("line"), py::arg("hc") = 0, py::arg("hits") = "")
            .def("bp_copper", [](Emulator& self, uint16_t index, int32_t to, const std::string& hits) -> int {
                return PythonScriptPositionBreakpoint(self, BRK_COPPER, index, 0, to, hits);
            }, "Add a ZX Next copper breakpoint: stops when the copper completes the list instruction at 'index' (to: range end). -1 when refused",
               py::arg("index"), py::arg("to") = -1, py::arg("hits") = "")
            .def("bp_magic", [](Emulator& self, const std::string& opcode, const std::string& hits) -> int {
                if (opcode != "ed_ff" && opcode != "dd_01")
                    return -1;
                return PythonScriptPositionBreakpoint(self, BRK_MAGIC, opcode == "ed_ff" ? BRK_MAGIC_ED_FF : BRK_MAGIC_DD_01, 0, -1, hits);
            }, "Add a ZX Next magic-opcode breakpoint: stops after the CPU ran 'ed_ff' or 'dd_01' (a NOP / LD BC,nn on the hardware). -1 when refused",
               py::arg("opcode"), py::arg("hits") = "")
            .def("event_kinds", [](Emulator& self) -> py::object {
                return StateNodeToPy(EventKinds::Catalog(self.GetContext()));
            }, "Every event kind bp_event names and chip bp_chipreg names, and which can fire on this machine: "
               "{available, events: [{name, id, cpu, side, fires, requires, description, value, arg}], chips: [{name, "
               "id, first, last, fitted, units, description}]} (GET /debug/event-kinds)")
            .def("bp_event", [](Emulator& self, const std::string& kind, int32_t value, int32_t vmask, const std::string& hits,
                                const std::string& cpu) -> int {
                GSCardEvent event = GSCardEvent::Count;
                if (!ParseGSCardEvent(kind.c_str(), event))
                    throw py::value_error("unknown event '" + kind + "'");
                BreakpointManager* bpm =
                    PythonBreakpoints(self, cpu.empty() ? (GSCardEventIsHostSide(event) ? "main" : "gs") : cpu);
                if (!bpm)
                    return -1;
                BreakpointSpec spec;
                spec.type = BRK_EVENT;
                spec.access = 0;
                spec.address = static_cast<uint16_t>(event);
                if (value >= 0)
                {
                    spec.nrValue = static_cast<uint8_t>(value);
                    spec.nrMask = 0xFF;
                }
                if (vmask >= 0)
                    spec.nrMask = static_cast<uint8_t>(vmask);
                std::string error;
                if (!BreakpointManager::ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error))
                    throw py::value_error(error);
                const uint16_t id = bpm->AddBreakpoint(spec, error);
                if (id == BRK_INVALID)
                    throw py::value_error(error);
                return id;
            }, "Add a General Sound / NeoGS protocol event breakpoint: the card's (int, nmi, reset, page, card_command, "
               "card_data, card_reply) stop the machine at the card's next instruction, the host's (host_command, "
               "host_data, host_reply) after the main CPU's access, the machine's events (the ZX Next's cpu_int, cpu_reti, cpu_nmi, cpu_retn, machine_reset, divmmc_map, divmmc_unmap, esxdos_call, zxndma_start, zxndma_done; TS-Conf's cpu_int, tsdma_start, tsdma_done; the Sprinter's cpu_int, cpu_reti, pld_read, pld_write, pld_event; every WD1793's and the +3 uPD765's fdc_command, fdc_done, fdc_step, fdc_crc_error, fdc_rnf; the tape's tape_block_start, tape_block_end, tape_end; the screen's border_change, video_mode; the bus analyzer's bus_finding; every model's int_accept, int_return) on "
               "the main CPU; value / vmask filter the byte; cpu defaults to the kind's side. Returns the id; ValueError with the reason when refused",
               py::arg("kind"), py::arg("value") = -1, py::arg("vmask") = -1, py::arg("hits") = "", py::arg("cpu") = "")
            .def("bp_chipreg", [](Emulator& self, const std::string& chipName, int32_t reg, int32_t end, int32_t unit,
                                  int32_t value, int32_t vmask, const std::string& hits) -> int {
                SoundChipKind chip = SoundChipKind::Count;
                if (!ParseSoundChipKind(chipName.c_str(), chip))
                    throw py::value_error("unknown chip '" + chipName + "': ay, fm, saa, opl4, opl4wave, dac or cbl");
                if (reg < 0 || reg > 0xFFFF || end > 0xFFFF)
                    throw py::value_error("a register is 0.." + std::to_string(SoundChipLastRegister(chip)));
                BreakpointManager* bpm = PythonBreakpoints(self, "main");
                if (!bpm)
                    return -1;
                BreakpointSpec spec;
                spec.type = BRK_CHIPREG;
                spec.access = 0;
                spec.chip = static_cast<uint8_t>(chip);
                spec.address = static_cast<uint16_t>(reg);
                if (end >= 0)
                {
                    spec.hasEnd = true;
                    spec.addressEnd = static_cast<uint16_t>(end);
                }
                if (unit >= 0)
                    spec.chipUnit = static_cast<uint8_t>(unit);
                if (value >= 0)
                {
                    spec.nrValue = static_cast<uint8_t>(value);
                    spec.nrMask = 0xFF;
                }
                if (vmask >= 0)
                    spec.nrMask = static_cast<uint8_t>(vmask);
                std::string error;
                if (!BreakpointManager::ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error))
                    throw py::value_error(error);
                const uint16_t id = bpm->AddBreakpoint(spec, error);
                if (id == BRK_INVALID)
                    throw py::value_error(error);
                return id;
            }, "Add a sound chip register breakpoint: stops the main CPU after its OUT wrote the register of chip ay, fm, "
               "saa, opl4, opl4wave, dac or cbl (end: the last register of a range; unit: one chip of the kind; value / vmask "
               "filter the byte). Returns the id; ValueError with the reason when refused",
               py::arg("chip"), py::arg("reg"), py::arg("end") = -1, py::arg("unit") = -1, py::arg("value") = -1,
               py::arg("vmask") = -1, py::arg("hits") = "")
            .def("bp_remove", [](Emulator& self, uint16_t id, const std::string& cpu) -> bool {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                return bpm ? bpm->RemoveBreakpointByID(id) : false;
            }, "Remove breakpoint by ID (cpu 'gs': the sound card CPU's)", py::arg("id"), py::arg("cpu") = "")
            .def("bp_clear", [](Emulator& self, const std::string& cpu) {
                if (BreakpointManager* bpm = PythonBreakpoints(self, cpu))
                    bpm->ClearUserBreakpoints();
            }, "Clear all breakpoints (cpu 'gs': the sound card CPU's)", py::arg("cpu") = "")
            .def("bp_enable", [](Emulator& self, uint16_t id, const std::string& cpu) -> bool {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                return bpm ? bpm->ActivateBreakpoint(id) : false;
            }, "Enable breakpoint (cpu 'gs': the sound card CPU's)", py::arg("id"), py::arg("cpu") = "")
            .def("bp_disable", [](Emulator& self, uint16_t id, const std::string& cpu) -> bool {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                return bpm ? bpm->DeactivateBreakpoint(id) : false;
            }, "Disable breakpoint (cpu 'gs': the sound card CPU's)", py::arg("id"), py::arg("cpu") = "")
            .def("bp_note", [](Emulator& self, uint16_t id, const std::string& note, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                BreakpointManager* bpm = ctx->pDebugManager->GetBreakpointsManager(PythonCpu(self, cpu));
                return bpm ? bpm->SetBreakpointNote(id, note) : false;
            }, "Set a breakpoint's note (empty clears it); False for an unknown id (cpu 'gs': the sound card CPU's)",
               py::arg("id"), py::arg("note"), py::arg("cpu") = "")
            .def("bp_condition", [](Emulator& self, uint16_t id, const std::string& condition,
                                    const std::string& dialect, const std::string& cpu) -> bool {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                if (!bpm || !bpm->GetBreakpointById(id))
                    return false;
                BreakpointConditionDialect d = BreakpointConditionDialect::Unreal;
                if (!BreakpointConditionProgram::ParseDialect(dialect, d))
                    throw py::value_error("dialect must be 'unreal' or 'c'");
                std::string error;
                if (!bpm->SetBreakpointCondition(id, condition, error, d))
                    throw py::value_error(error);
                return true;
            }, "Set a breakpoint's condition (empty clears it); ValueError with the reason when it does not compile "
               "(the old condition stays); False for an unknown id (cpu 'gs': the sound card CPU's)",
               py::arg("id"), py::arg("condition"), py::arg("dialect") = "", py::arg("cpu") = "")
            .def("bp_group", [](Emulator& self, uint16_t id, const std::string& group, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                BreakpointManager* bpm = ctx->pDebugManager->GetBreakpointsManager(PythonCpu(self, cpu));
                return bpm ? bpm->SetBreakpointGroup(id, group) : false;
            }, "Move a breakpoint into a group (created on use); False for an unknown id or an empty name (cpu 'gs': "
               "the sound card CPU's)",
               py::arg("id"), py::arg("group"), py::arg("cpu") = "")
            .def("bp_select", [](Emulator& self, const std::string& select, const std::string& op,
                                 const std::string& cpu) -> py::object {
                StateNode out = StateNode::Object();
                std::string error;
                EmulatorContext* ctx = self.GetContext();
                BreakpointManager* bpm =
                    ctx && ctx->pDebugManager ? ctx->pDebugManager->GetBreakpointsManager(PythonCpu(self, cpu)) : nullptr;
                if (bpm && BreakpointSelection::Run(*bpm, select, op, out, error))
                    return StateNodeToPy(out);
                out["ok"] = false;
                out["error"] = bpm ? error : std::string("no breakpoint manager");
                out["code"] = std::string(bpm ? DebugError::kInvalidArgument : DebugError::kNotFound);
                return StateNodeToPy(out);
            }, "Breakpoints by selection (all, an id, a kind: exec, read, write, mem, port, in, out, nextreg, beam, copper, "
               "magic, keyboard; group:<name>): op enable | disable | toggle | remove. {select, selected, changed, active}; "
               "a refusal: ok = False, error, code; cpu 'gs' / 'ms': the sound card CPU's breakpoints",
               py::arg("select"), py::arg("op"), py::arg("cpu") = "")
            .def("bp_export", [](Emulator& self, const std::string& path, const std::string& cpu,
                                 const std::string& select) -> py::object {
                const BreakpointIO::Scope scope{cpu, select};
                const BreakpointIO::Reply reply = path.empty() ? BreakpointIO::Export(self.GetContext(), scope)
                                                               : BreakpointIO::ExportFile(self.GetContext(), path, scope);
                return StateNodeToPy(reply.body);
            }, "The user's breakpoints as the JSON document {format: 'unreal-ng-breakpoints', version: 1, breakpoints: "
               "[...]} (BreakpointIO, as every surface): without a path the document as a dict, with one the file "
               "written ({ok, path, count}). cpu main / gs / ms: that CPU's only (default: every CPU); select all, a "
               "kind or group:<name>; a refusal: ok False, error, code",
               py::arg("path") = "", py::arg("cpu") = "", py::arg("select") = "")
            .def("bp_import", [](Emulator& self, const py::object& source, bool replace, const std::string& cpu,
                                 const std::string& select) -> py::object {
                const BreakpointIO::Scope scope{cpu, select};
                if (py::isinstance<py::dict>(source))
                    return StateNodeToPy(BreakpointIO::Import(self.GetContext(), PyToStateNode(source), scope, replace).body);
                if (!py::isinstance<py::str>(source))
                    throw py::type_error("bp_import(source): a file path, JSON text or the document dict");
                const std::string text = source.cast<std::string>();
                const size_t start = text.find_first_not_of(" \t\r\n");
                return StateNodeToPy((start != std::string::npos && text[start] == '{'
                                          ? BreakpointIO::ImportText(self.GetContext(), text, scope, replace)
                                          : BreakpointIO::ImportFile(self.GetContext(), text, scope, replace))
                                         .body);
            }, "Import breakpoints from a file path, JSON text or the document dict (bp_export's): all or nothing, new "
               "ids. {ok, imported, removed, skipped, ids: [{index, cpu, id}]}; refused: {ok: False, error, code, "
               "errors: [{index, code, message}]} and nothing changed. replace: the selected breakpoints removed first; "
               "cpu / select: only those entries (default: all)",
               py::arg("source"), py::arg("replace") = false, py::arg("cpu") = "", py::arg("select") = "")
            .def("bp_key", [](Emulator& self, const std::string& key, const std::string& on, const std::string& hits,
                              const std::string& group, const std::string& note) -> int {
                BreakpointManager* bpm = self.GetBreakpointManager();
                if (!bpm)
                    throw std::runtime_error("no breakpoint manager");
                BreakpointSpec spec;
                std::string error;
                if (!BreakpointManager::ParseKeyboardInto(key, on, spec, error) ||
                    !BreakpointManager::ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error))
                    throw py::value_error(error);
                spec.group = group;
                spec.note = note;
                const uint16_t id = bpm->AddBreakpoint(spec, error);
                if (id == BRK_INVALID)
                    throw py::value_error(error);
                return id;
            }, "Keyboard breakpoint: stops on the first keyboard read that sees the key ('any': any key) go down "
               "(on='press'), up ('release') or both. Returns the id",
               py::arg("key") = "any", py::arg("on") = "press", py::arg("hits") = "", py::arg("group") = "",
               py::arg("note") = "")
            .def("cpuprofile", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                profile::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const profile::Reply reply = profile::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "CPU time per routine (profilecontrol.h): op start (stack=True, beam=False, frames=True, paths=False, ring_kib=4096, "
               "stream='series.jsonl', reset=False) | stop | reset | mark (name='level2', drop=False) | status | report "
               "(since='level2', top=24, sort='self' | 'inclusive' | 'calls', callers=True, beam=False) | frames (last=50, "
               "top=8) | export (format='kit' | 'json' | 'instructions' | 'entries' | 'sym' | 'ann' | 'folded' | 'speedscope', path=, since=). The reply's fields "
               "plus text; a refusal: ok = False, error = why",
               py::arg("op") = "status")
            .def("invariants", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                invariants::Options options;
                for (const auto& [key, value] : kwargs)
                {
                    const std::string name = py::str(key).cast<std::string>();
                    // rules= a dict is the rule document itself
                    options[name] = name == "rules" && !py::isinstance<py::str>(value)
                                        ? StateNodeToJsonText(PyToStateNode(value))
                                        : TtdOptionTextPy(value);
                }
                const invariants::Reply reply = invariants::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Live invariants (invariantcontrol.h): op load (file='rules.json' | rules=dict or text: readonly, "
               "exec_only_in, sp_within, write_before_read rules; Inspeccy .inv accepted) | list | clear | violations "
               "(since=0, limit=100). The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("op") = "list")
            .def("peephole", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                peephole::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const peephole::Reply reply = peephole::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Peephole hints from executed code (peepholecontrol.h): op start (max_sites=65536, replay=False, "
               "reset=False, profile='both', min_ratio=1.0) | stop | reset | status | report (top=20, profile='speed' | "
               "'size' | 'both', min_ratio=, smc=False). The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("op") = "status")
            .def("irq", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                irq::Options options;
                for (const auto& [key, value] : kwargs)
                {
                    const std::string name = py::str(key).cast<std::string>();
                    if (name == "config" && py::isinstance<py::dict>(value))
                        options[name] = StateNodeToJsonText(PyToStateNode(value));  // the configuration as a dict
                    else
                        options[name] = TtdOptionTextPy(value);
                }
                const irq::Reply reply = irq::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Frame INT diagnostics (irqcontrol.h): op start (file='path' | config=dict or JSON, events='missed,"
               "guard_busy,late', max_events=256, late_t=200) | stop | reset (the counters too) | status | report "
               "(top=20). The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("op") = "status")
            .def("waits", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                waits::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const waits::Reply reply = waits::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Wait accounting, the time in poll loops (waitscontrol.h): op start (max_gap=4096, sources='ft812,tsconf,"
               "vdac4_link' | 'all' | ...,'port', ports='0x27AF,0x00FE/0x00FF') | stop | clear | status | report (top=20). "
               "The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("op") = "status")
            .def("displaylog", [](Emulator& self, const std::string& op, const py::kwargs& kwargs) -> py::object {
                displaylog::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const displaylog::Reply reply = displaylog::Execute(self, op, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "The FT812 display log of the TS-Conf VDAC2 / VDAC4 card (displaylogcontrol.h): op start (capacity=4096, hazards=True: also the RAM_G hazards) | "
               "stop | clear | status | report (last=32): each display list swap asked for and applied, how long each "
               "list was shown; list (which='shown' | 'pending' or event=N or frame=N, max=2048, vertices=True): the list walked as the chip draws it, event / frame from the lists the log keeps. The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("op") = "status")
            .def("jobs", [](Emulator& self, const std::string& action, const py::kwargs& kwargs) -> py::object {
                jobs::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                jobs::Reply reply;
                {
                    // wait blocks up to wait_ms: other Python threads run meanwhile
                    py::gil_scoped_release release;
                    reply = jobs::Execute(&self, action, options);
                }
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Long verbs as jobs (emulator/jobs/jobcontrol.h, PLAN #122 S2): action list (instance='this' | 'all' | "
               "<id>, state='active' | 'finished' | 'all', limit=50) | status (job=N, result=True) | wait (job=N, "
               "wait_ms=30000 (<= 60000): blocks until the job ends or the time is up, then as status) | cancel (job=N) "
               "| start (domain='ttd' | 'analysis', verb='dump', <the verb's options>: path='/tmp/a.ttd'). "
               "analysis(action, **{'async': True}, ...) starts one too. The reply's fields plus "
               "text; a refusal: ok = False, error = why",
               py::arg("action") = "list")
            .def("analysis", [](Emulator& self, const std::string& action, const py::kwargs& kwargs) -> py::object {
                analysis::Options options;
                for (const auto& [key, value] : kwargs)
                {
                    // An experiment spec or a naming batch's names may be a dict or a list: JSON text for
                    // analysis::Execute
                    if (py::isinstance<py::dict>(value) || py::isinstance<py::list>(value))
                        options[py::str(key).cast<std::string>()] =
                            py::module_::import("json").attr("dumps")(value).cast<std::string>();
                    else
                        options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                }
                const analysis::Reply reply = analysis::Execute(self, action, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Analysis layers (analysiscontrol.h): action start (level='facts' | 'counters', mode='z80' | 'physical', "
               "record=True for L1) | stop | status | build (frames=N, from_frame=F, from_tinframe=T, to_frame=E, path='l1.json', "
               "wait=ms: replay the recording, or the window F/T..E of it, "
               "into L1) | cancel | explain (address='$80BC' or a label, page='ram:3', what='auto' | 'routine' | "
               "'byte': a routine's fact sheet or a byte's facts) | query (kind='all' | 'conflicts' | 'records' | ..., "
               "range='8000-83FF', limit=200: L2 claims) | export (format='ctl' | 'skool' | 'fields' | 'geometry' | "
               "'layout' | 'symbols' | 'map', path='game.ctl', ranges='5900-59FF,8000-FFFF', width=8: the L2 draft) | "
               "gallery (kind='sprite' | 'tile' | 'font' | 'screen' | 'level_map', address='$8200' or a label, "
               "scale=2, path='sprite.png', limit=200: the L2 graphics, one drawn as a PNG, base64 in png) | "
               "findings (op='list' | 'add', kind=, status=, range=, format='table' | 'markdown' | 'jsonl', path=: "
               "the L3 findings register) | review (op='next' | 'list' | 'show' | 'resolve', id='F12', verdict='ok' | "
               "'wrong' | 'skip', label=, title=, comment=, kind='code' | 'text' | ..., experiment=spec, "
               "names={'$9000': 'PlayerY'} for a naming batch id='N3', reason='entry' | 'name' | ..., offset=N, "
               "limit=N: the review queue) | experiment (spec=a "
               "dict or a list of dicts, or path='e.json', finding='F12', parallel=N: poke / regs / input, N frames, "
               "checks on a muted clone) | cover (budget=64, per_branch=8, frames=50, ranges=: flip one-sided "
               "branches) | trace (path='pass.uatr', from_frame=F, from_tinframe=T, to_frame=E, "
               "to_tinframe=U, max_cycles=N, kinds='in,out', pc='8000-9FFF', addresses='4000-5AFF': the CPU access trace of a window, written to path, the last three a filter). "
               "The reply's fields plus text (the readable answer); "
               "a refusal: ok = False, error = why",
               py::arg("action") = "status")
            .def("markup", [](Emulator& self, const std::string& action, const py::kwargs& kwargs) -> py::object {
                markup::Options options;
                for (const auto& [key, value] : kwargs)
                {
                    // analysis may be a list of kinds: comma separated for markup::Execute
                    if (py::isinstance<py::list>(value))
                    {
                        std::string kinds;
                        for (const auto& kind : value)
                            kinds += (kinds.empty() ? "" : ",") + py::str(kind).cast<std::string>();
                        options[py::str(key).cast<std::string>()] = kinds;
                    }
                    else
                        options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                }
                const markup::Reply reply = markup::Execute(self, action, options);
                StateNode value = reply.ToValue();
                if (!reply.Ok())
                {
                    value = StateNode::Object();
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Memory markup (markupcontrol.h): action show (range='8000-80FF' or from=, to=, layer='user' | ..., "
               "limit=200: spans, instruction starts, comments) | layers | mark (range= or from=, to=, kind='code' | "
               "'data' | 'sprite' | ..., title=, cpu=True: the user layer) | unmark (range= or from=, to=) | comment "
               "(address='$8000' or a label, text=: empty removes) | clear (layer='user') | save (profile=, "
               "analysis='all' or ['code', 'sprite'], confidence=700, keep=True: into a software profile, unreal-qt "
               "only). The reply's fields plus text; a refusal: ok = False, error = why",
               py::arg("action") = "show")
            .def("trace", [](Emulator& self, const std::string& name, const std::string& op, const py::kwargs& kwargs) -> py::object {
                tracecontrol::Options options;
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const tracecontrol::Reply reply = tracecontrol::Execute(self, name, op, options);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["ok"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Profilers, traces, captures (tracecontrol): name opcode | memory | calltrace | coverage | porttrace | "
               "gsporttrace | pchist | aylog | audio | all; op start | stop | toggle | pause | resume | pause_toggle | "
               "clear | status; keyword options keep, capacity, seconds, source, on. {name, state, can_pause, ...}",
               py::arg("name"), py::arg("op") = "status")
            .def("bp_reset_hits", [](Emulator& self, int id, const std::string& cpu) -> bool {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                if (!bpm)
                    return false;
                if (id >= 0)
                    return bpm->ResetHitCount(static_cast<uint16_t>(id));
                bpm->ResetAllHitCounts();
                return true;
            }, "Hit counters back to 0 and per-hit records emptied: one breakpoint (id), or all (no id). False for an "
               "unknown id (cpu 'gs': the sound card CPU's)", py::arg("id") = -1, py::arg("cpu") = "")
            .def("bp_hit_log", [](Emulator& self, int64_t id, const std::string& cpu, int64_t from, int64_t limit) {
                StateNode args = StateNode::Object();
                args["instance"] = self.GetId();
                args["id"] = std::to_string(id);
                args["cpu"] = cpu;
                if (from >= 0)
                    args["from"] = std::to_string(from);
                if (limit >= 0)
                    args["limit"] = std::to_string(limit);
                return StateNodeToPy(monitoring::Call("breakpoint_hits", args).body);
            }, "A breakpoint's hits as WebAPI GET /api/v1/emulator/{id}/breakpoints/{bp}/hits: {ok, instance, cpu, id, "
               "stop, hit_count, match_count?, log: {capacity, keep, total, stored, dropped, oldest} or None, hits: "
               "[{index, hit, frame, t, pc, address, value?, kind, cpu_time?}], first_index, more, next_from?}; a "
               "refusal: ok False, error, message. from_index: the first record index (next_from goes on); limit: 1..10000 (default 100)",
               py::arg("id"), py::arg("cpu") = "", py::arg("from_index") = -1, py::arg("limit") = -1)
            .def("bp_count", [](Emulator& self, const std::string& cpu) -> size_t {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                return bpm ? bpm->GetBreakpointsCount() : 0;
            }, "Get breakpoint count (cpu 'gs': the sound card CPU's)", py::arg("cpu") = "")
            .def("bp_groups", [](Emulator& self, const std::string& cpu) {
                StateNode args = StateNode::Object();
                args["instance"] = self.GetId();
                args["cpu"] = cpu;
                return StateNodeToPy(monitoring::Call("breakpoint_groups", args).body);
            }, "The breakpoint groups: {ok, instance, cpu, groups: [{name, total, active, ids}]} as WebAPI "
               "GET /api/v1/emulator/{id}/breakpoints/groups (cpu 'gs': the sound card CPU's)", py::arg("cpu") = "")
            .def("bp_list", [](Emulator& self, const std::string& cpu) -> std::string {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                return bpm ? bpm->GetBreakpointListAsString() : "";
            }, "Get formatted breakpoint list (cpu 'gs': the sound card CPU's)", py::arg("cpu") = "")
            .def("bp_hits", [](Emulator& self, uint16_t id, const std::string& cpu) -> int64_t {
                BreakpointManager* bpm = PythonBreakpoints(self, cpu);
                const BreakpointSnapshot bp = bpm ? bpm->GetBreakpointById(id) : BreakpointSnapshot();
                return bp ? static_cast<int64_t>(bp->hitCount) : -1;
            }, "The breakpoint's hit count (a count-only one, stop=False, counts and never stops); -1 for an unknown id "
               "(cpu 'gs': the sound card CPU's)", py::arg("id"), py::arg("cpu") = "")
            .def("bp_status", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) {
                    result["valid"] = false;
                    return result;
                }
                BreakpointManager* bpm = ctx->pDebugManager->GetBreakpointsManager();
                if (!bpm) {
                    result["valid"] = false;
                    return result;
                }
                auto info = bpm->GetLastTriggeredBreakpointInfo();
                result["valid"] = info.valid;
                if (info.valid) {
                    result["id"] = info.id;
                    result["type"] = info.type;
                    result["address"] = info.address;
                    result["access"] = info.access;
                    result["active"] = info.active;
                    result["note"] = info.note;
                    result["group"] = info.group;
                    result["hit_count"] = info.hitCount;
                    if (!info.condition.empty())
                    {
                        result["condition"] = info.condition;
                        result["match_count"] = info.matchCount;
                    }
                    if (!info.conditionError.empty())
                        result["condition_error"] = info.conditionError;
                    if (!info.pageKind.empty())
                    {
                        py::dict page;
                        page["kind"] = info.pageKind;
                        page["page"] = info.pageNumber;
                        result["page"] = page;
                    }
                }
                return result;
            }, "Get last triggered breakpoint info (id, type, address, access)")
            .def("bp_clear_last", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (ctx && ctx->pDebugManager) {
                    BreakpointManager* bpm = ctx->pDebugManager->GetBreakpointsManager();
                    if (bpm) bpm->ClearLastTriggeredBreakpoint();
                }
            }, "Clear last triggered breakpoint tracking")

            // Labels/Symbols
            // Every label call takes cpu= ("gs" / "ms": the sound card CPU's own labels)
            .def("label_get", [](Emulator& self, const std::string& name, const std::string& cpu) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return py::none();
                LabelManager* lm = PythonLabels(self, cpu);
                auto label = lm ? lm->GetLabelByName(name) : nullptr;
                if (!label) return py::none();
                py::dict result;
                result["name"] = label->name;
                result["address"] = label->address;
                if (label->bank != UINT16_MAX) {
                    result["bank"] = label->bank;
                    result["bankType"] = label->isROM() ? "rom" : "ram";
                }
                result["type"] = label->type;
                result["module"] = label->module;
                result["comment"] = label->comment;
                result["active"] = label->active;
                return result;
            }, "Get label by name", py::arg("name"), py::arg("cpu") = "")
            .def("label_at", [](Emulator& self, uint16_t address, const std::string& cpu) -> py::object {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return py::none();
                LabelManager* lm = PythonLabels(self, cpu);
                auto label = lm ? lm->GetLabelByZ80Address(address) : nullptr;
                if (!label) return py::none();
                py::dict result;
                result["name"] = label->name;
                result["address"] = label->address;
                if (label->bank != UINT16_MAX) {
                    result["bank"] = label->bank;
                    result["bankType"] = label->isROM() ? "rom" : "ram";
                }
                result["type"] = label->type;
                result["module"] = label->module;
                result["active"] = label->active;
                return result;
            }, "Get label at address", py::arg("address"), py::arg("cpu") = "")
            .def("label_add", [](Emulator& self, const std::string& name, uint16_t address,
                                 const std::string& type, const std::string& module,
                                 const std::string& comment, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                LabelManager* lm = PythonLabels(self, cpu);
                return lm && lm->AddLabel(name, address, UINT16_MAX, UINT16_MAX, type, module, comment);
            }, "Add a label", py::arg("name"), py::arg("address"),
               py::arg("type") = "", py::arg("module") = "", py::arg("comment") = "", py::arg("cpu") = "")
            .def("label_remove", [](Emulator& self, const std::string& name, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                LabelManager* lm = PythonLabels(self, cpu);
                return lm && lm->RemoveLabel(name);
            }, "Remove label by name", py::arg("name"), py::arg("cpu") = "")
            .def("label_count", [](Emulator& self, const std::string& cpu) -> size_t {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return 0;
                LabelManager* lm = PythonLabels(self, cpu);
                return lm ? lm->GetLabelCount() : 0;
            }, "Get label count", py::arg("cpu") = "")
            .def("labels_list", [](Emulator& self, const std::string& module,
                                   const std::string& type, const std::string& cpu) -> py::list {
                py::list result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return result;
                LabelManager* lm = PythonLabels(self, cpu);
                if (!lm) return result;

                LabelManager::LabelFilter filter;
                if (!module.empty()) filter.module = module;
                if (!type.empty()) filter.type = type;

                auto labels = lm->GetLabels(filter);
                for (const auto& label : labels) {
                    py::dict lbl;
                    lbl["name"] = label->name;
                    lbl["address"] = label->address;
                    if (label->bank != UINT16_MAX) lbl["bank"] = label->bank;
                    lbl["type"] = label->type;
                    lbl["module"] = label->module;
                    lbl["active"] = label->active;
                    result.append(lbl);
                }
                return result;
            }, "List labels with optional filter", py::arg("module") = "", py::arg("type") = "", py::arg("cpu") = "")
            .def("labels_clear", [](Emulator& self, const std::string& cpu) {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return;
                LabelManager* lm = PythonLabels(self, cpu);
                if (lm) lm->ClearAllLabels();
            }, "Clear all labels", py::arg("cpu") = "")
            .def("symbols_load", [](Emulator& self, const std::string& path, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                LabelManager* lm = PythonLabels(self, cpu);
                return lm && lm->LoadLabels(path);
            }, "Load symbols from file", py::arg("path"), py::arg("cpu") = "")
            .def("symbols_save", [](Emulator& self, const std::string& path, const std::string& cpu) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                LabelManager* lm = PythonLabels(self, cpu);
                return lm && lm->SaveLabels(path);
            }, "Save symbols to file", py::arg("path"), py::arg("cpu") = "")
            // Symbol files and sets through SymbolControl (the same verbs, checks and fields as the WebAPI, CLI, MCP
            // and Lua); options as keyword arguments, a list for sets; a refusal: ok = False, error = why
            .def("symbols_formats", [](Emulator& self) { return SymbolsPy(self, "formats", {}, py::kwargs()); },
                 "Symbol file formats")
            .def("symbols_detect", [](Emulator& self, const std::string& path) { return SymbolsPy(self, "detect", {{"path", path}}, py::kwargs()); },
                 "Which symbol format a file is", py::arg("path"))
            .def("symbols_sets", [](Emulator& self, const std::string& cpu) {
                return SymbolsPy(self, "sets", cpu.empty() ? std::map<std::string, std::string>{} : std::map<std::string, std::string>{{"cpu", cpu}}, py::kwargs());
            }, "Symbol sets: user, one per loaded file, named (cpu=: a sound card CPU's store)", py::arg("cpu") = "")
            .def("symbols_import", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) {
                return SymbolsPy(self, "import", {{"path", path}}, kwargs);
            }, "Import a symbol file (format=, set=, space=, base=, policy=)", py::arg("path"))
            .def("symbols_export", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) {
                return SymbolsPy(self, "export", {{"path", path}}, kwargs);
            }, "Export symbols (format=, sets=[...], pages=)", py::arg("path"))
            .def("symbols_set", [](Emulator& self, const std::string& id, const py::kwargs& kwargs) {
                return SymbolsPy(self, "set", {{"id", id}}, kwargs);
            }, "Switch a symbol set on / off or change its priority (enabled=, priority=)", py::arg("id"))
            .def("symbols_drop", [](Emulator& self, const std::string& id, const std::string& cpu) {
                std::map<std::string, std::string> options{{"id", id}};
                if (!cpu.empty())
                    options["cpu"] = cpu;
                return SymbolsPy(self, "drop", options, py::kwargs());
            }, "Remove a symbol set", py::arg("id"), py::arg("cpu") = "")
            // Assembler sources through AsmControl: options as keyword arguments; a path is a host file or "disk:A/NAME.T"
            .def("asm_formats", [](Emulator& self) { return AsmPy(self, "formats", {}, py::kwargs()); }, "Assembler source formats")
            .def("asm_dialects", [](Emulator& self) { return AsmPy(self, "dialects", {}, py::kwargs()); }, "Dialects convert reads and writes")
            .def("asm_files", [](Emulator& self, const std::string& drive) { return AsmPy(self, "files", {{"drive", drive}}, py::kwargs()); },
                 "The files on a disk with their formats", py::arg("drive") = "A")
            .def("asm_detect", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) { return AsmPy(self, "detect", {{"path", path}}, kwargs); },
                 "Which format a source is", py::arg("path"))
            .def("asm_decode", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) { return AsmPy(self, "decode", {{"path", path}}, kwargs); },
                 "A source as text (codec=, version=, codepage=, output=)", py::arg("path"))
            .def("asm_encode", [](Emulator& self, const std::string& text, const py::kwargs& kwargs) { return AsmPy(self, "encode", {{"text", text}}, kwargs); },
                 "Text in a source format (codec=, version=, output=, start=)", py::arg("text"))
            .def("asm_convert", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) { return AsmPy(self, "convert", {{"path", path}}, kwargs); },
                 "A source in another dialect (to=, codec=, version=, from=, output=)", py::arg("path"))
            .def("asm_sync_status", [](Emulator& self, const py::kwargs& kwargs) { return AsmPy(self, "sync-status", {}, kwargs); },
                 "The assembler running in the machine and its text (assembler=, snapshot= a .szx / .sna / .z80 file instead)")
            .def("asm_sync_probe", [](Emulator& self, const py::kwargs& kwargs) { return AsmPy(self, "sync-probe", {}, kwargs); },
                 "Every assembler that identifies in RAM (snapshot= a snapshot file instead)")
            .def("asm_sync_extract", [](Emulator& self, const py::kwargs& kwargs) { return AsmPy(self, "sync-extract", {}, kwargs); },
                 "The source in RAM (as='text' | 'file' | 'dialect', to=, output=, snapshot=)")
            .def("asm_sync_watch", [](Emulator& self, const py::kwargs& kwargs) { return AsmPy(self, "sync-watch", {}, kwargs); },
                 "Watch the source in RAM: live labels and hints (interval=, quiet=, as=, to=, output=)")
            .def("asm_sync_unwatch", [](Emulator& self) { return AsmPy(self, "sync-unwatch", {}, py::kwargs()); }, "Stop the watch")
            .def("asm_sync_hints", [](Emulator& self) { return AsmPy(self, "sync-hints", {}, py::kwargs()); },
                 "The last build of the watched source: labels and hints")
            .def("asm_sync_inject", [](Emulator& self, const py::kwargs& kwargs) { return AsmPy(self, "sync-inject", {}, kwargs); },
                 "Write a host source into the assembler as its own text (text= | path=, from=, title=, force=, backup=; "
                 "snapshot= + output=: into a snapshot file instead)")
            .def("asm_sync_push_watch", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) {
                return AsmPy(self, "sync-push-watch", {{"path", path}}, kwargs);
            }, py::arg("path"), "Inject each save of a host source (and the files it INCLUDEs) into the assembler (from=, title=, force=, interval=, quiet=)")
            .def("asm_sync_push_unwatch", [](Emulator& self) { return AsmPy(self, "sync-push-unwatch", {}, py::kwargs()); }, "Stop the push watch")
            .def("symbols_import_source", [](Emulator& self, const std::string& path, const py::kwargs& kwargs) {
                return SymbolsPy(self, "import-source", {{"path", path}}, kwargs);
            }, "The labels a source defines, with values (main=, set=, policy=, generated=)", py::arg("path"))
            .def("symbols_scan", [](Emulator& self) { return SymbolsPy(self, "scan", {}, py::kwargs()); },
                 "Label tables of assemblers in RAM (ALASM, XAS): the candidates")
            .def("symbols_import_live", [](Emulator& self, const py::kwargs& kwargs) { return SymbolsPy(self, "import-live", {}, kwargs); },
                 "Read a label table from RAM into a set (scanner=, page=, offset=, set=, policy=)")

            // Disassembly
            .def("disasm", [](Emulator& self, int address, int count, const std::string& cpu, int before) -> py::list {
                py::list result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager || !ctx->pDebugManager->GetDisassembler()) {
                    return result;
                }
                count = std::clamp(count < 1 ? 10 : count, 1, 100);
                const size_t rowsBefore = static_cast<size_t>(std::clamp(before, 0, 100));
                // cpu "gs" / "ms": the sound card CPU's code, from its PC by default (cpuview.h)
                const DebugCpuId card = PythonCpu(self, cpu);
                uint16_t at = ctx->pCore->GetZ80()->pc;
                if (IsCardCpu(card))
                    CpuView::GetRegister(ctx, card, "pc", at);
                if (address >= 0)
                    at = static_cast<uint16_t>(address);
                // One builder with GET /disasm: the virtual window (anchors, the markup's data ranges as db rows)
                const StateNode listing = IsCardCpu(card)
                                              ? CpuView::Disasm(ctx, card, at, static_cast<size_t>(count), rowsBefore)
                                              : DebugSnapshot::Disasm(ctx, at, static_cast<size_t>(count), rowsBefore);
                if (const StateNode* instructions = listing.find("instructions"))
                    for (const StateNode& line : instructions->items)
                        result.append(StateNodeToPy(line));
                return result;
            }, py::arg("address") = -1, py::arg("count") = 10, py::arg("cpu") = "", py::arg("before") = 0,
               "Disassemble code at address (default: PC; cpu 'gs' / 'ms': a sound card CPU's; before: rows above "
               "the address first; db rows for the markup's data)")
            
            // Physical page disassembly
            .def("disasm_page", [](Emulator& self, const std::string& type, int page, int offset, int count,
                                   const std::string& cpu) -> py::list {
                PythonMainOnly(self, cpu, "the disassembly of a machine page");
                py::list result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager || !ctx->pDebugManager->GetDisassembler()) {
                    return result;
                }
                Z80Disassembler* disasm = ctx->pDebugManager->GetDisassembler().get();
                Memory* memory = ctx->pMemory;
                LabelManager* labelMgr = ctx->pDebugManager->GetLabelManager();
                
                bool isROM = (type == "rom");
                uint8_t* pageBase = isROM ? memory->ROMPageHostAddress(static_cast<uint8_t>(page)) 
                                          : memory->RAMPageAddress(static_cast<uint16_t>(page));
                if (!pageBase) return result;
                
                if (offset < 0) offset = 0;
                if (offset >= PAGE_SIZE) offset = PAGE_SIZE - 1;
                if (count < 1) count = 10;
                if (count > 100) count = 100;
                
                uint16_t currentOffset = static_cast<uint16_t>(offset);
                for (int i = 0; i < count && currentOffset < PAGE_SIZE; ++i) {
                    std::vector<uint8_t> buffer(4, 0);
                    for (int j = 0; j < 4 && (currentOffset + j) < PAGE_SIZE; ++j) {
                        buffer[j] = pageBase[currentOffset + j];
                    }
                    
                    uint8_t cmdLen = 0;
                    DecodedInstruction decoded;
                    std::string mnemonic = disasm->disassembleSingleCommand(buffer, currentOffset, &cmdLen, &decoded);
                    if (cmdLen == 0) cmdLen = 1;
                    
                    py::dict instr;
                    instr["offset"] = currentOffset;
                    std::string hexBytes;
                    for (uint8_t j = 0; j < cmdLen; ++j) {
                        char buf[4];
                        snprintf(buf, sizeof(buf), "%02X", buffer[j]);
                        hexBytes += buf;
                    }
                    instr["bytes"] = hexBytes;
                    instr["mnemonic"] = mnemonic;
                    instr["size"] = cmdLen;
                    
                    // Label at the instruction offset itself (e.g. jump destination marker)
                    if (labelMgr) {
                        auto label = labelMgr->GetLabelByZ80Address(currentOffset);
                        if (label && !label->name.empty())
                            instr["label"] = label->name;
                    }
                    
                    // Target address for jumps/calls. Static view has no runtime registers, so indirect
                    // targets (JP (HL), JP (IX)) can not be resolved and the field is omitted
                    if (decoded.hasJump || decoded.hasRelativeJump) {
                        uint16_t target = decoded.hasRelativeJump ? decoded.relJumpAddr : decoded.jumpAddr;
                        if (!decoded.hasIndirect) {
                            instr["target"] = target;
                            
                            if (labelMgr) {
                                auto targetLabel = labelMgr->GetLabelByZ80Address(target);
                                if (targetLabel && !targetLabel->name.empty())
                                    instr["targetLabel"] = targetLabel->name;
                            }
                        }
                    }
                    
                    result.append(instr);
                    currentOffset += cmdLen;
                }
                return result;
            }, py::arg("type"), py::arg("page"), py::arg("offset") = 0, py::arg("count") = 10, py::arg("cpu") = "",
               "Disassemble from physical RAM/ROM page (bypasses Z80 paging). type='ram'|'rom'; the main CPU's "
               "pages only (a card CPU: ValueError not_supported)")
            
            // Analyzer management
            .def("analyzer_list", [](Emulator& self) -> py::list {
                py::list analyzers;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return analyzers;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                if (!am) return analyzers;
                for (const auto& name : am->getRegisteredAnalyzers()) {
                    analyzers.append(name);
                }
                return analyzers;
            }, "List registered analyzers")
            .def("analyzer_enable", [](Emulator& self, const std::string& name) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                return am ? am->activate(name) : false;
            }, "Enable analyzer", py::arg("name"))
            .def("analyzer_disable", [](Emulator& self, const std::string& name) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return false;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                return am ? am->deactivate(name) : false;
            }, "Disable analyzer", py::arg("name"))
            .def("analyzer_status", [](Emulator& self, const std::string& name) -> py::dict {
                py::dict status;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return status;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                if (!am || !am->hasAnalyzer(name)) return status;
                
                status["enabled"] = am->isActive(name);
                
                if (name == "trdos") {
                    TRDOSAnalyzer* trdos = dynamic_cast<TRDOSAnalyzer*>(am->getAnalyzer(name));
                    if (trdos) {
                        std::string stateStr;
                        switch (trdos->getState()) {
                            case TRDOSAnalyzerState::IDLE: stateStr = "IDLE"; break;
                            case TRDOSAnalyzerState::IN_TRDOS: stateStr = "IN_TRDOS"; break;
                            case TRDOSAnalyzerState::IN_COMMAND: stateStr = "IN_COMMAND"; break;
                            case TRDOSAnalyzerState::IN_SECTOR_OP: stateStr = "IN_SECTOR_OP"; break;
                            case TRDOSAnalyzerState::IN_CUSTOM: stateStr = "IN_CUSTOM"; break;
                            default: stateStr = "UNKNOWN"; break;
                        }
                        status["state"] = stateStr;
                        status["event_count"] = trdos->getEventCount();
                    }
                }
                return status;
            }, "Get analyzer status", py::arg("name"))
            .def("analyzer_events", [](Emulator& self, const std::string& name, size_t limit) -> py::list {
                py::list events;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return events;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                if (!am) return events;
                
                if (name == "trdos") {
                    TRDOSAnalyzer* trdos = dynamic_cast<TRDOSAnalyzer*>(am->getAnalyzer(name));
                    if (trdos) {
                        auto evts = trdos->getEvents();
                        size_t start = (evts.size() > limit) ? evts.size() - limit : 0;
                        for (size_t i = start; i < evts.size(); i++) {
                            events.append(evts[i].format());
                        }
                    }
                } else if (IOSAnalyzer* osAnalyzer = dynamic_cast<IOSAnalyzer*>(am->getAnalyzer(name))) {
                    auto evts = osAnalyzer->getOsEvents();
                    size_t start = (evts.size() > limit) ? evts.size() - limit : 0;
                    for (size_t i = start; i < evts.size(); i++) {
                        events.append(evts[i].format());
                    }
                }
                return events;
            }, "Get analyzer events", py::arg("name"), py::arg("limit") = 50)
            .def("analyzer_state", [](Emulator& self, const std::string& name) -> py::dict {
                py::dict state;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return state;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                if (!am) return state;

                IOSAnalyzer* osAnalyzer = dynamic_cast<IOSAnalyzer*>(am->getAnalyzer(name));
                if (!osAnalyzer) return state;

                OsSnapshot snapshot = osAnalyzer->getOsSnapshot();
                state["os"] = snapshot.os;
                state["detected"] = snapshot.detected;
                state["profile"] = snapshot.profile;
                py::list tasks;
                for (const auto& task : snapshot.tasks) {
                    py::dict t;
                    t["id"] = task.id;
                    t["parent"] = task.parent;
                    t["flags"] = task.flags;
                    t["mainpg"] = task.mainpg;
                    if (!task.name.empty()) t["name"] = task.name;
                    t["stdin"] = task.stdinFd;
                    t["stdout"] = task.stdoutFd;
                    t["stderr"] = task.stderrFd;
                    t["last_time"] = task.lastTime;
                    tasks.append(t);
                }
                state["tasks"] = tasks;
                py::list blocks;
                for (const auto& block : snapshot.blocks) {
                    py::dict b;
                    b["index"] = block.index;
                    b["owner"] = block.owner;
                    blocks.append(b);
                }
                state["blocks"] = blocks;
                py::list handles;
                for (const auto& handle : snapshot.handles) {
                    py::dict h;
                    h["index"] = handle.index;
                    h["owner"] = handle.owner;
                    if (!handle.name.empty()) h["name"] = handle.name;
                    h["position"] = handle.position;
                    h["size"] = handle.size;
                    handles.append(h);
                }
                state["handles"] = handles;
                py::list pipes;
                for (const auto& pipe : snapshot.pipes) {
                    py::dict p;
                    p["handle"] = pipe.handle;
                    p["open_sides"] = pipe.openSides;
                    p["reader"] = pipe.reader;
                    p["lines"] = pipe.lines;
                    p["queued"] = pipe.queued;
                    pipes.append(p);
                }
                state["pipes"] = pipes;
                return state;
            }, "OS analyzer state: tasks, page/block ownership, file handles", py::arg("name"))
            .def("analyzer_clear", [](Emulator& self, const std::string& name) {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager) return;
                AnalyzerManager* am = ctx->pDebugManager->GetAnalyzerManager();
                if (!am) return;

                if (name == "trdos") {
                    TRDOSAnalyzer* trdos = dynamic_cast<TRDOSAnalyzer*>(am->getAnalyzer(name));
                    if (trdos) trdos->clear();
                } else if (IOSAnalyzer* osAnalyzer = dynamic_cast<IOSAnalyzer*>(am->getAnalyzer(name))) {
                    osAnalyzer->clearOsEvents();
                }
            }, "Clear analyzer events", py::arg("name"))
            
            // Screen state
            .def("screen_get_mode", [](Emulator& self) -> std::string {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pScreen) return "";
                return Screen::GetVideoModeName(ctx->pScreen->GetVideoMode());
            }, "Get video mode name")
            .def("screen_get_border", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pScreen) return 0;
                return ctx->pScreen->GetBorderColor();
            }, "Get border color (0-7)")
            .def("screen_get_flash", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pScreen) return 0;
                return ctx->pScreen->_vid.flash;
            }, "Get flash counter")
            .def("screen_get_active", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pScreen) return 0;
                return ctx->pScreen->GetActiveScreen();
            }, "Get active screen (0=normal, 1=shadow)")

            // Screen reports: the same core reports every automation module returns
            .def("screen_state", [](Emulator& self, bool verbose) -> py::object {
                return StateNodeToPy(DeviceState::Screen(self.GetContext(), verbose));
            }, "Screen state: model, video mode, resolution, border, shadow screen, active screen and RAM pages, contention, flash (verbose adds per-screen mapping and #7FFD)", py::arg("verbose") = false)
            .def("screen_mode", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::ScreenMode(self.GetContext()));
            }, "Video mode report: picture format, memory layout, displayed RAM pages, video latches")
            .def("screen_flash", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::ScreenFlash(self.GetContext()));
            }, "FLASH phase and timing")
            .def("screen_attributes", [](Emulator& self, int screen) -> py::object {
                return StateNodeToPy(DeviceState::ScreenAttributes(self.GetContext(), screen));
            }, "Per-cell ink/paper/bright/flash decoded from screen attribute memory", py::arg("screen") = -1)
            .def("screen_video_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::ScreenMode(self.GetContext()));
            }, "Former name of screen_mode, kept for existing scripts")

            // Capture operations
            .def("framebuffer", [](Emulator& self, const std::string& format) -> py::dict {
                FramebufferExport::Frame frame;
                std::string error;
                if (!FramebufferExport::Capture(self.GetContext(), format, frame, error))
                    throw py::value_error(error);
                py::dict d;
                d["width"] = frame.width;
                d["height"] = frame.height;
                d["format"] = frame.format;
                d["encoding"] = frame.encoding;
                py::bytes data(reinterpret_cast<const char*>(frame.bytes.data()), frame.bytes.size());
                d["data"] = data;
                // numpy when it is installed: (height, width, 4) uint8 for rgba, (height, width) uint16 for index
                try
                {
                    py::module_ np = py::module_::import("numpy");
                    py::object array = np.attr("frombuffer")(data, frame.format == "index" ? "<u2" : "u1");
                    if (frame.format == "index")
                        d["array"] = array.attr("reshape")(frame.height, frame.width);
                    else
                        d["array"] = array.attr("reshape")(frame.height, frame.width, 4);
                }
                catch (const py::error_already_set&)
                {
                }
                return d;
            }, py::arg("format") = "rgba",
               "The picture as raw pixels: width, height, format, encoding, data (bytes) and array (numpy, when installed); format 'rgba' (R,G,B,A) or 'index' (the Sprinter's u16 pens)")
            .def("capture_ocr", [](Emulator& self) -> std::string {
                return ScreenOCR::ocrScreen(self.GetId());
            }, "OCR text from screen (32x24 chars)")
            .def("capture_ocr_lines", [](Emulator& self) -> py::dict {
                // The ZX screen row by row: text, attribute bytes, inverse columns, the menu bar flag
                py::dict result;
                std::vector<ScreenOCR::ZxLine> lines;
                int page = -1;
                result["success"] = ScreenOCR::readZxScreen(&self, lines, page);
                result["screen_page"] = page;
                py::list rows;
                for (const ScreenOCR::ZxLine& line : lines)
                {
                    py::dict row;
                    row["text"] = line.text;
                    row["highlighted"] = line.highlighted;
                    py::list attrs, inverse;
                    for (size_t col = 0; col < line.attrs.size(); col++)
                    {
                        attrs.append(line.attrs[col]);
                        if (line.inverse[col])
                            inverse.append(col);
                    }
                    row["attrs"] = attrs;
                    row["inverse"] = inverse;
                    rows.append(row);
                }
                result["lines"] = rows;
                return result;
            }, "The ZX screen OCR row by row: success (false in a text mode: use capture_ocr), screen_page (5 / 7, -1 = the #4000 window), lines [{text, highlighted (the menu bar), attrs[32], inverse (columns)}]")
            .def("capture_screen", [](Emulator& self, const std::string& format, py::object fullLegacy, const std::string& area,
                                       const std::string& path, const std::string& source) -> py::dict {
                py::dict result;
                auto fail = [&](const std::string& message, const char* kind) {
                    result["success"] = false;
                    result["error"] = message;
                    result["kind"] = kind;
                    return result;
                };
                ScreenshotOptions options;  // the whole frame, PNG
                if (!Screenshotter::ParseFormat(format, options.format))
                    return fail("Unknown format '" + format + "': use png or gif", "bad-parameter");
                if (!area.empty() && !Screenshotter::ParseArea(area, options.area))
                    return fail("Unknown area '" + area + "': use full or screen", "bad-parameter");
                if (!source.empty() && !Screenshotter::ParseSource(source, options.source))
                    return fail("Unknown source '" + source + "': use presented, live or window", "bad-parameter");
                if (!fullLegacy.is_none())
                {
                    // Deprecated: full=True is area="full", full=False is area="screen"
                    const ScreenshotArea fromFull = fullLegacy.cast<bool>() ? ScreenshotArea::Full : ScreenshotArea::Screen;
                    if (!area.empty() && fromFull != options.area)
                        return fail("area and the deprecated full= disagree", "bad-parameter");
                    options.area = fromFull;
                }
                options.saveTo = path;

                if (!self.GetContext() || !self.GetContext()->pScreen)
                    return fail("The emulator has no screen", "no-frame");
                ScreenshotResult shot;
                {
                    // source window waits for the GUI thread, which may want the GIL meanwhile
                    py::gil_scoped_release release;
                    shot = Screenshotter::TakeFrom(*self.GetContext()->pScreen, options, self.IsEmulationParked());
                }
                if (!shot.ok)
                    return fail(shot.errorMessage, Screenshotter::ErrorName(shot.error));

                auto rect = [](const PictureRect& r) {
                    py::dict d;
                    d["x"] = r.x;
                    d["y"] = r.y;
                    d["width"] = r.width;
                    d["height"] = r.height;
                    return d;
                };
                py::dict frame;
                frame["width"] = shot.frame.width;
                frame["height"] = shot.frame.height;
                frame["mode"] = shot.frame.source == FrameSource::External ? std::string("external")
                                                                           : Screen::GetVideoModeName(shot.frame.videoMode);
                frame["source"] = Screenshotter::SourceName(shot.frame.source);
                frame["frame_number"] = shot.frame.frameNumber;
                if (shot.frame.beamLine >= 0)
                {
                    frame["partial"] = shot.frame.partial;
                    py::dict beam;
                    beam["line"] = shot.frame.beamLine;
                    beam["tstate"] = shot.frame.beamTstate;
                    frame["beam"] = beam;
                }
                result["success"] = true;
                result["source"] = Screenshotter::RequestSourceName(options.source);
                result["format"] = Screenshotter::FormatName(shot.format);
                result["area"] = Screenshotter::AreaName(options.area);
                result["width"] = shot.width;
                result["height"] = shot.height;
                result["size"] = shot.encodedSize;
                result["crop"] = rect(shot.crop);
                result["screen_window"] = rect(shot.frame.screenWindow);
                result["frame"] = frame;
                if (shot.fromWindow)
                {
                    py::dict window;
                    window["viewport"] = rect(shot.window.viewport);
                    window["picture"] = rect(shot.window.picture);
                    window["device_pixel_ratio"] = shot.window.devicePixelRatio;
                    window["backend"] = shot.window.backend;
                    result["window"] = window;
                }
                if (!shot.savedFile.empty())
                    result["file"] = shot.savedFile;
                else
                    result["data"] = Screenshotter::Base64Encode(shot.bytes);
                return result;
            }, "Screenshot of the presented frame: the whole frame (area='full', default) or the working picture "
               "(area='screen'), PNG (default) or GIF; returns a dict with the image base64 in 'data' (or 'file' when "
               "path is given), the frame geometry ('frame', 'screen_window') and the rectangle cut ('crop'). "
               "source='live' takes the frame as drawn now instead of the presented one (a paused machine adds the beam "
               "position and 'partial' to 'frame'); source='window' the picture as the unreal-qt window draws it (its "
               "shape, CRT shader and HUD, in display pixels, with 'window' describing it; GUI only, area 'full'). full= is a deprecated alias of area (True = 'full', False = 'screen')",
               py::arg("format") = "png", py::arg("full") = py::none(), py::arg("area") = "", py::arg("path") = "",
               py::arg("source") = "")
            
            .def("capture_screen_layer", [](Emulator& self, const std::string& layer, const std::string& format, py::object alpha,
                                             const std::string& path, const std::string& size) -> py::dict {
                py::dict result;
                const NextLayer::Result shot = NextLayer::Request(self.GetContext(), layer, format,
                                                                  alpha.is_none() ? std::string() : (alpha.cast<bool>() ? "true" : "false"), path, size);
                if (shot.status != NextLayer::Status::Ok)
                {
                    result["success"] = false;
                    result["error"] = shot.message;
                    result["kind"] = NextLayer::StatusName(shot.status);
                    return result;
                }
                result["success"] = true;
                result["layer"] = NextLayer::KindName(shot.kind);
                result["format"] = shot.rgba ? "rgba" : "png";
                result["alpha"] = shot.alpha;
                result["scale"] = NextLayer::ScaleName(shot.scale);
                result["width"] = shot.width;
                result["height"] = shot.height;
                result["size"] = shot.size;
                py::dict frame;
                frame["sequence"] = shot.sequence;
                frame["frame_number"] = shot.frameCounter;
                result["frame"] = frame;
                if (shot.kind == NextLayer::Kind::Ids)
                {
                    py::list legend;
                    for (unsigned id = 0; id < NextLayer::kIdCount; id++)
                    {
                        py::dict entry;
                        const uint32_t c = NextLayer::IdColour(id);
                        char colour[8];
                        std::snprintf(colour, sizeof colour, "#%02X%02X%02X", c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF);
                        entry["id"] = id;
                        entry["name"] = NextLayer::IdName(id);
                        entry["colour"] = std::string(colour);
                        legend.append(entry);
                    }
                    result["legend"] = legend;
                }
                if (!shot.savedFile.empty())
                    result["file"] = shot.savedFile;
                else
                    result["data"] = NextLayer::Base64(shot.bytes);
                return result;
            }, py::arg("layer"), py::arg("format") = "png", py::arg("alpha") = py::none(), py::arg("path") = "", py::arg("size") = "",
               "ONE LAYER of the last completed frame of a ZX Spectrum Next (design-layer-capture.md): 'ula' (with the border and LoRes), "
               "'layer2', 'tilemap', 'sprites' - a PNG with alpha 0 where the layer does not paint (format='rgba': the raw bytes; "
               "alpha=False: flattened onto the fallback colour) - or 'ids' (each pixel coloured by the layer that won it, legend in "
               "the answer). 640 x 512, the grid of capture_screen()'s 720 x 576 frame at (32, 32). Returns a dict like capture_screen (base64 'data' or 'file'); "
               "success=False with kind 'not-next' / 'layer-capture-off' / 'no-frame' / 'bad-parameter' otherwise")
            .def("next_layer_capture_control", [](Emulator& self, py::object enabled) -> py::object {
                return StateNodeToPy(DeviceState::NextLayerCaptureControl(self.GetContext(), enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0)));
            }, py::arg("enabled") = py::none(),
               "Switch (enabled=True/False) or report the per-layer record of the Next screen (on by default; takes effect at the next frame "
               "start): available, enabled, frames, last_frame, bytes")

            // Audio state
            .def("audio_is_muted", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pSoundManager) return true;
                return ctx->pSoundManager->isMuted();
            }, "Check if audio is muted")
            .def("audio_ay_read", [](Emulator& self, int chip, int reg) -> int {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pSoundManager) return 0;
                auto* ay = ctx->pSoundManager->getAYChip(chip);
                if (!ay || reg < 0 || reg > 15) return 0;
                return ay->readRegister(static_cast<uint8_t>(reg));
            }, "Read AY chip register", py::arg("chip") = 0, py::arg("reg"))
            .def("audio_ay_registers", [](Emulator& self, int chip) -> py::list {
                py::list regs;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pSoundManager) return regs;
                auto* ay = ctx->pSoundManager->getAYChip(chip);
                if (!ay) return regs;
                const uint8_t* data = ay->getRegisters();
                for (int i = 0; i < 16; i++) {
                    regs.append(data[i]);
                }
                return regs;
            }, "Get all 16 AY registers", py::arg("chip") = 0)
            .def("audio_ay_count", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pSoundManager) return 0;
                return ctx->pSoundManager->getAYChipCount();
            }, "Get AY chip count (TurboSound=2)")
            // Device state reports (core DeviceState: the same trees the
            // WebAPI, Lua, CLI and MCP return); chip=-1 -> overview
            .def("audio_ay_state", [](Emulator& self, int chip) -> py::object {
                return StateNodeToPy(chip < 0 ? DeviceState::Ay(self.GetContext()) : DeviceState::AyChip(self.GetContext(), chip));
            }, "AY/SSG state report: overview (chip=-1) or one chip fully decoded", py::arg("chip") = -1)
            .def("audio_fm_state", [](Emulator& self, int chip) -> py::object {
                return StateNodeToPy(chip < 0 ? DeviceState::Fm(self.GetContext()) : DeviceState::FmChip(self.GetContext(), chip));
            }, "TurboSound FM state report: board + chip summary (chip=-1) or one YM2203 FM half in full", py::arg("chip") = -1)
            .def("ide_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Ide(self.GetContext()));
            }, "IDE board: scheme, latches, both units (task file, command, CD sense); available=False without one")
            // CD audio of the ATAPI CD drives (CdAudioControl, PLAN #83)
            .def("cdaudio_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(CdAudioControl::State(self.GetContext()));
            }, "Every CD drive: disc and tracks, audio status, head (LBA, MSF, track, index), play range, page 0Eh, mixer row")
            .def("cdaudio", [](Emulator& self, const std::string& verb, const std::string& drive, const py::kwargs& options) -> py::object {
                CdAudioRequest request;
                request.verb = verb;
                request.drive = drive;
                for (const auto& item : options)
                {
                    const std::string name = py::str(item.first);
                    const py::handle value = item.second;
                    if (py::isinstance<py::bool_>(value))
                        request.options[name] = value.cast<bool>() ? "true" : "false";
                    else
                        request.options[name] = py::str(value);
                }
                return StateNodeToPy(CdAudioControl(self.GetContext()).Execute(request).ToValue());
            }, py::arg("verb") = "status", py::arg("drive") = "",
               "A CD audio verb: status, play (track=N [to=M] | lba=X frames=N | msf='MM:SS:FF' end=...), pause, resume, stop, "
               "volume (left=, right=, route=, sotc=), mixer (volume=, mute=, solo=); options as keywords")
            .def("tsconf_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::TsConf(self.GetContext()));
            }, "TS-Conf machine: memory map, video (mode, geometry, TSU, the engine's line), interrupts, DMA, clock, SD; available=False on other machines")
            .def("tsconf_tsu", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::TsConfTsu(self.GetContext()));
            }, "TS-Conf TSU and palette for debug views: tile layers, all 85 sprite descriptors decoded, the 256 CRAM cells; available=False on other machines")
            // Sprinter Sp2000: the same reports every interface uses (DeviceState::Sprinter,
            // SprinterPortTable, SprinterPortLookup); map / dos / pn5 / rw omitted = the machine's current state
            .def("sprinter_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Sprinter(self.GetContext()));
            }, "Sprinter Sp2000: PLD configuration (module Standard / Game, selected_by + why, the Game grid offset), port map, windows, registers and cells, clock, frame, video summary, Z84C15, floppy latch, CMOS / IDE links, BIOS images; available=False on other machines")
            .def("sprinter_text", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::SprinterText(self.GetContext()));
            }, "Sprinter screen text: the mode table's text squares, 80 x 32 (BIOS SETUP, DSS); available=False on other machines")
            // Device memory regions (emulator/memory/devicememory.h): the Sprinter's video RAM "vram"
            .def("memory_regions", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::MemoryRegions(self.GetContext()));
            }, "Device memory regions (memory a device owns outside the CPU's pages): name, description, size, page size, writable, write path")
            .def("region_read", [](Emulator& self, const std::string& name, uint32_t offset, uint32_t length) -> py::bytes {
                std::vector<uint8_t> bytes;
                std::string error;
                if (!DeviceMemory::Read(self.GetContext(), name, offset, length, bytes, error))
                    throw py::value_error(error);
                return py::bytes(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            }, py::arg("name"), py::arg("offset") = 0, py::arg("length") = 256,
               "Read bytes [offset, offset + length) of a device memory region ('vram'): bytes")
            .def("region_write", [](Emulator& self, const std::string& name, uint32_t offset, py::object data) -> int {
                std::vector<uint8_t> bytes;
                if (py::isinstance<py::str>(data))
                {
                    if (!DeviceMemory::ParseHexBytes(data.cast<std::string>(), bytes))
                        throw py::value_error("data: bytes, a list of ints or a hex string ('0000A8')");
                }
                else if (py::isinstance<py::bytes>(data))
                {
                    const std::string raw = data.cast<std::string>();
                    bytes.assign(raw.begin(), raw.end());
                }
                else
                {
                    for (const py::handle item : data)
                        bytes.push_back(static_cast<uint8_t>(item.cast<int>() & 0xFF));
                }
                std::string error;
                if (!DeviceMemory::Write(self.GetContext(), name, offset, bytes, "Python region write", error))
                    throw py::value_error(error);
                return static_cast<int>(bytes.size());
            }, py::arg("name"), py::arg("offset"), py::arg("data"),
               "Write bytes (bytes, list of ints or a hex string) through the device's own write path; returns the count")
            .def("region_save", [](Emulator& self, const std::string& name, const std::string& path, uint32_t offset, uint32_t length) {
                std::string error;
                if (!DeviceMemory::Save(self.GetContext(), name, path, offset, length, error))
                    throw py::value_error(error);
            }, py::arg("name"), py::arg("path"), py::arg("offset") = 0, py::arg("length") = 0,
               "Save a device memory region (or a part; length 0 = to the end) to a file")
            .def("region_load", [](Emulator& self, const std::string& name, const std::string& path, uint32_t offset) -> size_t {
                std::string error;
                size_t written = 0;
                if (!DeviceMemory::Load(self.GetContext(), name, path, offset, written, error))
                    throw py::value_error(error);
                return written;
            }, py::arg("name"), py::arg("path"), py::arg("offset") = 0,
               "Load a file into a device memory region at offset (through the device's write path); returns the byte count")
            .def("sprinter_video", [](Emulator& self, py::object page, bool all, bool squares) -> py::object {
                DeviceState::SprinterVideoQuery query;
                std::string error;
                const std::string pageText = page.is_none() ? std::string() : std::string(py::str(page));
                if (!DeviceState::SprinterVideoQueryFromStrings(pageText, all ? "1" : "0", squares ? "1" : "0", query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::SprinterVideo(self.GetContext(), query));
            }, py::arg("page") = py::none(), py::arg("all") = false, py::arg("squares") = true,
               "Sprinter mode table per square: HOLD, frame length, RGMOD, PORT_Y, counts, map (one letter a square: G 320, g 640, T text 40, t text 80, Z Spectrum cell, B border, . blank, * INT), palettes used, squares[b][a] decoded; page 0/1 (default RGMOD's), all=True = 56 x 40")
            .def("sprinter_palette", [](Emulator& self, py::object k) -> py::object {
                int palette = DeviceState::kSprinterPalettesUsed;
                std::string error;
                const std::string text = k.is_none() ? std::string() : std::string(py::str(k));
                if (!DeviceState::SprinterPaletteFromString(text, palette, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::SprinterPalette(self.GetContext(), palette));
            }, py::arg("k") = py::none(),
               "Sprinter palettes from video RAM: pens (n, rgb '#RRGGBB' = R, G, B as stored, vram address); k 0-7, 'all' or 'used' (default)")
            .def("sprinter_bios", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::SprinterBios(self.GetContext()));
            }, "Sprinter BIOS images (file, alias, version, CRC-32, present, loaded, selected, known_issues), known_issues of the loaded image, reload_pending, start options; available=False on other machines")
            .def("sprinter_bios_select", [](Emulator& self, py::object bios, py::object fastStart, py::object accelIntSuspend, bool reset) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    if (py::isinstance<py::bool_>(value))
                        return value.cast<bool>() ? "1" : "0";
                    return py::str(value);
                };
                SprinterBios::Options options;
                std::string error;
                if (!SprinterBios::OptionsFromStrings(text(bios), text(fastStart), text(accelIntSuspend), reset ? "1" : "0",
                                                      options, error))
                    throw py::value_error(error);
                const StateNode report = DeviceState::SprinterBiosSelect(self.GetContext(), options);
                const StateNode* available = report.find("available");
                if (available && !available->b)
                    throw py::value_error(report.find("description") ? report.find("description")->s : std::string("failed"));
                return StateNodeToPy(report);
            }, py::arg("bios") = py::none(), py::arg("fast_start") = py::none(), py::arg("accel_int_suspend") = py::none(),
               py::arg("reset") = true,
               "Select the Sprinter BIOS (3.04 / 3.06 / 3.07 / a file) and start options; the image loads at the reset (now unless reset=False)")
            .def("sprinter_zx_mode", [](Emulator& self, bool deep) -> py::object {
                return StateNodeToPy(DeviceState::SprinterZxMode(self.GetContext(), deep));
            }, py::arg("deep") = true,
               "Sprinter ZX (Spectrum) mode: active, the launcher configuration (each .ZX option from the hardware, the "
               "launcher's text in RAM), best-matching mode file with confidence, clock (CNF request, F12, MHz), frame / INT, "
               "ROMs by CRC, the decode of #7FFD / #1FFD / #01FD / #xxFD / #FE / #1F; deep=False skips the whole-RAM search")
            .def("next_state", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::Next(self.GetContext())); },
               "ZX Spectrum Next machine state (machine type, CPU clock, DivMMC, interrupts, CTC, SPI); available=False elsewhere")
            .def("next_regs", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextRegs(self.GetContext())); },
               "The NextREG table: number, name, access, value, reset")
            .def("next_mmu", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextMmu(self.GetContext())); },
               "The eight 8K MMU slots and the paging latches")
            .def("next_reg_journal", [](Emulator& self, py::object regs, py::object sources, py::object since, py::object from_frame,
                                        py::object to_frame, py::object limit) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextRegJournalQuery query;
                std::string error;
                if (!NextRegJournalQueryFromStrings(text(regs), text(sources), text(since), text(from_frame), text(to_frame),
                                                    text(limit), query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextRegJournalReport(self.GetContext(), query));
            }, py::arg("regs") = py::none(), py::arg("sources") = py::none(), py::arg("since") = py::none(),
               py::arg("from_frame") = py::none(), py::arg("to_frame") = py::none(), py::arg("limit") = py::none(),
               "NextREG write journal: who wrote which register (regs='07,02'), through the NEXTREG instruction, port #253B or "
               "the copper (sources='nextreg,port,copper,internal'), with frame, T, PC, value and previous; off by default - "
               "next_reg_journal_control(enabled=True) first")
            .def("next_reg_journal_control", [](Emulator& self, py::object enabled, bool clear, size_t capacity) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                return StateNodeToPy(DeviceState::NextRegJournalControl(self.GetContext(), enable, clear, capacity));
            }, py::arg("enabled") = py::none(), py::arg("clear") = false, py::arg("capacity") = 0,
               "Switch (enabled=True/False), clear or resize (capacity=N) the NextREG write journal")
            .def("next_sd", [](Emulator& self, py::object kinds, py::object card, py::object since, py::object from_frame,
                               py::object to_frame, py::object limit) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextSdJournalQuery query;
                std::string error;
                if (!NextSdJournalQueryFromStrings(text(kinds), text(card), text(since), text(from_frame), text(to_frame), text(limit),
                                                   query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextSdReport(self.GetContext(), query));
            }, py::arg("kinds") = py::none(), py::arg("card") = py::none(), py::arg("since") = py::none(),
               py::arg("from_frame") = py::none(), py::arg("to_frame") = py::none(), py::arg("limit") = py::none(),
               "The Next SD cards (type SDSC/SDHC, protocol state, blocks), the SPI engine and the SD journal: every command with "
               "its argument and R1, every block read / written, with frame, T and PC (kinds='command,read,write', card=0|1); the "
               "journal is off by default - next_sd_journal_control(enabled=True) first")
            .def("next_sd_journal_control", [](Emulator& self, py::object enabled, bool clear, size_t capacity) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                return StateNodeToPy(DeviceState::NextSdJournalControl(self.GetContext(), enable, clear, capacity));
            }, py::arg("enabled") = py::none(), py::arg("clear") = false, py::arg("capacity") = 0,
               "Switch (enabled=True/False), clear or resize (capacity=N) the SD journal")
            // Bus analyzer (docs/inprogress/2026-10-11-bus-analyzer)
            .def("bus_list", [](Emulator& self) -> py::object {
                return BusReplyToPy(DeviceState::BusList(self.GetContext()));
            }, "Every peripheral bus of the machine and its cards (zc.spi, next.spi, divmmc.spi, neogs.sd, ..., ATA ide0 / ide1): devices (an SD card's "
               "type, state and timing profile), trace and checks state")
            .def("bus_events", [](Emulator& self, const std::string& bus, py::object kinds, py::object slot, py::object since,
                                  py::object from_frame, py::object to_frame, py::object limit) -> py::object {
                BusEventQuery query;
                std::string error;
                if (!BusEventQueryFromStrings(PyText(kinds), PyText(slot), PyText(since), PyText(from_frame), PyText(to_frame), PyText(limit),
                                              query, error))
                    throw py::value_error(error);
                return BusReplyToPy(DeviceState::BusEvents(self.GetContext(), bus, query));
            }, py::arg("bus"), py::arg("kinds") = py::none(), py::arg("slot") = py::none(), py::arg("since") = py::none(),
               py::arg("from_frame") = py::none(), py::arg("to_frame") = py::none(), py::arg("limit") = py::none(),
               "A bus's trace: chip selects, bytes (mosi / miso), early accesses, truncated bytes and SD protocol events (command, "
               "argument, r1; block read / written), ATA register reads / writes, commands and data words, with seq, frame, t, pc and "
               "source (kinds='spi,sd,ata' or names); off by default - "
               "bus_control(bus, enabled=True) first")
            .def("bus_findings", [](Emulator& self, const std::string& bus, py::object rules, py::object since, py::object limit) -> py::object {
                BusFindingQuery query;
                std::string error;
                if (!BusFindingQueryFromStrings(PyText(rules), PyText(since), PyText(limit), query, error))
                    throw py::value_error(error);
                return BusReplyToPy(DeviceState::BusFindings(self.GetContext(), bus, query));
            }, py::arg("bus"), py::arg("rules") = py::none(), py::arg("since") = py::none(), py::arg("limit") = py::none(),
               "What the bus checks found (early_access, select_mid_byte, deselect_mid_command, command_while_busy, "
               "command_drops_answer, crc_error, dma_collision, ata_data_without_drq, ata_command_drops_data, ata_write_while_busy, dma_register_while_busy) "
               "with severity, PC and what it means on the real hardware")
            .def("bus_control", [](Emulator& self, const std::string& bus, py::object enabled, py::object checks, bool clear,
                                   size_t capacity, py::object protocolOnly) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                const int check = checks.is_none() ? -1 : (checks.cast<bool>() ? 1 : 0);
                const int protocol = protocolOnly.is_none() ? -1 : (protocolOnly.cast<bool>() ? 1 : 0);
                return BusReplyToPy(DeviceState::BusControl(self.GetContext(), bus, enable, check, clear, capacity, protocol));
            }, py::arg("bus"), py::arg("enabled") = py::none(), py::arg("checks") = py::none(), py::arg("clear") = false,
               py::arg("capacity") = 0, py::arg("protocol_only") = py::none(),
               "Switch a bus's trace (enabled) and checks, clear, resize; protocol_only leaves out single bytes, data words and "
               "status reads; bus='all' for every bus")
            .def("bus_sd_timing", [](Emulator& self, const std::string& bus, py::object profile, int64_t seed, py::object slot) -> py::object {
                return BusReplyToPy(DeviceState::BusSdTiming(self.GetContext(), bus, slot.is_none() ? -1 : slot.cast<int>(), PyText(profile),
                                                             seed));
            }, py::arg("bus"), py::arg("profile") = py::none(), py::arg("seed") = 0, py::arg("slot") = py::none(),
               "An SD card's timing profile: ideal (default), realistic (typical delays, random by seed) or slow (the SD "
               "specification's worst case); applied at the card's next access. No profile: report")
            .def("bus_export", [](Emulator& self, const std::string& bus, const std::string& format, py::object kinds, py::object since,
                                  py::object limit) -> std::string {
                BusEventQuery query;
                std::string error;
                const std::string count = limit.is_none() ? std::string("0") : PyText(limit);
                if (!BusEventQueryFromStrings(PyText(kinds), "", PyText(since), "", "", count, query, error))
                    throw py::value_error(error);
                const std::string text = DeviceState::BusExport(self.GetContext(), bus, format, query, error);
                if (!error.empty())
                    throw py::value_error(error);
                return text;
            }, py::arg("bus"), py::arg("format") = "vcd", py::arg("kinds") = py::none(), py::arg("since") = py::none(),
               py::arg("limit") = py::none(), "A bus's trace as VCD (SPI wires for GTKWave / PulseView) or JSON lines")
            .def("next_divmmc", [](Emulator& self, py::object kinds, py::object since, py::object from_frame,
                               py::object to_frame, py::object limit) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextDivMmcJournalQuery query;
                std::string error;
                if (!NextDivMmcJournalQueryFromStrings(text(kinds), text(since), text(from_frame), text(to_frame), text(limit),
                                                   query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextDivMmcReport(self.GetContext(), query));
            }, py::arg("kinds") = py::none(), py::arg("since") = py::none(),
               py::arg("from_frame") = py::none(), py::arg("to_frame") = py::none(), py::arg("limit") = py::none(),
               "The Next DivMMC (port #E3, the automap latch, NR #B8-#BB entries) and the DivMMC journal: what paged it in and out (map_in / map_out with the fetch address, retn, disabled, reset, port) and, for an entry at #0008, the esxDOS call (esx_call: name, return_address, af, bc, de, hl), with seq, frame, t, pc (kinds='map_in,esx_call'); the journal is off by default - next_divmmc_journal_control(enabled=True) first")
            .def("next_divmmc_journal_control", [](Emulator& self, py::object enabled, bool clear, size_t capacity) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                return StateNodeToPy(DeviceState::NextDivMmcJournalControl(self.GetContext(), enable, clear, capacity));
            }, py::arg("enabled") = py::none(), py::arg("clear") = false, py::arg("capacity") = 0,
               "Switch (enabled=True/False), clear or resize (capacity=N) the DivMMC journal")
            .def("next_audio", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextAudioReport(self.GetContext())); },
               "The Next's sound as configured: chip model, ABC / ACB, turbosound, the selected chip, per chip its pan, mono flag, registers and "
               "periods / volumes, and the four DAC channels with the left / right sums; available=False elsewhere")
            .def("next_input", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextInputReport(self.GetContext())); },
               "The Next's joystick modes (NR #05 left / right and the port each answers), the NR #0B I/O mode, the Kempston port #1F decoded and "
               "the answer of ports #1F and #37 by NR #05 / #82, the extended keys (NR #B0 / #B1) and the pads' MODE X Y Z (NR #B2); available=False elsewhere")
            .def("next_uart", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextUartReport(self.GetContext())); },
               "The Next's two UARTs (ESP and Pi): prescaler / baud, frame, RTS, the Rx / Tx FIFOs, the status byte as a read gives it, byte "
               "counters, NR #C6 interrupt enables and requests, and what is on each line; available=False elsewhere")
            .def("next_nmi", [](Emulator& self, py::object kinds, py::object since, py::object from_frame, py::object to_frame,
                                py::object limit) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextIntJournalQuery query;
                std::string error;
                if (!NextIntJournalQueryFromStrings(text(kinds), text(since), text(from_frame), text(to_frame), text(limit), query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextNmiReport(self.GetContext(), query));
            }, py::arg("kinds") = py::none(), py::arg("since") = py::none(), py::arg("from_frame") = py::none(),
               py::arg("to_frame") = py::none(), py::arg("limit") = py::none(),
               "The Next NMI sources (M1 / DRIVE button: would fire, blocked by), the NMI in service, the Multiface, NR #02 bits, the stackless NMI, "
               "the reset bits, the interrupts pending / in service, and the interrupt / NMI / reset journal (kinds int_ack, reti, nmi_request, retn, "
               "reset); the journal is off by default (next_nmi_journal_control(enabled=True))")
            .def("next_nmi_journal_control", [](Emulator& self, py::object enabled, bool clear, size_t capacity) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                return StateNodeToPy(DeviceState::NextNmiJournalControl(self.GetContext(), enable, clear, capacity));
            }, py::arg("enabled") = py::none(), py::arg("clear") = false, py::arg("capacity") = 0,
               "Switch (enabled=True/False), clear or resize (capacity=N) the interrupt / NMI / reset journal")
            .def("next_magic_port", [](Emulator& self, uint64_t since, size_t limit) -> py::object {
                return StateNodeToPy(DeviceState::NextMagicPortReport(self.GetContext(), since, limit));
            }, py::arg("since") = 0, py::arg("limit") = 200,
               "The magic debug port: its setting and the text a program wrote to it (items after seq 'since', the newest 'limit'); "
               "off by default (next_magic_port_control(enabled=True, port=0x00FF, mode='line'))")
            .def("next_magic_port_control", [](Emulator& self, py::object enabled, py::object port, const std::string& mode, bool clear) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                const int chosen = port.is_none() ? -1 : port.cast<int>();
                if (chosen < -1 || chosen > 0xFFFF)
                    throw py::value_error("port is 0..65535");
                py::object result = StateNodeToPy(DeviceState::NextMagicPortControl(self.GetContext(), enable, chosen, mode, clear));
                if (py::isinstance<py::dict>(result) && result.cast<py::dict>().contains("error"))
                    throw py::value_error(result.cast<py::dict>()["error"].cast<std::string>());
                return result;
            }, py::arg("enabled") = py::none(), py::arg("port") = py::none(), py::arg("mode") = "", py::arg("clear") = false,
               "Switch the magic debug port (enabled=True/False), choose its port (0..65535) and mode (hex, dec, ascii, line), clear its output")
            .def("next_dma", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextDma(self.GetContext())); },
               "The Next DMA as programmed and running (mode, ports A / B, direction, burst, prescaler, counters, status byte; on the "
               "NEXT-DDMA core the ddma part: #DF flags, 22-bit addresses, 2D block, transparent / fill values, Layer 2 X,Y, SRAM range); "
               "reading it does not advance its read sequence; available=False elsewhere")
            .def("next_video", [](Emulator& self) -> py::object { return StateNodeToPy(DeviceState::NextVideo(self.GetContext())); },
               "The Next video layers: layer order, ULA / Layer 2 / tilemap / sprites switches, clip windows, transparency, raster")
            .def("next_palette", [](Emulator& self, py::object palette, py::object range) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextPaletteQuery query;
                std::string error;
                if (!NextPaletteQueryFromStrings(text(palette), text(range), query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextPalette(self.GetContext(), query));
            }, py::arg("palette") = py::none(), py::arg("range") = py::none(),
               "The Next's 9-bit palettes: palette=0..7 | 'sprites_1' | 'all' (default the selected one), range='0-15'; no side effect")
            .def("next_ports", [](Emulator& self, py::object port, const std::string& access) -> py::object {
                std::string portText;
                if (py::isinstance<py::int_>(port))
                    portText = StringHelper::Format("%llx", static_cast<unsigned long long>(port.cast<long long>()));
                else if (!port.is_none())
                    portText = py::str(port);
                NextPortsQuery query;
                std::string error;
                if (!NextPortsQueryFromStrings(portText, access, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextPorts(self.GetContext(), query));
            }, py::arg("port") = py::none(), py::arg("access") = "r",
               "The internal port enable word (NR #82-#85) and, with port (int, or hex text), which device answers a read ('r') or write ('w')")
            .def("next_nextreg", [](Emulator& self, py::object reg, bool changed) -> py::object {
                std::string regText;
                if (py::isinstance<py::int_>(reg))
                    regText = StringHelper::Format("%llx", static_cast<unsigned long long>(reg.cast<long long>()));
                else if (!reg.is_none())
                    regText = py::str(reg);
                NextRegReadQuery query;
                std::string error;
                if (!NextRegReadQueryFromStrings(regText, changed ? "true" : "", query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextRegRead(self.GetContext(), query));
            }, py::arg("reg") = py::none(), py::arg("changed") = false,
               "One NextREG with decoded bits (reg=7 or '07'), or all of them (changed=True: only those that differ from their reset); "
               "no side effect")
            .def("next_copper", [](Emulator& self, py::object from_index, py::object count, bool raw) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextCopperQuery query;
                std::string error;
                if (!NextCopperQueryFromStrings(text(from_index), text(count), raw ? "true" : "", query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextCopper(self.GetContext(), query));
            }, py::arg("from_index") = py::none(), py::arg("count") = py::none(), py::arg("raw") = false,
               "The copper list as a disassembly (from_index, count: a window of 1024 words), the control mode, write address and pc; "
               "raw=True adds the whole list as hex; no side effect")
            .def("next_sprites", [](Emulator& self, py::object from_index, py::object count, bool all) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                NextSpritesQuery query;
                std::string error;
                if (!NextSpritesQueryFromStrings(text(from_index), text(count), all ? "true" : "", query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::NextSprites(self.GetContext(), query));
            }, py::arg("from_index") = py::none(), py::arg("count") = py::none(), py::arg("all") = false,
               "The 128 sprite attributes decoded (the visible ones of the page; all=True lists every one), switches, collision flags (not "
               "cleared), pattern memory summary")
            .def("next_pixel", [](Emulator& self, int x, int y, py::object sx) -> py::object {
                NextPixelQuery query;
                std::string error;
                if (!NextPixelQueryFromStrings(std::to_string(x), std::to_string(y), sx.is_none() ? std::string() : std::to_string(sx.cast<int>()), query, error))
                    throw py::value_error(error);
                const StateNode report = DeviceState::NextPixel(self.GetContext(), query);
                const StateNode* available = report.find("available");
                if (available && available->kind == StateNode::Kind::Bool && !available->b)
                    throw py::value_error("This machine is not a ZX Spectrum Next");
                const StateNode* ok = report.find("ok");
                if (ok && ok->kind == StateNode::Kind::Bool && !ok->b)
                    throw std::runtime_error(report.find("message") ? report.find("message")->s : std::string("no frame"));
                return StateNodeToPy(report);
            }, py::arg("x"), py::arg("y"), py::arg("sx") = py::none(),
               "The pixel inspector of the last captured Next frame (design-layer-capture.md): x 0-319, y 0-255, sx the sub-pixel 0 or 1. "
               "Returns winner {layer, id}, colour {rgb9, rgb}, layer_order and per layer (ula, layer2, tilemap, sprites) opaque, rgb9, wins, why "
               "and source (where the pixel byte came from). ValueError for a bad coordinate or another machine, RuntimeError with the layer "
               "capture off or before the first frame")
            .def("next_nextreg_write", [](Emulator& self, int reg, int value, const std::string& door) -> py::object {
                if (reg < 0 || reg > 255 || value < 0 || value > 255)
                    throw py::value_error("reg and value must be 0..255");
                NextRegWriteControl::Door which = NextRegWriteControl::Door::NextReg;
                if (!NextRegWriteControl::ParseDoor(door, which))
                    throw py::value_error("door must be nextreg, port or internal");
                const NextRegWriteControl::Result result =
                    NextRegWriteControl::Write(&self, static_cast<uint8_t>(reg), static_cast<uint8_t>(value), which, "python");
                if (!result.ok)
                    throw std::runtime_error(result.error);
                return StateNodeToPy(NextRegWriteControl::ToState(result));
            }, py::arg("reg"), py::arg("value"), py::arg("door") = "nextreg",
               "Write a NextREG through the board's write choke point (the NextREG journal sees it); door='nextreg' (the NEXTREG "
               "instruction), 'port' (OUT #243B / #253B) or 'internal'; paused, stopped or between frames. ValueError for a bad "
               "argument, RuntimeError when it is not a Next or no coherent moment came")
            .def("sprinter_pld_journal", [](Emulator& self, py::object kinds, py::object since, py::object from_frame,
                                            py::object to_frame, py::object limit, const std::string& source) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    return py::str(value);
                };
                DeviceState::SprinterJournalQuery query;
                std::string error;
                if (!DeviceState::SprinterJournalQueryFromStrings(text(kinds), text(since), text(from_frame), text(to_frame),
                                                                  text(limit), source, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::SprinterJournal(self.GetContext(), query));
            }, py::arg("kinds") = py::none(), py::arg("since") = py::none(), py::arg("from_frame") = py::none(),
               py::arg("to_frame") = py::none(), py::arg("limit") = py::none(), py::arg("source") = "live",
               "Sprinter PLD journal: who changed the PLD setup (port table, CNF / turbo, clock, #7FFD / #1FFD, ALL_MODE, RGMOD, "
               "HOLD, frame length, PLD load, F12, Ctrl+Alt+Del, resets) with frame, T, PC; source='ttd' reads the recording")
            .def("sprinter_pld_journal_control", [](Emulator& self, py::object enabled, bool clear) -> py::object {
                const int enable = enabled.is_none() ? -1 : (enabled.cast<bool>() ? 1 : 0);
                return StateNodeToPy(DeviceState::SprinterJournalControl(self.GetContext(), enable, clear));
            }, py::arg("enabled") = py::none(), py::arg("clear") = false, "Switch (enabled=True/False) or clear the Sprinter PLD journal")
            .def("sprinter_sound_ring", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::SprinterSoundRing(self.GetContext()));
            }, "Sprinter Covox-Blaster ring: 256 words, play / write index; available=False on other machines")
            .def("sprinter_ports", [](Emulator& self, py::object map, py::object dos, py::object pn5, const std::string& rw) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    if (py::isinstance<py::bool_>(value))
                        return value.cast<bool>() ? "1" : "0";
                    return py::str(value);
                };
                DeviceState::SprinterPortQuery query;
                std::string error;
                if (!DeviceState::SprinterPortQueryFromStrings(text(map), text(dos), text(pn5), rw, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::SprinterPortTable(self.GetContext(), query));
            }, py::arg("map") = py::none(), py::arg("dos") = py::none(), py::arg("pn5") = py::none(), py::arg("rw") = "",
               "The decoded Sprinter port table (RAM page #40): rows of code, name, address pattern; map 0-3, dos 0/1 (1 = TR-DOS on), pn5 0/1, rw 'r'/'w'/'rw'")
            .def("sprinter_port", [](Emulator& self, py::object port, const std::string& rw, py::object map, py::object dos, py::object pn5) -> py::object {
                auto text = [](const py::object& value) -> std::string {
                    if (value.is_none())
                        return std::string();
                    if (py::isinstance<py::bool_>(value))
                        return value.cast<bool>() ? "1" : "0";
                    return py::str(value);
                };
                uint16_t number = 0;
                if (py::isinstance<py::int_>(port))
                {
                    const long long value = port.cast<long long>();
                    if (value < 0 || value > 0xFFFF)
                        throw py::value_error("port must be 0-0xFFFF");
                    number = static_cast<uint16_t>(value);
                }
                else if (!py::isinstance<py::str>(port) || !DeviceState::SprinterPortFromString(port.cast<std::string>(), number))
                    throw py::value_error("port: an int or a hex string ('21BC', '#21BC')");
                DeviceState::SprinterPortQuery query;
                std::string error;
                if (!DeviceState::SprinterPortQueryFromStrings(text(map), text(dos), text(pn5), rw, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::SprinterPortLookup(self.GetContext(), number, query));
            }, py::arg("port"), py::arg("rw") = "", py::arg("map") = py::none(), py::arg("dos") = py::none(), py::arg("pn5") = py::none(),
               "One Sprinter port through the port table: index into page #40, code and name (or the Z84C15 when the chip answers it)")
            .def("network_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Network(self.GetContext()));
            }, "Network adapters: card (ZXNETUSB ports, W5300 address registers and sockets), virtual network (DHCP leases, sockets, guest servers, counters, recent activity); available=False without one")
            .def("network_configure", [](Emulator& self, py::kwargs settings) -> py::object {
                // SlotControl verb network (ZX-bus slots, owner decision Q11): a change of the ZX-bus cards is a slot
                // change applied by a restart (replace=, dry_run=, media= as for slots_plug), the other keys go to the
                // restarted machine (emu_get_selected(); this object then names the old one); without a card change
                // they apply in place (status 'accepted')
                SlotControlRequest request;
                request.verb = "network";
                request.emulatorId = self.GetId();
                for (auto item : settings)
                {
                    const std::string key = py::str(item.first);
                    if (key == "replace" || key == "replace_if_incompatible")
                    {
                        request.replaceIfIncompatible = item.second.cast<bool>();
                        continue;
                    }
                    if (key == "dry_run")
                    {
                        request.dryRun = item.second.cast<bool>();
                        continue;
                    }
                    if (key == "media")
                    {
                        request.media = py::str(item.second);
                        continue;
                    }
                    std::string text;
                    if (py::isinstance<py::bool_>(item.second))
                        text = item.second.cast<bool>() ? "on" : "off";
                    else
                        text = py::str(item.second);
                    request.settings.emplace_back(key, text);
                }
                SlotControlReply reply;
                {
                    py::gil_scoped_release release;   // a restart stops and builds a machine
                    reply = SlotControl::Execute(request);
                }
                if (!reply.Ok())
                    throw py::value_error(reply.message);
                return StateNodeToPy(reply.ToValue());
            }, "Change network settings: card='none'|'zxnetusb'|'zxwifi'|'atm2ioesp' (a list with ','), host_access=True|False, dns_mode='host'|'pass', hosts='name=ip,...', forwards='tcp:host:guest,...', remote_access=True|False (the host listeners of guest servers: 0.0.0.0, every interface, or 127.0.0.1 only; alone it keeps every connection), connect_timeout_ms=n, com_port='none'|'loopback'|'tcp:host:port'|'serial:device[,baud]'|'espnet[,baud]'|'at[,firmware][,baud]' (firmware: 'esp32'|'esp8266'|'esp8266-at221'|'esp8266-at222', for this module alone) (the machine's serial port: the ZX-Evo AVR's, the ATM Turbo 2+ keyboard controller's or the ZX Profi v5's 8251; an ESP module's baud defaults to the port's, 38400 on ATM2, else 115200), zx_wifi='at'|'espnet'|... (the ZX-WiFi card's ESP), com_modem_lines=True|False, esp_chip='esp32'|'esp8266'|'esp8266-at221'|'esp8266-at222' (the Sprinter's SprinterESP takes an ESP8266 build, else esp8266-at222), isa1_peer / isa2_peer='at'|'modem[,guest port]'|'loopback'|'tcp:host:port'|'serial:device[,baud]' (Sprinter: a UART card's line - SprinterESP default 'at', ISA modem default 'modem', SprinterSerial COM1 default 'none'), isa1_peer_b / isa2_peer_b (SprinterSerial COM2), modem_phonebook='5551234=host:port,...' (the numbers a Hayes modem peer dials; com_port='modem' puts one on any machine's serial port), avr_firmware='baseconf'|'base2010'..'base2023'|'ts'|'ts2013'|'ts2016-02'|'ts2016-04' (ZX-Evo), kbc_firmware='none'|'v22-7'..'v41' (ATM Turbo 2+ keyboard controller; com_port is its RS-232 from v31 on), atm2ioesp='at'|'espnet'|... and atm2ioesp_address=0xF0|0xF8 (the ATM2IOESP card on the ATM Turbo 2+ INTERNAL I/O connector), zifi='none'|'at[,firmware]'|'zifi-native[,s3|esp01s]'|'loopback'|'tcp:host:port'|'serial:device[,baud]' (TS-Conf, ZX-Evo with a TS firmware: the ZiFi board's ESP; 'at' = the original ESP-01, NonOS AT 1.7.4 unless an ESP8266 build is named; 'zifi-native' = the 2026 firmware, s3 = ESP32-S3-Zero, esp01s = ESP-01S), ethernet_mode='nat'|'bridge' and bridge_adapter='en0' (the frame cards: the gateway's NAT or their frames on a host adapter, see network_adapters()). A card value that changes the ZX-bus cards (zxnetusb, zxwifi) is a slot change applied by a machine restart (replace=True allows removals / an unrealistic fit, dry_run=True returns the plan, media='save'|'discard'; the other keys are applied to the restarted machine, emu_get_selected()); other settings apply at the next frame boundary, every connection closes (status 'accepted'). Returns the reply dict (ok, status, message, plan, restart, network); ValueError with the reason when refused")
            .def("execution_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Execution(self.GetContext()));
            }, "Execution arbiter: phase, intent (run / pause) and who set it, main loop, the command holding the CPU, queue, run-control claim, counters, driver_violations")
            .def("rtc_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Rtc(self.GetContext()));
            }, "CMOS clock: part, ports, NVRAM file, time base, time, registers A-D, alarms, cell dump; available=False without one")
            .def("profi_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::ProfiPeripherals(self.GetContext()));
            }, "ZX Profi board chips: port map in force, 8255, 8253 counters, 8251 and the #B3 latch; available=False on other machines")
            .def("rtc_read", [](Emulator& self, unsigned start, unsigned count) -> py::bytes {
                std::vector<uint8_t> bytes;
                std::string error;
                if (!RtcAccess::Read(self.GetContext(), start, count, bytes, error))
                    throw py::value_error(error);
                return py::bytes(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            }, py::arg("start"), py::arg("count") = 1,
               "Read CMOS cells as the guest reads them (no side effects); returns bytes")
            .def("rtc_write", [](Emulator& self, unsigned start, const std::vector<int>& values) {
                std::vector<uint8_t> bytes;
                for (int v : values)
                {
                    if (v < 0 || v > 255)
                        throw py::value_error("Every value must be 0-255");
                    bytes.push_back(static_cast<uint8_t>(v));
                }
                std::string error;
                if (!RtcAccess::Write(self.GetContext(), start, bytes, "Python rtc_write", error))
                    throw py::value_error(error);
            }, py::arg("start"), py::arg("values"),
               "Write CMOS cells like a guest write (time registers set the clock); values: list of ints 0-255 (list(b) for bytes)")
            // ISA slots (Sprinter ISA tdd §10): DeviceState::Isa and IsaAccess, as every interface
            .def("isa_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Isa(self.GetContext()));
            }, "ISA slots (Sprinter): the #9FBD latch, window 3, slots with the configured and fitted cards, counters; available=False elsewhere")
            .def("network_frames", [](Emulator& self, const std::string& link, unsigned last) -> py::object {
                return StateNodeToPy(EthernetAccess::Frames(self.GetContext(), link, last));
            }, py::arg("link") = "", py::arg("last") = 32,
               "The Ethernet gateway's capture of the frame-level cards (index, frame, direction, port, summary, hex)")
            .def("network_frames_pcap", [](Emulator& self, const std::string& link) -> py::bytes {
                std::vector<uint8_t> pcap;
                std::string error;
                if (!EthernetAccess::Pcap(self.GetContext(), link, pcap, error))
                    throw py::value_error(error);
                return py::bytes(reinterpret_cast<const char*>(pcap.data()), pcap.size());
            }, py::arg("link") = "", "The capture as a pcap file (bytes)")
            .def("network_traffic", [](Emulator& self, uint64_t since, const std::string& adapter, const std::string& kind,
                                       unsigned last) -> py::object {
                TrafficAccess::Query query;
                query.since = since;
                query.adapter = adapter;
                query.kind = kind;
                query.last = last;
                return StateNodeToPy(TrafficAccess::Records(self.GetContext(), query));
            }, py::arg("since") = 0, py::arg("adapter") = "", py::arg("kind") = "", py::arg("last") = 64,
               "Everything the network adapters sent and received (network #91): tap state + records (index, frame, "
               "t_in_frame, time_us, kind, direction, adapter, op, peer, summary, hex)")
            .def("network_traffic_pcapng", [](Emulator& self, const std::string& adapter) -> py::bytes {
                TrafficAccess::Query query;
                query.adapter = adapter;
                query.last = 0;
                std::vector<uint8_t> file;
                std::string error;
                if (!TrafficAccess::Pcapng(self.GetContext(), query, file, error))
                    throw py::value_error(error);
                return py::bytes(reinterpret_cast<const char*>(file.data()), file.size());
            }, py::arg("adapter") = "", "The traffic ring as a pcapng file (bytes) for Wireshark")
            .def("network_traffic_control", [](Emulator& self, const std::string& action, const std::string& path,
                                               uint64_t value) {
                std::string error;
                if (!TrafficAccess::Control(self.GetContext(), action, path, value, error))
                    throw py::value_error(error);
            }, py::arg("action"), py::arg("path") = "", py::arg("value") = 0,
               "clear | start (record into the pcapng file `path`, unbounded) | stop | ring (value: its bytes) | stream (the "
               "live pcapng stream for Wireshark on TCP port `value`, 0 = any free one; network_traffic()['stream'] has it) | "
               "stream-stop")
            .def("network_adapters", [](Emulator&) -> py::object {
                return StateNodeToPy(EthernetAccess::Adapters());
            }, "The host adapters the bridge can use (ethernet_mode='bridge'): name, ipv4, wireless, bridgeable; library, error")
            .def("network_inject_frame", [](Emulator& self, const std::string& link, const std::string& hex) {
                std::string error;
                if (!EthernetAccess::Inject(self.GetContext(), link, hex, "Python network_inject_frame", error))
                    throw py::value_error(error);
            }, py::arg("link"), py::arg("hex"), "A frame towards the card `link` (hex), offered at the next frame boundary")
            .def("isa_journal", [](Emulator& self, unsigned last) -> py::object {
                return StateNodeToPy(DeviceState::IsaJournal(self.GetContext(), last));
            }, py::arg("last") = 64, "ISA access journal: the last N card accesses and bus events (frame, t, pc, slot, register)")
            .def("isa_io_read", [](Emulator& self, int slot, py::object address) { return PyIsaCycle(self, "io_read", slot, address, -1); },
                 py::arg("slot"), py::arg("address"), "One ISA I/O read cycle (slot 1 or 2, 20-bit ISA address as int or '#30A' text); returns the byte")
            .def("isa_io_write", [](Emulator& self, int slot, py::object address, int value) { return PyIsaCycle(self, "io_write", slot, address, value); },
                 py::arg("slot"), py::arg("address"), py::arg("value"), "One ISA I/O write cycle")
            .def("isa_io_peek", [](Emulator& self, int slot, py::object address) { return PyIsaCycle(self, "io_peek", slot, address, -1); },
                 py::arg("slot"), py::arg("address"), "What the card shows at an I/O address, no side effect")
            .def("isa_mem_read", [](Emulator& self, int slot, py::object address) { return PyIsaCycle(self, "mem_read", slot, address, -1); },
                 py::arg("slot"), py::arg("address"), "One ISA memory read cycle; returns the byte")
            .def("isa_mem_write", [](Emulator& self, int slot, py::object address, int value) { return PyIsaCycle(self, "mem_write", slot, address, value); },
                 py::arg("slot"), py::arg("address"), py::arg("value"), "One ISA memory write cycle")
            .def("isa_reset", [](Emulator& self) { return PyIsaCycle(self, "reset", 0, py::int_(0), -1); },
                 "One RESET DRV pulse to both ISA slots")
            .def("isa_latch", [](Emulator& self, int value) { return PyIsaCycle(self, "latch", 0, py::int_(0), value); },
                 py::arg("value"), "Write the #9FBD latch (A19-A14, AEN bit 6, RESET bit 7)")
            .def("devices_state", [](Emulator& self, bool all) -> py::object {
                return StateNodeToPy(DeviceState::Catalog(self.GetContext(), all));
            }, py::arg("all") = false,
               "The state reports this machine has: id, title, summary, REST route, CLI command, Lua / Python function, "
               "MCP aspect; all=True: the absent ones too, each with why")
            .def("fdc_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Fdc(self.GetContext()));
            }, "Beta Disk WD1793 state report: registers, status bits, FSM, signals, drives")
            // Device histories (core/src/debugger/history/historycontrol.h): a bad request raises ValueError, a device
            // without a history KeyError
            .def("history_list", [](Emulator& self) -> py::object {
                HistoryRequest request;
                request.verb = "list";
                return StateNodeToPy(python_history::Run(self, request));
            }, "Every device history: device (registry id), what, mode, limit, written, kept, dropped, stream")
            .def("history", [](Emulator& self, const std::string& device, size_t last,
                               std::optional<uint64_t> since) -> py::object {
                HistoryRequest request;
                request.verb = "read";
                request.device = device;
                request.last = last;
                request.since = since;
                return StateNodeToPy(python_history::Run(self, request));
            }, py::arg("device"), py::arg("last") = 0, py::arg("since") = py::none(),
               "One device's history: stats and records (oldest first, the newest `last`; 0 = all). since=N: the "
               "first `last` records numbered after N, each with its seq, and next_since (the next read's cursor), "
               "missed (records after N no longer kept), restarted (N was past the newest: cleared since)")
            .def("history_config",
                 [](Emulator& self, const std::string& device, std::optional<std::string> mode,
                    std::optional<uint64_t> limit, std::optional<std::string> stream,
                    std::optional<uint64_t> streamLimit, std::optional<std::string> filter) -> py::object {
                     HistoryRequest request;
                     request.verb = "config";
                     request.device = device;
                     request.mode = mode;
                     request.limit = limit;
                     request.stream = stream;
                     request.streamLimit = streamLimit;
                     request.filter = filter;
                     return StateNodeToPy(python_history::Run(self, request));
                 },
                 py::arg("device"), py::arg("mode") = py::none(), py::arg("limit") = py::none(),
                 py::arg("stream") = py::none(), py::arg("stream_limit") = py::none(), py::arg("filter") = py::none(),
                 "Configure a device history: mode off / ring / capture, limit (ring size; capture cap, 0 = none), "
                 "stream (a JSON Lines file, '' = none), stream_limit, filter (which records are recorded at all: "
                 "'side=host out=true', '' = every record); omitted fields keep their value")
            .def("history_clear", [](Emulator& self, const std::string& device) -> py::object {
                HistoryRequest request;
                request.verb = "clear";
                request.device = device;
                return StateNodeToPy(python_history::Run(self, request));
            }, py::arg("device"), "Drop a device history's records and counts")
            .def("history_pause", [](Emulator& self, const std::string& device, bool paused) -> py::object {
                HistoryRequest request;
                request.verb = paused ? "pause" : "resume";
                request.device = device;
                return StateNodeToPy(python_history::Run(self, request));
            }, py::arg("device"), py::arg("paused") = true,
               "Hold a device history (nothing recorded, the records kept); paused=False goes on")
            .def("contention_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Contention(self.GetContext()));
            }, "Memory contention report: rule, switch, interface, contended slots, per-kind waits while debugging")
            .def("interrupts_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Interrupts(self.GetContext()));
            }, "Frame INT pulse statistics: raised, accepted, retriggered, missed by reason, masked, latency, tracking")

            // General Sound card (GS design §11.6). All actions mirror the
            // host-port semantics - each flushes the coprocessor to the
            // current ZX tact first. No-ops / None when the card is not fitted.
            .def("gs_enabled", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                return ctx && ctx->pSoundManager && ctx->pSoundManager->getGeneralSound() != nullptr;
            }, "Check if the General Sound card is fitted")
            // One report for every interface (DeviceState::Gs); available=False
            // with a description when no card is fitted
            .def("gs_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Gs(self.GetContext()));
            }, "General Sound state (the report WebAPI /state/audio/gs serves): device, mailbox, MPAG page, DAC "
               "channels, card CPU; 'neogs' on the NeoGS card")
            .def("audio_covox_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Covox(self.GetContext()));
            }, "Covox / SoundDrive state: fitment, the ports this model decodes, Beta-128 shared ports, DAC latches")
            .def("multisound_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::MultiSound(self.GetContext()));
            }, "The ZX-MultiSound card: options, shadowed built-ins, CPLD latches, YM2203 pair (the TSFM report's chips), "
               "SAA1099, General Sound, DACs, MIDI summary ({'available': False, ...} without the card)")
            .def("ultrags_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::UltraGs(self.GetContext()));
            }, "The Sprinter's ISA Ultra GS: base, sample memory, MOD / S3M position, voices "
               "({'available': False, ...} without the card)")
            .def("wildsound_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::WildSound(self.GetContext()));
            }, "The Sprinter's ISA Wild Sound: mode, stream, storage, the uploaded track, the XM player's position and "
               "channels, both AY chips ({'available': False, ...} without the card)")
            .def("midi_state", [](Emulator& self) -> py::object {
                return StateNodeToPy(DeviceState::Midi(self.GetContext()));
            }, "The MIDI line and the SAM2695 synthesizer: 16 parts (program, preset, volume, pan, voices, notes), "
               "polyphony, effects, counters, bank")
            .def("midi_panic", [](Emulator& self) -> py::dict {
                const MidiControlReply reply = MidiControl::Execute(self.GetContext(), "panic");
                py::dict d;
                d["ok"] = reply.ok;
                d["message"] = reply.message;
                return d;
            }, "MIDI panic: every voice of the synthesizer stops (applied at the next instruction boundary, a TTD input)")
            .def("audio_moonsound_state", [](Emulator& self, const std::string& part) -> py::object {
                if (part == "fm")
                    return StateNodeToPy(DeviceState::MoonSoundFm(self.GetContext()));
                if (part == "pcm")
                    return StateNodeToPy(DeviceState::MoonSoundPcm(self.GetContext()));
                if (!part.empty())
                    throw py::value_error("part must be '', 'fm' or 'pcm'");
                return StateNodeToPy(DeviceState::MoonSound(self.GetContext()));
            }, "MoonSound (OPL4) state: overview (part=''), the FM half (part='fm') or the wavetable half (part='pcm')",
               py::arg("part") = "")
            // NeoGS media: checked here, carried out on the machine's thread
            // (neogsmedia.h); true when accepted. Insert / eject follow the media
            // rules (while TTD records: an event at the next frame boundary)
            .def("gs_sd_insert", [](Emulator& self, const std::string& path) -> bool {
                return NeoGSMediaAccepted(NeoGSRequestSdInsert(self.GetContext(), path));
            }, "NeoGS: insert an SD card image (while TTD records: an event at the next frame boundary)", py::arg("path"))
            .def("gs_sd_eject", [](Emulator& self) -> bool {
                return NeoGSMediaAccepted(NeoGSRequestSdEject(self.GetContext()));
            }, "NeoGS: remove the SD card (while TTD records: an event at the next frame boundary)")
            .def("gs_flash_save", [](Emulator& self) -> bool {
                return NeoGSMediaAccepted(NeoGSRequestFlashSave(self.GetContext()));
            }, "NeoGS: save the reprogrammed flash (loaded in place of the shipped image with [NGS] FlashWrite=persist)")
            // ZX-Evo flash ROM (TS-Conf, ATM3): the saved flash (evoflashrequest.h)
            .def("rom_flash_state", [](Emulator& self) -> py::object {
                EvoFlash::PersistStatus st;
                if (!EvoFlashGetStatus(self.GetContext(), st))
                    return py::none();
                py::dict d;
                d["machine"] = st.machine;
                d["file"] = st.path;
                d["file_exists"] = st.fileExists;
                d["base_rom_sha256"] = st.baseDigest;
                d["loaded_from_file"] = st.loadedFromFile;
                d["unsaved"] = st.unsaved;
                d["changes"] = st.changes;
                d["other_image_files"] = st.otherImageFiles;
                return d;
            }, "ZX-Evo flash ROM: the saved flash file for the loaded ROM image, unsaved changes, files of other ROM "
               "images (not used); None on other machines")
            .def("rom_flash_save", [](Emulator& self) -> bool {
                return EvoFlashAccepted(EvoFlashRequestSave(self.GetContext()));
            }, "ZX-Evo flash ROM: write the saved flash now")
            .def("rom_flash_discard", [](Emulator& self) -> bool {
                return EvoFlashAccepted(EvoFlashRequestDiscard(self.GetContext()));
            }, "ZX-Evo flash ROM: delete the saved flash; the shipped ROM image returns at the next reset")
            .def("gs_stereo_mode", [](Emulator& self, const std::string& mode) -> bool {
                NeoGSConfig::StereoMode parsed = NeoGSConfig::StereoMode::Separated;
                SoundManager* sm = self.GetContext() ? self.GetContext()->pSoundManager : nullptr;
                if (!sm || !neogsParseStereoMode(mode, parsed))
                    return false;
                sm->setNeoGSStereoMode(parsed);
                return true;
            }, "NeoGS: 'separated' (as on the board), 'gs' (50% cross-feed like the classic GS) or 'mono'; applied at the next frame", py::arg("mode"))
            .def("gs_reset", [](Emulator& self) {
                return SubmitGSInput(self, ttd::TTDInputKind::GSReset);
            }, "Full power-on reset of the General Sound card (live input; True when submitted)")
            .def("gs_reset_card", [](Emulator& self) {
                // #33 bit7 semantics: CPU/banking/timing only, mailbox survives
                return SubmitGSInput(self, ttd::TTDInputKind::GSResetCard);
            }, "#33 bit7 card reset (CPU/banking/timing only; live input; True when submitted)")
            .def("gs_nmi", [](Emulator& self) {
                return SubmitGSInput(self, ttd::TTDInputKind::GSNmi);
            }, "Pulse the #33 bit6 NMI line (live input; True when submitted)")
            .def("gs_send_command", [](Emulator& self, int byte) {
                return SubmitGSInput(self, ttd::TTDInputKind::GSCommand, byte);
            }, "Send command byte to GS (OUT #BB semantics; live input; True when submitted)", py::arg("byte"))
            .def("gs_send_data", [](Emulator& self, int byte) {
                return SubmitGSInput(self, ttd::TTDInputKind::GSData, byte);
            }, "Send data byte to GS (OUT #B3 semantics; live input; True when submitted)", py::arg("byte"))
            .def("gs_send", [](Emulator& self, int command, std::optional<int> pre, std::vector<int> params,
                               std::optional<int> replies, uint32_t waitMs) -> py::object {
                const auto byte = [](int v, const char* what) {
                    if (v < 0 || v > 255)
                        throw py::value_error(std::string(what) + ": a byte 0..255");
                    return static_cast<uint8_t>(v);
                };
                GSSendRequest request;
                request.command = byte(command, "command");
                if (pre)
                    request.pre = byte(*pre, "pre");
                for (int p : params)
                    request.params.push_back(byte(p, "params"));
                if (replies)
                    request.replies = byte(*replies, "replies");
                const GSSendReply reply = GSSend(self.GetContext(), request, std::min<uint32_t>(waitMs, 10000));
                if (reply.status == 400)
                    throw py::value_error(reply.text);
                if (reply.status != 200)
                    throw std::runtime_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "The debugger's send (F6): each byte when the card may take it, the replies read, named by the firmware "
               "profile; waits up to wait_ms for them. A wrong parameter count is a ValueError",
               py::arg("command"), py::arg("pre") = py::none(), py::arg("params") = std::vector<int>{},
               py::arg("replies") = py::none(), py::arg("wait_ms") = 1000)
            .def("gs_conversation", [](Emulator& self, uint32_t id) -> py::object {
                const GSSendReply reply = GSConversationRead(self.GetContext(), id);
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "A send by id (0: the last): its bytes, replies and state", py::arg("id") = 0)
            // The NeoGS ZX-DMA trace (gszxdmatrace.h, gs-debugger N6)
            .def("gs_zxdma", [](Emulator& self, size_t last, uint64_t since) -> py::object {
                GSZxDmaTraceQuery query;
                query.last = last;
                query.since = since;
                return StateNodeToPy(DeviceState::GsZxDmaTrace(self.GetContext(), query));
            }, "The NeoGS ZX-DMA trace: {available, card, capturing, total_bytes_kept, last_seq, rows: [{seq, frame, "
               "host_t, card_time, direction, card_address, page, value, wait, host_pc, dropped}], text}; last: the "
               "newest N bytes (0: all), since: the rows after this seq. Recorded while the GS port trace captures",
               py::arg("last") = 256, py::arg("since") = 0)
            // The card CPU's profiler (gsprofilereport.h, gs-debugger X9 / X2 / X20)
            .def("gs_profile", [](Emulator& self, const std::string& cpu, size_t routines, size_t activity) -> py::object {
                GSProfileQuery query;
                query.cpu = cpu;
                query.routines = routines;
                query.activity = activity;
                return StateNodeToPy(DeviceState::GsProfile(self.GetContext(), query));
            }, "The card CPU's profiler: {available, card, cpu, on, frames, period_cycles, isr: {last_frame, "
               "since_start}, commands, current_command, routines, activity, text}; cpu 'gs' / 'ms', the top N routines "
               "(0: all), the newest N frames of activity. Started with gs_profile_control('start')",
               py::arg("cpu") = "", py::arg("routines") = 32, py::arg("activity") = 256)
            .def("gs_profile_control", [](Emulator& self, const std::string& action, const std::string& cpu) -> py::object {
                const GSProfileControlReply reply = GSProfileControl(self.GetContext(), action, cpu);
                if (reply.status == 400)
                    throw py::value_error(reply.text);
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "The profiler's start (cleared, then on), stop (the data kept) or clear: {action, cpu, card, on}",
               py::arg("action"), py::arg("cpu") = "")
            .def("gs_events", [](Emulator& self, const std::string& cpu, size_t first, size_t count, size_t rows) -> py::object {
                GSEventsQuery query;
                query.cpu = cpu;
                query.first = first;
                query.count = count;
                query.rows = rows;
                return StateNodeToPy(DeviceState::GsEvents(self.GetContext(), query));
            }, "The last complete host frame per card interrupt period: {available, frame, period_cycles, periods, rows: "
               "[{period, start, isr: [{accept, end, length, entry, nmi}], events: [[cycle, kind, value, detail]]}], "
               "totals, text}",
               py::arg("cpu") = "", py::arg("first") = 0, py::arg("count") = 0, py::arg("rows") = 16)
            // The card CPU analysis (gsanalysisreport.h, gs-debugger P5.6): switch, coverage / CDL, heat map
            .def("gs_analysis", [](Emulator& self, const std::string& action, const std::string& cpu, int decay) -> py::object {
                GSAnalysisControlRequest request;
                request.action = action;
                request.cpu = cpu;
                request.decay = decay;
                const GSAnalysisReply reply = GSAnalysisControl(self.GetContext(), request);
                const StateNode* error = reply.body.find("error");
                if (reply.status == 400)
                    throw py::value_error(error ? error->s : std::string("bad request"));
                if (reply.status != 200)
                    throw py::key_error(error ? error->s : std::string("no card"));
                return StateNodeToPy(reply.body);
            }, "The card CPU analysis switch: action status / on / off (keep the data) / reset (clear) / release (free); "
               "cpu gs (default) or ms (the ZX-MultiSound's GS); decay the heat lost per frame (0-255, -1 keeps it). "
               "Off by default; costs the card CPU nothing while off",
               py::arg("action") = "status", py::arg("cpu") = "", py::arg("decay") = -1)
            .def("gs_coverage", [](Emulator& self, const std::string& cpu, const std::string& space, int page,
                                   int ranges, bool raw) -> py::object {
                std::map<std::string, std::string> params{{"cpu", cpu}, {"space", space}, {"raw", raw ? "1" : ""}};
                if (page >= 0)
                    params["page"] = std::to_string(page);
                if (ranges >= 0)
                    params["ranges"] = std::to_string(ranges);
                GSAnalysisQuery query;
                std::string error;
                if (!GSAnalysisQueryFromParams([&params](const std::string& key) { return params[key]; }, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::GsCoverage(self.GetContext(), query));
            }, "Coverage / code-data log of the card CPU per physical page: {available, legend, spaces: [{space, totals, "
               "page_list: [{page, exec, code, read, write, jump, sub, dac, written, code_ranges, data_ranges, "
               "dac_ranges}]}], handlers: {executed, not_executed}, never_written: {rows: [{address, page, offset, pc, "
               "frame, kind}]}, text}; space rom / ram, page one 16 KB page (with sub_entries, raw: its flag bytes)",
               py::arg("cpu") = "", py::arg("space") = "", py::arg("page") = -1, py::arg("ranges") = 16,
               py::arg("raw") = false)
            .def("gs_heatmap", [](Emulator& self, const std::string& cpu, const std::string& channels,
                                  const std::string& recent, int frames, int cells, const std::string& format) -> py::object {
                std::map<std::string, std::string> params{{"cpu", cpu}, {"channels", channels}, {"recent", recent},
                                                          {"format", format}};
                if (frames >= 0)
                    params["frames"] = std::to_string(frames);
                if (cells >= 0)
                    params["cells"] = std::to_string(cells);
                GSAnalysisQuery query;
                std::string error;
                if (!GSAnalysisQueryFromParams([&params](const std::string& key) { return params[key]; }, query, error))
                    throw py::value_error(error);
                return StateNodeToPy(DeviceState::GsHeatmap(self.GetContext(), query));
            }, "The card RAM heat map: {cell_bytes, cells, group, columns, channels: [{name, accesses, hot_cells, max, "
               "data (base64) | rows (hex)}], recent: {frames, channels: [{name, ranges: [{start, end, length, page, "
               "offset}]}]}, text}; channels / recent comma lists of fetch, read, write, dac, sd_dma, zx_dma, all",
               py::arg("cpu") = "", py::arg("channels") = "", py::arg("recent") = "", py::arg("frames") = 50,
               py::arg("cells") = 4096, py::arg("format") = "base64")
            // The GS slot's statistics (gsslotstats.h, gs-debugger N7)
            .def("gs_stats", [](Emulator& self, const std::string& section, uint32_t since, const std::string& cpu) -> py::object {
                GSStatsQuery query;
                query.section = section;
                query.since = since;
                query.cpu = cpu; // "ms": the ZX-MultiSound's GS
                query.waitMs = 500;
                GSStatsReply reply;
                {
                    py::gil_scoped_release release; // a running machine answers from the next frame end
                    reply = GSStatsRead(self.GetContext(), query);
                }
                if (reply.pending)
                    throw std::runtime_error("no frame ended within 500 ms; read again");
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "The GS slot's statistics: the block or one section (card, mailbox, interrupts, cpu, audio, dma, spi, sd, "
               "mp3, flash, rates, errors); since: a baseline from gs_reset_counters; cpu: 'ms' the ZX-MultiSound's GS",
               py::arg("section") = "", py::arg("since") = 0, py::arg("cpu") = "")
            .def("gs_reset_counters", [](Emulator& self, const std::string& cpu) -> py::object {
                GSStatsQuery query;
                query.waitMs = 500;
                query.cpu = cpu;
                GSStatsReply reply;
                {
                    py::gil_scoped_release release;
                    reply = GSStatsResetCounters(self.GetContext(), query);
                }
                if (reply.pending)
                    throw std::runtime_error("no frame ended within 500 ms; read again");
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "A statistics baseline: {baseline, frame}; gs_stats(since=baseline) reads the counters since then; cpu: "
               "'ms' the ZX-MultiSound's GS", py::arg("cpu") = "")
            // The firmware objects through the card's profile (gsfirmwareobjects.h, gs-debugger §8A.9)
            .def("gs_firmware", [](Emulator& self, const std::string& object, const std::string& profile,
                                   const std::string& cpu) -> py::object {
                GSFirmwareObjectsQuery query;
                query.object = object;
                query.profile = profile;
                query.cpu = cpu;
                const GSFirmwareObjectsReply reply = GSFirmwareObjectsRead(self.GetContext(), query);
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "The GS card's firmware objects through its profile: struct instances as rows of fields, variables; "
               "object: one by name; profile: another profile by id; cpu: 'ms' the ZX-MultiSound's GS",
               py::arg("object") = "", py::arg("profile") = "", py::arg("cpu") = "")
            .def("gs_firmware_profiles", [](Emulator& self) -> py::object {
                (void)self;
                return StateNodeToPy(GSFirmwareProfilesState()["profiles"]);
            }, "The GS firmware profiles known: [{id, title, source, matches, commands, structs, instances, ...}]")
            // Device boards (debugger-model widget catalog §4, core DebugBoards): the same data as /debug/boards
            .def("boards", [](Emulator& self) -> py::object {
                return StateNodeToPy(DebugBoards::List(self.GetContext()).body["boards"]);
            }, "The device boards the machine has now: [{id, title, device, cpu, available, actions}]")
            .def("board", [](Emulator& self, const std::string& id, bool values) -> py::object {
                const DebugBoardReply reply = DebugBoards::Read(self.GetContext(), id, values);
                if (reply.status != 200)
                    throw py::key_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "One device board: its layout and values (values=True: {id, available, values})", py::arg("id"),
               py::arg("values") = false)
            .def("board_action", [](Emulator& self, const std::string& id, const std::string& action,
                                    const std::string& arg) -> py::object {
                const DebugBoardReply reply = DebugBoards::Action(self.GetContext(), id, action, arg);
                if (reply.status == 400 || reply.status == 404)
                    throw py::value_error(reply.text);
                if (reply.status != 200)
                    throw std::runtime_error(reply.text);
                return StateNodeToPy(reply.body);
            }, "A board's action: neogs_sd insert <image or folder> / eject (the media manager's slot sd.ngs), "
               "neogs_flash save", py::arg("id"), py::arg("action"), py::arg("arg") = std::string())
            .def("gs_read_data", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                return gs ? gs->getDataToHost() : -1;
            }, "Peek the GS data-to-host byte (IN #B3 value; status bit 7 is not cleared)")
            .def("gs_read_status", [](Emulator& self) -> int {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                return gs ? (gs->getStatusRaw() | 0x7E) : -1;
            }, "Peek the GS status register (IN #BB value)")
            .def("gs_switch_personality", [](Emulator& self, const std::string& personality) -> bool {
                // The card in the GS slot replaced as a slot change, applied by a machine restart (ZX-bus slots,
                // owner decision Q10): the same as slots_gs(). This object then names the old machine; the new one
                // is the selected emulator (emu_get_selected())
                SlotControlRequest request;
                request.verb = "gs";
                request.card = personality;
                request.emulatorId = self.GetId();
                SlotControlReply reply;
                {
                    py::gil_scoped_release release;
                    reply = SlotControl::Execute(request);
                }
                if (!reply.Ok())
                    throw std::runtime_error(reply.message);
                return true;
            }, "Replace the GS-slot card ('z80'/'lle', 'lw'/'lightweight' or 'ngs'/'neogs'): a machine restart; the new "
               "machine is emu_get_selected() (RuntimeError with the reason when refused, e.g. while TTD records)",
               py::arg("personality"))
            .def("gs_dump_module", [](Emulator& self, const std::string& path) -> py::object {
                // Diagnostics: write the last completed COM30..D2 upload
                // (the raw ProTracker module the host streamed) to a file -
                // same data dump_module serves via the WebAPI/MCP
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (!gs) return py::none();

                std::vector<uint8_t> bytes;
                bool playing = false;
                if (!gs->captureModuleUpload(bytes, playing))
                    return py::none();

                std::ofstream out(path, std::ios::binary);
                if (!out) return py::none();
                out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

                py::dict d;
                d["path"] = path;
                d["bytes"] = bytes.size();
                d["playing"] = playing;
                return d;
            }, "Write the last completed COM30..D2 module upload to a file (default 'gs-module-dump.mod')",
               py::arg("path") = "gs-module-dump.mod")

            // GS coprocessor triage: always-on activity counters + opt-in
            // port/DAC event trace - the "is the GS Z80 alive and doing DAC
            // pushes" tool, same data model as CLI 'gsporttrace' / WebAPI /
            // MCP / Lua (see gsporttrace.h).
            .def("gs_counters", [](Emulator& self) -> py::object {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (!gs) return py::none();

                const GSActivityCounters& c = gs->getActivityCounters();
                py::dict d;
                d["cpu_steps"] = c.cpuSteps;
                d["interrupts_accepted"] = c.interruptsAccepted;
                d["interrupt_periods"] = c.interruptPeriods;
                d["interrupts_coalesced"] = c.interruptsCoalesced;
                d["nmis_accepted"] = c.nmisAccepted;
                d["dac_fetches"] = c.dacFetches;
                d["volume_latch_writes"] = c.volumeLatchWrites;
                d["host_commands_received"] = c.hostCommandsReceived;
                d["host_commands_dropped"] = c.hostCommandsDropped;
                d["host_data_written"] = c.hostDataWritten;
                d["host_data_dropped"] = c.hostDataDropped;
                d["host_data_read"] = c.hostDataRead;
                d["last_dac_fetch_gs_cycle"] = c.lastDacFetchGsCycle;
                d["last_dac_fetch_frame"] = c.lastDacFetchFrame;
                d["trace_capturing"] = gs->isPortTraceCapturing();
                d["trace_event_count"] = gs->getPortTraceEventCount();
                d["pc"] = gs->getCPUReg(GSCpuRegister::PC);
                d["halted"] = gs->isCPUHalted();
                return d;
            }, "GS activity counters: CPU steps, interrupts/NMIs accepted + period/coalesce accounting, DAC fetches, volume writes, host mailbox traffic + FIFO drops")
            .def("gs_porttrace_start", [](Emulator& self) {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (gs) gs->startPortTrace();
            }, "Start capturing the GS port/DAC event trace (clears the buffer)")
            .def("gs_porttrace_stop", [](Emulator& self) {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (gs) gs->stopPortTrace();
            }, "Stop capturing the GS port/DAC event trace")
            .def("gs_porttrace_pause", [](Emulator& self) {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (gs) gs->pausePortTrace();
            }, "Pause the GS port/DAC event trace")
            .def("gs_porttrace_resume", [](Emulator& self) {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (gs) gs->resumePortTrace();
            }, "Resume a paused GS port/DAC event trace")
            .def("gs_porttrace_clear", [](Emulator& self) {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (gs) gs->clearPortTrace();
            }, "Clear the GS port/DAC event trace buffer")
            .def("gs_porttrace_events", [](Emulator& self, int count) -> py::object {
                auto* ctx = self.GetContext();
                GeneralSoundCard* gs = ctx && ctx->pSoundManager ? ctx->pSoundManager->getGeneralSound() : nullptr;
                if (!gs) return py::none();

                auto events = gs->getPortTraceLast(static_cast<size_t>(count));
                py::list result;
                for (const auto& e : events)
                {
                    py::dict ev;
                    ev["timestamp"] = e.timestamp;
                    ev["frame"] = e.frameNumber;
                    switch (e.side)
                    {
                        case GSTraceSide::Host: ev["side"] = "host"; break;
                        case GSTraceSide::GsInternal: ev["side"] = "gs"; break;
                        case GSTraceSide::DacFetch: ev["side"] = "dac"; break;
                        case GSTraceSide::Interrupt: ev["side"] = "interrupt"; break;
                        case GSTraceSide::ZxDma: ev["side"] = "zxdma"; break;
                        case GSTraceSide::Idle: ev["side"] = "idle"; break;
                    }
                    ev["direction"] = e.isOut() ? "out" : "in";
                    ev["port"] = e.port;
                    ev["value"] = e.value;
                    ev["pc"] = e.pc;
                    if (e.side == GSTraceSide::DacFetch) ev["channel"] = e.channel;
                    if (e.side == GSTraceSide::ZxDma) { ev["card_address"] = e.cardAddress(); ev["host_t"] = e.hostT(); ev["wait"] = e.waitT(); ev["dropped"] = e.isDropped(); }
                    if (e.side == GSTraceSide::Interrupt) ev["nmi"] = e.isNmi();
                    if (e.side == GSTraceSide::Idle) ev["iterations"] = e.iterations;
                    result.append(ev);
                }
                return result;
            }, "Last N buffered GS trace events (host ports, GS-side ports, DAC fetches, interrupts)", py::arg("count") = 50)

            // Advanced disk operations
            .def("disk_info", [](Emulator& self, int drive) -> py::dict {
                py::dict info;
                auto* ctx = self.GetContext();
                if (!ctx || drive < 0 || drive > 3) return info;
                FDD* fdd = ctx->coreState.diskDrives[drive];
                if (!fdd) return info;
                std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();  // the drive's image may change meanwhile
                DiskImage* disk = snapshot.get();
                if (!disk) return info;
                info["cylinders"] = disk->getCylinders();
                info["sides"] = disk->getSides();
                info["tracks"] = disk->getCylinders() * disk->getSides();
                // Geometry of track 0 side 0 (tracks may differ on non-TR-DOS images)
                auto* track0 = disk->getTrackForCylinderAndSide(0, 0);
                info["sectors_per_track"] = track0 ? static_cast<int>(track0->sectorCount()) : 0;
                info["sector_size"] = (track0 && track0->sectorCount() > 0) ? static_cast<int>(track0->getRawSector(0)->dataSize) : 0;
                info["track_size"] = track0 ? static_cast<int>(track0->rawSize()) : 0;
                return info;
            }, "Get disk geometry info", py::arg("drive"))
            .def("disk_read_sector", [](Emulator& self, int drive, int cyl, int side, int sector) -> py::bytes {
                auto* ctx = self.GetContext();
                if (!ctx || drive < 0 || drive > 3) return py::bytes();
                FDD* fdd = ctx->coreState.diskDrives[drive];
                if (!fdd) return py::bytes();
                std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();  // the drive's image may change meanwhile
                DiskImage* disk = snapshot.get();
                if (!disk) return py::bytes();
                auto* track = disk->getTrackForCylinderAndSide(cyl, side);
                if (!track) return py::bytes();
                auto* sec = track->getSector(static_cast<uint8_t>(sector));  // Sector number = sector + 1
                if (!sec || !sec->hasData) return py::bytes();
                return py::bytes(reinterpret_cast<char*>(sec->data), sec->dataSize);
            }, "Read sector data (128..1024 bytes depending on the sector's ID field)", py::arg("drive"), py::arg("cyl"), py::arg("side"), py::arg("sector"))
            .def("disk_write_sector", [](Emulator& self, int drive, int cyl, int side, int sector, const py::bytes& data,
                                         uint32_t offset) {
                if (drive < 0 || drive > 3)
                    throw py::value_error("bad drive (0-3)");
                const std::string text = data;
                const std::vector<uint8_t> bytes(text.begin(), text.end());
                const SectorWrite::Result result = SectorWrite::Write(&self, static_cast<uint8_t>(drive), cyl, side,
                                                                      sector + 1, offset, bytes, "python");
                if (result.busy)
                    throw std::runtime_error(result.error);
                if (!result.ok)
                    throw py::value_error(result.error);
            }, "Write bytes into a sector's data field (SectorWrite: data CRC follows, the image counts as modified, a TTD "
               "tool edit). sector is 0-based as in disk_read_sector (ID - 1). ValueError when refused (empty drive, "
               "write-protected, no such sector, past the data field), RuntimeError when no coherent moment came",
               py::arg("drive"), py::arg("cyl"), py::arg("side"), py::arg("sector"), py::arg("data"), py::arg("offset") = 0)
            .def("disk_read_sector_hex", [](Emulator& self, int drive, int track, int sector) -> std::string {
                auto* ctx = self.GetContext();
                if (!ctx || drive < 0 || drive > 3) return "";
                FDD* fdd = ctx->coreState.diskDrives[drive];
                if (!fdd) return "";
                std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();  // the drive's image may change meanwhile
                DiskImage* disk = snapshot.get();
                if (!disk) return "";
                return disk->DumpSectorHex(track, sector);
            }, "Read sector as hex dump", py::arg("drive"), py::arg("track"), py::arg("sector"))
            
            // Debug mode control
            .def("debugmode", [](Emulator& self, bool enable) -> bool {
                FeatureManager* fm = self.GetFeatureManager();
                return fm ? fm->setFeature("debugmode", enable) : false;
            }, "Enable/disable debug mode", py::arg("enable"))
            .def("is_debugmode", [](Emulator& self) -> bool {
                FeatureManager* fm = self.GetFeatureManager();
                return fm ? fm->isEnabled("debugmode") : false;
            }, "Check if debug mode is enabled")
            
            // Memory access counters - uses memory->GetAccessTracker() API
            .def("memcounters", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) {
                    result["error"] = "Memory not available";
                    return result;
                }
                Memory* memory = ctx->pMemory;
                MemoryAccessTracker& tracker = memory->GetAccessTracker();
                
                // Sum Z80 banks
                uint64_t totalReads = 0;
                uint64_t totalWrites = 0;
                uint64_t totalExecutes = 0;
                
                py::list banks;
                for (int bank = 0; bank < 4; bank++) {
                    uint64_t reads = tracker.GetZ80BankReadAccessCount(bank);
                    uint64_t writes = tracker.GetZ80BankWriteAccessCount(bank);
                    uint64_t executes = tracker.GetZ80BankExecuteAccessCount(bank);
                    
                    totalReads += reads;
                    totalWrites += writes;
                    totalExecutes += executes;
                    
                    py::dict bankInfo;
                    bankInfo["bank"] = bank;
                    bankInfo["reads"] = reads;
                    bankInfo["writes"] = writes;
                    bankInfo["executes"] = executes;
                    bankInfo["total"] = reads + writes + executes;
                    banks.append(bankInfo);
                }
                
                result["total_reads"] = totalReads;
                result["total_writes"] = totalWrites;
                result["total_executes"] = totalExecutes;
                result["total_accesses"] = totalReads + totalWrites + totalExecutes;
                result["banks"] = banks;
                return result;
            }, "Get memory access counters")
            .def("memcounters_reset", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (ctx && ctx->pMemory) {
                    ctx->pMemory->GetAccessTracker().ResetCounters();
                }
            }, "Reset memory access counters")
            
            // Call trace
            .def("calltrace", [](Emulator& self, int limit, const std::string& cpu) -> py::list {
                PythonMainOnly(self, cpu, "the call trace");
                py::list result;
                FeatureManager* fm = self.GetFeatureManager();
                bool enabled = fm ? fm->isEnabled("calltrace") : false;
                // TODO: Add actual call trace entries when CallTraceManager exposes API
                return result;
            }, "Get call trace entries (requires calltrace feature); the main CPU's only (a card CPU: ValueError "
               "not_supported)", py::arg("limit") = 50, py::arg("cpu") = "")
            .def("is_calltrace", [](Emulator& self) -> bool {
                FeatureManager* fm = self.GetFeatureManager();
                return fm ? fm->isEnabled("calltrace") : false;
            }, "Check if call trace is enabled")
            
            // Opcode profiler
            .def("profiler_start", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return false;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return false;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return false;
                FeatureManager* fm = self.GetFeatureManager();
                if (fm) fm->setFeature(Features::kOpcodeProfiler, true);
                z80->UpdateFeatureCache();  // the feature reaches the CPU's hot path (as POST /profiler/opcode/start)
                profiler->Start();
                return true;
            }, "Start opcode profiler session (enables feature, clears data)")
            .def("profiler_stop", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return false;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return false;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return false;
                profiler->Stop();
                return true;
            }, "Stop opcode profiler session")
            .def("profiler_clear", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (profiler) profiler->Clear();
            }, "Clear profiler data")
            .def("profiler_status", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return result;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return result;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return result;
                FeatureManager* fm = self.GetFeatureManager();
                auto status = profiler->GetStatus();
                result["feature_enabled"] = fm ? fm->isEnabled(Features::kOpcodeProfiler) : false;
                result["capturing"] = status.capturing;
                result["total_executions"] = status.totalExecutions;
                result["trace_size"] = status.traceSize;
                result["trace_capacity"] = status.traceCapacity;
                return result;
            }, "Get profiler status")
            .def("profiler_counters", [](Emulator& self, size_t limit) -> py::list {
                py::list result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return result;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return result;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return result;
                auto counters = profiler->GetTopOpcodes(limit);
                for (const auto& counter : counters) {
                    py::dict entry;
                    entry["prefix"] = counter.prefix;
                    entry["opcode"] = counter.opcode;
                    entry["count"] = counter.count;
                    entry["mnemonic"] = counter.mnemonic;
                    result.append(entry);
                }
                return result;
            }, "Get top opcodes by execution count", py::arg("limit") = 100)
            .def("profiler_trace", [](Emulator& self, size_t count) -> py::list {
                py::list result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return result;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return result;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return result;
                auto trace = profiler->GetRecentTrace(count);
                for (const auto& entry : trace) {
                    py::dict item;
                    item["pc"] = entry.pc;
                    item["prefix"] = entry.prefix;
                    item["opcode"] = entry.opcode;
                    item["flags"] = entry.flags;
                    item["a"] = entry.a;
                    item["frame"] = entry.frame;
                    item["tstate"] = entry.tState;
                    result.append(item);
                }
                return result;
            }, "Get recent execution trace", py::arg("count") = 100)
            .def("profiler_pause", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return false;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return false;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return false;
                profiler->Pause();
                return true;
            }, "Pause opcode profiler (retain data)")
            .def("profiler_resume", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return false;
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return false;
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return false;
                profiler->Resume();
                return true;
            }, "Resume paused opcode profiler")
            .def("profiler_opcode_session_state", [](Emulator& self) -> std::string {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pCore) return "unavailable";
                Z80* z80 = ctx->pCore->GetZ80();
                if (!z80) return "unavailable";
                OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                if (!profiler) return "unavailable";
                switch (profiler->GetSessionState()) {
                    case ProfilerSessionState::Stopped: return "stopped";
                    case ProfilerSessionState::Capturing: return "capturing";
                    case ProfilerSessionState::Paused: return "paused";
                    default: return "unknown";
                }
            }, "Get opcode profiler session state")
            
            // Memory profiler session control
            .def("memory_profiler_start", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                auto* tracker = &ctx->pMemory->GetAccessTracker();
                FeatureManager* fm = self.GetFeatureManager();
                if (fm) {
                    fm->setFeature("debugmode", true);
                    fm->setFeature("memorytracking", true);
                    tracker->UpdateFeatureCache();
                }
                tracker->StartMemorySession();
                return true;
            }, "Start memory profiler session (enables features, clears data)")
            .def("memory_profiler_pause", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().PauseMemorySession();
                return true;
            }, "Pause memory profiler (retain data)")
            .def("memory_profiler_resume", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().ResumeMemorySession();
                return true;
            }, "Resume paused memory profiler")
            .def("memory_profiler_stop", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().StopMemorySession();
                return true;
            }, "Stop memory profiler (retain data)")
            .def("memory_profiler_clear", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return;
                ctx->pMemory->GetAccessTracker().ClearMemoryData();
            }, "Clear memory profiler data")
            .def("memory_profiler_status", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return result;
                auto& tracker = ctx->pMemory->GetAccessTracker();
                FeatureManager* fm = self.GetFeatureManager();
                result["feature_enabled"] = fm ? fm->isEnabled("memorytracking") : false;
                result["capturing"] = tracker.IsMemoryCapturing();
                switch (tracker.GetMemorySessionState()) {
                    case ProfilerSessionState::Stopped: result["session_state"] = "stopped"; break;
                    case ProfilerSessionState::Capturing: result["session_state"] = "capturing"; break;
                    case ProfilerSessionState::Paused: result["session_state"] = "paused"; break;
                    default: result["session_state"] = "unknown"; break;
                }
                return result;
            }, "Get memory profiler status")
            
            // Calltrace profiler session control
            .def("calltrace_profiler_start", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                auto* tracker = &ctx->pMemory->GetAccessTracker();
                FeatureManager* fm = self.GetFeatureManager();
                if (fm) {
                    fm->setFeature("debugmode", true);
                    fm->setFeature("calltrace", true);
                    tracker->UpdateFeatureCache();
                }
                tracker->StartCalltraceSession();
                return true;
            }, "Start calltrace profiler session (enables features, clears data)")
            .def("calltrace_profiler_pause", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().PauseCalltraceSession();
                return true;
            }, "Pause calltrace profiler (retain data)")
            .def("calltrace_profiler_resume", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().ResumeCalltraceSession();
                return true;
            }, "Resume paused calltrace profiler")
            .def("calltrace_profiler_stop", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return false;
                ctx->pMemory->GetAccessTracker().StopCalltraceSession();
                return true;
            }, "Stop calltrace profiler (retain data)")
            .def("calltrace_profiler_clear", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return;
                ctx->pMemory->GetAccessTracker().ClearCalltraceData();
            }, "Clear calltrace profiler data")
            .def("calltrace_profiler_status", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pMemory) return result;
                auto& tracker = ctx->pMemory->GetAccessTracker();
                FeatureManager* fm = self.GetFeatureManager();
                result["feature_enabled"] = fm ? fm->isEnabled("calltrace") : false;
                result["capturing"] = tracker.IsCalltraceCapturing();
                switch (tracker.GetCalltraceSessionState()) {
                    case ProfilerSessionState::Stopped: result["session_state"] = "stopped"; break;
                    case ProfilerSessionState::Capturing: result["session_state"] = "capturing"; break;
                    case ProfilerSessionState::Paused: result["session_state"] = "paused"; break;
                    default: result["session_state"] = "unknown"; break;
                }
                auto* buffer = tracker.GetCallTraceBuffer();
                if (buffer) {
                    result["entry_count"] = buffer->GetCount();
                    result["capacity"] = buffer->GetCapacity();
                }
                return result;
            }, "Get calltrace profiler status")
            
            // Unified profiler control (all profilers at once)
            .def("profilers_start_all", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx) return false;
                FeatureManager* fm = self.GetFeatureManager();
                
                // Enable all profiler features
                if (fm) {
                    fm->setFeature("debugmode", true);
                    fm->setFeature("memorytracking", true);
                    fm->setFeature("calltrace", true);
                    fm->setFeature(Features::kOpcodeProfiler, true);
                }
                
                // Start memory and calltrace profilers
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    tracker.UpdateFeatureCache();
                    tracker.StartMemorySession();
                    tracker.StartCalltraceSession();
                }
                
                // Start opcode profiler
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        z80->UpdateFeatureCache();
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) profiler->Start();
                    }
                }
                return true;
            }, "Start all profilers (opcode, memory, calltrace)")
            .def("profilers_pause_all", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx) return false;
                
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    tracker.PauseMemorySession();
                    tracker.PauseCalltraceSession();
                }
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) profiler->Pause();
                    }
                }
                return true;
            }, "Pause all profilers")
            .def("profilers_resume_all", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx) return false;
                
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    tracker.ResumeMemorySession();
                    tracker.ResumeCalltraceSession();
                }
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) profiler->Resume();
                    }
                }
                return true;
            }, "Resume all profilers")
            .def("profilers_stop_all", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx) return false;
                
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    tracker.StopMemorySession();
                    tracker.StopCalltraceSession();
                }
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) profiler->Stop();
                    }
                }
                return true;
            }, "Stop all profilers")
            .def("profilers_clear_all", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (!ctx) return;
                
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    tracker.ClearMemoryData();
                    tracker.ClearCalltraceData();
                }
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) profiler->Clear();
                    }
                }
            }, "Clear all profiler data")
            .def("profilers_status_all", [](Emulator& self) -> py::dict {
                py::dict result;
                auto* ctx = self.GetContext();
                if (!ctx) return result;
                
                // Memory profiler status
                py::dict memStatus;
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    FeatureManager* fm = self.GetFeatureManager();
                    memStatus["feature_enabled"] = fm ? fm->isEnabled("memorytracking") : false;
                    memStatus["capturing"] = tracker.IsMemoryCapturing();
                    switch (tracker.GetMemorySessionState()) {
                        case ProfilerSessionState::Stopped: memStatus["session_state"] = "stopped"; break;
                        case ProfilerSessionState::Capturing: memStatus["session_state"] = "capturing"; break;
                        case ProfilerSessionState::Paused: memStatus["session_state"] = "paused"; break;
                        default: memStatus["session_state"] = "unknown"; break;
                    }
                }
                result["memory"] = memStatus;
                
                // Calltrace profiler status
                py::dict ctStatus;
                if (ctx->pMemory) {
                    auto& tracker = ctx->pMemory->GetAccessTracker();
                    FeatureManager* fm = self.GetFeatureManager();
                    ctStatus["feature_enabled"] = fm ? fm->isEnabled("calltrace") : false;
                    ctStatus["capturing"] = tracker.IsCalltraceCapturing();
                    switch (tracker.GetCalltraceSessionState()) {
                        case ProfilerSessionState::Stopped: ctStatus["session_state"] = "stopped"; break;
                        case ProfilerSessionState::Capturing: ctStatus["session_state"] = "capturing"; break;
                        case ProfilerSessionState::Paused: ctStatus["session_state"] = "paused"; break;
                        default: ctStatus["session_state"] = "unknown"; break;
                    }
                    auto* buffer = tracker.GetCallTraceBuffer();
                    if (buffer) {
                        ctStatus["entry_count"] = buffer->GetCount();
                    }
                }
                result["calltrace"] = ctStatus;
                
                // Opcode profiler status
                py::dict opStatus;
                if (ctx->pCore) {
                    Z80* z80 = ctx->pCore->GetZ80();
                    if (z80) {
                        OpcodeProfiler* profiler = z80->GetOpcodeProfiler();
                        if (profiler) {
                            FeatureManager* fm = self.GetFeatureManager();
                            auto status = profiler->GetStatus();
                            opStatus["feature_enabled"] = fm ? fm->isEnabled(Features::kOpcodeProfiler) : false;
                            opStatus["capturing"] = status.capturing;
                            opStatus["total_executions"] = status.totalExecutions;
                            switch (profiler->GetSessionState()) {
                                case ProfilerSessionState::Stopped: opStatus["session_state"] = "stopped"; break;
                                case ProfilerSessionState::Capturing: opStatus["session_state"] = "capturing"; break;
                                case ProfilerSessionState::Paused: opStatus["session_state"] = "paused"; break;
                                default: opStatus["session_state"] = "unknown"; break;
                            }
                        }
                    }
                }
                result["opcode"] = opStatus;
                
                return result;
            }, "Get status of all profilers")
            
            .def("key_route", [](Emulator& self, const std::string& route) -> std::string {
                Keyboard* keyboard = self.GetContext()->pKeyboard;
                if (!keyboard)
                    throw py::value_error("no keyboard");
                std::string error;
                if (!route.empty() && !keyboard->RequestHostRoute(route, error))
                    throw py::value_error(error);
                return Keyboard::HostRouteName(keyboard->EffectiveHostRoute());
            }, py::arg("route") = "", "Where host and injected keys go: route='auto'|'matrix'|'ps2'|'both' (the ZX matrix, the PS/2 controller of a ZX-Evo / ATM Turbo 2+, both); empty = query. Returns the route in force")
            .def("keyboard_controller", [](Emulator& self) -> std::string {
                Keyboard* keyboard = self.GetContext() ? self.GetContext()->pKeyboard : nullptr;
                return keyboard && keyboard->HasPs2Sink() ? keyboard->GetPs2Sink()->ControllerName() : std::string();
            }, "The PS/2 / XT keyboard controller's name ('PROFI-XT firmware 1.27', ...); '' when there is none or it has no name")
            .def("key_tap", [](Emulator& self, const std::string& keyName, uint16_t holdFrames, uint16_t count, uint16_t gapFrames) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                std::vector<std::string> chord;
                std::string error;
                if (!DebugKeyboardManager::ParseKeyChord(keyName, chord, error)) return false;  // not a silent no-op
                if (count < 1 || count > DebugKeyboardManager::MAX_TAP_COUNT) return false;
                if (chord.size() == 1)
                    ctx->pDebugManager->GetKeyboardManager()->TapKeyRepeated(chord.front(), holdFrames, count, gapFrames);
                else
                    ctx->pDebugManager->GetKeyboardManager()->TapComboRepeated(chord, holdFrames, count, gapFrames);
                return true;
            }, "Tap a key, or keys held together joined with '+' ('w+o'): press, hold, release; count taps in a row "
               "(1..100), gap_frames to wait after each release "
               "(repeats of one key always wait 5 released frames for the ROM)",
               py::arg("key"), py::arg("frames") = 2, py::arg("count") = 1, py::arg("gap_frames") = 0)
            .def("key_press", [](Emulator& self, const std::string& keyName) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                std::vector<std::string> chord;
                std::string error;
                if (!DebugKeyboardManager::ParseKeyChord(keyName, chord, error)) return false;  // not a silent no-op
                if (chord.size() == 1)
                    ctx->pDebugManager->GetKeyboardManager()->PressKey(chord.front());
                else
                    ctx->pDebugManager->GetKeyboardManager()->PressCombo(chord);
                return true;
            }, "Press and hold a key, or keys together joined with '+' ('w+o')", py::arg("key"))
            .def("key_release", [](Emulator& self, const std::string& keyName) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                std::vector<std::string> chord;
                std::string error;
                if (!DebugKeyboardManager::ParseKeyChord(keyName, chord, error)) return false;  // not a silent no-op
                if (chord.size() == 1)
                    ctx->pDebugManager->GetKeyboardManager()->ReleaseKey(chord.front());
                else
                    ctx->pDebugManager->GetKeyboardManager()->ReleaseCombo(chord);
                return true;
            }, "Release a held key or chord ('w+o')", py::arg("key"))
            .def("key_set", [](Emulator& self, const std::vector<std::string>& keyNames) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                std::string error;
                return ctx->pDebugManager->GetKeyboardManager()->SetHeldKeys(keyNames, error) ==
                       DebugKeyboardManager::SetHeldKeysStatus::Ok;
            }, "Set the complete held-key state in one call: these keys held (an item may be a chord 'caps+1'), every "
               "other injected key released; [] releases all. False (nothing changed) for an unknown name or while a "
               "replay drives the input", py::arg("keys"))
            .def("key_combo", [](Emulator& self, const std::vector<std::string>& keyNames, uint16_t holdFrames) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                ctx->pDebugManager->GetKeyboardManager()->TapCombo(keyNames, holdFrames);
                return true;
            }, "Tap multiple keys simultaneously", py::arg("keys"), py::arg("frames") = 2)
            .def("key_schedule", [](Emulator& self, const std::string& schedule) -> std::string {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return "no keyboard manager";
                return ctx->pDebugManager->GetKeyboardManager()->QueueSchedule({schedule});
            }, "Queue timed keys the frames that run next play: '10:p*20, 40:o*30' (p pressed after 10 frames, held "
               "20). Gates wait for the machine: 'if(W(#8000)==3), 0:space*4' (a frame-end condition), 'bp(3)#5, 2:space' (5 "
               "more hits of breakpoint 3); the items after a gate count from it. '' when queued, else what is wrong "
               "(nothing queued)", py::arg("schedule"))
            .def("key_macro", [](Emulator& self, const std::string& macroName) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                return ctx->pDebugManager->GetKeyboardManager()->ExecuteNamedSequence(macroName);
            }, "Execute predefined macro (e_mode, format, cat, etc.)", py::arg("name"))
            .def("key_type", [](Emulator& self, const std::string& text, uint16_t charDelayFrames) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                // false: a character no key types, nothing typed
                return ctx->pDebugManager->GetKeyboardManager()->TypeText(text, charDelayFrames).empty();
            }, "Type text with auto modifier handling (False: a character no key types, nothing typed)", py::arg("text"), py::arg("delay_frames") = 2)
            .def("key_trdos_command", [](Emulator& self, const std::string& keyword, const std::string& argument) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                ctx->pDebugManager->GetKeyboardManager()->TypeTRDOSCommand(keyword, argument);
                return true;
            }, "Type TR-DOS command with argument", py::arg("keyword"), py::arg("argument") = "")
            .def("key_release_all", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (ctx && ctx->pDebugManager->GetKeyboardManager())
                    return ctx->pDebugManager->GetKeyboardManager()->ReleaseAllKeys();
                return false;
            }, "Release all currently pressed keys and drop a queued key sequence: True when one was dropped")
            .def("key_is_running", [](Emulator& self) -> bool {
                auto* ctx = self.GetContext();
                if (!ctx || !ctx->pDebugManager->GetKeyboardManager()) return false;
                return ctx->pDebugManager->GetKeyboardManager()->IsSequenceRunning();
            }, "Check if a key sequence is currently running")
            .def("key_abort", [](Emulator& self) {
                auto* ctx = self.GetContext();
                if (ctx && ctx->pDebugManager->GetKeyboardManager()) {
                    ctx->pDebugManager->GetKeyboardManager()->AbortSequence();
                }
            }, "Abort current key sequence")
            .def("key_list", []() -> py::list {
                py::list keys;
                auto names = DebugKeyboardManager::GetAllKeyNames();
                for (const auto& name : names) {
                    keys.append(name);
                }
                return keys;
            }, "List all recognized key names")

            // -----------------------------------------------------------------
            // Kempston Mouse injection (automation-interfaces §4.6)
            // Errors raise: ValueError for bad arguments, RuntimeError for
            // TTD replay / missing device. Success returns the state dict.
            // -----------------------------------------------------------------
            .def("mouse_move", [](Emulator& self, int dx, int dy) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.Move(dx, dy));
            }, "Move the mouse by dx,dy emulated pixels (+x right, +y up; -127..127)", py::arg("dx"), py::arg("dy"))
            .def("mouse_glide", [](Emulator& self, int dx, int dy) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.Glide(dx, dy));
            }, "Long move (-4096..4096) in steps the program follows, one per frame; input sent meanwhile queues",
               py::arg("dx"), py::arg("dy"))
            .def("mouse_devices", [](Emulator& self) -> py::list {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                py::list devices;
                for (const MouseDeviceStatus& device : mgr.GetState().devices)
                    devices.append(MouseDeviceDict(device));
                return devices;
            }, "The machine's mouse devices (kempston, sprinter, evo-ps2, amx)")
            .def("mouse_busy", [](Emulator& self) -> bool {
                return MouseManagerOrThrow(self).IsBusy();
            }, "True while a glide (and the input queued behind it) is in progress")
            .def("mouse_press", [](Emulator& self, const std::string& button) -> py::dict {
                MouseButton resolved = MouseButtonOrThrow(button);
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.PressButton(resolved));
            }, "Press and hold a mouse button (left|right|middle, or l|r|m)", py::arg("button"))
            .def("mouse_release", [](Emulator& self, const std::string& button) -> py::dict {
                MouseButton resolved = MouseButtonOrThrow(button);
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.ReleaseButton(resolved));
            }, "Release a mouse button", py::arg("button"))
            .def("mouse_click", [](Emulator& self, const std::string& button, int64_t frames) -> py::dict {
                MouseButton resolved = MouseButtonOrThrow(button);
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                if (frames < 0 || frames > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()))
                    throw py::value_error("frames=" + std::to_string(frames) + " out of range 1.." +
                                          std::to_string(DebugMouseManager::MAX_CLICK_FRAMES));
                return MouseResultOrThrow(mgr, mgr.Click(resolved, static_cast<uint32_t>(frames)));
            }, "Press a mouse button, hold for frames, release", py::arg("button"),
               py::arg("frames") = static_cast<int64_t>(DebugMouseManager::DEFAULT_CLICK_FRAMES))
            .def("mouse_buttons", [](Emulator& self, const std::vector<std::string>& pressed) -> py::dict {
                uint8_t bits = 0;
                for (const auto& name : pressed)
                    bits |= static_cast<uint8_t>(MouseButtonOrThrow(name));
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.SetPressedButtons(bits));
            }, "Set exactly which mouse buttons are pressed ([] = none)", py::arg("pressed"))
            .def("mouse_wheel", [](Emulator& self, int steps) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.Wheel(steps));
            }, "Scroll the mouse wheel by steps (-7..7, + = away from user)", py::arg("steps"))
            .def("mouse_release_all", [](Emulator& self) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.ReleaseAllButtons());
            }, "Release all mouse buttons and cancel a pending click")
            .def("mouse_set_counters", [](Emulator& self, int x, int y) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                return MouseResultOrThrow(mgr, mgr.SetCounters(x, y));
            }, "Debug: write raw mouse X/Y counters (0..255)", py::arg("x"), py::arg("y"))
            .def("mouse_status", [](Emulator& self, const std::string& device) -> py::dict {
                DebugMouseManager& mgr = MouseManagerOrThrow(self);
                if (const MouseInjectResult check = mgr.CheckDevice(device); !check.ok())
                    throw py::value_error(check.message);
                MouseStateSnapshot state = mgr.GetState(device);
                if (!state.available)
                    throw std::runtime_error("Mouse device not available");
                py::dict d = MouseStateDict(state);
                // Routing mirrors GET /mouse/status: `present` alone cannot distinguish
                // "not fitted" from "fitted but shadowed" (mouse design Q4 / gap D-1)
                EmulatorContext* context = self.GetContext();
                if (context && context->pPortDecoder)
                {
                    bool decoded = false;
                    std::string note;
                    context->pPortDecoder->GetMouseRoutingState(decoded, note);
                    py::dict routing;
                    routing["ports_decoded"] = decoded;
                    routing["note"] = note;
                    d["routing"] = routing;
                }
                return d;
            }, "Get mouse counters, buttons, wheel, port values, port routing and the machine's mouse device",
               py::arg("device") = std::string())
            .def("mouse_click_pending", [](Emulator& self) -> bool {
                return MouseManagerOrThrow(self).IsClickPending();
            }, "True while a timed mouse click is still holding its button")
            .def("mouse_button_names", [](Emulator&) -> std::vector<std::string> {
                return DebugMouseManager::GetAllButtonNames();
            }, "List mouse button names")

            // -----------------------------------------------------------------
            // Kempston joystick injection (joystick TDD §5). Same contract as the mouse:
            // errors raise (ValueError for bad arguments, RuntimeError for TTD replay /
            // missing device), success returns the state dict (same keys as GET /joystick).
            // -----------------------------------------------------------------
            .def("joystick_press", [](Emulator& self, const py::object& buttons) -> py::dict {
                const std::string names = JoystickNamesOrThrow(buttons);
                DebugJoystickManager& mgr = JoystickManagerOrThrow(self);
                return JoystickResultOrThrow(mgr, mgr.Press(names));
            }, "Press and hold joystick buttons (up|down|left|right|fire|b5..b7; 'up+fire' or a list)", py::arg("buttons"))
            .def("joystick_release", [](Emulator& self, const py::object& buttons) -> py::dict {
                const std::string names = JoystickNamesOrThrow(buttons);
                DebugJoystickManager& mgr = JoystickManagerOrThrow(self);
                return JoystickResultOrThrow(mgr, mgr.Release(names));
            }, "Release joystick buttons", py::arg("buttons"))
            .def("joystick_set", [](Emulator& self, const py::object& state) -> py::dict {
                DebugJoystickManager& mgr = JoystickManagerOrThrow(self);
                if (py::isinstance<py::int_>(state))
                    return JoystickResultOrThrow(mgr, mgr.SetStateChecked(JoystickIntOrThrow(state, "state")));
                const std::string names = JoystickNamesOrThrow(state);
                if (names.empty())
                    return JoystickResultOrThrow(mgr, mgr.ReleaseAll());
                return JoystickResultOrThrow(mgr, mgr.SetNames(names));
            }, "Set exactly the held joystick buttons: a byte 0..255 or a list / string of names ([] = none)",
               py::arg("state"))
            .def("joystick_tap", [](Emulator& self, const py::object& buttons, const py::object& frames) -> py::dict {
                const std::string names = JoystickNamesOrThrow(buttons);
                const long long count = frames.is_none() ? static_cast<long long>(DebugJoystickManager::DEFAULT_TAP_FRAMES)
                                                         : JoystickIntOrThrow(frames, "frames");
                DebugJoystickManager& mgr = JoystickManagerOrThrow(self);
                return JoystickResultOrThrow(mgr, mgr.TapChecked(names, count));
            }, "Press joystick buttons, hold for frames (default 2), release", py::arg("buttons"),
               py::arg("frames") = py::none())
            .def("joystick_state", [](Emulator& self) -> py::dict {
                DebugJoystickManager& mgr = JoystickManagerOrThrow(self);
                const JoystickStateSnapshot state = mgr.GetState();
                if (!state.available)
                    throw std::runtime_error("Joystick device not available");
                return JoystickStateDict(state);
            }, "Get the joystick byte, held buttons, the IN #1F value, wiring, host keys and a pending tap")
            .def("joystick_tap_pending", [](Emulator& self) -> bool {
                return JoystickManagerOrThrow(self).IsTapPending();
            }, "True while a timed joystick tap is still holding its buttons")
            .def("joystick_button_names", [](Emulator&) -> std::vector<std::string> {
                return DebugJoystickManager::GetAllButtonNames();
            }, "List joystick button names")

            // -----------------------------------------------------------------
            // TTD (Time-Travel Debug) bindings — Phase 2 surface
            // -----------------------------------------------------------------

            // Session status — returns a dict mirroring the WebAPI shape
            .def("ttd_status", [](Emulator& self) -> py::object {
                return StateNodeToPy(TtdRunPy(self, "status").body);
            }, "Session status: the same fields as GET /ttd/status")

            .def("ttd_file_info", [](Emulator& /*self*/, const std::string& path) -> py::object {
                const ttd::TTDReply reply = ttd::TTDControl(nullptr).Execute({"file-info", {{"path", path}}});
                StateNode value = reply.body;
                if (!reply.Ok() && !value.find("error"))
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Describe a .ttd file without loading it: header, sections and the recorded machine "
               "(model, ROM signature, General Sound card, devices)", py::arg("path"))

            // journal=True also records the write journal; without it the
            // ttd_set_journal_enabled choice stands (off by default, D40)
            .def("ttd_start", [](Emulator& self, py::object journalObj, py::object blackBoxObj, py::object minutesObj) -> bool {
                std::map<std::string, std::string> options;
                if (!journalObj.is_none())
                    options["journal"] = journalObj.cast<bool>() ? "true" : "false";
                if (!blackBoxObj.is_none())
                    options["black_box"] = blackBoxObj.cast<bool>() ? "true" : "false";
                if (!minutesObj.is_none())
                    options["minutes"] = std::to_string(minutesObj.cast<uint32_t>());
                const ttd::TTDReply reply = TtdRunPy(self, "start", options);
                return reply.Ok() && (reply.body.find("started")->b || reply.body.find("already_active")->b);
            }, "Start TTD recording (journal=True also records the write journal; black_box=True records as the "
               "black box: the last `minutes`, default 5, turbo and host speed stay free)",
               py::arg("journal") = py::none(), py::arg("black_box") = py::none(), py::arg("minutes") = py::none())

            .def("ttd_set_history_limit", [](Emulator& self, py::object framesObj, py::object bytesObj) -> py::tuple {
                std::map<std::string, std::string> options;
                if (!framesObj.is_none())
                    options["frames"] = std::to_string(framesObj.cast<uint64_t>());
                if (!bytesObj.is_none())
                    options["bytes"] = std::to_string(bytesObj.cast<uint64_t>());
                const StateNode& body = TtdBodyOrThrow(TtdRunPy(self, "history-limit", options));
                return py::make_tuple(static_cast<uint64_t>(body.find("history_limit_frames")->i),
                                      static_cast<uint64_t>(body.find("history_limit_bytes")->i));
            }, "Bound the TTD history: while recording, the oldest frames are released beyond `frames` checkpoints "
               "or `bytes` of checkpoint data (0 = no limit, None keeps the current value). Returns (frames, bytes) in force",
               py::arg("frames") = py::none(), py::arg("bytes") = py::none())

            .def("ttd_set_journal_enabled", [](Emulator& self, bool enabled) {
                TtdBodyOrThrow(TtdRunPy(self, "journal", {{"enabled", enabled ? "true" : "false"}}));
            }, "Switch the write journal at any moment, also while recording: a journal segment starts or ends there",
               py::arg("enabled"))

            .def("ttd_get_journal_enabled", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "journal");
                return reply.Ok() && reply.body.find("write_journal_setting")->b;
            }, "Whether the write journal is recorded (off by default)")

            .def("ttd_cancel_journal_build", [](Emulator& self) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "journal-build-cancel", {});
                if (!reply.Ok())
                    throw std::runtime_error(reply.message);
                return StateNodeToPy(reply.body);
            }, "Stop a write-journal build that runs (from another thread): {cancelled}")
            .def("ttd_build_journal", [](Emulator& self, py::object fromObj, py::object toObj) -> py::object {
                std::map<std::string, std::string> options;
                if (!fromObj.is_none())
                    options["from_frame"] = std::to_string(fromObj.cast<uint64_t>());
                if (!toObj.is_none())
                    options["to_frame"] = std::to_string(toObj.cast<uint64_t>());
                const ttd::TTDReply reply = TtdRunPy(self, "journal-build", options);
                // A build that ran and failed answers with its counts; a refusal raises
                if (!reply.Ok() && !reply.body.find("frames_built"))
                    throw std::runtime_error(reply.message);
                StateNode value = reply.body;
                if (reply.Ok())
                    value["error"] = StateNode();
                return StateNodeToPy(value);
            }, "Build the write journal for frames from_frame..to_frame (default: the whole session) by replaying "
               "them, about 2-4 ms per frame; not while recording",
               py::arg("from_frame") = py::none(), py::arg("to_frame") = py::none())

            .def("ttd_stop", [](Emulator& self) { (void)TtdRunPy(self, "stop"); }, "Stop TTD recording (history retained)")

            .def("ttd_invalidate", [](Emulator& self, const std::string& reason) {
                const ttd::TTDReply reply = TtdRunPy(self, "invalidate", {{"reason", reason}});
                if (reply.error == ttd::TTDControlError::Conflict)
                    throw std::runtime_error(reply.message);  // recording: stop it first
            }, "Drop all TTD history (RuntimeError while recording)", py::arg("reason") = "python invalidate")

            .def("ttd_seek", [](Emulator& self, uint64_t frame, std::optional<uint32_t> tInFrame) -> py::object {
                // Without a T-state: the frame's end (D13)
                std::map<std::string, std::string> options{{"frame", std::to_string(frame)}};
                if (tInFrame)
                    options["tinframe"] = std::to_string(*tInFrame);
                return TtdSeekPy(TtdRunPy(self, "seek", options));
            }, "Seek to a point in the timeline (the machine stays paused there; ttd_resume continues). "
               "Without tinframe it lands at the frame's end (D13)",
               py::arg("frame"), py::arg("tinframe") = py::none())

            .def("ttd_step_back", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "step-back");
                return reply.Ok() && reply.body.find("stepped")->b;
            }, "Step back one frame")

            .def("ttd_step_forward", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "step-forward");
                return reply.Ok() && reply.body.find("stepped")->b;
            }, "Step forward one frame")

            .def("ttd_resume", [](Emulator& self, py::object frameObj, uint32_t tInFrame) -> bool {
                // No frame: resume exactly where the machine stands
                std::map<std::string, std::string> options;
                if (!frameObj.is_none())
                {
                    options["frame"] = std::to_string(frameObj.cast<uint64_t>());
                    options["tinframe"] = std::to_string(tInFrame);
                }
                const ttd::TTDReply reply = TtdRunPy(self, "resume", options);
                return reply.Ok() && reply.body.find("resumed")->b;
            }, "Resume recording from current or specified point (the machine runs again)",
               py::arg("frame") = py::none(), py::arg("tinframe") = 0)

            .def("ttd_position", [](Emulator& self) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "position");
                return reply.Ok() ? StateNodeToPy(reply.body) : py::object(py::dict());
            }, "Get current TTD position")

            .def("ttd_markers", [](Emulator& self) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "markers");
                return StateNodeToPy(reply.Ok() ? *reply.body.find("markers") : StateNode::Array());
            }, "List external-event markers (replay barriers)")

            // -------------------------------------------------------------
            // TD-4 — agent bookmarks (advisory annotations, never barriers).
            // Labels are keys: non-empty, at most 63 chars, unique per session.
            // -------------------------------------------------------------

            .def("ttd_bookmark_add", [](Emulator& self, const std::string& label,
                                         py::object frameObj, uint32_t tInFrame, py::kwargs kwargs) -> py::object {
                // Position omitted: the current position (mark here). Keywords: note, tags, watch, context
                std::map<std::string, std::string> options{{"label", label}};
                TtdKwargsPy(options, kwargs);
                if (!frameObj.is_none())
                {
                    options["frame"] = std::to_string(frameObj.cast<uint64_t>());
                    options["tinframe"] = std::to_string(tInFrame);
                }
                const ttd::TTDReply reply = TtdRunPy(self, "bookmark-add", options);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["added"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Add an agent bookmark (advisory, never a replay barrier); omit frame to mark the current position. "
               "Keywords: note='...', tags=['a', 'b'], watch=['#A130', '#A140:4'], context=True (the registers, the "
               "instruction and the watched bytes at the moment)",
               py::arg("label"), py::arg("frame") = py::none(), py::arg("tinframe") = 0)

            .def("ttd_bookmarks", [](Emulator& self, py::object tag) -> py::object {
                std::map<std::string, std::string> options;
                if (!tag.is_none())
                    options["tag"] = py::str(tag).cast<std::string>();
                const ttd::TTDReply reply = TtdRunPy(self, "bookmarks", options);
                return StateNodeToPy(reply.Ok() ? *reply.body.find("bookmarks") : StateNode::Array());
            }, "List agent bookmarks (time-sorted) with their notes, tags, context and watched bytes; tag: only those",
               py::arg("tag") = py::none())

            .def("ttd_bookmark_note", [](Emulator& self, const std::string& label, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options{{"label", label}};
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "bookmark-note", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["updated"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Edit an agent bookmark: note='...' (append=True: as a new line), tags=[...], add_tags=[...], "
               "remove_tags=[...], rename='...'", py::arg("label"))

            .def("ttd_bookmark_export", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "bookmark-export", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The agent bookmarks written up: format='markdown' (a WALKTHROUGH section) | 'profile' (a game "
               "profile's header comment) | 'json', tag, title, path (written there too); the machine does not move")

            .def("ttd_bookmark_delete", [](Emulator& self, const std::string& label) -> bool {
                return TtdRunPy(self, "bookmark-delete", {{"label", label}}).Ok();
            }, "Delete an agent bookmark by label", py::arg("label"))

            // A bookmark seek IS a seek — identical result shape to ttd_seek
            // (plus the resolved label); a bookmark never halts anything.

            .def("ttd_seek_bookmark", [](Emulator& self, const std::string& label) -> py::object {
                return TtdSeekPy(TtdRunPy(self, "seek", {{"bookmark", label}}));
            }, "Seek to an agent bookmark by label", py::arg("label"))

            // -------------------------------------------------------------
            // TTD branches: a resume in the past keeps the old future as a
            // branch. A branch is named by its id (0 = the trunk), its GUID
            // or its name.
            // -------------------------------------------------------------

            .def("ttd_branches", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "branches", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The branches of the history: {branches, total, count, active, viewed, lineage, text}. Keywords: "
               "scope='all' | 'lineage', created_by, run, tag (one or a list: every one), name_prefix, "
               "pinned=True | False, min_length, max_length (frames), created_after, created_before (host "
               "microseconds), limit, offset")

            .def("ttd_branch_info", [](Emulator& self, py::object branch) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "branch-info", {{"branch", TtdOptionTextPy(branch)}});
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "One branch (an id, a GUID or a name): {branch, children, ancestors, files, file_bytes, folder, text}",
               py::arg("branch"))

            .def("ttd_branch_create", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "branch-create", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["created"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "A branch at a moment (default: here; frame, tinframe, branch=<lineage>): name, reason, tags, note, "
               "pinned, run (a run id), created_by, media='ask' | 'empty' | 'keep'. run_frames=N runs it headless N "
               "frames fed by input=['0:a', '10:caps+5:4'] (frame:key[+key][:hold|:down|:up]) and records it; "
               "read=['#5C00:16'] reads memory where it ended; go_back=True returns where you stood. {created, branch, "
               "parent, at, ran_frames, aborted, end, reads, returned_to, state, text}")

            .def("ttd_branch_prune", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "branch-prune", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Delete the branches a filter picks (the ttd_branches keywords); a dry run unless dry_run=False. The "
               "active lineage and pinned branches stay: {dry_run, would_delete | deleted, kept, frames, file_bytes, "
               "text}")

            .def("ttd_branch_switch_to", [](Emulator& self, const std::string& to) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "branch-switch", {{"to", to}});
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["switched"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Switch relative to the active branch: to='previous' (the branch left last; again: further back), "
               "'next_sibling' / 'prev_sibling' (the next / previous branch at the nearest fork, by creation): "
               "{switched, branch, arrived_at, state, text} or {switched: False, error}",
               py::arg("to"))

            .def("ttd_branch_switch", [](Emulator& self, py::object branch, py::object frameObj,
                                          uint32_t tInFrame) -> py::object {
                std::map<std::string, std::string> options{{"branch", TtdOptionTextPy(branch)}};
                if (!frameObj.is_none())
                {
                    options["frame"] = std::to_string(frameObj.cast<uint64_t>());
                    options["tinframe"] = std::to_string(tInFrame);
                }
                const ttd::TTDReply reply = TtdRunPy(self, "branch-switch", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["switched"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Continue on a branch (an id, a GUID or a name) at frame / tinframe on it (default: its end): "
               "{switched, branch, arrived_at, state, check, text}",
               py::arg("branch"), py::arg("frame") = py::none(), py::arg("tinframe") = 0)

            .def("ttd_branch_update", [](Emulator& self, py::object branch, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options{{"branch", TtdOptionTextPy(branch)}};
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "branch-update", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["updated"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Edit a branch: name='...', note='...', tags=[...], add_tags=[...], remove_tags=[...], pinned=True, "
               "color=0..31 (the tag palette's index) or 'none'",
               py::arg("branch"))

            .def("ttd_branch_delete", [](Emulator& self, py::object branch, bool force) -> py::object {
                std::map<std::string, std::string> options{{"branch", TtdOptionTextPy(branch)}};
                if (force)
                    options["force"] = "true";
                const ttd::TTDReply reply = TtdRunPy(self, "branch-delete", options);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["deleted"] = false;
                    value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Delete a branch and its descendants (force=True: pinned ones too): {deleted, removed, removed_names, "
               "text}", py::arg("branch"), py::arg("force") = false)

            // -------------------------------------------------------------
            // Phase 4 — Reverse search + dump + instruction step
            // -------------------------------------------------------------
            .def("ttd_dump", [](Emulator& self, const std::string& path, bool lineage) -> bool {
                std::map<std::string, std::string> options{{"path", path}};
                if (lineage)
                    options["lineage"] = "true";
                const ttd::TTDReply reply = TtdRunPy(self, "dump", options);
                if (!reply.Ok())
                    throw std::runtime_error("ttd_dump: " + reply.message);
                return true;
            }, "Dump TTD session to .ttd file: every branch, or lineage=True only the active branch's lineage as one "
               "linear history. True; RuntimeError with the reason when it fails (the system's words, a full disk "
               "only when it is; the partial file is removed)", py::arg("path"), py::arg("lineage") = false)

            // Loading refuses a session recorded on a different machine model:
            // a checkpoint is raw RAM pages plus a chipset snapshot, so it only
            // restores into an instance of the model it came from. Returns a
            // dict rather than a bool so the caller can show the reason.
            .def("ttd_load", [](Emulator& self, const std::string& path) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "load", {{"path", path}});
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["ok"] = false;
                    if (!value.find("error"))
                        value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Load a .ttd session for playback (seek to position the emulator)", py::arg("path"))

            .def("ttd_export_clip", [](Emulator& self, uint64_t fromFrame, uint64_t toFrame, const std::string& path,
                                       py::object chunkObj) -> py::object {
                std::map<std::string, std::string> options{
                    {"from", std::to_string(fromFrame)}, {"to", std::to_string(toFrame)}, {"path", path}};
                if (!chunkObj.is_none())
                    options["chunk"] = TtdOptionTextPy(chunkObj);
                const ttd::TTDReply reply = TtdRunPy(self, "export-clip", options);
                if (reply.error == ttd::TTDControlError::BadRequest && !reply.body.find("frames"))
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                {
                    value["ok"] = false;
                    if (!value.find("error"))
                        value["error"] = reply.message;
                }
                return StateNodeToPy(value);
            }, "Write frames from_frame..to_frame as a lossless clip into the directory path (final picture, plane B "
               "when zxdlss is on, frame meta): one call instead of a seek and a capture per frame; not while recording",
               py::arg("from_frame"), py::arg("to_frame"), py::arg("path"), py::arg("chunk") = py::none())

            .def("ttd_port_events", [](Emulator& self, const std::string& event, py::object argObj,
                                        py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options{{"event", event}};
                if (!argObj.is_none())
                    options["arg"] = TtdOptionTextPy(argObj);
                for (const auto& [key, value] : kwargs)
                    options[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                const ttd::TTDReply reply = TtdRunPy(self, "port-events", options);
                StateNode value = reply.body;
                value["ok"] = reply.Ok();
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "When did the program ...: search the port journals for an event (key, ear, ay-read, ay-write, "
               "ay-select, border, beeper, in, out) with an optional argument (a key name, an AY register) and "
               "options (limit, newest, from, to, port, port_mask, value, value_mask, match, trigger, ay_register; "
               "file= searches a .ttd on disk without loading it; context= each hit's registers and stack_top at "
               "its instruction, replayed, default on except while recording); keyboard reads carry rows and keys",
               py::arg("event"), py::arg("arg") = py::none())

            .def("ttd_find_last", [](Emulator& self, py::object addrObj,
                                      const std::string& access,
                                      py::object valueObj,
                                      py::object pcFromObj,
                                      py::object pcToObj,
                                      py::object beforeFrameObj,
                                      uint32_t beforeTin,
                                      py::object physPageObj,
                                      py::object addrFromObj,
                                      py::object addrToObj,
                                      py::object spaceObj,
                                      const py::kwargs& kwargs) -> py::object {
                std::map<std::string, std::string> options{{"access", access}};
                // all, changes_only, limit, before, from_frame
                TtdKwargsPy(options, kwargs);
                // space="vram" / "cache": addr / addr_from / addr_to are offsets in that memory
                if (!spaceObj.is_none())
                    options["space"] = py::str(spaceObj).cast<std::string>();
                const std::pair<const char*, py::object*> fields[] = {
                    {"addr", &addrObj},     {"value", &valueObj},        {"pc_from", &pcFromObj},
                    {"pc_to", &pcToObj},    {"phys_page", &physPageObj}, {"addr_from", &addrFromObj},
                    {"addr_to", &addrToObj}};
                for (const auto& [name, obj] : fields)
                    if (!obj->is_none())
                        options[name] = TtdOptionTextPy(*obj);
                if (!beforeFrameObj.is_none())
                {
                    options["before_frame"] = TtdOptionTextPy(beforeFrameObj);
                    options["before_tin"] = std::to_string(beforeTin);
                }
                const ttd::TTDReply reply = TtdRunPy(self, "find-last", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                if (!reply.Ok())
                {
                    StateNode value = reply.body;
                    value["found"] = false;
                    value["error"] = reply.message;
                    return StateNodeToPy(value);
                }
                if (!reply.body.find("found")->b && !reply.body.find("blocked") && !reply.body.find("hits"))
                    return py::none();  // genuinely no match
                return StateNodeToPy(reply.body);
            }, "Reverse search: find last access at address or within address/PC range. Keywords: all=True (the list "
               "newest first, the machine stays), changes_only=True (writes that changed the byte, with old_value), "
               "limit, before (machine T, at or before), from_frame (not older)",
               py::arg("addr") = py::none(),
               py::arg("access") = "write",
               py::arg("value") = py::none(),
               py::arg("pc_from") = py::none(),
               py::arg("pc_to") = py::none(),
               py::arg("before_frame") = py::none(),
               py::arg("before_tin") = 0,
               py::arg("phys_page") = py::none(),
               py::arg("addr_from") = py::none(),
               py::arg("addr_to") = py::none(),
               py::arg("space") = py::none())

            .def("ttd_step_instruction_back", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "step-instruction", {{"dir", "back"}});
                return reply.Ok() && reply.body.find("stepped")->b;
            }, "Step back one instruction")

            .def("ttd_step_instruction_forward", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "step-instruction", {{"dir", "forward"}});
                return reply.Ok() && reply.body.find("stepped")->b;
            }, "Step forward one instruction")

            .def("ttd_reverse_step", [](Emulator& self, uint32_t count) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "reverse-step", {{"count", std::to_string(count)}});
                return reply.Ok() && reply.body.find("reached")->b;
            }, "Step back N instructions (M1 boundaries)",
               py::arg("count") = 1)

            .def("ttd_reverse_step_tstates", [](Emulator& self, uint64_t tstates) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "reverse-step", {{"tstates", std::to_string(tstates)}});
                return reply.Ok() && reply.body.find("reached")->b;
            }, "Step back N t-states (lands at nearest M1 <= target)",
               py::arg("tstates"))

            .def("ttd_reverse_step_scanlines", [](Emulator& self, uint64_t scanlines) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "reverse-step", {{"scanlines", std::to_string(scanlines)}});
                return reply.Ok() && reply.body.find("reached")->b;
            }, "Step back N scanlines of the machine (lands at nearest M1 <= target)",
               py::arg("scanlines") = 1)

            .def("ttd_reverse_step_over", [](Emulator& self) -> bool {
                const ttd::TTDReply reply = TtdRunPy(self, "reverse-step-over", {});
                return reply.Ok() && reply.body.find("stepped")->b;
            }, "Step back over a routine whose return comes before, else one instruction back")

            .def("ttd_reverse_continue", [](Emulator& self, const std::vector<uint16_t>& pcs, const py::kwargs& kwargs) -> py::object {
                std::string list;
                for (uint16_t pc : pcs)
                    list += (list.empty() ? "" : ",") + std::to_string(pc);
                std::map<std::string, std::string> options{{"pcs", list}};
                // phys_page, all, first_per_pc, limit, before_frame, before_tin, before, from_frame, condition
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "reverse-continue", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                if (!reply.Ok())
                {
                    StateNode value = reply.body;
                    value["matched"] = false;
                    value["error"] = reply.message;
                    return StateNodeToPy(value);
                }
                if (!reply.body.find("matched")->b && !reply.body.find("blocked_by_marker") && !reply.body.find("hits"))
                    return py::none();
                return StateNodeToPy(reply.body);
            }, "Run backward until any PC matches; returns dict or None. Keywords: phys_page (a page or 'rom'), "
               "all=True (every hit newest first, the machine stays), first_per_pc=True (one hit per PC, its newest), "
               "limit, before_frame / before_tin or before "
               "(at or before), from_frame (not older)",
               py::arg("pcs"))

            // Positions on a sound card's CPU (gs-debugger design §8): cpu "gs" / "neogs" / "ms" / "multisound"; the
            // main CPU follows by replay. Each returns the move's reply dict (status, reached, from, target, card);
            // a refusal has ok False and error; an unknown cpu or a bad value raises ValueError
            .def("ttd_card_seek", [](Emulator& self, const std::string& cpu, uint64_t instruction) -> py::object {
                return TtdCardReplyPy(TtdRunPy(self, "seek", {{"cpu", cpu}, {"instruction", std::to_string(instruction)}}));
            }, "Move to a sound card CPU's instruction count (the main CPU follows by replay)",
               py::arg("cpu"), py::arg("instruction"))

            .def("ttd_card_step", [](Emulator& self, const std::string& cpu, int64_t n) -> py::object {
                const uint64_t count = n < 0 ? 0 - static_cast<uint64_t>(n) : static_cast<uint64_t>(n);
                return TtdCardReplyPy(TtdRunPy(self, "step-instruction", {{"cpu", cpu},
                                                                          {"dir", n < 0 ? "back" : "forward"},
                                                                          {"count", std::to_string(count)}}));
            }, "Step a sound card's CPU by n instructions (negative: back)",
               py::arg("cpu"), py::arg("n") = 1)

            .def("ttd_card_reverse_step_over", [](Emulator& self, const std::string& cpu) -> py::object {
                return TtdCardReplyPy(TtdRunPy(self, "reverse-step-over", {{"cpu", cpu}}));
            }, "A sound card CPU's step over back: one card instruction back, or past a whole card routine to its "
               "CALL / RST when that instruction is its return (over_call, skipped in the reply)",
               py::arg("cpu"))

            .def("ttd_card_step_over", [](Emulator& self, const std::string& cpu) -> py::object {
                return TtdCardReplyPy(TtdRunPy(self, "step-instruction", {{"cpu", cpu}, {"kind", "over"}}));
            }, "A sound card CPU's step over through the history (its breakpoints end it first; history_end: not "
               "ended in the history, the card at its end)",
               py::arg("cpu"))

            .def("ttd_card_step_out", [](Emulator& self, const std::string& cpu) -> py::object {
                return TtdCardReplyPy(TtdRunPy(self, "step-instruction", {{"cpu", cpu}, {"kind", "out"}}));
            }, "A sound card CPU's step out through the history (its breakpoints end it first; history_end: not "
               "ended in the history, the card at its end)",
               py::arg("cpu"))

            .def("ttd_card_run_to_cursor", [](Emulator& self, const std::string& cpu, uint32_t pc,
                                              std::optional<uint64_t> maxFrames) -> py::object {
                std::map<std::string, std::string> options{
                    {"cpu", cpu}, {"dir", "forward"}, {"kind", "to"}, {"pc", std::to_string(pc)}};
                if (maxFrames)
                    options["max_frames"] = std::to_string(*maxFrames);
                return TtdCardReplyPy(TtdRunPy(self, "step-instruction", options));
            }, "A sound card CPU's run to the cursor through the history: its next instruction at pc after the card's "
               "position, its breakpoints first (not reached in the history or in max_frames frames: reached False, "
               "status no_hit, nothing moved)",
               py::arg("cpu"), py::arg("pc"), py::arg("max_frames") = py::none())

            .def("ttd_card_reverse_continue", [](Emulator& self, const std::string& cpu, std::optional<uint64_t> maxFrames) -> py::object {
                std::map<std::string, std::string> options{{"cpu", cpu}};
                if (maxFrames)
                    options["max_frames"] = std::to_string(*maxFrames);
                return TtdCardReplyPy(TtdRunPy(self, "reverse-continue", options));
            }, "Back to a sound card CPU's previous breakpoint hit (status no_hit when there is none)",
               py::arg("cpu"), py::arg("max_frames") = py::none())

            .def("ttd_card_position", [](Emulator& self, std::optional<std::string> cpu) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "position");
                const StateNode* cards = reply.Ok() ? reply.body.find("cards") : nullptr;
                if (!cpu)
                    return StateNodeToPy(cards ? *cards : StateNode::Array());
                DebugCpuId id = DebugCpuId::Main;
                if (!DebugManager::ParseCpuName(*cpu, id))
                    throw py::value_error("Unknown cpu '" + *cpu + "' (main, gs, neogs, ms or multisound)");
                if (cards)
                    for (const StateNode& card : cards->items)
                        if (card.find("cpu")->s == DebugCpuName(id))
                            return StateNodeToPy(card);
                return py::none();
            }, "A sound card CPU's readout (instruction, pc, card_position, main); all cards' list without cpu; None "
               "for a cpu without a card",
               py::arg("cpu") = py::none())

            .def("ttd_coverage_probe", [](Emulator& self, uint64_t frame, const std::string& kindStr,
                                          uint32_t addrFrom, uint32_t addrTo, py::object pageObj, py::object spaceObj) -> py::object {
                std::map<std::string, std::string> options{{"frame", std::to_string(frame)}, {"kind", kindStr},
                                                           {"addr_from", std::to_string(addrFrom)},
                                                           {"addr_to", std::to_string(addrTo)}};
                if (!pageObj.is_none())
                    options["phys_page"] = TtdOptionTextPy(pageObj);
                if (!spaceObj.is_none())
                    options["space"] = py::str(spaceObj).cast<std::string>();   // vram / cache: offsets in that memory
                return TtdCoveragePy(TtdRunPy(self, "coverage-probe", options));
            }, "Was the address range touched in this frame (coverage index)",
                py::arg("frame") = 0, py::arg("kind") = "executed", py::arg("addr_from") = 0, py::arg("addr_to") = 0xFFFF, py::arg("phys_page") = py::none(),
                py::arg("space") = py::none())

            .def("ttd_coverage_scan", [](Emulator& self, uint64_t fromFrame, py::object toFrameObj,
                                         const std::string& kindStr, uint32_t addrFrom, uint32_t addrTo,
                                         py::object pageObj, size_t limit, py::object spaceObj, const py::kwargs& kwargs) -> py::object {
                std::map<std::string, std::string> options{
                    {"from_frame", std::to_string(fromFrame)}, {"kind", kindStr},
                    {"addr_from", std::to_string(addrFrom)},   {"addr_to", std::to_string(addrTo)},
                    {"limit", std::to_string(limit)}};
                if (!toFrameObj.is_none())
                    options["to_frame"] = TtdOptionTextPy(toFrameObj);
                if (!pageObj.is_none())
                    options["phys_page"] = TtdOptionTextPy(pageObj);
                if (!spaceObj.is_none())
                    options["space"] = py::str(spaceObj).cast<std::string>();
                TtdKwargsPy(options, kwargs);   // order="newest", ranges=True
                return TtdCoveragePy(TtdRunPy(self, "coverage-scan", options));
            }, "Frames in from_frame..to_frame that touched the address range (coverage index). Keywords: "
               "order='newest' (the newest matches first), ranges=True (runs of consecutive frames)",
                py::arg("from_frame") = 0, py::arg("to_frame") = py::none(), py::arg("kind") = "executed",
                py::arg("addr_from") = 0, py::arg("addr_to") = 0xFFFF, py::arg("phys_page") = py::none(), py::arg("limit") = 200,
                py::arg("space") = py::none())

            .def("ttd_coverage_rare", [](Emulator& self, uint64_t fromFrame, py::object toFrameObj, uint32_t maxFrames,
                                         const std::string& kindStr, uint32_t addrFrom, uint32_t addrTo,
                                         py::object pageObj, size_t limit, py::object spaceObj) -> py::object {
                std::map<std::string, std::string> options{
                    {"from_frame", std::to_string(fromFrame)}, {"max_frames", std::to_string(maxFrames)},
                    {"kind", kindStr}, {"addr_from", std::to_string(addrFrom)}, {"addr_to", std::to_string(addrTo)},
                    {"limit", std::to_string(limit)}};
                if (!toFrameObj.is_none())
                    options["to_frame"] = TtdOptionTextPy(toFrameObj);
                if (!pageObj.is_none())
                    options["phys_page"] = TtdOptionTextPy(pageObj);
                if (!spaceObj.is_none())
                    options["space"] = py::str(spaceObj).cast<std::string>();
                return TtdCoveragePy(TtdRunPy(self, "coverage-rare", options));
            }, "Blocks of the address range touched in at most max_frames frames of from_frame..to_frame, with "
               "those frames, rarest first (coverage index, one call)",
                py::arg("from_frame") = 0, py::arg("to_frame") = py::none(), py::arg("max_frames") = 1,
                py::arg("kind") = "executed", py::arg("addr_from") = 0, py::arg("addr_to") = 0xFFFF,
                py::arg("phys_page") = py::none(), py::arg("limit") = 200, py::arg("space") = py::none())

            // probe-frames: a game profile's probes (a dict, or a list of up to 16) over the history, a replay
            .def("ttd_probe_frames", [](Emulator& self, py::object probesObj, uint64_t fromFrame, py::object toFrameObj,
                                        size_t limit) -> py::object {
                py::list list;
                if (py::isinstance<py::dict>(probesObj))
                    list.append(probesObj);
                else
                    list = py::list(probesObj);
                StateNode probes = StateNode::Array();
                for (const py::handle& item : list)
                {
                    if (!py::isinstance<py::dict>(item))
                        throw py::value_error("probes: each probe is a dict such as {'probe': 'exec', 'address': 0x8000}");
                    StateNode probe = StateNode::Object();
                    for (const auto& [key, value] : item.cast<py::dict>())
                        if (!value.is_none())
                            probe[py::str(key).cast<std::string>()] = TtdOptionTextPy(value);
                    probes.push(probe);
                }
                std::map<std::string, std::string> options{
                    {"probes", StateNodeToJsonText(probes)}, {"from_frame", std::to_string(fromFrame)},
                    {"limit", std::to_string(limit)}};
                if (!toFrameObj.is_none())
                    options["to_frame"] = TtdOptionTextPy(toFrameObj);
                const ttd::TTDReply reply = TtdRunPy(self, "probe-frames", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The frames of from_frame..to_frame each probe fired in (a game profile's probe shape: probe "
               "exec|read|write|port-in|port-out, address, end, page, port_mask, if), replayed with the machine put "
               "back: {probes: [{frames, hits, frame_count, hit_count, ...}], replayed_frames, truncated, "
               "next_from_frame?}; no history is a dict with error",
                py::arg("probes"), py::arg("from_frame") = 0, py::arg("to_frame") = py::none(), py::arg("limit") = 1000)

            // A memory at a past checkpoint and what changed between two, from the store (no seek). A bad
            // argument raises ValueError; a refusal (no history) is a dict with error
            .def("ttd_memory_at", [](Emulator& self, const std::string& space, py::object frameObj, py::object offsetObj,
                                     uint32_t length, uint32_t tinframe) -> py::object {
                std::map<std::string, std::string> options{
                    {"space", space}, {"length", std::to_string(length)}, {"tinframe", std::to_string(tinframe)}};
                // space='cpu' without frame: the machine now
                if (!frameObj.is_none())
                    options["frame"] = TtdOptionTextPy(frameObj);
                if (!offsetObj.is_none())
                    options["offset"] = TtdOptionTextPy(offsetObj);
                const ttd::TTDReply reply = TtdRunPy(self, "memory-at", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "A memory as it was at the checkpoint at or before frame: {space, offset, length, at_frame, exact, hex}; "
               "space='cpu' without frame: the machine now (live=True)",
                py::arg("space"), py::arg("frame") = py::none(), py::arg("offset") = py::none(), py::arg("length") = 256,
                py::arg("tinframe") = 0)

            .def("ttd_memory_diff", [](Emulator& self, const std::string& space, uint64_t fromFrame, uint64_t toFrame,
                                       uint64_t limit) -> py::object {
                const ttd::TTDReply reply = TtdRunPy(self, "memory-diff", {{"space", space}, {"from_frame", std::to_string(fromFrame)},
                                                                           {"to_frame", std::to_string(toFrame)},
                                                                           {"limit", std::to_string(limit)}});
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The byte ranges of a memory that differ between two checkpoints: {changed_bytes, ranges: [{offset, length}]}",
                py::arg("space"), py::arg("from_frame"), py::arg("to_frame"), py::arg("limit") = 100)

            // Reads of the past without seeking (PLAN #122 S1, V2). A bad argument raises ValueError; a refusal (no
            // history, a frame that did not end in it) is a dict with error
            .def("ttd_memory_series", [](Emulator& self, py::object ranges, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                // ranges: a string, or a list of strings / dicts {space, address | offset, page, length} (JSON text)
                bool objects = false;
                if (py::isinstance<py::list>(ranges) || py::isinstance<py::tuple>(ranges))
                    for (const auto& item : ranges)
                        objects = objects || py::isinstance<py::dict>(item);
                options["ranges"] = objects ? py::module_::import("json").attr("dumps")(ranges).cast<std::string>()
                                            : TtdOptionTextPy(ranges);
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "memory-series", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Memory ranges at the start of many frames in one walk of the checkpoints (no seek): ranges "
               "'[space:]offset:length, ...' or a list of such strings or dicts; keywords from_frame, to_frame, step, "
               "frames (a list), changes_only, format (base64 | hex | values), limit, max_bytes. Returns {rows: "
               "[{frame, exact, at_tinframe, data: [one per range]}], frames_read, truncated, next_from_frame?, ...}",
                py::arg("ranges"))

            .def("ttd_screen_at", [](Emulator& self, uint64_t frame, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options{{"frame", std::to_string(frame)}};
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "screen-at", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "A past frame's picture or screen bytes (no seek): keywords which (shown | normal | shadow), format (png "
               "| bitmap | attributes | raw), area (full | screen), encoding (base64 | hex). Returns {data, mime?, "
               "shown: {at_start, at_end, changed_during_frame, flips}, moment_text, ...}",
                py::arg("frame"))

            .def("ttd_coverage_summary", [](Emulator& self, uint64_t fromFrame, py::object toFrameObj,
                                            py::object kindObj, uint64_t bucketSize, size_t limit) -> py::object {
                std::map<std::string, std::string> options{{"from_frame", std::to_string(fromFrame)},
                                                           {"bucket_size", std::to_string(bucketSize)},
                                                           {"limit", std::to_string(limit)}};
                if (!toFrameObj.is_none())
                    options["to_frame"] = TtdOptionTextPy(toFrameObj);
                if (!kindObj.is_none())
                    options["kind"] = TtdOptionTextPy(kindObj);
                return TtdCoveragePy(TtdRunPy(self, "coverage-summary", options));
            }, "Activity heatmap over from_frame..to_frame (coverage index)",
                py::arg("from_frame") = 0, py::arg("to_frame") = py::none(), py::arg("kind") = py::none(),
                py::arg("bucket_size") = 0, py::arg("limit") = 100)

            .def("ttd_timeline", [](Emulator& self, uint64_t fromFrame, py::object toFrameObj, uint64_t bucketSize,
                                    size_t limit, bool buckets, bool ports, unsigned minPhaseMs, py::object fileObj,
                                    py::object branchObj) -> py::object {
                std::map<std::string, std::string> options{
                    {"from_frame", std::to_string(fromFrame)}, {"bucket_size", std::to_string(bucketSize)},
                    {"limit", std::to_string(limit)},          {"buckets", buckets ? "true" : "false"},
                    {"ports", ports ? "true" : "false"},       {"min_phase_ms", std::to_string(minPhaseMs)}};
                if (!toFrameObj.is_none())
                    options["to_frame"] = TtdOptionTextPy(toFrameObj);
                if (!fileObj.is_none())
                    options["file"] = TtdOptionTextPy(fileObj);
                if (!branchObj.is_none())
                    options["branch"] = TtdOptionTextPy(branchObj);
                const ttd::TTDReply reply = TtdRunPy(self, "timeline", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The recording cut into phases of the same activity (tape, disk, input, net, sound, screen, burst, halt, "
               "paging), each with its facts; from what the session holds, no replay. file: a .ttd file (or a "
               "recording's folder) read without loading it, branch: a line of that file (id, GUID or name)",
                py::arg("from_frame") = 0, py::arg("to_frame") = py::none(), py::arg("bucket_size") = 0,
                py::arg("limit") = 20, py::arg("buckets") = false, py::arg("ports") = true, py::arg("min_phase_ms") = 200,
                py::arg("file") = py::none(), py::arg("branch") = py::none());

        emulatorClass.def("ttd_cause_chain", [](Emulator& self, py::object target, py::object frameObj,
                                                py::object tinObj, py::object pageObj, unsigned depth,
                                                unsigned maxLinks, unsigned maxFrames, bool flags,
                                                bool text) -> py::object {
                std::map<std::string, std::string> options{{"depth", std::to_string(depth)},
                                                           {"max_links", std::to_string(maxLinks)},
                                                           {"max_frames", std::to_string(maxFrames)},
                                                           {"flags", flags ? "true" : "false"},
                                                           {"text", text ? "true" : "false"}};
                std::vector<ttd::TTDCauseReg> regs;
                const std::string name = TtdOptionTextPy(target);
                if (py::isinstance<py::str>(target) && ttd::TTDCauseRegsByName(name, regs))
                    options["reg"] = name;
                else
                    options["addr"] = name;
                if (!frameObj.is_none())
                    options["frame"] = TtdOptionTextPy(frameObj);
                if (!tinObj.is_none())
                    options["tinframe"] = TtdOptionTextPy(tinObj);
                if (!pageObj.is_none())
                    options["phys_page"] = TtdOptionTextPy(pageObj);
                const ttd::TTDReply reply = TtdRunPy(self, "cause-chain", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Where a memory byte (target: a Z80 address) or a register (target: 'A', 'HL', \"E'\") got its value: the "
               "chain of links back to constants, port reads, interrupt pushes and the initial memory",
                py::arg("target"), py::arg("frame") = py::none(), py::arg("tinframe") = py::none(),
                py::arg("phys_page") = py::none(), py::arg("depth") = 4, py::arg("max_links") = 32,
                py::arg("max_frames") = 50, py::arg("flags") = false, py::arg("text") = false);

        emulatorClass.def("ttd_backtrace", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "backtrace", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The call stack at a moment (frame, tinframe; default: the current position): each return address "
               "above SP with the CALL / RST / interrupt that pushed it and when; max_depth, max_slots, text");

        emulatorClass.def("ttd_find_event", [](Emulator& self, const std::string& kind, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                options["kind"] = kind;
                const ttd::TTDReply reply = TtdRunPy(self, "find-event", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The first (or last) moments an event happened. kind: mem (addr, cond changed / increased / decreased / "
               "equals / becomes / differs / bit_set / bit_clear, value, bit, size, exact), screen (cond change / "
               "cleared, min_changed), exec (addr, addr_to), port (dir, port, port_mask, value, value_mask), border "
               "(value), key (key, pressed); order first / last, from_frame, to_frame, limit, text",
                py::arg("kind"));

        emulatorClass.def("ttd_explain_frame", [](Emulator& self, py::object frame, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                if (!frame.is_none())
                    options["frame"] = std::to_string(frame.cast<uint64_t>());
                const ttd::TTDReply reply = TtdRunPy(self, "explain-frame", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "What one frame did (default: the current one): time split (isr / halt / code), routines by time, "
               "interrupts, paging, ports per device, memory changed with its writers, screen and border, keys, "
               "markers. kwargs: sections ('routines,memory'), limit, text",
                py::arg("frame") = py::none());

        emulatorClass.def("ttd_inputs", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "inputs", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The recorded input of a frame range on a lineage (default: the active branch's whole history): events "
               "with the controls they pressed and released (device keyboard, kempston, mouse, next-pad-left, ...), "
               "and the holds as spans from press to release (held: not released by the end). kwargs: from_frame, "
               "to_frame, branch (id, GUID or name), kinds ('key,joystick'), limit, text");

        emulatorClass.def("ttd_activity", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "activity", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Memory activity as an address x time grid from the coverage index: rows (address bands: the CPU's 64 KB, "
               "or per physical page), grid {executed, written, read} with per row its distinct addresses per column "
               "(an empty list: nothing), max per kind. kwargs: from_frame, to_frame, columns, rows (cpu bands over 64 KB) and "
               "page_rows (ram bands per page), each a power of two, "
               "space ('auto', 'cpu', 'ram'), kinds ('written,read'), text");

        emulatorClass.def("ttd_watches", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "watches", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "The session's watch list (TTD Studio G5, at most 16 memory variables kept with the recording): watches "
               "(each {name, space, address, page, size, signed, format, view, range}), count, max, revision. kwargs: "
               "action ('list', 'set', 'add', 'update', 'remove', 'move', 'clear'), name, new_name, address, space "
               "('cpu', 'ram7', ...), page, size (1 or 2), signed, format ('dec', 'hex', 'bin'), view ('values', "
               "'graph'), position (0 is the first), list (a JSON array for set)");

        emulatorClass.def("ttd_diff", [](Emulator& self, uint64_t fromFrame, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                options["from_frame"] = std::to_string(fromFrame);
                const ttd::TTDReply reply = TtdRunPy(self, "diff", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "What differs between two moments: from_frame (from_tinframe) and to_frame / to_tinframe (default: the "
               "current position) - registers, latches, the slot mapping, memory ranges with the last write in "
               "between, screen and border, devices, the time, keys and markers in between. kwargs: from_tinframe, "
               "to_frame, to_tinframe, sections ('cpu,memory'), limit, writers, text",
                py::arg("from_frame"));

        emulatorClass.def("ttd_replay_check", [](Emulator& self, py::kwargs kwargs) -> py::object {
                std::map<std::string, std::string> options;
                TtdKwargsPy(options, kwargs);
                const ttd::TTDReply reply = TtdRunPy(self, "replay-check", options);
                if (reply.error == ttd::TTDControlError::BadRequest)
                    throw py::value_error(reply.message);
                StateNode value = reply.body;
                if (!reply.Ok())
                    value["error"] = reply.message;
                return StateNodeToPy(value);
            }, "Each frame replayed from its checkpoint and compared with the next checkpoint (default: the whole "
               "history): checked / matched / diverged / skipped counts and what diverged per frame (cpu, chipset, "
               "ram pages, devices, device regions). kwargs: from_frame, to_frame, stride, limit, text");

        emulatorClass.def("ttd_seek_check", [](Emulator& self, py::object enabled) -> py::object {
                std::map<std::string, std::string> options;
                if (!enabled.is_none())
                    options["enabled"] = enabled.cast<bool>() ? "true" : "false";
                return StateNodeToPy(TtdBodyOrThrow(TtdRunPy(self, "seek-check", options)));
            }, "Every seek also replay-checks the frame it lands in (off by default; None keeps the setting). Returns "
               "{enabled, seek_checks, seek_check_divergences, last_seek_divergence}",
               py::arg("enabled") = py::none());

        // ================================================================
        // Phase-2 analysis capabilities — parity with WebAPI/MCP/CLI/Lua:
        // step out, skip until, memory find, screen digest, beam, frame cost,
        // coverage, AY log, audio capture, assembler, label resolve, listings.
        // ================================================================

        // The card's events by name (gs-debugger requirements X13): on_tap(kind="event", event=...) on the gs CPU
        static const std::pair<const char*, GSCardEvent> kCardEventCallbacks[] = {
            {"gs_on_command", GSCardEvent::CardCommandRead}, {"gs_on_data", GSCardEvent::CardDataRead},
            {"gs_on_reply", GSCardEvent::CardReplyWrite},    {"gs_on_int", GSCardEvent::Int},
            {"gs_on_nmi", GSCardEvent::Nmi},                 {"gs_on_page", GSCardEvent::PageSwitch},
            {"gs_on_dac_fetch", GSCardEvent::DacFetch},      {"gs_on_clock_change", GSCardEvent::ClockChange},
            {"gs_on_dma_start", GSCardEvent::DmaStart},      {"gs_on_dma_done", GSCardEvent::DmaDone},
            {"gs_on_gscfg0", GSCardEvent::ConfigWrite}};
        for (const auto& [name, kind] : kCardEventCallbacks)
        {
            const GSCardEvent event = kind;
            emulatorClass.def(name, [event](Emulator& self, const py::object& fn, const std::string& policy,
                                            uint32_t budget_us, uint32_t ring, const std::string& label,
                                            const std::string& mode, uint64_t instructions, const std::string& role,
                                            const std::string& cpu) -> int {
                CallbackSpec spec;
                spec.trigger = CallbackTrigger::Tap;
                if (!DebugManager::ParseCpuName(cpu, spec.cpu) || !IsCardCpu(spec.cpu))
                    throw py::value_error("cpu must be a card's: 'gs' or 'ms'");
                spec.tap.type = BRK_EVENT;
                spec.tap.access = 0;
                spec.tap.address = static_cast<uint16_t>(event);
                return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions, role);
            }, "Call fn(hit) on this sound card CPU event (on_tap(kind='event', event=...) on cpu 'gs', or 'ms' the "
               "MultiSound's General Sound; hit['value'] the event's byte, hit['arg'] its detail). The id; ValueError "
               "when refused",
               py::arg("fn"), py::arg("policy") = "suspend", py::arg("budget_us") = 1000, py::arg("ring") = 256,
               py::arg("label") = "", py::arg("mode") = "", py::arg("instructions") = 0, py::arg("role") = "view",
               py::arg("cpu") = "gs");
        }
        for (const auto& [name, access] : {std::pair<const char*, uint8_t>{"gs_on_port_in", BRK_IO_IN},
                                           std::pair<const char*, uint8_t>{"gs_on_port_out", BRK_IO_OUT}})
        {
            const uint8_t direction = access;
            emulatorClass.def(name, [direction](Emulator& self, uint8_t port, const py::object& fn,
                                                const std::string& policy, uint32_t budget_us, uint32_t ring,
                                                const std::string& label, const std::string& mode,
                                                uint64_t instructions, const std::string& role,
                                                const std::string& cpu) -> int {
                CallbackSpec spec;
                spec.trigger = CallbackTrigger::Tap;
                if (!DebugManager::ParseCpuName(cpu, spec.cpu) || !IsCardCpu(spec.cpu))
                    throw py::value_error("cpu must be a card's: 'gs' or 'ms'");
                spec.tap.type = BRK_IO;
                spec.tap.access = direction;
                spec.tap.address = port;
                spec.tap.portMask = 0x00FF;
                return PythonRegisterCallback(self, spec, fn, policy, budget_us, ring, label, mode, instructions, role);
            }, "Call fn(hit) on the sound card CPU's IN / OUT of this port (its 8-bit decode). The id; ValueError when "
               "refused",
               py::arg("port"), py::arg("fn"), py::arg("policy") = "suspend", py::arg("budget_us") = 1000,
               py::arg("ring") = 256, py::arg("label") = "", py::arg("mode") = "", py::arg("instructions") = 0,
               py::arg("role") = "view", py::arg("cpu") = "gs");
        }

        emulatorClass.def("step_out", [](Emulator& self, const std::string& cpu) -> py::dict {
            if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                return PythonCardStep(self, card, "out", 1);
            py::dict d;
            try
            {
                self.StepOut();
                Z80State* z80 = self.GetZ80State();
                if (z80)
                {
                    d["pc"] = z80->pc;
                    d["sp"] = z80->sp;
                }
                d["ok"] = true;
            }
            catch (const std::exception& e)
            {
                d["ok"] = false;
                d["error"] = e.what();
            }
            return d;
        }, "Step out of the current subroutine (emulation ends paused); cpu='gs' / 'ms': the sound card CPU's",
           py::arg("cpu") = "")

        // card_run_to(until, value=0, cpu="gs"): a card CPU's run to a moment (RunControl::CardRunTo)
        .def("card_run_to", [](Emulator& self, const std::string& until, uint64_t value, const std::string& cpu) {
            const DebugCpuId card = PythonCpu(self, cpu);
            if (!IsCardCpu(card))
                throw py::value_error("cpu must be a card's: 'gs' or 'ms'");
            return PythonCardRun(self, [&](execution::RunControl& control, const execution::Requester& requester) {
                return control.CardRunTo(requester, card, until, value);
            });
        }, "Run a sound card CPU (the machine paused) until: 'cycle' (card cycle value of the ZX frame, the next "
           "frame's when passed), 'int' (its next accepted interrupt: the handler's first instruction), 'command' (the "
           "host's next command write: paused after that main instruction), 'main_t' (the main CPU to T-state value "
           "of the frame). A breakpoint of any CPU ends it first, 5 s at most. Returns {ok, stop, until, hit, pc, sp, "
           "main_pc, main_sp, card_cycle, main_t, frame, command, state} or {ok: False, error}",
           py::arg("until"), py::arg("value") = 0, py::arg("cpu") = "gs")

        .def("skip_until", [](Emulator& self, py::object pcValue, unsigned maxTStates, const std::string& cpu) -> py::dict {
            py::dict d;
            uint32_t target32 = 0;
            if (py::isinstance<std::string>(pcValue))
            {
                try { target32 = static_cast<uint32_t>(std::stoul(pcValue.cast<std::string>(), nullptr, 0)); }
                catch (...) { d["error"] = "invalid pc"; return d; }
            }
            else
            {
                target32 = static_cast<uint32_t>(pcValue.cast<long>());
            }

            if (target32 > 0xFFFF) { d["error"] = "pc out of 16-bit range"; return d; }
            const uint16_t target = static_cast<uint16_t>(target32);
            if (const DebugCpuId card = PythonCpu(self, cpu); IsCardCpu(card))
                return PythonCardStep(self, card, "to", 1, target);

            // Safety budget: default 100 frames of emulated time, hard cap 200 s
            EmulatorContext* context = self.GetContext();
            if (maxTStates == 0 && context)
                maxTStates = context->config.frame * 100;
            if (maxTStates == 0)
                maxTStates = 6988800;
            if (maxTStates > 700000000u)
                maxTStates = 700000000u;

            self.RunUntilCondition([target](const Z80State& state) { return state.pc == target; }, maxTStates);

            Z80State* z80 = self.GetZ80State();
            d["hit"] = z80 && z80->pc == target;
            d["max_tstates"] = maxTStates;
            if (z80)
            {
                d["pc"] = z80->pc;
                d["sp"] = z80->sp;
            }
            return d;
        }, "Fast-forward until PC reaches the target (breakpoints skipped); cpu='gs' / 'ms': the sound card CPU runs "
           "to the cursor (a breakpoint on the way ends it; max_tstates not used)",
           py::arg("pc"), py::arg("max_tstates") = 0, py::arg("cpu") = "")

        .def("mem_find",
             [](Emulator& self, py::object patternValue, uint32_t start, py::object endValue, unsigned alignment,
                unsigned max, const std::string& space, const std::string& mask, const std::string& cpu) -> py::object {
            const DebugCpuId searched = PythonCpu(self, cpu);
            std::vector<uint8_t> bytes;
            const bool number = py::isinstance<py::int_>(patternValue);
            const bool text = number || py::isinstance<py::str>(patternValue);
            if (!text)
                for (auto item : patternValue)
                    bytes.push_back(static_cast<uint8_t>(item.cast<int>() & 0xFF));
            MemorySearchRequest request;
            std::string message;
            const uint32_t end = endValue.is_none() ? 0xFFFFFFFFu : endValue.cast<uint32_t>();
            const std::string pattern = number ? MemorySearch::NumberPattern(patternValue.cast<uint64_t>())
                                        : text ? patternValue.cast<std::string>() : std::string();
            if (!MemorySearch::BuildRequest(pattern, text ? nullptr : &bytes,
                                            mask, space, start, end, max, alignment, request, message))
            {
                py::dict d;
                d["error"] = message;
                d["code"] = DebugError::kInvalidArgument;
                return std::move(d);
            }
            request.cpu = searched;
            return StateNodeToPy(MemorySearch::ToState(request, MemorySearch::Search(self.GetContext(), request)));
        }, "Search memory for a byte pattern (MemorySearch): hex text with ?? / A? wildcards or a byte sequence; "
           "space 'cpu' (default), 'ram' (every RAM page) or a page ('ram5', 'rom2', 'cache0'); mask = hex bytes, "
           "1 bits must match. Matches: address (cpu) or page {kind, page} + offset, context_start, context "
           "(4 bytes before, the match, 4 after); cpu 'gs' / 'ms': the sound card CPU's own 64K view (space cpu only). "
           "A refusal: {error, code}",
           py::arg("pattern"), py::arg("start") = 0, py::arg("end") = py::none(), py::arg("alignment") = 1,
           py::arg("max") = 64, py::arg("space") = "", py::arg("mask") = "", py::arg("cpu") = "")

        .def("screen_digest",
             [](Emulator& self, py::object startValue, py::object endValue, bool includeBorder,
                const std::string& mode) -> py::dict {
            py::dict d;
            EmulatorContext* context = self.GetContext();
            if (!context || !context->pMemory || !context->pScreen)
            {
                d["error"] = "context not initialized";
                return d;
            }

            // One computation for every interface (ScreenDigestCompute): the same pages, surface and change tracking
            ScreenDigestQuery query;
            if (mode == "active")
                query.active = true;
            else if (mode != "default")
                throw py::value_error("mode must be 'default' or 'active'");
            if (!startValue.is_none() || !endValue.is_none())
            {
                query.range = true;
                query.start = startValue.is_none() ? 0x4000 : startValue.cast<uint16_t>();
                query.end = endValue.is_none() ? 0x7FFF : endValue.cast<uint16_t>();
                if (query.start > query.end)
                {
                    d["error"] = "start must be <= end";
                    return d;
                }
            }
            query.includeBorder = includeBorder;
            const ScreenDigestResult r = ScreenDigestCompute::Compute(context, query);
            if (!r.ok)
            {
                d["error"] = r.error;
                return d;
            }
            if (r.range)
            {
                d["range_start"] = r.start;
                d["range_end"] = r.end;
                d["range_digest"] = r.rangeDigest;
            }
            else if (r.deviceSurface)
            {
                // A picture outside the RAM pages (the Sprinter's video RAM)
                py::dict activeSurface;
                activeSurface["video_mode"] = r.videoMode;
                activeSurface["memory"] = r.surface.name;
                activeSurface["bytes"] = r.surface.bytes;
                activeSurface["digest"] = r.surface.digest;
                d["active_surface"] = activeSurface;
            }
            else
            {
                if (r.activeSurface)
                {
                    py::dict activeSurface;
                    activeSurface["video_mode"] = r.videoMode;
                    py::list pages;
                    for (uint16_t page : r.activePages)
                        pages.append(page);
                    activeSurface["pages"] = pages;
                    d["active_surface"] = activeSurface;
                }
                py::dict perBank;
                for (const auto& [page, digest] : r.banks)
                    perBank[py::int_(page)] = digest;
                d["banks"] = perBank;
            }
            if (r.includeBorder)
                d["border_color"] = r.border;
            d["combined"] = r.combined;
            d["frame"] = r.frame;
            d["algorithm"] = "fnv1a-64";
            d["changed"] = r.changed;
            d["previous_digest"] = r.previousDigest;
            if (r.previousFrame != 0)
                d["previous_digest_frame"] = r.previousFrame;
            return d;
        }, "Screen-area FNV-1a-64 digest (change detection without pixel transfer)",
           py::arg("start") = py::none(), py::arg("end") = py::none(), py::arg("include_border") = true,
           py::arg("mode") = "default")

        .def("ports_map", [](Emulator& self) -> py::dict {
            py::dict d;
            EmulatorContext* context = self.GetContext();
            if (!context || !context->pPortDecoder)
            {
                d["error"] = "context not initialized";
                return d;
            }

            auto portHex = [](uint16_t value) {
                char text[8];
                std::snprintf(text, sizeof(text), "0x%04X", value);
                return std::string(text);
            };

            d["model"] = Config::GetModelFullName(context->config.mem_model);

            py::list entries;
            for (const PortMapEntry& entry : context->pPortDecoder->getPortMapEntries())
            {
                py::dict item;
                item["port"] = portHex(entry.port);
                item["mask"] = portHex(entry.mask);
                item["match"] = portHex(entry.match);
                item["device"] = entry.device;
                item["gate"] = entry.gate ? py::object(py::str(entry.gate)) : py::object(py::none());

                // Tagged registry fields (P1-2): names from the core single
                // source - identical strings on WebAPI /ports, MCP and Lua
                py::list tagNames;
                for (const std::string& tagName : PortTagSetToStrings(entry.tags))
                    tagNames.append(tagName);
                item["tags"] = tagNames;  // empty list = untagged row
                const char* latchName = PagingLatchToString(entry.latch);
                item["latch"] = latchName ? py::object(py::str(latchName)) : py::object(py::none());
                if (latchName)
                {
                    // The latch's value now, and decoded (PortDecoder::ReadPagingLatch / DecodePagingLatch)
                    const uint32_t value = PortDecoder::ReadPagingLatch(entry.latch, context->emulatorState);
                    item["latch_value"] = value;
                    py::dict fields;
                    for (const DecodedLatchField& field :
                         DecodePagingLatch(entry.latch, value, context->config.mem_model, context->config.ramsize))
                    {
                        if (field.isBool)
                            fields[py::str(field.key)] = field.boolValue;
                        else
                            fields[py::str(field.key)] = field.intValue;
                    }
                    item["latch_fields"] = fields;
                }

                entries.append(item);
            }
            d["entries"] = entries;

            bool mouseDecoded = false;
            std::string mouseNote;
            context->pPortDecoder->GetMouseRoutingState(mouseDecoded, mouseNote);

            const CONFIG& config = context->config;
            const EmulatorState& state = context->emulatorState;
            py::dict live;
            live["trdos_active"] = (state.flags & (CF_TRDOS | CF_DOSPORTS)) != 0;
            live["mouse_ports_decoded"] = mouseDecoded;
            live["mouse_routing_note"] = mouseNote;
            const bool scorpion = IsScorpionModel(config.mem_model);
            if (scorpion)
                live["shadow_monitor_paged"] = (state.p1FFD & 0x02) != 0;
            else
                live["shadow_monitor_paged"] = py::none();  // latch does not exist on this model
            // Sprinter: the map / DOS / PN5 the port table is read with now (as WebAPI /ports)
            if (config.mem_model == MM_SPRINTER)
            {
                const StateNode sprinter = DeviceState::Sprinter(context);
                if (const StateNode* decoderNode = sprinter.find("decoder"))
                    live["sprinter_port_table"] = StateNodeToPy(*decoderNode);
            }
            d["live"] = live;
            return d;
        }, "Static port map: which devices answer which I/O ports on this model, "
           "under which gating conditions, plus the live routing flags")

        .def("paging_state", [](Emulator& self) -> py::dict {
            py::dict d;
            EmulatorContext* context = self.GetContext();
            if (!context || !context->pPortDecoder || !context->pMemory)
            {
                d["error"] = "context not initialized";
                return d;
            }

            auto hexByte = [](uint32_t value) {
                char text[8];
                std::snprintf(text, sizeof(text), "0x%02X", value);
                return std::string(text);
            };
            auto hexWord = [](uint16_t value) {
                char text[8];
                std::snprintf(text, sizeof(text), "0x%04X", value);
                return std::string(text);
            };

            const CONFIG& config = context->config;
            const EmulatorState& state = context->emulatorState;
            Memory& memory = *context->pMemory;
            PortDecoder* decoder = context->pPortDecoder;
            ROM* rom = context->pCore ? context->pCore->GetROM() : nullptr;

            d["model"] = Config::GetModelFullName(config.mem_model);
            if (IsProfiModel(config.mem_model))
            {
                // The board, its sync PROM and the keyboard on its connector (as GET /state/paging)
                d["profi_board"] = config.mem_model == MM_PROFI3 ? "v3" : "v5";
                d["profi_sync_prom"] = ProfiSyncPromName(
                    ProfiResolveSyncProm(static_cast<ProfiSyncProm>(config.profi_sync_prom), config.mem_model));
                d["profi_keyboard"] = ProfiKeyboardName(ProfiKeyboardInForce(context));
                // The hi-res clocks (design-hires.md): the CPU clock there (no turbo), the v5's ZQ3 and SB7
                d["profi_hires_cpu_hz"] = ProfiHiresCpuHz(config);
                d["profi_zq3_mhz"] = static_cast<int>(ProfiClampZq3(config.profi_zq3_mhz));
                d["profi_ay_clock"] = (config.mem_model == MM_PROFI && config.profi_ay_clock_new) ? "new" : "old";
            }
            d["paging_locked"] = (state.p7FFD & PORT_7FFD_LOCK) != 0;
            d["trdos_active"] = (state.flags & (CF_TRDOS | CF_DOSPORTS)) != 0;

            // Latches array
            py::list latches;
            for (const PortMapEntry& entry : decoder->GetPagingLatches(Tags(PortTag::Memory)))
            {
                py::dict latch;
                latch["port"] = hexWord(entry.port);
                latch["device"] = entry.device ? entry.device : "";
                latch["gate"] = entry.gate ? py::object(py::str(entry.gate)) : py::object(py::none());

                // Tag names + latch binding from the core single source -
                // identical strings on /state/paging, MCP, CLI and Lua
                py::list tagNames;
                for (const std::string& tagName : PortTagSetToStrings(entry.tags))
                    tagNames.append(tagName);
                latch["tags"] = tagNames;
                const char* latchName = PagingLatchToString(entry.latch);
                latch["latch"] = latchName ? py::object(py::str(latchName)) : py::object(py::none());

                uint32_t value = PortDecoder::ReadPagingLatch(entry.latch, state);
                latch["value"] = hexByte(value);

                // Decoded bits: core §5.1 dictionary (DecodePagingLatch) with
                // native ints/bools, matching /state/paging verbatim
                py::dict decoded;
                for (const DecodedLatchField& field : DecodePagingLatch(entry.latch, value, config.mem_model, config.ramsize))
                {
                    if (field.isBool)
                        decoded[field.key.c_str()] = field.boolValue;
                    else
                        decoded[field.key.c_str()] = field.intValue;
                }
                if (decoded.size() > 0)
                    latch["decoded"] = decoded;
                latches.append(latch);
            }
            d["latches"] = latches;

            // Banks array
            py::list banks;
            const char* ranges[] = {"0x0000-0x3FFF", "0x4000-0x7FFF", "0x8000-0xBFFF", "0xC000-0xFFFF"};
            for (int i = 0; i < 4; ++i)
            {
                py::dict bank;
                bank["bank"] = i;
                bank["address_range"] = ranges[i];

                if (i == 0 && memory.IsBank0ROM())
                {
                    bank["type"] = "ROM";
                    uint8_t romPage = memory.GetROMPage();
                    bank["page"] = static_cast<int>(romPage);
                    if (rom)
                    {
                        uint8_t* pagePtr = memory.ROMPageHostAddress(romPage);
                        if (pagePtr)
                        {
                            std::string sig = rom->CalculateSignature(pagePtr, 0x4000);
                            // GetROMPageTitle carries the "Unknown ROM, <digest>"
                            // fallback and names blank pages and copies; role =
                            // core layout table (§5.2) - a role/name mismatch is
                            // the wrong-ROM signal
                            bank["name"] = rom->GetROMPageTitle(romPage);
                            bank["signature"] = sig;
                        }
                        bank["role"] = rom->GetROMPageRole(romPage);
                    }
                }
                else
                {
                    bank["type"] = "RAM";
                    switch (i) {
                        case 0: bank["page"] = static_cast<int>(memory.GetRAMPageForBank0()); break;
                        case 1: bank["page"] = static_cast<int>(memory.GetRAMPageForBank1()); break;
                        case 2: bank["page"] = static_cast<int>(memory.GetRAMPageForBank2()); break;
                        case 3: bank["page"] = static_cast<int>(memory.GetRAMPageForBank3()); break;
                    }
                }
                // The CPU waits for the video logic there (Core::IsSlotContended)
                bank["contended"] = context->pCore && context->pCore->IsSlotContended(static_cast<uint8_t>(i));
                // A write reaches the page (the mapper's view: ROM, TS-Conf W0_WE, ...)
                bank["writable"] = memory.IsWindowWritable(static_cast<uint8_t>(i));
                banks.append(bank);
            }

            // Sprinter: the PLD maps the windows - kind and physical page from DeviceState::SprinterPaging
            // (the /state/paging view), and the whole view as `sprinter`
            if (config.mem_model == MM_SPRINTER)
            {
                const StateNode sprinter = DeviceState::SprinterPaging(context);
                if (const StateNode* windows = sprinter.find("windows"))
                {
                    for (size_t i = 0; i < windows->items.size() && i < 4; i++)
                    {
                        py::dict bank = banks[i].cast<py::dict>();
                        if (const StateNode* kind = windows->items[i].find("kind"))
                            bank["type"] = kind->s;
                        if (const StateNode* page = windows->items[i].find("page"))
                            bank["page"] = page->i;
                    }
                }
                d["sprinter"] = StateNodeToPy(sprinter);
            }
            // GMX: the card's register file (the /state/paging `gmx` view)
            if (config.mem_model == MM_GMX)
                d["gmx"] = StateNodeToPy(DeviceState::GmxPaging(context));
            // Pentagon 2.666 LE: the window maps and the board latches (the /state/paging `p2666` view)
            if (config.mem_model == MM_P2666)
                d["p2666"] = StateNodeToPy(DeviceState::P2666Paging(context));
            d["banks"] = banks;
            return d;
        }, "Tagged paging latches + bank table (P1-2 design)")

        // Beam and video debug translation (PLAN #42): the same DeviceState reports every interface returns
        .def("beam_position", [](Emulator& self) -> py::object {
            return StateNodeToPy(DeviceState::VideoBeam(self.GetContext()));
        }, "Raster beam position and zone at the current t-state, plus the layer pixel under it (layers)")
        .def("video_layout", [](Emulator& self) -> py::object {
            return StateNodeToPy(DeviceState::VideoLayout(self.GetContext()));
        }, "Current video mode: layers, beam windows, framebuffer placement")
        .def("video_pixel", [](Emulator& self, unsigned x, unsigned y, unsigned layer) -> py::object {
            return StateNodeToPy(DeviceState::VideoPixel(self.GetContext(), layer, x, y));
        }, "Memory, registers and palette cell behind a surface pixel", py::arg("x"), py::arg("y"), py::arg("layer") = 0)
        .def("video_pixel_at", [](Emulator& self, unsigned t) -> py::object {
            return StateNodeToPy(DeviceState::VideoPixelAtBeam(self.GetContext(), t));
        }, "The same for the point under the beam at a frame T-state (layer pixel or border)", py::arg("t"))
        .def("video_address", [](Emulator& self, unsigned page, unsigned offset) -> py::object {
            return StateNodeToPy(DeviceState::VideoAddress(self.GetContext(), page, offset));
        }, "Pixels a RAM byte (page, offset 0..0x3FFF) feeds", py::arg("page"), py::arg("offset"))
        .def("video_address_in", [](Emulator& self, const std::string& space, unsigned offset, unsigned page) -> py::object {
            return StateNodeToPy(DeviceState::VideoAddressIn(self.GetContext(), space, page, offset));
        }, "Pixels a byte of a space feeds: ram (page, offset), sprite_ram (attribute word, byte offset) or "
           "palette (16-bit cell, byte offset)", py::arg("space"), py::arg("offset"), py::arg("page") = 0)
        .def("video_address_z80", [](Emulator& self, unsigned address) -> py::object {
            return StateNodeToPy(DeviceState::VideoAddressZ80(self.GetContext(), address));
        }, "Pixels the byte at a Z80 address feeds (current paging)", py::arg("address"))
        .def("video_changes", [](Emulator& self, unsigned frames) -> py::object {
            return StateNodeToPy(DeviceState::VideoChanges(self.GetContext(), frames));
        }, py::arg("frames") = 2,
           "Video change log: per frame the latches at its start, every latch change (t, line, t_in_line, pc, changes 'old -> new') and palette / mode table write counts; frames 1 = the last completed frame, 2 = also the current one (paused)")
        .def("video_text", [](Emulator& self, unsigned layer) -> py::object {
            return StateNodeToPy(DeviceState::VideoText(self.GetContext(), layer));
        }, "Text grid of a text mode (ATM / ZX-Evo)", py::arg("layer") = 0)
        // The operation log (machine state coordinator): reset, snapshot load, media changes, refusals included - the
        // OperationsStatus report every interface returns. since: entries after that seq; limit: the newest N (0: all)
        .def("operations", [](Emulator& self, uint64_t since, uint64_t limit) -> py::object {
            return StateNodeToPy(OperationsStatus::Report(&self, since, static_cast<size_t>(limit)));
        }, py::arg("since") = 0, py::arg("limit") = 0,
           "Operation log: reset, snapshot load, media changes, refusals; {mode, last_seq, capacity, entries[]}")
        // Temporal effects (ZX DLSS de-flicker): status and switch, the TemporalStatus report every interface returns
        .def("video_temporal", [](Emulator& self) -> py::object {
            return StateNodeToPy(TemporalStatus::Report(self.GetContext()));
        }, "ZX DLSS de-flicker status: algorithm, active, video / audio delay, frame counters, timing, algorithms")
        .def("video_temporal_set", [](Emulator& self, const std::string& name) -> py::object {
            if (!TemporalStatus::Set(self.GetContext(), name))
            {
                StateNode error = StateNode::Object();
                error["ok"] = false;
                error["error"] = "Unknown temporal algorithm '" + name + "'. Valid: " + TemporalStatus::OfferedList() + ", off";
                return StateNodeToPy(error);
            }
            return StateNodeToPy(TemporalStatus::Report(self.GetContext()));
        }, "Switch the ZX DLSS de-flicker: an algorithm name, or \"\" / \"off\"; returns the new status", py::arg("name"))
        // GUI window display settings (GPU, CRT effects / profile, temporal blending): the WindowDisplay report every
        // interface returns. Both wait for the GUI thread, which may want the GIL meanwhile
        .def("window_display", [](Emulator&) -> py::object {
            WindowDisplay::Result r;
            {
                py::gil_scoped_release release;
                r = WindowDisplay::Get();
            }
            return StateNodeToPy(r.Ok() ? WindowDisplay::Report(r.settings) : WindowDisplay::ErrorNode(r));
        }, "The GUI window's display settings: backend, gpu_available, gpu, crt, crt_profile, crt_profiles, blending, "
           "blending_frames, blending_weights, blending_decay, emulator, fullscreen, view, views, scale, integer_scale, toolbar, status_bar, hud, "
           "hud_theme, hud_themes, hud_notices, osd_keyboard, osd_keyboard_picture, osd_keyboard_pictures, "
           "osd_keyboard_style, osd_keyboard_styles, next_layers, "
           "next_layers_mode, next_layers_shown; {ok: False, error, kind: 'no-window'} headless")
        .def("window_display_set", [](Emulator&, const py::kwargs& changes) -> py::object {
            WindowDisplayChange change;
            for (const auto& item : changes)
            {
                const std::string key = py::str(item.first);
                const py::handle value = item.second;
                std::string word;
                WindowDisplay::Result bad;
                bad.status = WindowDisplay::Status::BadParameter;
                // hud_notices={'ram-page': False}, next_layers_shown={'sprites': False}: one key each
                const char* prefix = key == "hud_notices" ? WindowDisplay::kHudNoticePrefix
                                     : key == "next_layers_shown" ? WindowDisplay::kNextLayerPrefix
                                                                  : nullptr;
                if (prefix != nullptr && py::isinstance<py::dict>(value))
                {
                    for (const auto& entry : value.cast<py::dict>())
                    {
                        const std::string onOff = py::isinstance<py::bool_>(entry.second)
                                                      ? (entry.second.cast<bool>() ? "on" : "off")
                                                      : std::string("?");
                        if (!WindowDisplay::ApplyWord(change, prefix + std::string(py::str(entry.first)), onOff,
                                                      bad.error))
                            return StateNodeToPy(WindowDisplay::ErrorNode(bad));
                    }
                    continue;
                }
                if (py::isinstance<py::bool_>(value))
                    word = value.cast<bool>() ? "on" : "off";
                else if (py::isinstance<py::float_>(value))
                    word = WindowDisplay::NumberWord(value.cast<double>());
                else if (py::isinstance<py::int_>(value) || py::isinstance<py::str>(value))
                    word = py::str(value);
                if (word.empty())
                    bad.error = "'" + key + "' takes a bool, a number or a str";
                if (!bad.error.empty() || !WindowDisplay::ApplyWord(change, key, word, bad.error))
                    return StateNodeToPy(WindowDisplay::ErrorNode(bad));
            }
            WindowDisplay::Result r;
            {
                py::gil_scoped_release release;
                r = WindowDisplay::Set(change);
            }
            return StateNodeToPy(r.Ok() ? WindowDisplay::Report(r.settings) : WindowDisplay::ErrorNode(r));
        }, "Change the GUI window's display settings, the way the View menu does: any of gpu=, crt=, blending=, "
           "fullscreen=, integer_scale=, toolbar=, status_bar=, hud=, osd_keyboard=, next_layers= (bool), crt_profile= (one of "
           "crt_profiles: none, basic, ...), blending_frames= (2..5), blending_weights= ('equal', 'exponential'), "
           "blending_decay= (0.1..0.9), view= ('full', 'screen', 'content'), scale= (1..4), hud_theme= (one of hud_themes), hud_notices= ({id: bool}), "
           "osd_keyboard_picture= (one of osd_keyboard_pictures), osd_keyboard_style= ('photo', 'schematic', 'hybrid'), "
           "next_layers_mode= ('layers', 'composed', 'winner'), "
           "next_layers_shown= ({'ula'|'layer2'|'tilemap'|'sprites': bool}); returns the settings after the change, "
           "or {ok: False, error, kind}")
        .def("window_crt_params", [](Emulator&) -> py::object {
            WindowDisplay::ParametersResult r;
            {
                py::gil_scoped_release release;
                r = WindowDisplay::GetCrtParameters();
            }
            return StateNodeToPy(r.Ok() ? WindowDisplay::CrtParametersReport(r.parameters) : WindowDisplay::ErrorNode(r));
        }, "The active CRT profile's parameters: {profile, kind (preset | profile | none), parameters: [{name, "
           "description, value, initial, minimum, maximum, step}]}; {ok: False, error, kind} headless")
        .def("window_crt_params_set", [](Emulator&, const py::dict& values, const py::dict& steps,
                                          const py::object& reset) -> py::object {
            CrtParameterChange change;
            WindowDisplay::ParametersResult bad;
            bad.status = WindowDisplay::Status::BadParameter;
            auto numbers = [&](const py::dict& dict, std::vector<std::pair<std::string, double>>& out) {
                for (const auto& entry : dict)
                {
                    if (!py::isinstance<py::float_>(entry.second) && !py::isinstance<py::int_>(entry.second))
                    {
                        bad.error = "A parameter takes a number: {name: value}";
                        return false;
                    }
                    out.emplace_back(std::string(py::str(entry.first)), entry.second.cast<double>());
                }
                return true;
            };
            if (!numbers(values, change.values) || !numbers(steps, change.steps))
                return StateNodeToPy(WindowDisplay::ErrorNode(bad));
            if (py::isinstance<py::bool_>(reset))
                change.resetAll = reset.cast<bool>();
            else if (py::isinstance<py::str>(reset))
                change.reset.push_back(reset.cast<std::string>());
            else if (py::isinstance<py::list>(reset))
                for (const py::handle name : reset.cast<py::list>())
                    change.reset.push_back(std::string(py::str(name)));
            WindowDisplay::ParametersResult r;
            {
                py::gil_scoped_release release;
                r = WindowDisplay::SetCrtParameters(change);
            }
            return StateNodeToPy(r.Ok() ? WindowDisplay::CrtParametersReport(r.parameters) : WindowDisplay::ErrorNode(r));
        }, "Change the active CRT profile's parameters: values={name: value}, steps={name: steps} (a dial's), "
           "reset=True | name | [names]; returns the parameters after it, or {ok: False, error, kind}",
           py::arg("values") = py::dict(), py::arg("steps") = py::dict(), py::arg("reset") = py::none())
        // The GUI window recording (the picture as drawn, CRT and all, the on-screen keyboard, the machine's sound): the
        // WindowRecording report every interface returns. They wait for the GUI thread, which may want the GIL meanwhile
        .def("window_record", [](Emulator& self, const std::string& path, const py::kwargs& options) -> py::object {
            WindowRecordingRequest request;
            request.path = path;
            for (const auto& item : options)
            {
                const std::string key = py::str(item.first);
                const py::handle value = item.second;
                WindowRecording::Result bad;
                bad.status = WindowRecording::Status::BadParameter;
                std::string word;
                if (py::isinstance<py::bool_>(value))
                    word = value.cast<bool>() ? "on" : "off";
                else if (py::isinstance<py::float_>(value))
                    word = WindowDisplay::NumberWord(value.cast<double>());
                else if (py::isinstance<py::int_>(value) || py::isinstance<py::str>(value))
                    word = py::str(value);
                else
                    bad.error = "'" + key + "' takes a bool, a number or a str";
                if (!bad.error.empty() || !WindowRecording::ApplyWord(request, key, word, bad.error))
                    return StateNodeToPy(WindowRecording::ErrorNode(bad));
            }
            WindowRecording::Result r;
            {
                py::gil_scoped_release release;
                r = WindowRecording::Start(self.GetId(), request);
            }
            return StateNodeToPy(r.Ok() ? WindowRecording::Report(r.recording) : WindowRecording::ErrorNode(r));
        }, "Record the GUI window as it draws (CRT and all) with the on-screen keyboard and the machine's sound, one "
           "video frame per emulated frame, to path (.mov: prores, .mp4: h264): keyboard= ('default', a picture id, "
           "False), codec= ('prores', 'h264'), audio= (bool), fps= (1..100, audio=False only), scale= (1..4), "
           "hardware= / fit= (booleans), picture_height= (0..4320: the CRT drawn at that height), width= / height= (the frame), layout= ('below', 'side'), "
           "transfer= ('auto', the default: nv12 where the file is 4:2:0 anyway, yuv444 for a 4:4:4 encoder up to 1080p, "
           "else picture; 'picture': the window's picture scaled by ffmpeg; 'nv12': the frame at its size as NV12, "
           "4:2:0, for a GPU encoder; 'yuv444': the same in planar 4:4:4); returns {recording, path, keyboard, frames, width, height, fps, audio, "
           "sample_rate, audio_samples, transfer} or {ok: False, error, kind}",
           py::arg("path"))
        .def("window_record_frames", [](Emulator& self, int frames) -> py::object {
            execution::script::Check(self, execution::Origin::Python);
            WindowRecording::Result r;
            {
                py::gil_scoped_release release;
                r = WindowRecording::RunFrames(self, frames);
            }
            if (!r.Ok())
                return StateNodeToPy(WindowRecording::ErrorNode(r));
            StateNode report = WindowRecording::Report(r.recording);
            report["ran"] = r.ran;
            return StateNodeToPy(report);
        }, "A paused machine runs frames frames (1..100000), each one drawn by the window and recorded before the next; "
           "returns the recording's status with ran", py::arg("frames"))
        .def("window_record_stop", [](Emulator&) -> py::object {
            WindowRecording::Result r;
            {
                py::gil_scoped_release release;
                r = WindowRecording::Stop();
            }
            return StateNodeToPy(r.Ok() ? WindowRecording::Report(r.recording) : WindowRecording::ErrorNode(r));
        }, "Finish the window recording (waits for ffmpeg, muxes the sound in); returns its last status")
        .def("window_record_status", [](Emulator&) -> py::object {
            WindowRecording::Result r;
            {
                py::gil_scoped_release release;
                r = WindowRecording::Get();
            }
            return StateNodeToPy(r.Ok() ? WindowRecording::Report(r.recording) : WindowRecording::ErrorNode(r));
        }, "The GUI window recording's status: {recording, path, keyboard, frames, width, height, fps, audio, "
           "sample_rate, audio_samples}")
        .def("video_viewport", [](Emulator& self) -> py::object {
            return StateNodeToPy(VideoViewport::Report(self));
        }, "The overscan frame and its viewport: {overscan, overscan_available, viewport, viewports, framebuffer, "
           "display, video_mode}")
        .def("video_viewport_set", [](Emulator& self, const std::string& name) -> py::object {
            const VideoViewport::Result r = VideoViewport::SetViewport(self, name);
            if (!r.Ok())
            {
                StateNode error = StateNode::Object();
                error["ok"] = false;
                error["error"] = r.error;
                return StateNodeToPy(error);
            }
            return StateNodeToPy(VideoViewport::Report(self));
        }, "Crop the overscan frame: 'full', 'symmetric', 'standard', 'screen_only', 'next' or 'prev' (overscan on: "
           "feature 'overscan'); returns the viewport report, or {ok: False, error}", py::arg("name"))

        .def("frame_cost", [](Emulator& self) -> py::dict {
            py::dict d;
            EmulatorContext* context = self.GetContext();
            if (!context) { d["error"] = "no context"; return d; }

            const CONFIG& config = context->config;
            const EmulatorState& state = context->emulatorState;

            const uint64_t frameBudget = static_cast<uint64_t>(config.frame) * state.current_z80_frequency_multiplier;
            const uint64_t lastHalted = state.tstates_halted_last;
            const uint64_t lastActive = frameBudget > lastHalted ? frameBudget - lastHalted : 0;

            py::dict last;
            last["tstates_total"] = frameBudget;
            last["tstates_halted"] = lastHalted;
            last["tstates_active"] = lastActive;
            last["halted_percent"] = frameBudget ? lastHalted * 100.0 / frameBudget : 0.0;
            d["last"] = last;

            py::dict average;
            average["frames"] = static_cast<uint64_t>(state.frame_cost_frames);
            average["tstates_total"] = static_cast<uint64_t>(state.tstates_frame_total);
            average["tstates_halted"] = static_cast<uint64_t>(state.tstates_halted_total);
            average["tstates_active"] = static_cast<uint64_t>(state.tstates_frame_total - state.tstates_halted_total);
            d["average"] = average;
            // The wait accounting while it is on (waits('start')): the poll loops' part of the active time
            const StateNode waitsNode = waits::FrameCostNode(self);
            if (waitsNode.kind == StateNode::Kind::Object)
            {
                uint64_t wait = 0;
                for (const auto& [key, value] : waitsNode.members)
                    if (key == "last_frame_wait_tstates")
                        wait = std::min<uint64_t>(static_cast<uint64_t>(value.i), lastActive);
                last["tstates_wait"] = wait;
                last["tstates_work"] = lastActive - wait;
                d["waits"] = StateNodeToPy(waitsNode);
            }
            return d;
        }, "Halt/active cost of the last frame plus session averages (and the poll loops' wait while waits is on)")

        .def("coverage_start", [](Emulator& self, bool keep) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            CoverageAnalyzer* coverage = manager ? manager->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr;
            if (!coverage || !manager) { d["error"] = "coverage analyzer not available"; return d; }

            if (!keep)
                coverage->clear();
            d["success"] = manager->activate("coverage");
            d["recording"] = coverage->isRecording();
            return d;
        }, "Start a coverage session", py::arg("keep") = false)

        .def("coverage_stop", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            if (!manager) { d["error"] = "analyzer manager not available"; return d; }

            d["success"] = manager->deactivate("coverage");
            return d;
        }, "Stop the coverage session (data kept for queries)")

        .def("coverage_status", [](Emulator& self, unsigned maxRanges) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            CoverageAnalyzer* coverage = manager ? manager->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr;
            if (!coverage || !manager) { d["error"] = "coverage analyzer not available"; return d; }

            const size_t executedCount = coverage->getExecutedCount();
            d["active"] = manager->isActive("coverage");
            d["recording"] = coverage->isRecording();
            d["executed_count"] = executedCount;
            d["coverage_percent"] = executedCount * 100.0 / 65536.0;
            d["instructions"] = static_cast<uint64_t>(coverage->getInstructionCount());

            py::list ranges;
            for (const auto& range : coverage->getExecutedRanges(maxRanges))
            {
                py::dict item;
                item["start"] = range.first;
                item["end"] = range.second;
                ranges.append(item);
            }
            d["ranges"] = ranges;
            return d;
        }, "Coverage summary with executed ranges", py::arg("max_ranges") = 100)

        .def("coverage_gaps", [](Emulator& self, uint16_t start, uint16_t end, unsigned max) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            CoverageAnalyzer* coverage = manager ? manager->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr;
            if (!coverage || !manager) { d["error"] = "coverage analyzer not available"; return d; }

            py::list gaps;
            for (const auto& gap : coverage->getGaps(start, end, max))
            {
                py::dict item;
                item["start"] = gap.first;
                item["end"] = gap.second;
                gaps.append(item);
            }
            d["gaps"] = gaps;
            d["count"] = py::len(gaps);
            return d;
        }, "Unexecuted address gaps within [start, end]",
           py::arg("start") = 0x4000, py::arg("end") = 0xFFFF, py::arg("max") = 100)

        .def("coverage_export", [](Emulator& self, py::object path, const std::string& format, uint16_t start, uint16_t end,
                                   bool merge) -> py::dict {
            py::dict d;
            coverageexport::Options options = {{"format", format}, {"start", std::to_string(start)},
                                               {"end", std::to_string(end)}, {"merge", merge ? "true" : "false"}};
            if (!path.is_none())
                options["path"] = py::str(path).cast<std::string>();
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            const coverageexport::Result r =
                coverageexport::Export(manager ? manager->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr, options);
            if (!r.Ok()) { d["error"] = r.message; return d; }
            d["success"] = true;
            d["format"] = r.format;
            d["start"] = r.start;
            d["end"] = r.end;
            d["count"] = r.count;
            if (r.path.empty())
                d["map"] = r.text;
            else
            {
                d["path"] = r.path;
                d["merged"] = r.merged;
            }
            d["message"] = r.message;
            return d;
        }, "The coverage as SkoolKit's code execution map (one $HHHH line per executed instruction start); written to "
           "path, else returned in map",
           py::arg("path") = py::none(), py::arg("format") = "skoolkit-map", py::arg("start") = 0, py::arg("end") = 0xFFFF,
           py::arg("merge") = false)

        .def("ay_log_start", [](Emulator& self, unsigned capacity) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            AYLogAnalyzer* aylog = manager ? manager->getAnalyzer<AYLogAnalyzer>("aylog") : nullptr;
            if (!aylog || !manager) { d["error"] = "AY log analyzer not available"; return d; }

            d["success"] = manager->activate("aylog");
            aylog->setCapacity(capacity);
            d["capacity"] = static_cast<uint64_t>(aylog->getCapacity());
            return d;
        }, "Start AY register-write logging", py::arg("capacity") = 4096)

        .def("ay_log_stop", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            if (!manager) { d["error"] = "analyzer manager not available"; return d; }

            d["success"] = manager->deactivate("aylog");
            return d;
        }, "Stop AY logging (records kept for queries)")

        .def("ay_log_status", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            AYLogAnalyzer* aylog = manager ? manager->getAnalyzer<AYLogAnalyzer>("aylog") : nullptr;
            if (!aylog || !manager) { d["error"] = "AY log analyzer not available"; return d; }

            d["active"] = manager->isActive("aylog");
            d["recording"] = aylog->isRecording();
            d["entry_count"] = static_cast<uint64_t>(aylog->getEntryCount());
            d["capacity"] = static_cast<uint64_t>(aylog->getCapacity());
            d["dropped"] = static_cast<uint64_t>(aylog->getDroppedCount());
            return d;
        }, "AY log session status")

        .def("ay_log_dump", [](Emulator& self, unsigned count, py::object offsetValue) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            AYLogAnalyzer* aylog = manager ? manager->getAnalyzer<AYLogAnalyzer>("aylog") : nullptr;
            if (!aylog || !manager) { d["error"] = "AY log analyzer not available"; return d; }

            const size_t total = aylog->getEntryCount();
            const size_t offset = offsetValue.is_none() ?
                                      (total > count ? total - count : 0) :
                                      offsetValue.cast<size_t>();

            py::list records;
            for (const auto& record : aylog->getEntries(offset, count))
            {
                py::dict item;
                item["frame"] = static_cast<uint64_t>(record.frame);
                item["tacts"] = record.tacts;
                item["pc"] = record.pc;
                item["port"] = record.port;
                item["chip"] = record.chip;
                item["reg"] = record.reg;
                item["value"] = record.value;
                item["type"] = record.port == 0xFFFD ? (record.value > 0x0F ? "switch" : "select") : "write";
                records.append(item);
            }
            d["records"] = records;
            d["total"] = static_cast<uint64_t>(total);
            return d;
        }, "Dump AY log records (latest by default)",
           py::arg("count") = 20, py::arg("offset") = py::none())

        .def("audio_mixer", [](Emulator& self) -> py::object {
            return StateNodeToPy(DeviceState::AudioMixer(self.GetContext()));
        }, "Per-device mixer: master (muted, rate) and devices (source key, name, muted, solo, audible, volume, gain_db, peak, active, capturable)")
        .def("audio_mixer_set", [](Emulator& self, const std::string& source, py::object muted, py::object solo, py::object volume, py::object gainDb) -> py::object {
            auto text = [](const py::object& value) -> std::string {
                if (value.is_none())
                    return std::string();
                if (py::isinstance<py::bool_>(value))
                    return value.cast<bool>() ? "1" : "0";
                return py::str(value);
            };
            AudioMixer::Change change;
            std::string error;
            if (!AudioMixer::ChangeFromStrings(text(muted), text(solo), text(volume), text(gainDb), change, error) ||
                !AudioMixer::Apply(self.GetContext(), source, change, error))
                throw py::value_error(error);
            return StateNodeToPy(DeviceState::AudioMixer(self.GetContext()));
        }, py::arg("source"), py::arg("muted") = py::none(), py::arg("solo") = py::none(), py::arg("volume") = py::none(),
           py::arg("gain_db") = py::none(), "Set one mixer device (source key from audio_mixer(), or 'master' for muted) or channel ('ay1.a', 'gs.3'): returns the mixer")
        .def("audio_mixer_get", [](Emulator& self, const std::string& source) -> py::object {
            StateNode node;
            std::string error;
            if (!AudioMixer::Read(self.GetContext(), source, node, error))
                throw py::value_error(error);
            return StateNodeToPy(node);
        }, py::arg("source"), "One mixer row ('ay1') or channel ('ay1.a'): muted, solo, audible, volume, gain_db, peak, active, channels")
        .def("audio_levels", [](Emulator& self) -> py::object {
            return StateNodeToPy(AudioMixer::Levels(self.GetContext()));
        }, "Every mixer row's and channel's levels and mute / solo (the WebSocket topic audio.mixer)")
        .def("audio_capture_start", [](Emulator& self, double seconds, const std::string& sourceKey, const std::string& file) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            if (!context || !context->pDebugManager) { d["error"] = "debug manager not available"; return d; }

            const double maxSeconds = file.empty() ? 30.0 : AudioCaptureAnalyzer::MAX_STREAM_SECONDS;
            if (seconds < 0.01 || seconds > maxSeconds)
            {
                d["error"] = file.empty() ? "seconds must be within [0.01, 30.0] (give file= for longer)"
                                          : "seconds must be within [0.01, 86400]";
                return d;
            }

            AnalyzerManager* manager = context->pDebugManager->GetAnalyzerManager();
            AudioCaptureAnalyzer* capture =
                manager ? manager->getAnalyzer<AudioCaptureAnalyzer>("audiocapture") : nullptr;
            if (!capture || !manager) { d["error"] = "audio capture analyzer not available"; return d; }

            AudioSourceType source = AudioSourceType::MasterMix;
            std::string sourceError;
            if (!AudioMixer::Capturable(context, sourceKey, source, sourceError))
                throw py::value_error(sourceError);

            const size_t rate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;
            const size_t target = static_cast<size_t>(seconds * static_cast<double>(rate)) * 2;

            manager->activate("audiocapture");
            if (!file.empty())
            {
                // The samples go to the WAV while they come; it closes by itself at the target
                std::string streamError;
                if (!capture->startStreamCapture(file, static_cast<uint32_t>(rate), target, source, streamError))
                {
                    d["error"] = streamError;
                    return d;
                }
                d["wav_path"] = file;
            }
            else
                capture->startCapture(target, source);

            d["armed"] = capture->isCaptureArmed();
            d["source"] = AudioMixer::Key(source);
            d["target_samples"] = static_cast<uint64_t>(target);
            d["sample_rate"] = static_cast<uint64_t>(rate);
            return d;
        }, "Arm a stereo capture (source: a mixer key - beeper, ay1, covox, gs ... - for one device's own buffer; default the master mix). "
           "file: a WAV path - the samples are written there while they come (seconds up to 86400, no memory ceiling)",
           py::arg("seconds") = 1.0, py::arg("source") = "", py::arg("file") = "")

        .def("set_speed", [](Emulator& self, int multiplier) -> bool {
            if (multiplier != 1 && multiplier != 2 && multiplier != 4 && multiplier != 8 && multiplier != 16)
                throw py::value_error("speed must be 1, 2, 4, 8 or 16");
            return self.SetSpeedMultiplier(static_cast<uint8_t>(multiplier));
        }, py::arg("multiplier"),
           "Host speed multiplier (1, 2, 4, 8, 16); False while TTD records")

        .def("get_speed", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            if (!context || !context->pCore) { d["error"] = "core not available"; return d; }
            FeatureManager* fm = self.GetFeatureManager();
            d["multiplier"]   = context->pCore->GetHostSpeedMultiplier();
            d["effective"]    = context->pCore->GetSpeedMultiplier();  // with the machine's hardware turbo
            d["turbo_mode"]   = fm && fm->isEnabled(Features::kTurboMode);
            d["turbo_active"] = context->config.turbo_mode;
            d["turbo_audio"]  = context->config.turbo_mode_audio;
            return d;
        }, "Host speed multiplier, effective multiplier and turbo state")

        // Core audio rate control (same switch as CLI 'setting audio_rate',
        // WebAPI PUT settings/audio_rate and Lua set_audio_rate). Pin the
        // rate (44100..192000) for this run - never persisted to the ini;
        // 0 = auto (follow the priority chain: device > [SOUND] CoreRate >
        // 44100). Applied at the next frame boundary; deferred while a
        // recording is in progress. Returns False for unsupported rates.
        .def("set_audio_rate", [](Emulator& self, int rate) -> bool {
            auto* context = self.GetContext();
            if (!context || !context->pSoundManager) return false;
            context->pSoundManager->setCoreRatePin(static_cast<uint32_t>(rate));
            return context->pSoundManager->getCoreRatePin() == static_cast<uint32_t>(rate);
        }, py::arg("rate"),
           "Pin the core audio rate (44100..192000 Hz); 0 releases the pin (auto)")

        .def("get_audio_rate", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            if (!context || !context->pSoundManager) { d["error"] = "sound manager not available"; return d; }
            SoundManager* sound = context->pSoundManager;
            d["pin"] = sound->getCoreRatePin();  // 0 = auto
            d["core_rate"] = static_cast<uint64_t>(sound->getCoreRate());
            d["target_rate"] = static_cast<uint64_t>(sound->getTargetCoreRate());
            return d;
        }, "Core audio rate state: pin (0 = auto), effective core_rate, target_rate")

        // Sound character (same source as CLI 'setting ay_voicing|ay_punch|
        // ay_room|beeper_punch', WebAPI PUT settings/<name> and Lua
        // set_sound_character): runtime only, applied at the next frame boundary
        .def("get_sound_character", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            if (!context || !context->pSoundManager) { d["error"] = "sound manager not available"; return d; }
            for (const SoundCharacterSettings::Descriptor& desc : SoundCharacterSettings::Descriptors())
                d[desc.name] = SoundCharacterSettings::Get(*context->pSoundManager, desc.name);
            return d;
        }, "Sound character settings as text: ay_voicing, ay_punch, ay_room, beeper_punch")

        .def("set_sound_character", [](Emulator& self, const std::string& name, const std::string& value) -> py::dict {
            py::dict d;
            d["ok"] = false;
            auto* context = self.GetContext();
            if (!context || !context->pSoundManager) { d["error"] = "sound manager not available"; return d; }
            std::string error;
            if (!SoundCharacterSettings::Set(*context->pSoundManager, name, value, error))
            {
                d["error"] = error;
                return d;
            }
            d["ok"] = true;
            d["value"] = SoundCharacterSettings::Get(*context->pSoundManager, name);
            return d;
        }, py::arg("name"), py::arg("value"),
           "Set ay_voicing (headphones|classic|flat|warm|tv|small_speaker), ay_punch (on|off), ay_room (off|15db..1db) or beeper_punch (on|off)")

        .def("audio_capture_status", [](Emulator& self) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            AnalyzerManager* manager = context && context->pDebugManager ?
                                           context->pDebugManager->GetAnalyzerManager() : nullptr;
            AudioCaptureAnalyzer* capture =
                manager ? manager->getAnalyzer<AudioCaptureAnalyzer>("audiocapture") : nullptr;
            if (!capture || !manager) { d["error"] = "audio capture analyzer not available"; return d; }

            d["armed"] = capture->isCaptureArmed();
            d["complete"] = capture->isCaptureComplete();
            d["captured_samples"] = static_cast<uint64_t>(capture->getCapturedSamples());
            d["target_samples"] = static_cast<uint64_t>(capture->getTargetSamples());
            d["to_file"] = capture->isStreaming();
            if (capture->isStreaming())
            {
                d["wav_path"] = capture->getStreamPath();
                d["file_closed"] = capture->isStreamClosed();
                d["file_failed"] = capture->hasStreamFailed();
            }
            return d;
        }, "Audio capture progress (to_file / wav_path / file_closed for a capture written to a file)")

        .def("audio_capture_result", [](Emulator& self, py::object pathValue) -> py::dict {
            py::dict d;
            auto* context = self.GetContext();
            if (!context || !context->pDebugManager) { d["error"] = "debug manager not available"; return d; }

            AnalyzerManager* manager = context->pDebugManager->GetAnalyzerManager();
            AudioCaptureAnalyzer* capture =
                manager ? manager->getAnalyzer<AudioCaptureAnalyzer>("audiocapture") : nullptr;
            if (!capture || !manager) { d["error"] = "audio capture analyzer not available"; return d; }

            if (capture->isStreaming())
            {
                // The audio is in the WAV, not in memory: nothing to analyze
                if (!capture->isStreamClosed())
                {
                    d["error"] = "the capture file is still being written - poll audio_capture_status";
                    return d;
                }
                const size_t streamRate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;
                const size_t streamFrames = capture->getCapturedSamples() / 2;
                d["frames"] = static_cast<uint64_t>(streamFrames);
                d["sample_rate"] = static_cast<uint64_t>(streamRate);
                d["duration_seconds"] = static_cast<double>(streamFrames) / streamRate;
                d["complete"] = capture->isCaptureComplete();
                d["wav_path"] = capture->getStreamPath();
                d["file_failed"] = capture->hasStreamFailed();
                return d;
            }

            const auto& buffer = capture->getBuffer();
            const size_t frames = std::min(buffer.size(), capture->getCapturedSamples()) / 2;
            if (frames == 0)
            {
                d["error"] = "no captured audio — call audio_capture_start first";
                return d;
            }

            const size_t rate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;

            double peak[2] = {0.0, 0.0};
            double sumSquares[2] = {0.0, 0.0};
            for (size_t frame = 0; frame < frames; frame++)
            {
                for (int channel = 0; channel < 2; channel++)
                {
                    const double normalized = static_cast<double>(buffer[frame * 2 + channel]) / 32768.0;
                    const double magnitude = std::fabs(normalized);
                    if (magnitude > peak[channel])
                        peak[channel] = magnitude;
                    sumSquares[channel] += normalized * normalized;
                }
            }

            d["frames"] = static_cast<uint64_t>(frames);
            d["sample_rate"] = static_cast<uint64_t>(rate);
            d["duration_seconds"] = static_cast<double>(frames) / rate;
            d["complete"] = capture->isCaptureComplete();
            d["left_peak"] = peak[0];
            d["left_rms"] = std::sqrt(sumSquares[0] / frames);
            d["right_peak"] = peak[1];
            d["right_rms"] = std::sqrt(sumSquares[1] / frames);

            if (!pathValue.is_none())
            {
                const std::string path = pathValue.cast<std::string>();
                TinyWav wav{};
                if (tinywav_open_write(&wav, 2, static_cast<int32_t>(rate), TW_INT16, TW_INTERLEAVED,
                                       path.c_str()) == 0)
                {
                    tinywav_write_i(&wav, const_cast<void*>(static_cast<const void*>(buffer.data())),
                                    static_cast<int>(frames));
                    tinywav_close_write(&wav);
                    d["saved"] = path;
                }
                else
                {
                    d["save_error"] = "failed to open wav";
                }
            }
            return d;
        }, "Capture stats (peak/RMS per channel) with optional WAV export",
           py::arg("path") = py::none())

        // Section timing (SectionTimerAnalyzer): the machine runs at full speed, interrupts accounted; behind the
        // feature 'sectiontimer' (feature_set('sectiontimer', True))
        .def("section_timer_start", [](Emulator& self, const std::vector<std::string>& sections,
                                       const std::vector<std::string>& breakIf, const std::vector<std::string>& extra,
                                       bool recursive, uint32_t frameT, size_t capacity, bool stack,
                                       py::object opcodes, const std::vector<std::string>& opcodePairs,
                                       const std::string& spansFile) -> py::object {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            SectionTimerAnalyzer::Spec spec;
            spec.sections = sections;
            spec.breakIf = breakIf;
            spec.extra = extra;
            spec.recursive = recursive;
            spec.frameT = frameT;
            spec.capacity = capacity;
            spec.stack = stack;
            if (!opcodes.is_none())
                spec.opcodes = opcodes.cast<bool>() ? SectionTimerAnalyzer::Opcodes::On : SectionTimerAnalyzer::Opcodes::Off;
            spec.opcodePairs = opcodePairs;
            spec.spansFile = spansFile;
            std::string error;
            if (!timer->Start(spec, error))
                throw py::value_error(error);
            return py::module_::import("json").attr("loads")(SectionTimerAnalyzer::ToJson(timer->GetResult(0, 0)));
        }, "Start the section timer: sections = NAME (labels NAME, NAME.End) or 'name=ENTRY:EXIT[,EXIT]' (none: every "
           "X with an X.End), 'name=ENTRY:' a period section, a trailing '@T' a budget (default: the frame); spans_file = "
           "an Inspeccy span statistics file; break_if = '[net:]NAME<op>T' pauses at that pass's exit; stack = keep the top 8 stack "
           "words a pass; opcodes = False: no opcode markers (default op1 = LD B,B / LD C,C, op2 = LD D,D / LD E,E, "
           "not on Sprinter or Next); opcode_pairs = '[name=]START:END'. Returns the results without passes "
           "(opcode_markers.text says which opcode markers are on). ValueError when the feature is off",
           py::arg("sections") = std::vector<std::string>{}, py::arg("break_if") = std::vector<std::string>{},
           py::arg("extra") = std::vector<std::string>{}, py::arg("recursive") = false, py::arg("frame_t") = 0u,
           py::arg("capacity") = SectionTimerAnalyzer::kDefaultCapacity, py::arg("stack") = false,
           py::arg("opcodes") = py::none(), py::arg("opcode_pairs") = std::vector<std::string>{},
           py::arg("spans_file") = std::string())
        .def("section_timer_markers", [](Emulator& self) -> py::object {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            SectionTimerAnalyzer::OpcodeMarkers markers;
            const std::vector<SectionTimerAnalyzer::Section> pairs = timer->ListPairs(&markers);
            return py::module_::import("json").attr("loads")(
                SectionTimerAnalyzer::PairsJson(pairs, markers, timer->IsActive()));
        }, "The section timer's marker pairs (address and opcode, with names) and its opcode markers' state: "
           "{active, pairs, opcode_markers}")
        .def("section_timer_add", [](Emulator& self, const std::string& kind, const std::string& pair) {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            if (kind != "address" && kind != "opcode")
                throw py::value_error("kind is address or opcode: " + kind);
            std::string error;
            if (!timer->AddPair(kind == "opcode" ? SectionTimerAnalyzer::Kind::Opcode : SectionTimerAnalyzer::Kind::Address,
                                pair, error))
                throw py::value_error(error);
        }, "Add a marker pair, also while the timer runs: kind 'address' with 'name=ENTRY:EXIT[,EXIT]' or 'opcode' "
           "with '[name=]START:END'. ValueError with the reason",
           py::arg("kind"), py::arg("pair"))
        .def("section_timer_update", [](Emulator& self, const std::string& name, const std::string& pair) {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            std::string error;
            if (!timer->UpdatePair(name, pair, error))
                throw py::value_error(error);
        }, "Replace the pair NAME (its results are dropped, the others stay)", py::arg("name"), py::arg("pair"))
        .def("section_timer_remove", [](Emulator& self, const std::string& name) {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            std::string error;
            if (!timer->RemovePair(name, error))
                throw py::value_error(error);
        }, "Remove the pair NAME with its results", py::arg("name"))
        .def("section_timer_opcodes", [](Emulator& self, bool enabled) {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            std::string error;
            if (!timer->SetOpcodeMarkers(enabled, error))
                throw py::value_error(error);
        }, "Switch the opcode markers on or off (ValueError on Sprinter / Next)", py::arg("enabled"))
        .def("section_timer_stop", [](Emulator& self) -> bool {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            return timer && timer->Stop();
        }, "Disarm the section timer; the results stay. False when it was not running")
        .def("section_timer_clear", [](Emulator& self) {
            if (SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext()))
                timer->Clear();
        }, "Drop the section timer's results")
        .def("section_timer_result", [](Emulator& self, size_t offset, size_t limit, bool text) -> py::object {
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(self.GetContext());
            if (!timer)
                throw std::runtime_error("section timer not available");
            const SectionTimerAnalyzer::Result r =
                timer->GetResult(offset, std::min(limit, SectionTimerAnalyzer::kMaxReadLimit));
            if (text)
                return py::str(SectionTimerAnalyzer::ToText(r));
            return py::module_::import("json").attr("loads")(SectionTimerAnalyzer::ToJson(r));
        }, "The section timer's results (running or paused): sections with count / min / max / avg / net, passes "
           "[name, frame, t, elapsed, net, interrupts, sp(, stack)] from offset, oldest first, at most 10000 a call, "
           "the counters (passes_total, passes_kept, passes_overwritten), stopped, opcode_markers; text=True: a table",
           py::arg("offset") = 0, py::arg("limit") = SectionTimerAnalyzer::kDefaultReadLimit, py::arg("text") = false)

        .def("video_record", [](Emulator& self, const std::string& action, py::object optsValue) -> py::dict {
            // capture::RecordingControl: the presets, modes and option rules every plane shares
            std::map<std::string, std::string> options;
            if (py::isinstance<py::dict>(optsValue))
            {
                for (auto item : optsValue.cast<py::dict>())
                {
                    const std::string name = py::str(item.first);
                    py::handle value = item.second;
                    if (value.is_none())
                        continue;
                    if (py::isinstance<py::bool_>(value))
                    {
                        // audio=True / False: aac or none, as before; other flags as text
                        const bool on = value.cast<bool>();
                        options[name] = name == "audio" ? (on ? "aac" : "none") : (on ? "true" : "false");
                    }
                    else
                        options[name] = py::str(value);
                }
            }
            std::error_code ec;
            const std::string folder = (std::filesystem::temp_directory_path(ec) / "unreal-python").string();
            const capture::RecordingReply reply = capture::RecordingControl(self, folder).Execute(action, options);
            py::dict d = StateNodeToPy(reply.body).cast<py::dict>();
            if (!reply.ok)
            {
                d["error"] = reply.message.empty() ? reply.error : reply.message;
                d["code"] = reply.error;
            }
            return d;
        }, "Video recording control (action=start|stop|pause|resume|toggle|status|presets; opts: preset, mode, "
           "format, container, filename, audio, fps, scale, region, profile, acceleration, video_bitrate, audio_bitrate)",
           py::arg("action"), py::arg("opts") = py::none())

        .def("video_record_status", [](Emulator& self) -> py::dict {
#ifdef ENABLE_RECORDING
            py::dict d;
            auto* context = self.GetContext();
            RecordingManager* rm = context ? context->pRecordingManager : nullptr;
            if (!rm) { d["error"] = "recording manager not available"; return d; }

            d["recording"] = rm->IsRecording();
            d["paused"] = rm->IsPaused();
            d["feature_enabled"] = rm->isFeatureEnabled();
            d["realtime_capable"] = rm->IsRealtimeCapable();
            if (!rm->GetLastRecordingError().empty())
                d["last_error"] = rm->GetLastRecordingError();

            const RecordingManager::RecordingStats stats = rm->GetStats();
            d["frames_recorded"] = static_cast<uint64_t>(stats.framesRecorded);
            d["recorded_duration"] = stats.recordedDuration;
            d["emulated_duration"] = stats.emulatedDuration;
            d["output_file_size"] = static_cast<uint64_t>(stats.outputFileSize);
            d["average_frame_time_ms"] = stats.averageFrameTime;
            d["recent_fps"] = stats.recentFps;
            d["audio_samples_recorded"] = static_cast<uint64_t>(stats.audioSamplesRecorded);
            d["video_codec"] = rm->GetVideoCodec();
            d["profile"] = rm->GetOutputProfile();
            d["acceleration"] = EncoderAccelerationName(rm->GetEncoderAcceleration());
            d["audio"] = rm->HasAudio();
            d["audio_codec"] = rm->HasAudio() ? rm->GetAudioCodec() : std::string();
            d["audio_sample_rate"] = rm->HasAudio() ? rm->GetAudioSampleRate() : 0u;
            d["audio_channels"] = rm->HasAudio() ? rm->GetAudioChannels() : 0u;
            d["audio_duration"] = rm->HasAudio() ? rm->GetAudioDuration() : 0.0;
            d["output"] = rm->GetOutputFilename();
            return d;
#else
            (void)self;
            py::dict d;
            d["error"] = "recording support is disabled in this build (ENABLE_RECORDING=OFF)";
            return d;
#endif
        }, "Current recording state and live statistics")

        .def("assemble", [](Emulator& self, const std::string& code, py::object addressValue, bool write,
                            const std::string& cpu) -> py::dict {
            py::dict d;
            const DebugCpuId target = PythonCpu(self, cpu);
            if (IsCardCpu(target))
                d["cpu"] = DebugCpuName(target);
            uint16_t address = 0;
            if (py::isinstance<std::string>(addressValue))
            {
                try { address = static_cast<uint16_t>(std::stoul(addressValue.cast<std::string>(), nullptr, 0)); }
                catch (...) { d["error"] = "invalid address"; d["code"] = DebugError::kInvalidArgument; return d; }
            }
            else
            {
                address = static_cast<uint16_t>(addressValue.cast<long>() & 0xFFFF);
            }

            Z80TextAssembler assembler;
            AsmResult asmResult = assembler.Assemble(code, address);

            d["ok"] = asmResult.ok;
            if (!asmResult.ok)
            {
                d["error"] = asmResult.error.message;
                d["error_line"] = asmResult.error.line;
                d["code"] = DebugError::kInvalidArgument;
                return d;
            }

            if (write && IsCardCpu(target))
            {
                const std::string refused = CpuView::Write(&self, target, "Python assemble write",
                                                           static_cast<uint16_t>(asmResult.startAddress), asmResult.bytes);
                if (!refused.empty())
                    throw std::runtime_error(refused);
                d["written"] = true;
            }
            else if (write)
            {
                Memory* memory = self.GetMemory();
                if (memory)
                {
                    self.EditMemoryFromToolOrThrow("Python assemble write", [&] {
                        uint32_t addr = asmResult.startAddress;
                        for (uint8_t b : asmResult.bytes)
                            memory->ToolWriteToZ80Memory(static_cast<uint16_t>((addr++) & 0xFFFF), b);
                    });
                    d["written"] = true;
                }
            }

            d["address"] = asmResult.startAddress;
            d["end_address"] = asmResult.endAddress;
            d["bytes"] = asmResult.bytes;

            if (!asmResult.symbols.empty())
            {
                py::dict symbols;
                for (const auto& sym : asmResult.symbols)
                    symbols[sym.first.c_str()] = sym.second;
                d["symbols"] = symbols;
            }
            return d;
        }, "Assemble Z80 source text; optionally write the bytes into RAM (cpu 'gs' / 'ms': into the sound card "
           "CPU's view)",
           py::arg("code"), py::arg("address"), py::arg("write") = false, py::arg("cpu") = "")

        .def("label_resolve", [](Emulator& self, py::object queryValue, const std::string& cpu) -> py::dict {
            py::dict d;
            LabelManager* labelMgr = PythonLabels(self, cpu);
            if (!labelMgr) { d["error"] = "label manager not available"; return d; }

            std::string query;
            if (py::isinstance<std::string>(queryValue))
                query = queryValue.cast<std::string>();
            else
                query = std::to_string(queryValue.cast<long>());

            // Name direction
            auto label = labelMgr->GetLabelByName(query);
            if (label)
            {
                d["found"] = true;
                d["query"] = "name";
                d["address"] = label->address;
                d["name"] = label->name;
                if (!label->type.empty())
                    d["type"] = label->type;
                return d;
            }

            // Address direction: 0x / $ / decimal
            uint16_t address = 0;
            bool isAddress = false;
            try
            {
                if (query.rfind("0x", 0) == 0 || query.rfind("0X", 0) == 0)
                {
                    address = static_cast<uint16_t>(std::stoul(query.substr(2), nullptr, 16));
                    isAddress = true;
                }
                else if (query[0] == '$')
                {
                    address = static_cast<uint16_t>(std::stoul(query.substr(1), nullptr, 16));
                    isAddress = true;
                }
                else if (!query.empty() && query.find_first_not_of("0123456789") == std::string::npos)
                {
                    address = static_cast<uint16_t>(std::stoul(query));
                    isAddress = true;
                }
            }
            catch (...)
            {
            }

            if (!isAddress)
            {
                d["found"] = false;
                d["query"] = "name";
                if (labelMgr->GetLabelCount() == 0)
                    d["hint"] = "no labels loaded — symbols_load first";
                return d;
            }

            d["query"] = "address";
            d["address"] = address;

            auto exact = labelMgr->GetLabelByZ80Address(address);
            d["found"] = exact != nullptr;
            if (exact)
                d["name"] = exact->name;

            auto atAddress = labelMgr->GetAllLabelsAtAddress(address);
            if (!atAddress.empty())
            {
                py::list aliases;
                for (const auto& l : atAddress)
                {
                    py::dict item;
                    item["name"] = l->name;
                    item["address"] = l->address;
                    aliases.append(item);
                }
                d["aliases"] = aliases;
            }

            const Label* bestBelow = nullptr;
            const Label* bestAbove = nullptr;
            for (const auto& l : labelMgr->GetAllLabels())
            {
                if (l->address < address && (!bestBelow || l->address > bestBelow->address))
                    bestBelow = l.get();
                else if (l->address > address && (!bestAbove || l->address < bestAbove->address))
                    bestAbove = l.get();
            }
            if (bestBelow)
            {
                d["nearest_below"] = bestBelow->name;
                d["nearest_below_address"] = bestBelow->address;
            }
            if (bestAbove)
            {
                d["nearest_above"] = bestAbove->name;
                d["nearest_above_address"] = bestAbove->address;
            }
            return d;
        }, "Resolve a label name to its address, or an address to label(s)", py::arg("query"), py::arg("cpu") = "")

        // Source-level debug info: SourceControl and RunControl, the bodies REST gives; a refusal adds ok = False
        .def("listing_load", [](Emulator& self, const std::string& path) -> py::object {
            return SourceReplyPy(SourceControl(self.GetContext()).Load(path));
        }, "Load an sjasmplus listing (.lst) or SLD (--sld) and the other file of the build beside it", py::arg("path"))

        .def("listing_status", [](Emulator& self) -> py::object {
            return SourceReplyPy(SourceControl(self.GetContext()).Status());
        }, "What is loaded and the build's bytes against memory")

        .def("listing_source_at", [](Emulator& self, py::object addressValue, int context) -> py::object {
            Z80State* z80 = self.GetZ80State();
            if (addressValue.is_none() && z80 == nullptr)
            {
                py::dict d;
                d["ok"] = false;
                d["error"] = "Z80 state not available";
                return std::move(d);
            }
            const uint16_t address = addressValue.is_none() ? z80->pc : addressValue.cast<uint16_t>();
            return SourceReplyPy(SourceControl(self.GetContext()).SourceAt(address, context));
        }, "Source line of the byte at an address (default: PC) in the page mapped there", py::arg("address") = py::none(),
           py::arg("context") = 5)

        .def("listing_step_line", [](Emulator& self, uint64_t maxTStates) -> py::object {
            return ListingRunPy(self, [maxTStates](execution::RunControl& control, const execution::Requester& requester) {
                return control.StepLine(requester, maxTStates);
            });
        }, "Step to the next source line (RunControl::StepLine)", py::arg("max_tstates") = 0)

        .def("listing_run_to_line", [](Emulator& self, int lineNumber, uint64_t maxTStates) -> py::object {
            return ListingRunPy(self, [lineNumber, maxTStates](execution::RunControl& control, const execution::Requester& requester) {
                return control.RunToLine(requester, lineNumber, maxTStates);
            });
        }, "Run until PC reaches the first code byte of a listing line (RunControl::RunToLine)", py::arg("line"),
           py::arg("max_tstates") = 0);

        // Port trace (PDR) bindings — runtime feature "porttrace"
        registerPortTraceBindings(emulatorClass);

        // TS-Conf VDAC2 card (FT812): bus capture
        registerVdac2Bindings(emulatorClass);

        // TS-Conf VDAC4 board (Tang + ESP32-S3): state
        registerVdac4Bindings(emulatorClass);
    }
}