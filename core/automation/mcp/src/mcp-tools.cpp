// MCP smart tools: the registry and its composition
//
// Tools orchestrate existing WebAPI endpoints over the loopback IApiCaller. The core tools (emulator_manage,
// load_software, control_execution, inspect_state, the input tools, time_travel, memory_access, rzx_playback,
// companion_manage) live one per source, mcp-tools-*.cpp (list in mcp-tools-core.h); the other smart tools in their
// own modules (mcp-symbols, mcp-analysis, mcp-media, ...). BuildFullRegistry below composes them all.
//
// Every tool accepts "target" (emulator id or "auto"); results are dual-content
// (text summary + structuredContent). Drogon-free.

#include "mcp-tools.h"
#include "mcp-tools-core.h"

#include "mcp-compact.h"

#include "mcp-analysis.h"
#include "mcp-media.h"
#include "mcp-bus.h"
#include "mcp-history.h"
#include "mcp-jobs.h"
#include "mcp-slots.h"
#include "mcp-actions.h"
#include "mcp-gui.h"
#include "mcp-streamdeck.h"
#include "mcp-audio.h"
#include "mcp-gsanalysis.h"
#include "mcp-controllers.h"
#include "mcp-router.h"
#include "mcp-symbols.h"
#include "mcp-asm.h"
#include "mcp-signature.h"
#include "mcp-plan.h"
#include "mcp-invariants.h"
#include "mcp-peephole.h"
#include "mcp-irq.h"
#include "mcp-vdac4.h"

#include "../../common/answerbudget.h"  // max_chars, read by the dispatcher (header only)
#include "../../common/guimethods.h"   // the GUI plane's catalogue, when the program registered one (header only)

namespace mcp
{

/// region <ToolRegistry>

void ToolRegistry::Register(const std::string& name, const std::string& description, Json::Value inputSchema, ToolHandler handler)
{
    ToolDefinition definition;
    definition.name = name;
    definition.description = description;
    definition.inputSchema = std::move(inputSchema);
    Json::Value& format = definition.inputSchema["properties"][kResponseFormatArg];
    format["type"] = "string";
    format["enum"].append("text");
    format["enum"].append("json");
    format["default"] = "text";
    format["description"] = "Who the reply is for: text (default) = human-readable; json = also the full machine-readable "
                            "result as JSON text (use it when the text summary does not carry the data you need)";
    Json::Value& budget = definition.inputSchema["properties"][answer_budget::kArg];
    budget["type"] = "integer";
    budget["minimum"] = static_cast<Json::UInt64>(answer_budget::kMinChars);
    budget["description"] = "Fit the whole answer in this many characters (500 or more): the first lines and the last "
                            "ones stay, a line says what was left out and how to get it; JSON loses the tail of its "
                            "biggest arrays and says so in \"truncated\". Default: no limit";
    Json::Value& help = definition.inputSchema["properties"][compact::kHelpArg];
    help["type"].append("boolean");
    help["type"].append("string");
    help["description"] = "true (an overview of the tool) or the name of an action or an argument: its documentation, "
                          "answered instead of running the tool";
    definition.handler = std::move(handler);
    _tools[name] = std::move(definition);
}

const ToolDefinition* ToolRegistry::Find(const std::string& name) const
{
    auto it = _tools.find(name);
    return it == _tools.end() ? nullptr : &it->second;
}

Json::Value ToolRegistry::ToolListJson() const
{
    Json::Value tools(Json::arrayValue);
    for (const auto& [name, definition] : _tools)
    {
        if (compact::Enabled())
        {
            tools.append(compact::Tool(definition));
            continue;
        }
        Json::Value tool;
        tool["name"] = name;
        tool["description"] = definition.description;
        tool["inputSchema"] = definition.inputSchema;
        tools.append(tool);
    }
    return tools;
}

std::vector<std::string> ToolRegistry::ToolNames() const
{
    std::vector<std::string> names;
    names.reserve(_tools.size());
    for (const auto& [name, definition] : _tools)
    {
        names.push_back(name);
    }
    return names;
}

/// endregion </ToolRegistry>

/// region <Shared helpers>
// The shared helper vocabulary (Endpoint / DescribeErrorBody / FormatRegisters /
// RunSeries / ForwardCall / RunFrames / ResolveAndForward …) lives in
// mcp-tool-utils.h so every smart-tool module speaks the same language.

/// endregion </Shared helpers>

/// region <Registry composition>

std::unique_ptr<ToolRegistry> BuildFullRegistry(IApiCaller::Ptr caller)
{
    auto registry = std::make_unique<ToolRegistry>();

    // Phase 1 — Core 5 smart tools
    RegisterEmulatorManage(*registry);
    RegisterLoadSoftware(*registry);
    RegisterControlExecution(*registry);
    RegisterInspectState(*registry);
    RegisterTypeInput(*registry);
    RegisterMouseInput(*registry);
    RegisterJoystickInput(*registry);

    // TD-1 — time_travel: the full TTD surface (session, navigation, reverse
    // search, .ttd files, TD-4 bookmarks, TD-7 coverage index)
    RegisterTimeTravel(*registry);

    // rzx_playback: RZX input recordings (play / record / stop / status / seek)
    RegisterRzxPlayback(*registry);

    // memory_access: every memory by name - the Z80 view and the device memory regions
    RegisterMemoryAccess(*registry);

    // companion_manage: list and revoke companion clients (docs/inprogress/2026-10-16-companion-client)
    RegisterCompanionManage(*registry);

    // Phase 2 — smart tools
    RegisterManageSymbols(*registry);
    RegisterAsmSource(*registry);
    RegisterSignatureInfo(*registry);
    // plan: test plans (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md)
    RegisterPlan(*registry);
    // invariants: live rules (docs/emulator/analysis/invariants.md)
    RegisterInvariants(*registry);
    // peephole: hints from executed code (docs/emulator/analysis/peephole.md)
    RegisterPeephole(*registry);
    // irq: frame INT diagnostics (docs/emulator/analysis/interrupts.md)
    RegisterIrq(*registry);
    RegisterDebugCode(*registry);
    RegisterAnalyzePerformance(*registry);
    // analysis: the analysis layers (docs/emulator/analysis/analysis-layers.md), calls counted per action
    RegisterAnalysis(*registry);
    RegisterCaptureMedia(*registry);
    RegisterMediaSlots(*registry);
    // controllers: connectors and retro devices (docs/inprogress/2026-10-17-controller-manager/surfaces.md §7)
    RegisterControllers(*registry);
    // actions: the core ActionRegistry by id (docs/inprogress/2026-10-18-control-surfaces/actions.md §6)
    RegisterActions(*registry);
    // streamdeck: the Stream Deck daemon as unreal-qt supervises it (docs/inprogress/2026-10-19-streamdeck-integration)
    RegisterStreamDeck(*registry);
    // bus_analyzer: peripheral bus traces, checks, SD card timing (docs/inprogress/2026-10-11-bus-analyzer)
    RegisterBusAnalyzer(*registry);
    RegisterDeviceHistory(*registry);
    // jobs: the long verbs run as jobs, list / status / wait (long-poll) / cancel / start (PLAN #122 S2)
    RegisterJobs(*registry);
    // audio_mixer: the mixer's rows and channels, the levels, the sound settings
    RegisterAudioMixer(*registry);
    // gs_analysis: the GS card CPU coverage / heat map (docs/inprogress/2026-09-27-gs-debugger, P5.6)
    RegisterGSAnalysis(*registry);
    // vdac4_state: the TS-Conf VDAC4 board (docs/inprogress/2026-11-15-tsconf-vdac4/design.md §10.2)
    RegisterVdac4State(*registry);

    // gui_<interface>, gui_list, gui_state: the GUI control plane's methods, when the program registered them before
    // the start (gui-control-plane design §4.10)
    RegisterGui(*registry, GuiPlane::Catalogue());

    // Router tools (search_api + invoke_api)
    RegisterRouterTools(*registry, std::move(caller));

    return registry;
}

/// endregion </Registry composition>

} // namespace mcp