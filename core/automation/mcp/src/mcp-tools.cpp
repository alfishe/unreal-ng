// MCP smart tools — registry core + Phase 1 "Core 5" tools
//
// Tools orchestrate existing WebAPI endpoints over the loopback IApiCaller:
//   1. emulator_manage    — lifecycle: create/list/start/stop/pause/resume/reset/destroy
//   2. load_software      — auto-detect .sna/.z80/.szx/.spg/.rzx, tapes (.tap/.tzx/...), .trd/.scl/.fdi and load
//   3. control_execution  — stepping/running + breakpoint management
//   4. inspect_state      — multi-aspect state inspection (registers/memory/disasm/...)
//   5. type_input         — keyboard: type/tap/press/release/combo/macro
//
// Phase 2 smart tools live in their own modules: mcp-symbols (manage_symbols),
// mcp-analysis (debug_code, analyze_performance) and mcp-media (capture_media);
// they are composed into the registry by BuildFullRegistry below.
//
// Every tool accepts "target" (emulator id or "auto"); results are dual-content
// (text summary + structuredContent). Drogon-free.

#include "mcp-tools.h"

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
#include "mcp-tool-utils.h"

#include "../../common/answerbudget.h"  // max_chars, read by the dispatcher (header only)
#include "../../common/guimethods.h"   // the GUI plane's catalogue, when the program registered one (header only)

#include "../../../src/debugger/callbacks/callbacktext.h"  // the callback line every plane prints (header only)

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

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

/// region <emulator_manage>

namespace
{

/// A slot change reply (WebAPI /slots/{slot}/{verb}, SlotControl) as a tool result: the status and message, the
/// plan's lines (what it removes, shadows, loses) and the restart (the new emulator id). Refusals are errors that
/// carry the whole plan, so the caller sees every card a replaceIfIncompatible would remove
ToolResult SlotReplyResult(int status, Json::Value response, const std::string& what = "slots")
{
    if (status == 0)
        return ToolResult::Error("WebAPI unreachable - is the emulator running with WebAPI enabled (port 8090)?");
    std::string text = what + ": " + response.get("status", "").asString();
    const std::string message = response.get("message", "").asString();
    if (!message.empty())
        text += ": " + message;
    for (const Json::Value& line : response["plan"]["lines"])
        text += "\n  " + line.asString();
    const Json::Value& restart = response["restart"];
    if (restart.get("restarted", false).asBool())
        text += "\nrestarted: emulator " + restart.get("previousEmulatorId", "").asString() + " -> " +
                restart.get("emulatorId", "").asString() + (restart.get("started", false).asBool() ? " (running)" : "");
    for (const Json::Value& line : response["media"]["lines"])
        text += "\n  media: " + line.asString();
    const std::string networkNote = response["network"].get("note", "").asString();
    if (!networkNote.empty())
        text += "\nnetwork: " + networkNote;
    if (status >= 200 && status < 300)
        return ToolResult::Ok(std::move(text), std::move(response));
    return ToolResult::Error(text);
}

/// The emulator_manage actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& EmulatorManageActions()
{
    static const std::vector<std::string> actions = {"create", "switch_model", "list", "list_models", "list_machines", "server", "status", "operations", "zxpoly_status", "start", "stop", "pause", "resume", "reset", "destroy", "preset",
                               "transfer_state",
                               "gs_reset", "gs_reset_card", "gs_nmi", "gs_send_command", "gs_send_data", "gs_read_status", "gs_read_data",
                               "gs_send", "gs_conversation",
                               "gs_switch_personality", "gs_dump_module", "gs_sd_insert", "gs_sd_eject", "gs_flash_save",
                               "gs_stereo_mode", "gs_reset_counters", "gs_profile_start", "gs_profile_stop",
                               "gs_profile_clear", "board_action",
                               "rom_flash_status", "rom_flash_save", "rom_flash_discard",
                               "slots_catalog", "slots_matrix", "slots_plug", "slots_remove", "slots_unplug", "slots_set",
                               "network_configure", "switches", "switch", "features", "feature"};
    return actions;
}

void RegisterEmulatorManage(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], EmulatorManageActions());
    schema["properties"]["action"]["description"] =
        "Lifecycle operation. 'preset' makes a ready machine for a reproducible run in one call and answers when it is "
        "ready: 'model' with 'ram' (zero), 'cards' ([\"edge.1=kempston\"]: no restart, no polling), 'features' "
        "({\"kempstonmouse\": false}), 'muted' (true), 'paused' (true: at power-on, before the first instruction), 'fast_tape' (false), "
        "'take_control' (true: you hold run control, as after control_execution take_control), 'replace' (false; true "
        "destroys every other instance); the answer lists the effective settings; a refusal names the valid values "
        "and leaves no instance behind. "
        "'reset' is soft (the reset button) unless 'hard': true (a power cycle). 'create' makes a new running instance (fails with a reason on models this build "
        "cannot create — no silent fallback); 'list' shows all instances with their machine identity; "
        "'list_models' enumerates hardware models with creatable flags; 'list_machines' gives them grouped by "
        "family -> machine -> RAM size, the creatable ones ('all': true for every one; with a 'target' id that instance's "
        "machine is placed as 'current'); 'server' reports the build fingerprint "
        "and models_creatable; 'status' reports one instance's details; 'operations' its operation log (who reset, "
        "loaded a snapshot, inserted / ejected media, when, with which result - refusals included; 'since' / 'limit'). "
        "'switch_model' replaces the target with "
        "a new instance of 'model' (new id; the machine state is lost, the media follow into the same slots with "
        "their unsaved writes; media with unsaved writes the new model has no slot for need 'stranded'; a ZX-Poly "
        "configuration name as 'model' switches to that machine). 'transfer_state' copies the target's running "
        "state in memory into another instance: 'to' names an existing one, or 'model' (+ optional 'ram_size', "
        "'symbolic_id', 'start') "
        "creates a new one with the source's sound cards; same model = full clone, another model = what it can "
        "express (pages, CPU, paging, TSFM / GS / NeoGS RAM+flash / MoonSound SRAM ...); refused with a per-item "
        "reason when the target cannot hold the state; 'check': true (with 'to') only decides; floppies and the tape follow as clean in-memory copies with a postfixed path, SD / HDD / CD are NOT moved. 'create' with 'zxpoly': true starts a "
        "ZX-Poly machine (four synchronized instances of 'model', default PENTAGON; optional 'zxpoly_file': a "
        ".zxp snapshot, a .prom ROM image or a multiloader disk); the returned id is its master, the slaves are "
        "hidden members. 'zxpoly_status' reports a ZX-Poly machine's modules, platform registers, lock, video "
        "mode and lockstep check. 'gs_*' actions drive the General Sound "
        "card over the same /control/audio/gs endpoint the WebAPI serves (gs_reset/gs_reset_card/gs_nmi/"
        "gs_send_command/gs_send_data/gs_read_status/gs_read_data; the byte actions need 'value'; writes, "
        "resets and NMI apply at the next instruction boundary, reads are side-effect-free peeks); "
        "'gs_send' is the debugger's send: 'value' the command, 'pre' its pre byte, 'params' the bytes after it, "
        "'replies' to override the reply count; each byte goes in when the card may take it, the replies are read, "
        "all named by the firmware profile (a wrong parameter count is refused); answered when done or after "
        "'wait_ms' (default 1000); 'gs_conversation' reads a send by 'send_id' (none: the last); "
        "'gs_switch_personality' replaces the card in the GS slot (needs 'personality': 'z80'|'lle', "
        "'lw'|'lightweight' or 'ngs'|'neogs'): a slot change applied by a machine restart (new emulator id; "
        "'replace_if_incompatible' / 'dry_run' as for slots_plug); NeoGS only: 'gs_sd_insert' (needs 'path' to a raw "
        "image), 'gs_sd_eject', 'gs_flash_save' (applied at the next instruction boundary; insert/eject are "
        "refused while TTD records), 'gs_stereo_mode' (needs 'mode': 'separated' as on the board, 'gs' 50% "
        "cross-feed like the classic GS, or 'mono'; applied at the next frame); 'gs_dump_module' writes the last completed COM30..D2 module "
        "upload to a file (optional 'path', defaults to 'gs-module-dump.mod'); 'gs_reset_counters' stores the GS "
        "slot's statistics counters as a baseline and returns its id (inspect_state aspect 'audio_gs_stats' with "
        "'since': the counters since then; the card is not touched). 'gs_profile_start' / 'gs_profile_stop' / "
        "'gs_profile_clear' drive the card CPU's profiler (start clears and switches it on, stop keeps the data; "
        "'gs_cpu' 'ms' for the ZX-MultiSound's GS; read with inspect_state aspects 'audio_gs_profile' and "
        "'audio_gs_events'). "
        "'board_action' runs a device board's action (inspect_state aspect 'boards' lists them): 'board' the board, "
        "'operation' its action, 'path' the argument - board neogs_sd: insert (path: an SD image or a host folder) / "
        "eject through the media manager's slot sd.ngs, board neogs_flash: save. "
        "ZX-Evo flash ROM (TS-Conf, ATM3; GET/POST /memory/rom/flash): 'rom_flash_status' reports the saved flash "
        "(the file zxevo-flash-<machine>-<ROM image SHA-256>.rom in the settings folder, unsaved changes, files of "
        "other ROM images that are not used), 'rom_flash_save' writes it now, 'rom_flash_discard' deletes it (the "
        "shipped ROM image returns at the next reset). "
        "ZX-bus slots (the cards on the machine's buses; the slot report is inspect_state aspect 'slots'): "
        "'slots_catalog' lists every card with its options and how it fits this machine (slot, fit real / adapter / "
        "unrealistic, outcome fits / needs-replace / refused); 'slots_matrix' the compatibility tables (optional "
        "'table'); 'slots_plug' puts 'card' into 'slot' (zxbus.next, ay-socket, auto) with optional 'options' "
        "(\"dip=ym,saa gsRam=2m\"), 'slots_remove' (alias 'slots_unplug') takes the card out of 'slot', 'slots_set' changes its 'options'. "
        "A change is planned first: one that would remove a card (or fit one unrealistically) is refused with the "
        "plan unless 'replace_if_incompatible' is true; 'dry_run' returns the plan only; 'media_disposition' "
        "save | discard for unsaved media of a removed card. Applied, the machine restarts with the new slot set: "
        "a new emulator id (restart.emulatorId), the machine state is lost, the media follow. "
        "'network_configure' changes the [NETWORK] settings ('settings': {\"card\": \"zxnetusb,zxwifi\", \"host_access\": "
        "false, \"hosts\": \"name=10.0.2.7\", ...}, the keys of POST /network/config): a change of the ZX-bus network "
        "cards (zxnetusb, zxwifi) is a slot change applied by a restart like slots_plug ('replace_if_incompatible', "
        "'dry_run', 'media_disposition' apply; the other settings go to the restarted machine), any other setting "
        "applies in place (status accepted). 'switches' lists the machine's front-panel switches (the Profi's turbo, "
        "cpm; none on most machines), 'switch' flips one ('switch': turbo | cpm, 'on': true | false; recorded by TTD "
        "like a key). 'features' lists the instance's runtime features (id, alias, on / off, what each does), "
        "'feature' switches one ('name': id or alias, 'enabled': true | false; applied at once, per instance). Among "
        "them the devices on the bus: kempstonmouse (on by default: the Kempston mouse answers #FADF / #FBDF / #FFDF, "
        "so a program that reads its stick or keys at #DF gets the mouse counters; 'feature' name=kempstonmouse "
        "enabled=false frees those ports) and kempstonjoystick.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "Emulator id, or 'auto' to reuse the single instance (auto-created when none exists)";
    schema["properties"]["all"]["type"] = "boolean";
    schema["properties"]["all"]["description"] = "list_machines: every machine, also the ones this build cannot create";
    schema["properties"]["model"]["type"] = "string";
    schema["properties"]["model"]["description"] =
        "Hardware model short name for 'create' / 'preset' / 'switch_model' / 'transfer_state' (new destination) — e.g. 48K, 128k, PLUS2, PLUS2A, "
        "PLUS3, PENTAGON, P2666, SCORPION, PROFSCORP, GMX, ATM450, ATM710, ATM3, TSL, PROFI, PROFI3, NEXT, SPRINTER; machine "
        "variants TSL-VDAC2, PROFI-PLUS and PROFI-KARABAS (a base model with a fixed board) (see list_models; creatability is "
        "build-dependent — check the 'creatable' flags: KAY, QUORUM, LSY256 and PHOENIX are listed but not creatable). ZX-Poly "
        "configurations ZXPOLY-48K, ZXPOLY-128K, ZXPOLY-PENTAGON create the four-instance machine by name "
        "(same as 'zxpoly': true with the base model)";
    schema["properties"]["ram"]["type"] = "string";
    schema["properties"]["ram"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["ram"]["enum"].append("zero");
    schema["properties"]["ram"]["enum"].append("random");
    schema["properties"]["ram"]["description"] =
        "preset: RAM contents of the new machine - zero (default: every RAM page reads 0, a reproducible run) or random";
    schema["properties"]["cards"]["type"] = "array";
    schema["properties"]["cards"]["description"] =
        "preset: the cards to fit, each \"<slot>=<card>\" (\"edge.1=kempston\"; slot auto: the planner's choice) or "
        "{slot, card, options, adapter, replace}; planned as slots_plug plans a card, and the machine is created "
        "with them: no restart";
    schema["properties"]["features"]["type"] = "object";
    schema["properties"]["features"]["description"] =
        "preset: runtime features to set, {name: true | false} by id or alias ({\"kempstonmouse\": false}); an unknown "
        "name refuses the call";
    schema["properties"]["muted"]["type"] = "boolean";
    schema["properties"]["muted"]["description"] = "preset: mute the mixer's master (default true)";
    schema["properties"]["paused"]["type"] = "boolean";
    schema["properties"]["paused"]["description"] =
        "preset: leave the machine started and paused at power-on, before its first instruction (default true); false: running";
    schema["properties"]["fast_tape"]["type"] = "boolean";
    schema["properties"]["fast_tape"]["description"] =
        "preset: the tape accelerators - false (default) switches features fasttape (the ROM loader trap) and turbotape "
        "(turbo while the tape plays) off, a tape loads in real machine time; true switches both on. A name in "
        "'features' wins";
    schema["properties"]["take_control"]["type"] = "boolean";
    schema["properties"]["take_control"]["description"] =
        "preset: take run control of the new machine for you (default true; release_control ends the session)";
    schema["properties"]["replace"]["type"] = "boolean";
    schema["properties"]["replace"]["description"] =
        "preset: destroy every other instance once the new machine is built (default false: the machine is created "
        "next to the existing ones, and calls with target auto then need its id)";
    schema["properties"]["select"]["type"] = "boolean";
    schema["properties"]["select"]["description"] =
        "preset: make the new machine the selected one (the one the GUI shows and target auto means; default false: "
        "the selection is left alone)";
    schema["properties"]["ram_size"]["type"] = "integer";
    schema["properties"]["ram_size"]["description"] = "Optional RAM size in KB for 'create' / 'switch_model' / 'transfer_state' with 'model' (e.g. 128, 256, 512)";
    schema["properties"]["sound"]["type"] = "boolean";
    schema["properties"]["sound"]["description"] =
        "'create': false starts the new machine with the feature 'sound' off (no synthesis, the chips' state still "
        "tracked): faster runs nobody listens to. Default: the model's unreal.ini ([SOUND] Enabled, on when unset)";
    schema["properties"]["ram_power_on"]["type"] = "string";
    schema["properties"]["ram_power_on"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["ram_power_on"]["enum"].append("random");
    schema["properties"]["ram_power_on"]["enum"].append("zero");
    schema["properties"]["ram_power_on"]["description"] =
        "'create' / 'switch_model': RAM contents of the new machine - 'zero' (every RAM page reads 0: reproducible "
        "runs, the machine depends on nothing outside it) or 'random' (noise in the screen pages 5 and 7 like real "
        "DRAM). Default for create: the model's unreal.ini ([MISC] RAMPowerOn, random when unset); for "
        "switch_model: the current machine's mode. A ZX-Poly machine applies it to all four modules";
    schema["properties"]["sprinter_bios"]["type"] = "string";
    schema["properties"]["sprinter_bios"]["description"] =
        "'create' with model SPRINTER: the BIOS image - 3.07 (default), 3.06, 3.04 (DSS 1.71 needs 3.06+) or a file in "
        "rom/sprinter (on a running Sprinter: invoke_api POST /api/v1/emulator/{id}/sprinter/bios {bios, reset})";
    schema["properties"]["sprinter_fast_start"]["type"] = "boolean";
    schema["properties"]["sprinter_fast_start"]["description"] =
        "'create' with model SPRINTER: true skips the PLD loader (~1.7 s emulated); default [SPRINTER] FastStart";
    for (const char* key : {"sprinter_isa_slot1", "sprinter_isa_slot2"})
    {
        schema["properties"][key]["type"] = "string";
        schema["properties"][key]["description"] =
            "'create' with model SPRINTER: the card in ISA slot 1 / 2 - none | ne2000 | zxbus | ram | el3c509b | "
            "sprinteresp | modem | dual16552 | wildsound (default [ISA] Slot1 = none, Slot2 = ne2000; a kind not built yet is "
            "refused in the slot report /state/isa); fixed for the instance's lifetime";
    }
    schema["properties"]["profi_keyboard"]["type"] = "string";
    schema["properties"]["profi_keyboard"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* value : {"default", "matrix", "xt", "xttable"})
        schema["properties"]["profi_keyboard"]["enum"].append(value);
    schema["properties"]["profi_keyboard"]["description"] =
        "'create' with model PROFI / PROFI3: the keyboard on the board's connector - xt (the PROFI-XT controller on its "
        "reconstructed firmware: PC keys, F1-F10 / Home / End / PgUp / PgDn / Ins / Del as letter + EXT), xttable (the "
        "same from its key table), matrix (the Spectrum matrix), default (v5 xt, v3 matrix). See unreal://machine/profi";
    schema["properties"]["profi_zq3_mhz"]["type"] = "integer";
    schema["properties"]["profi_zq3_mhz"]["description"] =
        "'create' with model PROFI: the v5's third crystal, an even 16-24 MHz (default 20): the hi-res CPU clock is "
        "ZQ3 / 4 (5 MHz), ZQ3 / 2 with TURBO";
    schema["properties"]["profi_ay_clock"]["type"] = "string";
    schema["properties"]["profi_ay_clock"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["profi_ay_clock"]["enum"].append("old");
    schema["properties"]["profi_ay_clock"]["enum"].append("new");
    schema["properties"]["profi_ay_clock"]["description"] =
        "'create' with model PROFI: jumper SB7 - old = the AY at 1.5 MHz in hi-res (default), new = 1.75 MHz always";
    schema["properties"]["stranded"]["type"] = "string";
    schema["properties"]["stranded"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* value : {"refuse", "save", "discard", "keep"})
        schema["properties"]["stranded"]["enum"].append(value);
    schema["properties"]["stranded"]["description"] =
        "switch_model: unsaved writes on media the new model has no slot for - refuse (default: the switch fails "
        "and lists them), save (into their own files), discard, keep (detached media on the new machine)";
    schema["properties"]["to"]["type"] = "string";
    schema["properties"]["to"]["description"] =
        "transfer_state: existing destination emulator id (otherwise 'model' creates a new destination)";
    schema["properties"]["check"]["type"] = "boolean";
    schema["properties"]["check"]["description"] =
        "transfer_state with 'to': only report whether the transfer is possible and what would move; nothing changes";
    schema["properties"]["keep_frame_position"]["type"] = "boolean";
    schema["properties"]["keep_frame_position"]["description"] =
        "transfer_state: keep the source's in-frame position when both models share the frame geometry (default true)";
    schema["properties"]["symbolic_id"]["type"] = "string";
    schema["properties"]["symbolic_id"]["description"] = "transfer_state with 'model': the new instance's symbolic id";
    schema["properties"]["start"]["type"] = "boolean";
    schema["properties"]["start"]["description"] =
        "transfer_state with 'model': start the new instance (default: when the source is running and not paused)";
    schema["properties"]["zxpoly"]["type"] = "boolean";
    schema["properties"]["zxpoly"]["description"] =
        "For 'create': start a ZX-Poly machine (four synchronized instances of 'model'; default PENTAGON)";
    schema["properties"]["zxpoly_file"]["type"] = "string";
    schema["properties"]["zxpoly_file"]["description"] =
        "For 'create' with zxpoly: host path of a .zxp snapshot, a .prom ZX-Poly ROM image (Test ROM) or a "
        "multiloader disk (.trd/.scl; needs a model with TR-DOS)";
    schema["properties"]["value"]["type"] = "integer";
    schema["properties"]["value"]["description"] = "Byte value (0-255) required by gs_send_command and gs_send_data; "
                                                   "gs_send: the command";
    schema["properties"]["pre"]["type"] = "integer";
    schema["properties"]["pre"]["description"] = "gs_send: the data byte written before the command (0-255)";
    schema["properties"]["params"]["type"] = "array";
    schema["properties"]["params"]["items"]["type"] = "integer";
    schema["properties"]["params"]["description"] = "gs_send: the data bytes after the command, in order";
    schema["properties"]["replies"]["type"] = "integer";
    schema["properties"]["replies"]["description"] = "gs_send: reply bytes to read (default: the firmware profile's)";
    schema["properties"]["wait_ms"]["type"] = "integer";
    schema["properties"]["wait_ms"]["description"] = "gs_send: how long to wait for the replies (0..10000, default 1000)";
    schema["properties"]["send_id"]["type"] = "integer";
    schema["properties"]["send_id"]["description"] = "gs_conversation: the send (default the last)";
    schema["properties"]["since"]["type"] = "integer";
    schema["properties"]["since"]["description"] =
        "operations: only entries after this seq (the last_seq of a previous answer)";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["description"] = "operations: only the newest N entries (default 20; 0: every entry kept)";
    schema["properties"]["gs_cpu"]["type"] = "string";
    schema["properties"]["gs_cpu"]["description"] =
        "gs_reset_counters, gs_profile_*: the card ('gs' or empty: the slot's General Sound, 'ms': the ZX-MultiSound's)";
    schema["properties"]["personality"]["type"] = "string";
    schema["properties"]["personality"]["description"] =
        "Required by gs_switch_personality: 'z80'|'lle' for the Z80 coprocessor card, 'ngs'|'neogs' for NeoGS, 'lw'|'lightweight' for the "
        "in-tree mod-player card";
    schema["properties"]["mode"]["type"] = "string";
    schema["properties"]["mode"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* mode : {"separated", "gs", "mono"})
        schema["properties"]["mode"]["enum"].append(mode);
    schema["properties"]["mode"]["description"] =
        "Required by gs_stereo_mode (NeoGS): how the DAC channels reach the two sides - 'separated' (as on the board), "
        "'gs' (50% cross-feed like the classic GS) or 'mono'";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "File path: optional for gs_dump_module (defaults to 'gs-module-dump.mod' in the server's working directory), "
        "required for gs_sd_insert (the SD card image); board_action: the action's argument (neogs_sd insert: an "
        "image or a host folder)";
    schema["properties"]["board"]["type"] = "string";
    schema["properties"]["board"]["description"] = "board_action: the board (neogs_sd, neogs_flash; inspect_state aspect 'boards')";
    schema["properties"]["operation"]["type"] = "string";
    schema["properties"]["operation"]["description"] = "board_action: the board's action (neogs_sd: insert, eject; neogs_flash: save)";
    schema["properties"]["slot"]["type"] = "string";
    schema["properties"]["slot"]["description"] =
        "slots_plug / slots_remove / slots_set: the slot - ay-socket, <bus>.<n> (zxbus.1, edge.1), <bus>.next, or auto "
        "(plug: where the planner puts the card); slots_catalog: plan every card into this slot (what a picker for "
        "one slot offers)";
    schema["properties"]["card"]["type"] = "string";
    schema["properties"]["card"]["description"] = "slots_plug: the card id (slots_catalog): multisound, neogs, gs, tsfm, ...";
    schema["properties"]["options"]["description"] =
        "slots_plug / slots_set: card options, \"dip=ym,saa gsRam=2m\" or {\"dip\": \"ym,saa\"}";
    schema["properties"]["adapter"]["type"] = "string";
    schema["properties"]["adapter"]["description"] = "slots_plug: an adapter in the slot (the card sits behind it)";
    schema["properties"]["replace_if_incompatible"]["type"] = "boolean";
    schema["properties"]["replace_if_incompatible"]["description"] =
        "slots_plug / slots_remove / slots_set / gs_switch_personality: allow the removals (and an unrealistic fit) "
        "the plan lists; without it such a change is refused with the plan";
    schema["properties"]["dry_run"]["type"] = "boolean";
    schema["properties"]["dry_run"]["description"] = "Slot changes: return the plan only, change nothing";
    schema["properties"]["media_disposition"]["type"] = "string";
    schema["properties"]["media_disposition"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["media_disposition"]["enum"].append("save");
    schema["properties"]["media_disposition"]["enum"].append("discard");
    schema["properties"]["media_disposition"]["description"] =
        "Slot changes: unsaved media of a removed card (sd.ngs) - save into their files or discard";
    schema["properties"]["table"]["type"] = "string";
    schema["properties"]["table"]["description"] = "slots_matrix: one table (functions, cards, card-x-card, machines, card-x-machine)";
    schema["properties"]["settings"]["type"] = "object";
    schema["properties"]["settings"]["description"] =
        "network_configure: the [NETWORK] settings, e.g. {\"card\": \"zxwifi\", \"zx_wifi\": \"at\", \"host_access\": true} "
        "(the keys of POST /network/config: card, host_access, dns_mode, hosts, forwards, remote_access, com_port, "
        "zx_wifi, esp_chip, ...)";
    schema["properties"]["switch"]["type"] = "string";
    schema["properties"]["switch"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["switch"]["enum"].append("turbo");
    schema["properties"]["switch"]["enum"].append("cpm");
    schema["properties"]["switch"]["description"] = "switch: the front-panel switch (turbo: Profi v3 / v5, cpm: Profi v5)";
    schema["properties"]["on"]["type"] = "boolean";
    schema["properties"]["on"]["description"] = "switch: the position (true = on)";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] =
        "feature: the feature's id or alias (kempstonmouse / kmouse, sound, turbomode / turbo, ...; 'features' lists them)";
    schema["properties"]["enabled"]["type"] = "boolean";
    schema["properties"]["enabled"]["description"] = "feature: true = on, false = off";
    schema["properties"]["hard"]["type"] = "boolean";
    schema["properties"]["hard"]["default"] = false;
    schema["properties"]["hard"]["description"] =
        "reset: false = soft reset, the reset button (the ZX Next restarts NextZXOS at once); true = hard reset, a "
        "power cycle (the ZX Next runs its boot ROM, the logo and the firmware again)";
    schema["properties"]["slots"]["type"] = "object";
    schema["properties"]["slots"]["description"] =
        "'create': the new machine's slot set in the [SLOTS] key form, replacing its INI's: {\"zxbus.1\": "
        "\"multisound\", \"zxbus.1.dip\": \"ym,saa,gs,sd\", \"ay-socket\": \"none\"}";
    schema["required"].append("action");

    registry.Register(
        "emulator_manage",
        "Manage Unreal-NG emulator instances: create, list, switch models, start/stop/pause/resume/reset/destroy; "
        "preset: a ready machine for a reproducible run in one call (cards, features, muted, paused, run control). "
        "Multi-instance: target identifies the machine; 'auto' reuses the single instance or creates a default 128k one. "
        "Also drives the General Sound card (gs_reset/gs_reset_card/gs_nmi/gs_send_command/gs_send_data/"
        "gs_read_status/gs_read_data/gs_switch_personality/gs_dump_module; NeoGS: gs_sd_insert/gs_sd_eject/gs_flash_save/gs_stereo_mode) "
        "the ZX-Evo's saved flash ROM (rom_flash_status/rom_flash_save/rom_flash_discard), "
        "and the ZX-bus slots (slots_catalog/slots_matrix/slots_plug/slots_remove/slots_set; a change restarts the machine); "
        "network_configure changes the network settings (a network card change is a slot change: a restart). "
        "features / feature list and switch the runtime features (feature name=kempstonmouse enabled=false takes the "
        "Kempston mouse off ports #FADF / #FBDF / #FFDF).",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            if (action == "list")
            {
                caller.Call("GET", "/api/v1/emulator", nullptr, [done](int status, Json::Value body) {
                    if (status != 200)
                    {
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                        return;
                    }
                    const Json::Value& emulators = body["emulators"];
                    std::ostringstream out;
                    out << emulators.size() << " emulator(s)";
                    for (Json::ArrayIndex i = 0; i < emulators.size(); ++i)
                    {
                        out << "\n- " << emulators[i]["id"].asString() << " state=" << emulators[i]["state"].asString()
                            << " running=" << (emulators[i]["is_running"].asBool() ? "true" : "false");
                    }
                    done(ToolResult::Ok(out.str(), std::move(body)));
                });
                return;
            }

            if (action == "list_models")
            {
                ForwardCall("GET", "/api/v1/emulator/models", nullptr, caller, "Available hardware models", AppendFields(done));
                return;
            }

            if (action == "list_machines")
            {
                std::string path = "/api/v1/emulator/machines";
                std::string query;
                if (args.isMember("all") && args["all"].asBool())
                    query += "all=true";
                if (const std::string target = args.get("target", "").asString(); !target.empty() && target != "auto")
                    query += (query.empty() ? "" : "&") + std::string("id=") + target;
                if (!query.empty())
                    path += "?" + query;
                // The tree as text too (an agent may see only the text): a family per line, its machines with
                // their RAM sizes, the current one marked
                caller.Call("GET", path, nullptr, [done](int status, Json::Value body) {
                    if (status != 200)
                    {
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                        return;
                    }
                    const Json::Value& current = body["current"];
                    std::ostringstream out;
                    out << "Machines by family (start one: create / switch_model with model = the name):";
                    for (const Json::Value& family : body["families"])
                    {
                        out << "\n" << family["title"].asString() << " [" << family["id"].asString() << "]:";
                        bool first = true;
                        for (const Json::Value& machine : family["machines"])
                        {
                            out << (first ? " " : ", ") << machine["name"].asString();
                            first = false;
                            const Json::Value& sizes = machine["ram_sizes_kb"];
                            if (sizes.size() > 1)
                            {
                                out << " (";
                                for (Json::ArrayIndex i = 0; i < sizes.size(); ++i)
                                    out << (i ? "/" : "") << sizes[i].asUInt();
                                out << "K)";
                            }
                            if (!machine["creatable"].asBool())
                                out << " (not creatable)";
                            if (current.isObject() && current["machine"].asString() == machine["name"].asString())
                                out << " <- current, " << current["ram_kb"].asUInt() << "K";
                        }
                    }
                    done(ToolResult::Ok(out.str(), std::move(body)));
                });
                return;
            }

            // Server-level status (parity with GET /api/v1/emulator/status):
            // build fingerprint + models_creatable. Same information the CLI
            // 'status' command prints and the WebAPI serves - one source.
            if (action == "server")
            {
                ForwardCall("GET", "/api/v1/emulator/status", nullptr, caller, "Server build fingerprint and creatable models", AppendFields(done));
                return;
            }

            // A preset machine in one call (MachinePreset through POST /emulator/preset): the answer's text is the core's; with
            // take_control the new session becomes this client's, as after control_execution take_control
            if (action == "preset")
            {
                Json::Value body;
                for (const char* key : {"model", "ram", "cards", "features", "muted", "paused", "fast_tape",
                                        "take_control", "replace", "select"})
                {
                    if (args.isMember(key))
                        body[key] = args[key];
                }
                body["surface"] = "mcp";
                body["client"] = args.isMember("_mcp_client") ? args["_mcp_client"].asString() : std::string("mcp agent");
                if (args.isMember("_peer"))
                    body["peer"] = args["_peer"].asString();
                caller.Call("POST", "/api/v1/emulator/preset", &body, [&caller, done](int status, Json::Value reply) {
                    if (status != 201 && status != 200)
                    {
                        const std::string why = reply.get("message", "").asString();
                        done(ToolResult::Error("preset refused (HTTP " + std::to_string(status) + "): " +
                                               (why.empty() ? DescribeErrorBody(reply) : why)));
                        return;
                    }
                    std::string text = reply.get("text", "").asString();
                    const std::string session = reply["control"].get("session", "").asString();
                    if (!session.empty())
                    {
                        caller.SetSession(session);
                        text += " The user sees it and can take it back; release_control ends the session; a host "
                                "script driving this emulator too sends the session id as X-Unreal-Session.";
                    }
                    done(ToolResult::Ok(text, std::move(reply)));
                });
                return;
            }

            if (action == "create")
            {
                Json::Value body;
                const bool zxpoly = args.isMember("zxpoly") && args["zxpoly"].asBool();
                const bool hasModel = args.isMember("model") && args["model"].isString() && !args["model"].asString().empty();
                body["model"] = hasModel ? args["model"].asString()
                                         : std::string(zxpoly ? "PENTAGON" : TargetResolver::kDefaultAutoCreateModel);
                if (zxpoly)
                {
                    // Same request the WebAPI documents: {"zxpoly": {"file": ...}}
                    body["zxpoly"] = Json::Value(Json::objectValue);
                    if (args.isMember("zxpoly_file") && args["zxpoly_file"].isString())
                        body["zxpoly"]["file"] = args["zxpoly_file"].asString();
                }
                if (args.isMember("ram_size") && args["ram_size"].asUInt() > 0)
                {
                    body["ram_size"] = args["ram_size"].asUInt();
                }
                if (args.isMember("ram_power_on") && args["ram_power_on"].isString())
                    body["ram_power_on"] = args["ram_power_on"].asString();
                if (args.isMember("sound") && args["sound"].isBool())
                    body["sound"] = args["sound"].asBool();
                if (args.isMember("sprinter_bios") && args["sprinter_bios"].isString())
                    body["sprinter"]["bios"] = args["sprinter_bios"].asString();
                if (args.isMember("sprinter_fast_start") && args["sprinter_fast_start"].isBool())
                    body["sprinter"]["fast_start"] = args["sprinter_fast_start"].asBool();
                if (args.isMember("sprinter_isa_slot1") && args["sprinter_isa_slot1"].isString())
                    body["sprinter"]["isa_slot1"] = args["sprinter_isa_slot1"].asString();
                if (args.isMember("sprinter_isa_slot2") && args["sprinter_isa_slot2"].isString())
                    body["sprinter"]["isa_slot2"] = args["sprinter_isa_slot2"].asString();
                if (args.isMember("profi_keyboard") && args["profi_keyboard"].isString())
                    body["profi"]["keyboard"] = args["profi_keyboard"].asString();
                if (args.isMember("profi_zq3_mhz") && args["profi_zq3_mhz"].isInt())
                    body["profi"]["zq3_mhz"] = args["profi_zq3_mhz"].asInt();
                if (args.isMember("profi_ay_clock") && args["profi_ay_clock"].isString())
                    body["profi"]["ay_clock"] = args["profi_ay_clock"].asString();
                if (args.isMember("slots") && args["slots"].isObject())
                    body["slots"] = args["slots"];
                // The reply has no model (symbolic_id is the instance's own name, usually empty): the text names the asked one
                const std::string model = body.get("model", "").asString();
                caller.Call("POST", "/api/v1/emulator/start", &body, [done, model](int status, Json::Value response) {
                    if (status == 201 || status == 200)
                    {
                        // the text first: argument order is unspecified, and gcc moves `response` out before reading it
                        const std::string symbolic = response.get("symbolic_id", "").asString();
                        const std::string note = response.get("note", "").asString();  // e.g. a RAM size the core cannot address
                        const std::string text = "Created and started emulator " + response["id"].asString() + " (model " +
                                                 (model.empty() ? std::string("default") : model) +
                                                 (symbolic.empty() ? "" : ", name " + symbolic) + ")" +
                                                 (note.empty() ? "" : ". Note: " + note);
                        done(ToolResult::Ok(text, std::move(response)));
                        return;
                    }
                    done(ToolResult::Error("Create failed (HTTP " + std::to_string(status) + "): " + DescribeErrorBody(response)));
                });
                return;
            }

            // Remaining actions need a resolved target
            auto forward = [&caller, &args, action, done](const std::string& id) {
                if (action == "status")
                {
                    ForwardCall("GET", Endpoint(id), nullptr, caller, "Status of " + id, AppendFields(done));
                }
                else if (action == "operations")
                {
                    const uint64_t since = args.isMember("since") ? args["since"].asUInt64() : 0;
                    const uint64_t limit = args.isMember("limit") ? args["limit"].asUInt64() : 20;
                    const std::string path = Endpoint(id, "/operations") + "?since=" + std::to_string(since) +
                                             "&limit=" + std::to_string(limit);
                    caller.Call("GET", path, nullptr, [id, done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error(status == 0 ? "WebAPI unreachable"
                                                               : "HTTP " + std::to_string(status) + ": " +
                                                                     DescribeErrorBody(body)));
                            return;
                        }
                        // One line per operation, oldest first; the full entries go to structuredContent
                        std::string text = "Operations of " + id + " (mode " + body["mode"].asString() + ", last #" +
                                           body["last_seq"].asString() + "):";
                        if (body["entries"].empty())
                            text += " none";
                        for (const Json::Value& e : body["entries"])
                        {
                            text += "\n#" + e["seq"].asString() + " frame " + e["frame"].asString() + " " +
                                    e["kind"].asString();
                            if (!e["summary"].asString().empty())
                                text += " " + e["summary"].asString();
                            text += " " + e["status"].asString() + " [" + e["mode"].asString() + ", " +
                                    e["source"].asString() + "]";
                            if (e["effect"].asString() != "none")
                                text += " ttd: " + e["effect"].asString();
                            if (!e["detail"].asString().empty())
                                text += " - " + e["detail"].asString();
                        }
                        done(ToolResult::Ok(text, std::move(body)));
                    });
                }
                else if (action == "rom_flash_status")
                {
                    ForwardCall("GET", Endpoint(id, "/memory/rom/flash"), nullptr, caller, "Saved flash of " + id, AppendFields(done));
                }
                else if (action == "rom_flash_save" || action == "rom_flash_discard")
                {
                    Json::Value body;
                    body["action"] = action == "rom_flash_save" ? "save" : "discard";
                    ForwardCall("POST", Endpoint(id, "/memory/rom/flash"), &body, caller,
                                "Flash " + body["action"].asString() + " on " + id, done);
                }
                else if (action == "switches" || action == "switch")
                {
                    Json::Value request;
                    if (action == "switch")
                    {
                        if (!args["switch"].isString() || !args["on"].isBool())
                        {
                            done(ToolResult::Error("switch needs 'switch' (turbo | cpm) and 'on' (true | false)"));
                            return;
                        }
                        request["name"] = args["switch"].asString();
                        request["on"] = args["on"].asBool();
                    }
                    caller.Call(action == "switch" ? "POST" : "GET", Endpoint(id, "/switches"),
                                action == "switch" ? &request : nullptr, [id, done](int status, Json::Value body) {
                                    if (status != 200)
                                    {
                                        done(ToolResult::Error(status == 0 ? "WebAPI unreachable"
                                                                           : "HTTP " + std::to_string(status) + ": " +
                                                                                 DescribeErrorBody(body)));
                                        return;
                                    }
                                    std::string text = "Front-panel switches of " + id + ":";
                                    if (body["switches"].empty())
                                        text += " none on this machine";
                                    for (const Json::Value& sw : body["switches"])
                                        text += " " + sw["name"].asString() + (sw["on"].asBool() ? " on" : " off");
                                    done(ToolResult::Ok(text, std::move(body)));
                                });
                }
                else if (action == "features")
                {
                    // The list as text too (an agent may see only the text): a feature per line
                    caller.Call("GET", Endpoint(id, "/features"), nullptr, [id, done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error(status == 0 ? "WebAPI unreachable"
                                                               : "HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        const Json::Value& features = body["features"];
                        std::string text = std::to_string(features.size()) + " feature(s) of " + id +
                                           " (switch one: action feature, name, enabled):";
                        for (const Json::Value& feature : features)
                        {
                            text += "\n- " + feature["id"].asString();
                            if (const std::string alias = feature.get("alias", "").asString(); !alias.empty())
                                text += " (" + alias + ")";
                            text += feature["enabled"].asBool() ? ": on" : ": off";
                            if (const std::string mode = feature.get("mode", "").asString(); !mode.empty())
                                text += ", mode " + mode;
                            if (const std::string description = feature.get("description", "").asString(); !description.empty())
                                text += " - " + description;
                        }
                        done(ToolResult::Ok(text, std::move(body)));
                    });
                }
                else if (action == "feature")
                {
                    if (!args["name"].isString() || args["name"].asString().empty() || !args["enabled"].isBool())
                    {
                        done(ToolResult::Error("feature needs 'name' (the feature's id or alias; action features lists "
                                               "them) and 'enabled' (true | false)"));
                        return;
                    }
                    const std::string name = args["name"].asString();
                    const bool enabled = args["enabled"].asBool();
                    Json::Value request;
                    request["enabled"] = enabled;
                    caller.Call("PUT", Endpoint(id, "/feature/" + UrlEncodeSegment(name)), &request,
                                [id, name, enabled, done](int status, Json::Value body) {
                                    if (status == 200)
                                    {
                                        // The feature's effect on this machine (e.g. which opcode markers
                                        // the section timer took), in the text an agent reads
                                        std::string text = "Feature " + name + (enabled ? ": on" : ": off") +
                                                           " [target " + id + "]";
                                        if (body["detail"].isString() && !body["detail"].asString().empty())
                                            text += "\n" + body["detail"].asString();
                                        done(ToolResult::Ok(text, std::move(body)));
                                        return;
                                    }
                                    if (status == 404 && body["available_features"].isArray())
                                    {
                                        // An unknown name: the valid ones and the nearest
                                        std::vector<std::string> valid;
                                        for (const Json::Value& feature : body["available_features"])
                                            valid.push_back(feature.asString());
                                        done(ToolResult::Error(UnknownValueText("feature", name, valid)));
                                        return;
                                    }
                                    done(ToolResult::Error(status == 0 ? "WebAPI unreachable"
                                                                       : "HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                                });
                }
                else if (action == "zxpoly_status")
                {
                    ForwardCall("GET", Endpoint(id, "/zxpoly"), nullptr, caller, "ZX-Poly status of " + id, AppendFields(done));
                }
                else if (action == "start")
                {
                    ForwardCall("POST", Endpoint(id, "/start"), nullptr, caller, "Started " + id, done);
                }
                else if (action == "stop")
                {
                    ForwardCall("POST", Endpoint(id, "/stop"), nullptr, caller, "Stopped " + id, done);
                }
                else if (action == "pause")
                {
                    ForwardCall("POST", Endpoint(id, "/pause"), nullptr, caller, "Paused " + id, done);
                }
                else if (action == "resume")
                {
                    ForwardCall("POST", Endpoint(id, "/resume"), nullptr, caller, "Resumed " + id, done);
                }
                else if (action == "reset")
                {
                    // Soft by default (the reset button); 'hard': true is a power cycle
                    const bool hard = args.isMember("hard") && args["hard"].isBool() && args["hard"].asBool();
                    Json::Value body;
                    body["hard"] = hard;
                    ForwardCall("POST", Endpoint(id, "/reset"), &body, caller,
                                std::string(hard ? "Hard reset " : "Soft reset ") + id, done);
                }
                else if (action == "destroy")
                {
                    ForwardCall("DELETE", Endpoint(id), nullptr, caller, "Destroyed " + id, done);
                }
                else if (action == "transfer_state")
                {
                    const bool hasTo = args.isMember("to") && args["to"].isString() && !args["to"].asString().empty();
                    const bool hasModel =
                        args.isMember("model") && args["model"].isString() && !args["model"].asString().empty();
                    if (hasTo == hasModel)
                    {
                        done(ToolResult::Error("transfer_state needs exactly one of 'to' (an existing emulator id) or "
                                               "'model' (a new instance, see list_models)"));
                        return;
                    }
                    Json::Value body;
                    if (hasTo)
                        body["to"] = args["to"].asString();
                    else
                        body["model"] = args["model"].asString();
                    if (hasModel && args.isMember("ram_size") && args["ram_size"].asUInt() > 0)
                        body["ram_size"] = args["ram_size"].asUInt();
                    if (args.isMember("check") && args["check"].asBool())
                        body["check"] = true;
                    if (args.isMember("keep_frame_position") && args["keep_frame_position"].isBool())
                        body["keep_frame_position"] = args["keep_frame_position"].asBool();
                    if (hasModel && args.isMember("symbolic_id") && args["symbolic_id"].isString() &&
                        !args["symbolic_id"].asString().empty())
                        body["symbolic_id"] = args["symbolic_id"].asString();
                    if (hasModel && args.isMember("start") && args["start"].isBool())
                        body["start"] = args["start"].asBool();
                    caller.Call("POST", Endpoint(id, "/snapshot/transfer"), &body, [id, done](int status, Json::Value response) {
                        // The report carries the per-item reasons on success and on refusal alike
                        const std::string summary = response.get("summary", "").asString();
                        if (status >= 200 && status < 300)
                        {
                            std::string message = response.get("check", false).asBool()
                                                      ? "Transfer check " + id + " -> " + response.get("target_id", "").asString()
                                                      : "Transferred " + id + " -> " + response.get("target_id", "").asString() +
                                                            (response.get("created", false).asBool() ? " (new instance)" : "");
                            if (!summary.empty())
                                message += "\n" + summary;
                            done(ToolResult::Ok(std::move(message), std::move(response)));
                            return;
                        }
                        std::string message = "Transfer refused (HTTP " + std::to_string(status) + "): " +
                                              (summary.empty() ? DescribeErrorBody(response) : summary);
                        done(ToolResult::Error(std::move(message)));
                    });
                }
                else if (action == "switch_model")
                {
                    if (!args.isMember("model") || !args["model"].isString() || args["model"].asString().empty())
                    {
                        done(ToolResult::Error("switch_model needs 'model' (see list_models)"));
                        return;
                    }
                    Json::Value body;
                    body["model"] = args["model"].asString();
                    if (args.isMember("ram_size") && args["ram_size"].asUInt() > 0)
                        body["ram_size"] = args["ram_size"].asUInt();
                    if (args.isMember("stranded") && args["stranded"].isString())
                        body["stranded"] = args["stranded"].asString();
                    if (args.isMember("ram_power_on") && args["ram_power_on"].isString())
                        body["ram_power_on"] = args["ram_power_on"].asString();
                    const std::string model = body["model"].asString();
                    caller.Call("POST", Endpoint(id, "/model"), &body, [id, model, done](int status, Json::Value response) {
                        if (status >= 200 && status < 300)
                        {
                            // The cards that went along or were dropped (ZX-bus slots R-OP-9), then the media
                            std::string message = "Switched " + id + " to " + model + ": new emulator " +
                                                  response.get("new_emulator_id", "").asString();
                            for (const Json::Value& line : response["report"])
                                message += "\n  " + line.asString();
                            done(ToolResult::Ok(std::move(message), std::move(response)));
                            return;
                        }
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(response)));
                    });
                }
                else if (action == "slots_catalog" || action == "slots_matrix")
                {
                    std::string path = action == "slots_catalog" ? "/slots/catalog" : "/slots/matrix";
                    if (action == "slots_catalog" && args.isMember("slot") && args["slot"].isString() &&
                        !args["slot"].asString().empty())
                        path += "?slot=" + args["slot"].asString();
                    if (action == "slots_matrix" && args.isMember("table") && args["table"].isString())
                        path += "?table=" + args["table"].asString();
                    caller.Call("GET", Endpoint(id, path), nullptr, [action, done](int status, Json::Value response) {
                        if (status >= 200 && status < 300)
                        {
                            std::string text;
                            if (action == "slots_catalog")
                            {
                                text = "Cards for " + response.get("model", "").asString() + ":";
                                for (const Json::Value& card : response["cards"])
                                {
                                    const Json::Value& here = card["thisMachine"];
                                    text += "\n- " + card["id"].asString() + " (" + card["name"].asString() + "): " +
                                            here.get("outcome", "").asString() + " in " + here.get("slot", "").asString() +
                                            ", fit " + here.get("fit", "").asString();
                                }
                            }
                            else
                            {
                                for (const Json::Value& table : response["tables"])
                                    text += "## " + table["name"].asString() + "\n\n" + table["markdown"].asString() + "\n";
                            }
                            done(ToolResult::Ok(text, std::move(response)));
                            return;
                        }
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(response)));
                    });
                }
                else if (action == "network_configure")
                {
                    if (!args.isMember("settings") || !args["settings"].isObject() || args["settings"].empty())
                    {
                        done(ToolResult::Error("Action 'network_configure' requires 'settings' (an object, e.g. "
                                               "{\"card\": \"zxnetusb\"})"));
                        return;
                    }
                    Json::Value body = args["settings"];
                    if (args.isMember("replace_if_incompatible"))
                        body["replaceIfIncompatible"] = args["replace_if_incompatible"].asBool();
                    if (args.isMember("dry_run"))
                        body["dryRun"] = args["dry_run"].asBool();
                    if (args.isMember("media_disposition") && args["media_disposition"].isString())
                        body["mediaDisposition"] = args["media_disposition"].asString();
                    caller.Call("POST", Endpoint(id, "/network/config"), &body, [done](int status, Json::Value response) {
                        done(SlotReplyResult(status, std::move(response), "network"));
                    });
                }
                else if (action == "slots_plug" || action == "slots_remove" || action == "slots_unplug" || action == "slots_set")
                {
                    // 'slots_unplug' is another name of 'slots_remove' (agents asked for it; E1)
                    const bool removeCard = action == "slots_remove" || action == "slots_unplug";
                    const std::string slot = args.get("slot", "").asString();
                    if (slot.empty() && action != "slots_plug")
                    {
                        done(ToolResult::Error("Action '" + action + "' requires 'slot' (see inspect_state aspect slots)"));
                        return;
                    }
                    Json::Value body(Json::objectValue);
                    if (action == "slots_plug")
                    {
                        if (!args.isMember("card") || !args["card"].isString() || args["card"].asString().empty())
                        {
                            done(ToolResult::Error("Action 'slots_plug' requires 'card' (see slots_catalog)"));
                            return;
                        }
                        body["card"] = args["card"].asString();
                        if (args.isMember("adapter") && args["adapter"].isString())
                            body["adapter"] = args["adapter"].asString();
                    }
                    if (args.isMember("options"))
                        body["options"] = args["options"];
                    if (args.isMember("replace_if_incompatible"))
                        body["replaceIfIncompatible"] = args["replace_if_incompatible"].asBool();
                    if (args.isMember("dry_run"))
                        body["dryRun"] = args["dry_run"].asBool();
                    if (args.isMember("media_disposition") && args["media_disposition"].isString())
                        body["mediaDisposition"] = args["media_disposition"].asString();
                    const std::string verb = action == "slots_plug" ? "plug" : removeCard ? "remove" : "options";
                    caller.Call("POST", Endpoint(id, "/slots/" + (slot.empty() ? std::string("auto") : slot) + "/" + verb), &body,
                                [done](int status, Json::Value response) { done(SlotReplyResult(status, std::move(response))); });
                }
                else if (action == "gs_reset" || action == "gs_reset_card" || action == "gs_nmi" ||
                         action == "gs_send_command" || action == "gs_send_data" ||
                         action == "gs_read_status" || action == "gs_read_data" ||
                         action == "gs_send" || action == "gs_conversation" ||
                         action == "gs_switch_personality" || action == "gs_dump_module" || action == "gs_sd_insert" ||
                         action == "gs_sd_eject" || action == "gs_flash_save" || action == "gs_stereo_mode" ||
                         action == "gs_reset_counters" || action == "gs_profile_start" || action == "gs_profile_stop" ||
                         action == "gs_profile_clear")
                {
                    // GS card control (GS design §11.3): forwards to the same
                    // /control/audio/gs endpoint the WebAPI serves - the "gs_"
                    // prefix maps 1:1 onto the body action names
                    Json::Value body;
                    body["action"] = action.substr(3);
                    if (action == "gs_send" || action == "gs_conversation")
                    {
                        if (action == "gs_send" && !args.isMember("value"))
                        {
                            done(ToolResult::Error("Action 'gs_send' requires 'value' (the command, 0-255)"));
                            return;
                        }
                        for (const char* field : {"value", "pre", "params", "replies", "wait_ms", "send_id"})
                            if (args.isMember(field))
                                body[field] = args[field];
                    }
                    else if (action == "gs_send_command" || action == "gs_send_data")
                    {
                        if (!args.isMember("value"))
                        {
                            done(ToolResult::Error("Action '" + action + "' requires 'value' (0-255)"));
                            return;
                        }
                        body["value"] = args["value"].asInt();
                    }
                    else if (action == "gs_switch_personality")
                    {
                        if (!args.isMember("personality") || !args["personality"].isString())
                        {
                            done(ToolResult::Error("Action '" + action + "' requires 'personality' (z80, lle, lw, lightweight, ngs or neogs)"));
                            return;
                        }
                        body["personality"] = args["personality"].asString();
                        if (args.isMember("replace_if_incompatible"))
                            body["replaceIfIncompatible"] = args["replace_if_incompatible"].asBool();
                        if (args.isMember("dry_run"))
                            body["dryRun"] = args["dry_run"].asBool();
                        if (args.isMember("media_disposition") && args["media_disposition"].isString())
                            body["mediaDisposition"] = args["media_disposition"].asString();
                    }
                    else if ((action == "gs_dump_module" || action == "gs_sd_insert") && args.isMember("path") &&
                             args["path"].isString())
                    {
                        body["path"] = args["path"].asString();
                    }
                    else if (action == "gs_sd_insert")
                    {
                        done(ToolResult::Error("Action 'gs_sd_insert' requires 'path' (an SD card image)"));
                        return;
                    }
                    else if (action == "gs_stereo_mode")
                    {
                        if (!args.isMember("mode") || !args["mode"].isString())
                        {
                            done(ToolResult::Error("Action 'gs_stereo_mode' requires 'mode' (separated, gs or mono)"));
                            return;
                        }
                        body["mode"] = args["mode"].asString();
                    }
                    else if ((action == "gs_reset_counters" || action.rfind("gs_profile_", 0) == 0) && args.isMember("gs_cpu") &&
                             args["gs_cpu"].isString())
                        body["cpu"] = args["gs_cpu"].asString();  // "ms": the ZX-MultiSound's GS
                    caller.Call("POST", Endpoint(id, "/control/audio/gs"), &body, [action, done](int status, Json::Value response) {
                        if (action == "gs_switch_personality" && response.isMember("status"))
                        {
                            // A slot change (Q10): the plan, the restart, the new emulator id
                            done(SlotReplyResult(status, std::move(response)));
                            return;
                        }
                        if (status >= 200 && status < 300 && (action == "gs_send" || action == "gs_conversation"))
                        {
                            // The decoded line: the agent may see only the text
                            std::string message = "GS send " + std::to_string(response.get("id", 0).asUInt()) + ": " +
                                                  response.get("text", "").asString();
                            done(ToolResult::Ok(std::move(message), std::move(response)));
                            return;
                        }
                        if (status >= 200 && status < 300 && action.rfind("gs_profile_", 0) == 0)
                        {
                            std::string message = response.get("text", "").asString();
                            done(ToolResult::Ok(std::move(message), std::move(response)));
                            return;
                        }
                        if (status >= 200 && status < 300 && action == "gs_reset_counters")
                        {
                            const std::string baseline = std::to_string(response.get("baseline", 0).asUInt());
                            std::string message = "GS statistics baseline " + baseline + " at frame " +
                                                  std::to_string(response.get("frame", 0).asUInt64()) +
                                                  " (inspect_state aspect audio_gs_stats with since " + baseline + ")";
                            done(ToolResult::Ok(std::move(message), std::move(response)));
                            return;
                        }
                        if (status >= 200 && status < 300)
                        {
                            if (response.isMember("value"))
                            {
                                std::string message = "GS " + action.substr(3) + " -> " + std::to_string(response["value"].asInt());
                                done(ToolResult::Ok(std::move(message), std::move(response)));
                            }
                            else if (action == "gs_dump_module")
                            {
                                std::string message = "GS module dumped: " + std::to_string(response.get("bytes", 0).asUInt64()) +
                                                        " bytes -> " + response.get("path", "").asString();
                                done(ToolResult::Ok(std::move(message), std::move(response)));
                            }
                            else
                            {
                                done(ToolResult::Ok("GS " + action.substr(3) + " done", std::move(response)));
                            }
                            return;
                        }
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(response)));
                    });
                }
                else if (action == "board_action")
                {
                    // A device board's action (core DebugBoards): POST /debug/boards/{board}/actions/{operation}
                    if (!args["board"].isString() || !args["operation"].isString())
                    {
                        done(ToolResult::Error("Action 'board_action' requires 'board' and 'operation' (e.g. board "
                                               "neogs_sd, operation insert, path <image or folder>)"));
                        return;
                    }
                    Json::Value body(Json::objectValue);
                    if (args["path"].isString())
                        body["arg"] = args["path"].asString();
                    caller.Call("POST", Endpoint(id, "/debug/boards/" + args["board"].asString() + "/actions/" + args["operation"].asString()),
                                &body, [done](int status, Json::Value response) {
                                    if (status >= 200 && status < 300)
                                    {
                                        std::string message = "Board " + response.get("board", "").asString() + " " +
                                                              response.get("action", "").asString() +
                                                              (response.isMember("arg") ? " " + response["arg"].asString() : std::string()) +
                                                              ": " + response.get("status", "").asString();
                                        done(ToolResult::Ok(std::move(message), std::move(response)));
                                        return;
                                    }
                                    done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(response)));
                                });
                }
                else
                {
                    done(ToolResult::Error(UnknownValueText("action", action, EmulatorManageActions())));
                }
                (void)args;
            };

            TargetResolver::ResolveFromArgs(args, caller, [forward, done](bool ok, const std::string& idOrError) {
                if (!ok)
                {
                    done(ToolResult::Error(idOrError));
                    return;
                }
                forward(idOrError);
            });
        });
}

} // namespace

/// endregion </emulator_manage>

/// region <load_software>

namespace
{

// Try to read a local file. Returns true if successful, populates content.
bool TryReadLocalFile(const std::string& path, std::vector<uint8_t>& content)
{
    namespace fs = std::filesystem;

    std::error_code ec;
    if (!fs::exists(path, ec) || ec)
        return false;

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open())
        return false;

    const auto size = file.tellg();
    if (size <= 0 || size > 4 * 1024 * 1024) // Max 4MB
        return false;

    content.resize(static_cast<size_t>(size));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(content.data()), size);
    return file.good();
}

// Extract just the filename from a path
std::string ExtractFilename(const std::string& path)
{
    auto pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

/// Tape autostart, as the media.open action does it: LOAD "" typed into the ROM editor (POST /basic/run leaves a
/// 128K menu for 128 BASIC first; the ROM loader then takes the tape, which is already playing). Typing needs a running
/// machine: a paused or a not yet started one runs for the typing and is paused again, so the agent's run_frames go
/// on from where they were. `loaded` is the text of the load step
void AutostartTape(IApiCaller& caller, const std::string& id, const std::string& loaded, ToolCallback done)
{
    caller.Call("GET", Endpoint(id), nullptr, [&caller, id, loaded, done](int status, Json::Value info) {
        if (status < 200 || status >= 300)
        {
            done(ToolResult::Error(loaded + "; autostart: the machine's state is unknown (HTTP " +
                                   std::to_string(status) + "): " + DescribeErrorBody(info)));
            return;
        }
        const bool running = info.get("is_running", false).asBool();
        const bool paused = info.get("is_paused", false).asBool();
        const bool holdAfter = !running || paused;  // still before the typing: still after it
        const std::string wake = !running ? "/start" : paused ? "/resume" : "";

        auto finish = [&caller, id, loaded, holdAfter, done](int typedStatus, Json::Value typed) {
            const bool ok = typedStatus >= 200 && typedStatus < 300;
            auto report = [ok, typedStatus, loaded, done, typed = std::move(typed)](int, Json::Value) mutable {
                if (ok)
                {
                    // Read the editor before the move: the order of evaluation of the arguments is unspecified (gcc
                    // moves `typed` first, MSVC / clang last)
                    const std::string editor = typed.get("editor", "BASIC").asString();
                    done(ToolResult::Ok(loaded + ", LOAD \"\" typed (" + editor + ")", std::move(typed)));
                    return;
                }
                done(ToolResult::Error(loaded + "; autostart: LOAD \"\" was not typed (HTTP " +
                                       std::to_string(typedStatus) + "): " + DescribeErrorBody(typed)));
            };
            if (holdAfter)
                caller.Call("POST", Endpoint(id, "/pause"), nullptr, std::move(report));
            else
                report(200, Json::Value());
        };
        auto type = [&caller, id, finish]() {
            Json::Value command;
            command["command"] = "LOAD \"\"";
            caller.Call("POST", Endpoint(id, "/basic/run"), &command, finish);
        };
        if (wake.empty())
        {
            type();
            return;
        }
        caller.Call("POST", Endpoint(id, wake), nullptr, [&caller, id, running, type, finish](int wakeStatus, Json::Value body) {
            if (wakeStatus < 200 || wakeStatus >= 300)
            {
                finish(wakeStatus, std::move(body));
                return;
            }
            if (running)
            {
                type();
                return;
            }
            // A machine that ran frames before its start keeps the pause those direct runs left: it starts paused
            caller.Call("POST", Endpoint(id, "/resume"), nullptr, [type](int, Json::Value) { type(); });
        });
    });
}

void RegisterLoadSoftware(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] = "Absolute or relative path to the software file";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["drive"]["type"] = "string";
    schema["properties"]["drive"]["default"] = "A";
    schema["properties"]["drive"]["description"] = "Floppy drive for disk images (A-D or 0-3; autostart needs A)";
    schema["properties"]["play"]["type"] = "boolean";
    schema["properties"]["play"]["default"] = false;
    schema["properties"]["play"]["description"] = "Start tape playback immediately after loading a tape";
    schema["properties"]["autostart"]["type"] = "boolean";
    schema["properties"]["autostart"]["default"] = false;
    schema["properties"]["autostart"]["description"] =
        "Run the software after loading it. Disk images, drive A only: quick-reset into TR-DOS and run the disk, "
        "same as the Qt UI's drag-and-drop autostart (ignored for other drives). Tapes: playback starts and "
        "LOAD \"\" is typed (a 128K menu is left for 128 BASIC first), as the media.open action; a paused machine "
        "runs for the typing and is paused again, so run_frames go on loading. Ignored for snapshots. An .mgt on "
        "a machine with an MGT card (+D: 48K-PLUSD, 128K-PLUSD; DISCiPLE: 48K-DISCIPLE, 128K-DISCIPLE) runs its "
        "plan (run, run+load, system-disk+load, mount): "
        "the steps go on after the answer, their progress is inspect_state fdc -> autostart.";
    schema["properties"]["basic"]["type"] = "string";
    schema["properties"]["basic"]["enum"].append("48");
    schema["properties"]["basic"]["enum"].append("128");
    schema["properties"]["basic"]["description"] =
        "MGT +D disk autostart only: the BASIC of the reset. Omitted = the machine's own (48 BASIC on a 48K, 128 "
        "BASIC on a 128K); '48' = 48 BASIC on any machine (a 128K in 48K mode); '128' = 128 BASIC (refused on a 48K)";
    schema["properties"]["commit"]["type"] = "string";
    schema["properties"]["commit"]["description"] =
        "Snapshots only: who writes the machine. Omitted = the plan decides (the machine's own policy, else the legacy "
        "commit that has always loaded snapshots); 'legacy' = the legacy commit even where the machine has a policy; "
        "or a registered policy name (an unknown name is refused and the answer lists the known ones). The answer's "
        "report shows the commit that ran, or why the load was refused";
    schema["properties"]["switch_model"]["type"] = "boolean";
    schema["properties"]["switch_model"]["description"] =
        "Snapshots and RZX recordings: a file for another machine (an .szx saved on another model, a 128K .z80 / .sna "
        "on a 48K, an .spg) replaces this machine with the one it needs (true: the answer's emulator_id is the new "
        "one) or is refused with the machine named (false). Omitted: an .spg and an .rzx switch, a snapshot of "
        "another machine is refused unless the configuration has [SNAPSHOT] SwitchModel=1";
    schema["properties"]["inspect"]["type"] = "boolean";
    schema["properties"]["inspect"]["default"] = false;
    schema["properties"]["inspect"]["description"] =
        "Snapshots only: do not load, report what loading would do on this machine (the file's contents - format, "
        "banks, CPU, paging, extensions - and the plan: who would commit it, or the refusal and its reason). Nothing "
        "is written";
    schema["properties"]["paused"]["type"] = "boolean";
    schema["properties"]["paused"]["default"] = false;
    schema["properties"]["paused"]["description"] =
        "Pause the machine before loading, so the program has not run a single instruction when the call "
        "returns: poke it (memory_access write), set breakpoints or start coverage, then resume / run_frames";
    schema["required"].append("path");

    registry.Register(
        "load_software",
        "Load software into the emulator by auto-detecting the file type: snapshots (.sna .snx .z80 .szx), TS-Conf programs (.spg, switches the machine to model TSL: the answer's emulator_id is then the new one), RZX input recordings (.rzx, played on the machine the recording needs), tapes (.tap .tzx .spc .sta .ltp .zxt), "
        "disk images (.trd .scl .fdi .udi .dsk .td0 .mgt .img .ima .mb2 .mbd .d40 .d80 .pro). The machine must be created first (target:'auto' "
        "handles that). If the path exists locally on the MCP host, the file is uploaded to the emulator "
        "automatically; otherwise, the path is passed to the emulator for direct loading.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string path = args["path"].asString();
            if (path.empty())
            {
                done(ToolResult::Error("Missing 'path' argument"));
                return;
            }

            // Extension detection
            auto dot = path.find_last_of('.');
            if (dot == std::string::npos || dot + 1 >= path.size())
            {
                done(ToolResult::Error("Cannot determine file type of '" + path +
                                            "'. Supported: .sna .snx .z80 .szx .spg (snapshot), .rzx (input recording), .tap .tzx .spc .sta .ltp .zxt (tape), "
                                            ".trd .scl .fdi .udi .dsk .td0 .mgt .img .ima .mb2 .mbd .d40 .d80 .pro (disk)"));
                return;
            }
            std::string ext = path.substr(dot + 1);
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            bool isSnapshot = ext == "sna" || ext == "snx" || ext == "z80" || ext == "szx" || ext == "spg" || ext == "rzx";
            const auto& tapeExtensions = TapeExtensions();
            bool isTape = std::find(tapeExtensions.begin(), tapeExtensions.end(), ext) != tapeExtensions.end();
            bool isDisk = ext == "trd" || ext == "scl" || ext == "fdi" || ext == "udi" || ext == "dsk" ||
                          ext == "td0" || ext == "mgt" || ext == "img" || ext == "ima" ||
                          ext == "mb2" || ext == "mbd" || ext == "d40" || ext == "d80" || ext == "pro";
            if (!isSnapshot && !isTape && !isDisk)
            {
                done(ToolResult::Error("Unsupported file type '." + ext +
                                            "'. Supported: .sna .snx .z80 .szx .spg (snapshot), .rzx (input recording), .tap .tzx .spc .sta .ltp .zxt (tape), "
                                            ".trd .scl .fdi .udi .dsk .td0 .mgt .img .ima .mb2 .mbd .d40 .d80 .pro (disk)"));
                return;
            }

            bool play = args.isMember("play") && args["play"].asBool();
            bool autostart = args.isMember("autostart") && args["autostart"].asBool();
            // MGT +D autostart: the BASIC of the reset; the route checks the value
            const std::string basic = !args.isMember("basic") || args["basic"].isNull() ? std::string()
                                      : args["basic"].isIntegral()                    ? std::to_string(args["basic"].asInt64())
                                      : args["basic"].isString()                      ? args["basic"].asString()
                                                                                      : std::string("(not text)");
            const bool inspect = args.isMember("inspect") && args["inspect"].asBool();
            const bool pausedFirst = args.isMember("paused") && args["paused"].asBool();
            // Not given: the surface's default (the launcher's rule for a snapshot, a switch for a recording)
            const std::string switchModel = !args.isMember("switch_model") || !args["switch_model"].isBool()
                                                ? std::string()
                                                : (args["switch_model"].asBool() ? "true" : "false");
            std::string commit = args.isMember("commit") && args["commit"].isString() ? args["commit"].asString() : "";
            // A policy name is an identifier: it goes into a query string as is
            if (commit.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::string::npos)
            {
                done(ToolResult::Error("'commit' is a name: letters, digits, '_', '.' and '-' only"));
                return;
            }
            std::string drive = args.isMember("drive") && args["drive"].isString() && !args["drive"].asString().empty()
                                    ? args["drive"].asString()
                                    : "A";

            // Try to read local file for piggybacking (MCP bridge uploads embedded content)
            auto fileContent = std::make_shared<std::vector<uint8_t>>();
            const bool isLocalFile = TryReadLocalFile(path, *fileContent);
            const std::string filename = ExtractFilename(path);

            TargetResolver::ResolveFromArgs(args, caller, [path, ext, pausedFirst, isSnapshot, isTape, isDisk, play, autostart, basic, drive, inspect, commit, switchModel, &caller, done,
                                                           isLocalFile, fileContent, filename](bool ok, const std::string& idOrError) {
                if (!ok)
                {
                    done(ToolResult::Error(idOrError));
                    return;
                }
                const std::string& id = idOrError;
                // paused: the pause lands first, so the load leaves a machine that has not run the program yet
                auto load = [=, &caller]() {

                    // Build headers for raw upload
                    std::map<std::string, std::string> headers;
                    headers["X-Filename"] = filename;
                    if (autostart && isDisk)
                    {
                        headers["X-Autostart"] = "true";
                        if (!basic.empty())
                            headers["X-Autostart-Basic"] = basic;
                    }

                    // An RZX recording plays on the model it needs (the model
                    // switches when this machine is another one: a new target id)
                    if (ext == "rzx")
                    {
                        if (isLocalFile)
                        {
                            const std::string endpoint =
                                Endpoint(id, "/rzx/play") + (switchModel.empty() ? std::string() : "?switch_model=" + switchModel);
                            ForwardCallRaw("POST", endpoint, *fileContent, headers, caller,
                                           "Playing RZX " + filename + " (uploaded) from " + id, done);
                        }
                        else
                        {
                            Json::Value body;
                            body["path"] = path;
                            if (!switchModel.empty())
                                body["switch_model"] = switchModel == "true";
                            ForwardCall("POST", Endpoint(id, "/rzx/play"), &body, caller, "Playing RZX " + path + " from " + id,
                                        done);
                        }
                        return;
                    }

                    if (isSnapshot)
                    {
                        // inspect = what a load would do (nothing written); the commit choice rides on a query for an upload
                        const std::string action = inspect ? "/snapshot/inspect" : "/snapshot/load";
                        const std::string verb = inspect ? "Inspected snapshot " : "Loaded snapshot ";
                        if (isLocalFile)
                        {
                            std::string query;
                            if (!commit.empty())
                                query += "commit=" + commit;
                            if (!switchModel.empty())
                                query += (query.empty() ? "" : "&") + std::string("switch_model=") + switchModel;
                            const std::string endpoint = Endpoint(id, action) + (query.empty() ? std::string() : "?" + query);
                            ForwardCallRaw("POST", endpoint, *fileContent, headers, caller,
                                           verb + filename + " (uploaded) on " + id, done);
                        }
                        else
                        {
                            Json::Value body;
                            body["path"] = path;
                            if (!commit.empty())
                                body["commit"] = commit;
                            if (!switchModel.empty())
                                body["switch_model"] = switchModel == "true";
                            ForwardCall("POST", Endpoint(id, action), &body, caller, verb + path + " on " + id, done);
                        }
                        return;
                    }

                    if (isTape)
                    {
                        auto loadDone = [&caller, id, path, filename, play, autostart, done, isLocalFile](int status, Json::Value response) {
                            if (status < 200 || status >= 300)
                            {
                                done(ToolResult::Error("Tape load failed (HTTP " + std::to_string(status) + "): " +
                                                       DescribeErrorBody(response)));
                                return;
                            }
                            std::string loadedName = isLocalFile ? filename + " (uploaded)" : path;
                            if (!play && !autostart)
                            {
                                done(ToolResult::Ok("Loaded tape " + loadedName + " into " + id, std::move(response)));
                                return;
                            }
                            // The play answer says what the deck does after the call (Tape::PlayWithReport: playing
                            // or not and why, the block, the position): it goes into the text, an agent may see
                            // nothing else
                            const std::string loaded = "Loaded tape " + loadedName + " into " + id;
                            caller.Call("POST", Endpoint(id, "/tape/play"), nullptr,
                                        [&caller, id, loaded, autostart, done](int playStatus, Json::Value playBody) {
                                            if (playStatus < 200 || playStatus >= 300)
                                            {
                                                done(ToolResult::Error("Tape loaded, playback failed (HTTP " +
                                                                       std::to_string(playStatus) + "): " +
                                                                       DescribeErrorBody(playBody)));
                                                return;
                                            }
                                            const std::string message = playBody.get("message", "").asString();
                                            const std::string played =
                                                loaded + ". " + (message.empty() ? "Tape playback started" : message);
                                            if (!autostart)
                                            {
                                                done(ToolResult::Ok(played, std::move(playBody)));
                                                return;
                                            }
                                            // Autostart plays the tape as well: LOAD "" waits for it
                                            AutostartTape(caller, id, played, done);
                                        });
                        };

                        if (isLocalFile)
                        {
                            caller.CallRaw("POST", Endpoint(id, "/tape/load"), *fileContent, headers, loadDone);
                        }
                        else
                        {
                            Json::Value body;
                            body["path"] = path;
                            caller.Call("POST", Endpoint(id, "/tape/load"), &body, loadDone);
                        }
                        return;
                    }

                    // Disk. An agent may see only the text: say whether the autostart ran and why not
                    auto diskDone = [done](ToolResult result) {
                        if (!result.isError && result.structured.isObject() && result.structured.isMember("autostarted"))
                        {
                            const std::string message = result.structured.get("autostart_message", "").asString();
                            result.text += result.structured["autostarted"].asBool() ? "; autostarted" : "; not autostarted";
                            if (!message.empty())
                                result.text += " (" + message + ")";
                            // An MGT disk on the +D: the plan and its BASIC; the steps go on after the answer
                            const std::string plan = result.structured.get("plan", "").asString();
                            if (!plan.empty())
                                result.text += "; plan " + plan + ", " + result.structured.get("basic", "").asString() +
                                               " BASIC (progress: inspect_state fdc -> autostart)";
                        }
                        done(std::move(result));
                    };
                    if (isLocalFile)
                    {
                        ForwardCallRaw("POST", Endpoint(id, "/disk/" + drive + "/insert"), *fileContent, headers, caller,
                                       "Inserted disk " + filename + " (uploaded) into drive " + drive + " of " + id, diskDone);
                    }
                    else
                    {
                        Json::Value body;
                        body["path"] = path;
                        if (autostart)
                        {
                            body["autostart"] = true;
                            if (!basic.empty())
                                body["basic"] = basic;
                        }
                        ForwardCall("POST", Endpoint(id, "/disk/" + drive + "/insert"), &body, caller,
                                    "Inserted disk " + path + " into drive " + drive + " of " + id, diskDone);
                    }
                };
                if (!pausedFirst)
                {
                    load();
                    return;
                }
                caller.Call("POST", Endpoint(id, "/pause"), nullptr, [load, done](int status, Json::Value response) {
                    if (status < 200 || status >= 300)
                    {
                        done(ToolResult::Error("Pause before the load failed (HTTP " + std::to_string(status) + "): " +
                                               DescribeErrorBody(response)));
                        return;
                    }
                    load();
                });
            });
        });
}

} // namespace

/// endregion </load_software>

/// region <control_execution>

namespace
{

/// callback_text's reader over the WebAPI's JSON of one callback (GET /callbacks)
struct CallbackJsonReader
{
    const Json::Value& value;

    std::string Text(const char* key) const
    {
        return value[key].isString() ? value[key].asString() : std::string();
    }
    int64_t Number(const char* key) const
    {
        if (value[key].isBool())
            return value[key].asBool() ? 1 : 0;
        return value[key].isNumeric() ? value[key].asInt64() : 0;
    }
    bool Has(const char* key) const
    {
        return value.isMember(key);
    }
};

std::string FormatCallbackLine(const Json::Value& callback)
{
    return callback_text::FormatLine(CallbackJsonReader{callback});
}

/// "Script callbacks: N" and a line per callback, as the CLI's `callback list`
std::string FormatCallbackList(const Json::Value& list)
{
    const Json::Value& items = list["callbacks"];
    std::string text = callback_text::ListHeader(items.isArray() ? items.size() : 0);
    if (list.isMember("hooks"))
        text += "\n" + callback_text::FormatHooks(CallbackJsonReader{list["hooks"]});
    if (items.isArray())
        for (const Json::Value& callback : items)
            text += "\n" + FormatCallbackLine(callback);
    if (!items.isArray() || items.empty())
        text += " (a Lua or Python script registers them: on_tap, on_breakpoint, on_game_event)";
    return text;
}

/// A breakpoint never fires while the breakpoints feature is off, and an add or import says nothing of it: switch the
/// feature on (it switches debug mode on too) and say so in the result's text, then `done`
static void WithBreakpointsFeatureOn(IApiCaller& caller, const std::string& id, ToolResult added, ToolCallback done)
{
    auto result = std::make_shared<ToolResult>(std::move(added));
    caller.Call("GET", Endpoint(id, "/feature/breakpoints"), nullptr,
                [id, &caller, done, result](int status, Json::Value feature) {
        if (status == 200 && feature.get("enabled", false).asBool())
        {
            done(std::move(*result));
            return;
        }
        static const Json::Value kOn = [] {
            Json::Value on;
            on["enabled"] = true;
            return on;
        }();
        caller.Call("PUT", Endpoint(id, "/feature/breakpoints"), &kOn, [done, result](int putStatus, Json::Value) {
            result->text += putStatus >= 200 && putStatus < 300
                                ? " (the breakpoints feature was off: switched on, debug mode with it)"
                                : " (warning: the breakpoints feature is off and switching it on failed: "
                                  "the breakpoint will not fire)";
            done(std::move(*result));
        });
    });
}

/// JSON text as a value; the text itself (a string) when it is no JSON, so the route names the problem
static Json::Value ParseJsonText(const std::string& text)
{
    Json::Value value;
    Json::CharReaderBuilder builder;
    std::string errors;
    std::istringstream in(text);
    return Json::parseFromStream(builder, in, &value, &errors) ? value : Json::Value(text);
}

/// Compact JSON text (one line)
static std::string CompactJson(const Json::Value& value)
{
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, value);
}

/// GET /debug/event-kinds as text: one line per event kind and chip, "+" can fire / fitted, "-" not and what it needs
static std::string FormatEventKinds(const std::string& id, const Json::Value& body)
{
    std::ostringstream out;
    size_t fire = 0;
    for (const Json::Value& e : body["events"])
        fire += e["fires"].asBool() ? 1 : 0;
    out << "Event kinds on " << id << ": " << body["events"].size() << ", " << fire
        << " can fire here (bp_add type event, event <name>; cpu the default)";
    for (const Json::Value& e : body["events"])
    {
        out << "\n" << (e["fires"].asBool() ? "+ " : "- ") << e["name"].asString() << " [" << e["cpu"].asString() << "] "
            << e["description"].asString();
        if (e.isMember("value"))
            out << "; value: " << e["value"].asString();
        if (e.isMember("arg"))
            out << "; arg: " << e["arg"].asString();
        if (!e["fires"].asBool())
            out << " (needs " << e["requires"].asString() << ")";
    }
    out << "\nChips (bp_add type chipreg, chip <name>, address = the register):";
    for (const Json::Value& c : body["chips"])
    {
        out << "\n" << (c["fitted"].asBool() ? "+ " : "- ") << c["name"].asString() << " " << Hex16(c["first"].asUInt())
            << "-" << Hex16(c["last"].asUInt()) << " " << c["description"].asString();
        if (c.isMember("units"))
            out << "; unit: " << c["units"].asString();
    }
    return out.str();
}

/// The control_execution actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& ControlExecutionActions()
{
    static const std::vector<std::string> actions = {"run", "pause", "resume", "step", "step_n", "step_over", "step_out", "run_frame", "run_frames",
                               "run_tstates", "run_to_interrupt", "run_to_scanline", "run_scanlines", "run_to_pixel",
                               "run_until_pc", "card_run_to", "run_until", "watch_add", "watch_list", "watch_remove", "pace", "bp_add", "bp_remove", "bp_enable", "bp_disable", "bp_clear",
                               "bp_list", "bp_reset_hits", "bp_hits", "bp_toggle", "bp_groups", "bp_group_set", "bp_note", "bp_condition", "bp_import", "bp_export", "bp_event_kinds",
                               "callbacks", "callback_resume", "callback_remove", "callback_policy",
                               "set_register", "port_out", "select_cpu", "wait", "take_control", "release_control"};
    return actions;
}

void RegisterControlExecution(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], ControlExecutionActions());
    schema["properties"]["action"]["description"] =
        "Execution primitive. Stepping/running actions return the new register state. bp_* actions manage breakpoints "
        "(bp_add switches the breakpoints feature on); bp_event_kinds lists every event kind of bp_add type event and "
        "chip of type chipreg: its CPU, what value / arg carry, whether it can fire on this machine. run_frame / run_to_interrupt skip breakpoints: to stop at one, "
        "resume and then wait; run_frames / run_tstates / run_until_pc skip them unless breakpoints=true. run_frames / "
        "run_tstates / step_n run all they are asked or refuse (no silent limit) and say what ran (frames_run, frame, t, "
        "stop). run_to_scanline / run_scanlines / run_to_pixel skip breakpoints too. run_until: whole frames until a rule holds "
        "at a frame end (condition, text, screen, event; max_frames) - one call instead of run_frames + a read per "
        "chunk. watch_add arms the same rules on the running machine (then pause / notify): resume, then wait. "
        "pace: the paced run (pace_op). callbacks / "
        "callback_resume / callback_remove / callback_policy list and manage the Lua / Python script callbacks "
        "(callback_id, policy); a callback is registered only from a script. select_cpu (cpu; none: report): the CPU "
        "the debugger front-ends show; a card CPU shown follows the main CPU's steps of the paused machine, so its "
        "registers and memory are the ones at the main CPU's moment.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["description"] =
        "Instruction count for step_n (1..10000000; more is refused, never cut); scanline count for run_scanlines "
        "(1..1000)";
    schema["properties"]["scanline"]["type"] = "integer";
    schema["properties"]["scanline"]["description"] = "For run_to_scanline: the scanline to stop at (0..319 on most models)";
    schema["properties"]["pc"]["oneOf"][0]["type"] = "integer";
    schema["properties"]["pc"]["oneOf"][1]["type"] = "string";
    schema["properties"]["pc"]["description"] = "For run_until_pc: the address (number, \"0x8000\", \"#8000\")";
    schema["properties"]["max_tstates"]["type"] = "integer";
    schema["properties"]["max_tstates"]["description"] = "For run_until_pc: the t-state budget (0 / absent: 100 frames)";
    schema["properties"]["breakpoints"]["type"] = "boolean";
    schema["properties"]["breakpoints"]["description"] =
        "For run_until_pc, run_frames, run_tstates: a breakpoint on the way stops it (default false)";
    schema["properties"]["pace_op"]["type"] = "string";
    schema["properties"]["pace_op"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* op : {"get", "set", "next", "prev", "start", "stop", "toggle", "step"})
        schema["properties"]["pace_op"]["enum"].append(op);
    schema["properties"]["pace_op"]["description"] =
        "For pace: get (default; the ladder too), set (preset / interval_ms), next (finer) / prev (coarser), start, "
        "stop, toggle, step (one step at the pace). A paced run steps on its own and stops at a breakpoint";
    schema["properties"]["preset"]["type"] = "string";
    schema["properties"]["preset"]["description"] =
        "For pace set: full, 25fps, 5fps, 1fps (a frame per 40 / 200 / 1000 ms), frame, 100lines, 10lines, 1line, 1op "
        "(one unit per interval_ms)";
    schema["properties"]["interval_ms"]["type"] = "integer";
    schema["properties"]["interval_ms"]["description"] = "For pace set: the interval of frame .. 1op, 1..5000 ms";
    schema["properties"]["client"]["type"] = "string";
    schema["properties"]["client"]["description"] = "For take_control: your name, shown to the user";
    schema["properties"]["lease_seconds"]["type"] = "integer";
    schema["properties"]["lease_seconds"]["description"] =
        "For take_control: the session ends after this long without a call (default 60; 0 = none)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["description"] =
        "Frame count for run_frames: 1..200000 in one call (more is refused, never cut). Runs are split-independent: "
        "calls of 30 and 70 frames end at the same T-state and state as one call of 100. The answer gives frames_run, "
        "tstates_run, frame, t and stop (done / breakpoint / stopped)";
    schema["properties"]["tstates"]["type"] = "integer";
    schema["properties"]["tstates"]["description"] =
        "T-state count for run_tstates: 1..14000000000 in one call (more is refused). On the same timeline as run_frames: "
        "slices end where one run ends (a slice already reached by the previous one's last instruction runs nothing)";
    schema["properties"]["address"]["oneOf"][0]["type"] = "integer";
    schema["properties"]["address"]["oneOf"][1]["type"] = "string";
    schema["properties"]["address"]["description"] =
        "Breakpoint address for bp_add: a Z80 address (number, \"0x8000\", \"#8000\") or port number; for execution / read / "
        "write also a label's name (\"Sparkles.End\")";
    schema["properties"]["type"]["type"] = "string";
    schema["properties"]["type"]["default"] = "execution";
    schema["properties"]["type"]["description"] = "Breakpoint type for bp_add: execution, read, write, port_in, port_out, nextreg_write, nextreg_read, "
        "nextreg (address = the ZX Next register number, address_end a range; see doors / value / value_mask), "
        "beam (address = line of the copper's counter, hc = pixel clock; TS-Conf: the raster line 0..319, hc the CPU tact 0..223), copper (address = copper list index, address_end a range: "
        "stops when the copper completes that instruction), keyboard (key, on: stops on the first keyboard read that sees the key "
        "go down / up), magic_ed_ff / magic_dd_01 (ZX Next: stops after the CPU ran that magic "
        "opcode - a NOP on the hardware, other emulators' debug trap; no address), event (a sound card's protocol "
        "event, see event; no address), chipreg (a sound chip's register write by the main CPU: chip, address = the "
        "register, address_end a range, unit, value / value_mask the byte)";
    schema["properties"]["chip"]["type"] = "string";
    schema["properties"]["chip"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* chip : {"ay", "fm", "saa", "opl4", "opl4wave", "dac", "cbl"})
        schema["properties"]["chip"]["enum"].append(chip);
    schema["properties"]["chip"]["description"] =
        "For bp_add of chipreg: ay (AY / YM2149 and a YM2203's SSG, registers 0-15), fm (YM2203 FM, #10-#FF), saa "
        "(SAA1099, 0-#1F), opl4 (MoonSound FM, bank 1 as #100-#1FF), opl4wave (0-#FF), dac (Covox / SounDrive: the "
        "channel 0-3), cbl (the Sprinter's Covox Blaster: 0 the data, 1 the control)";
    schema["properties"]["unit"]["type"] = "integer";
    schema["properties"]["unit"]["description"] =
        "For bp_add of chipreg: one chip of the kind (TurboSound / TS-FM 0-1, the Next's AYs 0-2); absent: any";
    schema["properties"]["cpu"]["type"] = "string";
    schema["properties"]["cpu"]["description"] =
        "For bp_* (bp_export / bp_import: default every CPU), set_register, the steps, run_until_pc and select_cpu: whose breakpoints / register / step, main (default), gs (the CPU of the "
        "General Sound / NeoGS card: execution, read, write, port and card events; a gs stop parks the machine, wait "
        "reports the card instruction) or ms (the General Sound on a MultiSound card, the same way). A card CPU's "
        "step / step_n / step_over / step_out resumes the machine until the card ends it and pauses it again; the "
        "main CPU moves on to where the card catches up (a host port access or the frame end); a breakpoint of any "
        "CPU ends it first, none within 2 s (over / out 5 s) answers timeout. run_until_pc with a card CPU runs that "
        "CPU to pc (run to the cursor; breakpoints always end it, max_tstates not used, 5 s). card_run_to: the card "
        "CPU whose run (default gs; see until)";
    schema["properties"]["event"]["type"] = "string";
    schema["properties"]["event"]["description"] =
        "For run_until / watch_add: a game event of the profile (events:) fires. For bp_add of event: int, nmi, reset, page, card_command, card_data, card_reply, dac_fetch, clock_change, "
        "dma_start, dma_done, gscfg0 (cpu gs; the last five from the card's hardware, the DMA ones and gscfg0 NeoGS "
        "only), host_command, host_data, host_reply (cpu main: the host's access to #B3 / #BB), the ZX Next's machine "
        "events cpu_int, cpu_reti, cpu_nmi, cpu_retn, machine_reset, divmmc_map, divmmc_unmap, esxdos_call, zxndma_start, zxndma_done, tsdma_start, tsdma_done, pld_read, pld_write, pld_event, fdc_command, fdc_done, fdc_step, fdc_crc_error, fdc_rnf (every WD1793, the +3's uPD765), tape_block_start, tape_block_end, tape_end (the tape), border_change, video_mode (the screen), int_accept, int_return (every model: the CPU accepted an INT or NMI / returned from it; cpu main); value / value_mask filter the byte (the DAC byte, GSCFG0, the DMA module "
        "0 ZX / 1 SD / 2 MP3, the interrupt or NMI source, the esxDOS call, the interrupt mode 0-2 or 3 an NMI)";
    schema["properties"]["hc"]["type"] = "integer";
    schema["properties"]["hc"]["description"] = "For bp_add of beam: the pixel clock in the row (0..511, default 0)";
    schema["properties"]["address_end"]["oneOf"][0]["type"] = "integer";
    schema["properties"]["address_end"]["oneOf"][1]["type"] = "string";
    schema["properties"]["address_end"]["description"] =
        "Optional for bp_add: range end, inclusive (execution / read / write); a number or a label's name";
    schema["properties"]["slot_only"]["type"] = "boolean";
    schema["properties"]["slot_only"]["description"] = "Optional for bp_add with page: only through the slot of address";
    schema["properties"]["port_mask"]["type"] = "integer";
    schema["properties"]["port_mask"]["description"] =
        "Optional for bp_add of port_in / port_out: match (port & port_mask) == (address & port_mask); 255 catches #FE "
        "on any high byte";
    schema["properties"]["doors"]["type"] = "string";
    schema["properties"]["doors"]["description"] =
        "Optional for bp_add of nextreg*: the doors a write comes through - nextreg (NEXTREG instructions), port (OUT #253B), "
        "copper (a copper MOVE); comma separated; default all. Reads always come through port #253B";
    schema["properties"]["value_mask"]["type"] = "integer";
    schema["properties"]["value_mask"]["description"] =
        "Optional for bp_add of nextreg*: compare only these bits of 'value' (default #FF when a value is given)";
    schema["properties"]["hits"]["type"] = "string";
    schema["properties"]["hits"]["description"] =
        "Optional for bp_add: stop on the Nth hit only ('5'), from the Nth on ('>=5') or every Nth ('%5'); every hit is "
        "counted (bp_list shows hit_count)";
    schema["properties"]["stop"]["type"] = "boolean";
    schema["properties"]["stop"]["description"] =
        "Optional for bp_add of execution / read / write / port / event / chipreg: false to only count the hits, never "
        "stop (bp_list shows the count, 'count only'; bp_hits lists when each hit came); default true";
    schema["properties"]["hit_log"]["type"] = "integer";
    schema["properties"]["hit_log"]["description"] =
        "Optional for bp_add with stop false: the hits its per-hit record keeps (frame, t, pc, address, value; bp_hits "
        "reads it), 0..100000, default 1000, 0 none";
    schema["properties"]["hit_log_keep"]["type"] = "string";
    schema["properties"]["hit_log_keep"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["hit_log_keep"]["enum"].append("first");
    schema["properties"]["hit_log_keep"]["enum"].append("last");
    schema["properties"]["hit_log_keep"]["description"] =
        "Optional for bp_add with stop false: first (default: the first hit_log hits) or last (the newest)";
    schema["properties"]["hit_from"]["type"] = "integer";
    schema["properties"]["hit_from"]["description"] =
        "Optional for bp_hits: the first record index to list (default 0; the answer's next_from goes on)";
    schema["properties"]["hit_limit"]["type"] = "integer";
    schema["properties"]["hit_limit"]["description"] = "Optional for bp_hits: hits to list at most, 1..10000 (default 100)";
    schema["properties"]["page"]["type"] = "string";
    schema["properties"]["page"]["description"] =
        "Optional for bp_add of execution / read / write: 'ram32', 'rom3', 'cache0', 'bank8k33' (an 8K RAM bank), the ZX "
        "Next's 'divmmcrom', 'divmmc0'..'divmmc15' (its 8K RAM banks), 'mfrom', 'mfram' (the Multiface), or (read / "
        "write) 'vram1' (the Sprinter's video RAM page, the address its offset) - a physical breakpoint on that "
        "page at offset address & #3FFF, through whatever slot shows the page (slot_only: only through the slot of "
        "address)";
    schema["properties"]["condition"]["type"] = "string";
    schema["properties"]["condition"]["description"] =
        "For run_until / watch_add: a frame-end condition (M(x), W(x), registers, FRAME, x@prev, labels: "
        "'M(#5C3A) < M(#5C3A)@prev'). Optional for bp_add of execution / read / write / port_in / port_out, and for "
        "bp_condition ('' clears): stop "
        "only when this holds. Unreal language: registers (A, HL, IX, SP, A', I, R, IFF1), flags (Z, NZ, CY), M(addr) "
        "byte, W(addr) word, the access (RD, WR, VAL, PORT, ADDR), FRAME, T, PG0-PG3, labels; == != < > <= >= && || "
        "! & | ^ ~ + - * / % << >>; comparisons bind tighter than & | ^; numbers decimal, hex written #FF, $FF or "
        "0xFF. Refused with the reason and its column; hit policies count only the hits where it "
        "holds (bp_list: hits = condition true, matched = every match)";
    schema["properties"]["text"]["type"] = "string";
    schema["properties"]["text"]["description"] =
        "For run_until / watch_add: wait until this text is on screen (ROM-font OCR, case-sensitive; the text layer in "
        "text modes)";
    schema["properties"]["screen"]["type"] = "string";
    schema["properties"]["screen"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["screen"]["enum"].append("changed");
    schema["properties"]["screen"]["enum"].append("stable");
    schema["properties"]["screen"]["description"] =
        "For run_until / watch_add: changed (differs from the start) or stable (unchanged for stable_frames frames)";
    schema["properties"]["stable_frames"]["type"] = "integer";
    schema["properties"]["stable_frames"]["description"] = "For screen=stable: frames without a change (default 25)";
    schema["properties"]["match"]["type"] = "string";
    schema["properties"]["match"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["match"]["enum"].append("any");
    schema["properties"]["match"]["enum"].append("all");
    schema["properties"]["match"]["description"] = "For run_until / watch_add: any rule (default) or all at the same frame end";
    schema["properties"]["max_frames"]["type"] = "integer";
    schema["properties"]["max_frames"]["description"] = "For run_until: the frame budget, 1..200000 (default 3000)";
    schema["properties"]["keys"]["type"] = "string";
    schema["properties"]["keys"]["description"] =
        "For run_until: a key schedule played from the run's first frame, items F:KEY[+KEY][*H] (pressed F frames in, "
        "held H frames), e.g. \"10:p*20, 40:o*30\" (as type_input schedule). It replaces a queued schedule; the rest "
        "the run did not reach is dropped when it ends";
    schema["properties"]["record"]["type"] = "boolean";
    schema["properties"]["record"]["description"] =
        "For run_until: start a TTD recording before the run (left on, for find_last / cause_chain on the run; "
        "already recording: it goes on). With keys and a condition, one call proves a fix after load_software";
    schema["properties"]["then"]["type"] = "string";
    schema["properties"]["then"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["then"]["enum"].append("pause");
    schema["properties"]["then"]["enum"].append("notify");
    schema["properties"]["then"]["description"] =
        "For watch_add: pause (default) the machine at the hit's frame end, or only notify (watch_hit on the "
        "WebSocket debug.events, wait wakes)";
    schema["properties"]["once"]["type"] = "boolean";
    schema["properties"]["once"]["description"] = "For watch_add: removed after its first hit (default true)";
    schema["properties"]["label"]["type"] = "string";
    schema["properties"]["label"]["description"] = "For watch_add: a name shown with its hits";
    schema["properties"]["watch_id"]["type"] = "string";
    schema["properties"]["watch_id"]["description"] = "For watch_remove: the id, or all";
    schema["properties"]["condition_dialect"]["type"] = "string";
    schema["properties"]["condition_dialect"]["description"] =
        "Optional with condition: unreal (default) or c (C precedence, decimal numbers)";
    schema["properties"]["note"]["type"] = "string";
    schema["properties"]["note"]["description"] = "Optional annotation for bp_add";
    schema["properties"]["group"]["type"] = "string";
    schema["properties"]["group"]["description"] = "Optional group for bp_add (created on use; default 'default')";
    schema["properties"]["bp_id"]["type"] = "string";
    schema["properties"]["bp_id"]["description"] =
        "Breakpoint id for bp_remove/bp_enable/bp_disable/bp_reset_hits/bp_hits/bp_group_set/bp_note/bp_condition "
        "(bp_reset_hits without it: all)";
    schema["properties"]["callback_id"]["type"] = "integer";
    schema["properties"]["callback_id"]["description"] =
        "Script callback id for callback_resume / callback_remove / callback_policy (the callbacks list shows them)";
    schema["properties"]["policy"]["type"] = "string";
    schema["properties"]["policy"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* policy : {"suspend", "disable", "ignore", "unpaced"})
        schema["properties"]["policy"]["enum"].append(policy);
    schema["properties"]["policy"]["description"] =
        "For callback_policy: what happens over the budget - suspend (default: suspended after 3 calls over it within "
        "50 frames or one over 10 times it, until callback_resume), disable (its tap removed), ignore (counted only)";
    schema["properties"]["select"]["type"] = "string";
    schema["properties"]["select"]["description"] =
        "Instead of bp_id, for bp_remove/bp_enable/bp_disable/bp_toggle: all, a kind (exec, read, write, mem, port, in, out, "
        "nextreg, nextreg_read, nextreg_write, beam, copper, magic, keyboard) or group:<name> (bp_toggle default: all); "
        "for bp_export / bp_import: only those breakpoints (bp_import: entries outside it are skipped)";
    schema["properties"]["document"]["type"] = Json::Value(Json::arrayValue);
    schema["properties"]["document"]["type"].append("object");
    schema["properties"]["document"]["type"].append("string");
    schema["properties"]["document"]["description"] =
        "For bp_import: the breakpoint document bp_export answers ({format: 'unreal-ng-breakpoints', version: 1, "
        "breakpoints: [{cpu, type, access, address, ..., condition, group, note, enabled}]}), as an object or JSON text";
    schema["properties"]["replace"]["type"] = "boolean";
    schema["properties"]["replace"]["description"] =
        "For bp_import: remove the breakpoints in the scope (cpu, select) first; default false (added to the existing)";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "For bp_export / bp_import: a host file on the emulator's machine instead of the document (export writes it)";
    schema["properties"]["key"]["type"] = "string";
    schema["properties"]["key"]["description"] =
        "For bp_add of keyboard: the key (space, enter, caps, symbol, a..z, 0..9; default any key)";
    schema["properties"]["on"]["type"] = "string";
    schema["properties"]["on"]["description"] = "For bp_add of keyboard: press (default), release or both";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] = "Register for set_register: a, f, bc, de, hl, ix, iy, sp, pc, i, r, im, "
                                                  "iff1, iff2 and the alternates (af', bc', ...)";
    schema["properties"]["port"]["type"] = "string";
    schema["properties"]["port"]["description"] = "Port for port_out: 0..#FFFF as 0x13AF, #13AF, 13AFh or decimal";
    schema["properties"]["value"]["type"] = "string";
    schema["properties"]["value"]["description"] = "Byte for port_out: 0..#FF, the same forms; for bp_add of nextreg*: stop only on this value (0..255); for set_register: 0..#FFFF; "
                                                   "for card_run_to: the card cycle of the frame (until cycle) or the main CPU's T-state of the frame (until main_t)";
    schema["properties"]["until"]["type"] = "string";
    schema["properties"]["until"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* until : {"cycle", "int", "command", "main_t"})
        schema["properties"]["until"]["enum"].append(until);
    schema["properties"]["until"]["description"] =
        "For card_run_to (the machine paused; cpu gs by default, or ms): cycle - the card CPU parks at the first "
        "instruction boundary at or after card cycle value of the ZX frame (a cycle already passed: the next "
        "frame's); int - at the handler's first instruction of the card's next accepted interrupt; command - the "
        "machine pauses after the main CPU's next OUT to the card's command port (the card has not taken it; the "
        "answer names the byte); main_t - the main CPU runs to T-state value of the frame (the next frame's when "
        "past). A breakpoint of any CPU ends it first, none in 5 s answers timeout";
    schema["properties"]["since"]["type"] = "integer";
    schema["properties"]["since"]["description"] =
        "For wait: the debugger seq last seen (inspect_state snapshot shows it); omitted = the current one";
    schema["properties"]["timeout_ms"]["type"] = "integer";
    schema["properties"]["timeout_ms"]["description"] = "For wait: 0..60000, default 10000";
    schema["required"].append("action");

    registry.Register(
        "control_execution",
        "Advance or halt the CPU: pause/resume/run, step (1 or N instructions), step_over, step_out, run_frame(s), "
        "run_tstates, run_to_interrupt, run_to_scanline, run_scanlines, run_to_pixel (the first paper pixel), "
        "run_until_pc (until PC = pc), pace (run at a pace: 25 / 5 / 1 fps, a frame, lines or an instruction per "
        "interval). Also manages breakpoints (bp_add/bp_remove/bp_enable/bp_disable/bp_clear/bp_list/"
        "bp_reset_hits; bp_add takes ranges, physical pages, port masks, hit policies, conditions and keyboard keys; "
        "a breakpoint with stop false only counts and records each hit's frame, t and pc, bp_hits lists them; "
        "bp_remove / bp_enable / bp_disable / bp_toggle take a bp_id or a select: all, a kind, group:<name>; bp_groups "
        "lists the groups, bp_group_set / bp_note / bp_condition change a breakpoint's group / note / condition; "
        "bp_export answers every CPU's breakpoints as a JSON document (or writes it to path), bp_import adds them back "
        "all or nothing, new ids, replace clears the scope first; cpu / select narrow both; bp_event_kinds lists the "
        "event kinds and chips bp_add takes, which can fire on this machine, what value / arg carry). "
        "callbacks lists the script callbacks (Lua on_tap / on_breakpoint / on_game_event, Python emu.on_*) with their "
        "state and statistics; callback_resume (a suspended one, fresh statistics), callback_remove and "
        "callback_policy (suspend, disable, ignore; unpaced for frame and sync hooks) manage one by callback_id. "
        "set_register writes a CPU register (name, "
        "value). "
        "port_out writes a port through the machine's decoder like a CPU OUT (paging, TS-Conf registers, AY, border), "
        "without breakpoints or device waits, as a TTD tool edit; it works paused or running. "
        "wait blocks until something a debugger shows changes (a stop, a run start, a tool edit, a watch hit) or "
        "timeout_ms passes. run_until runs whole frames until a rule holds at a frame end (condition, text on screen, "
        "screen changed / stable, a game event; max_frames) and answers where in one call; keys plays a key schedule "
        "and record starts a TTD recording in the same call. watch_add arms the same "
        "rules on the running machine (then pause / notify, once, label), watch_list / watch_remove (watch_id) manage "
        "them; a hit is pushed as watch_hit on the WebSocket debug.events and wakes wait. "
        "Stepping actions automatically include the new register snapshot. "
        "take_control opens an automation session (optional client: your name; lease_seconds, default 60): the user sees "
        "it in the GUI, its controls lock, and your calls run while other surfaces' runs are refused; release_control "
        "ends it (yours: the explicit one, else the implicit session your changes opened). A call refused held_by_other "
        "names the holder: take_control takes over an implicit session of another client (a host script's), never an "
        "explicit one. If the user takes control back, calls answer revoked_by_user: stop, do not retry, ask the user.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            TargetResolver::ResolveFromArgs(args, caller, [action, &args, &caller, done](bool ok, const std::string& idOrError) {
                if (!ok)
                {
                    done(ToolResult::Error(idOrError));
                    return;
                }
                const std::string& id = idOrError;
                // bp_*: the CPU whose breakpoints (the routes' ?cpu=)
                const std::string cpuQuery = args.isMember("cpu") ? "?cpu=" + args["cpu"].asString() : std::string();

                // Automation session (execution arbiter design §6a)
                if (action == "take_control")
                {
                    Json::Value body;
                    body["surface"] = "mcp";
                    body["client"] = args.isMember("client")        ? args["client"].asString()
                                     : args.isMember("_mcp_client") ? args["_mcp_client"].asString()
                                                                    : std::string("mcp agent");
                    body["lease_seconds"] = args.isMember("lease_seconds") ? args["lease_seconds"].asUInt() : 60u;
                    if (args.isMember("_peer"))
                        body["peer"] = args["_peer"].asString();
                    caller.Call("POST", Endpoint(id, "/control/session"), &body, [&caller, done](int status, Json::Value reply) {
                        if (status == 200 && reply.isMember("session"))
                        {
                            caller.SetSession(reply["session"].asString());
                            std::string text = "You hold run control of this emulator (the user sees it and can take it "
                                               "back). release_control ends the session. Session id " +
                                               reply["session"].asString() +
                                               ": a host script driving this emulator too sends it as X-Unreal-Session.";
                            if (reply["took_over"].isObject())
                            {
                                const Json::Value& was = reply["took_over"];
                                text += " Took over the implicit session of " + was["surface"].asString() +
                                        (was["client"].asString().empty() ? std::string()
                                                                          : " (" + was["client"].asString() + ")") +
                                        ".";
                            }
                            done(ToolResult::Ok(text, std::move(reply)));
                        }
                        else
                            done(ToolResult::Error("take_control refused (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(reply) + " - do not retry; ask the user."));
                    });
                    return;
                }
                if (action == "release_control")
                {
                    // Without a session of its own the WebAPI ends the implicit session it holds for this MCP server
                    caller.Call("DELETE", Endpoint(id, "/control/session"), nullptr, [&caller, done](int status, Json::Value reply) {
                        caller.SetSession({});
                        if (status == 200 && reply.get("released", false).asBool())
                            done(ToolResult::Ok("Automation session ended: run control released.", std::move(reply)));
                        else if (status == 200)
                        {
                            const std::string text = "Nothing to release: you held no session of this emulator. " +
                                                     reply.get("message", "").asString();
                            done(ToolResult::Ok(text, std::move(reply)));
                        }
                        else
                            done(ToolResult::Error("release_control failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(reply)));
                    });
                    return;
                }

                // Simple pass-through actions
                if (action == "run" || action == "resume")
                {
                    caller.Call("POST", Endpoint(id, "/resume"), nullptr, [action, done](int status, Json::Value body) {
                        if (status >= 200 && status < 300)
                        {
                            done(ToolResult::Ok(action == "run" ? "Running (until breakpoint/pause)" : "Resumed", std::move(body)));
                        }
                        else if (IsSessionRefusal(body))
                        {
                            // The automation gate refused it (another client's session, a take-back): not "running"
                            done(ToolResult::Error("Resume refused (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(body)));
                        }
                        else if (status == 400 || status == 409)
                        {
                            // Idempotent: already running
                            done(ToolResult::Ok("Emulator is already running", std::move(body)));
                        }
                        else
                        {
                            done(ToolResult::Error("Resume failed (HTTP " + std::to_string(status) + "): " + DescribeErrorBody(body)));
                        }
                    });
                    return;
                }

                if (action == "pause")
                {
                    caller.Call("POST", Endpoint(id, "/pause"), nullptr, [id, &caller, done](int status, Json::Value body) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("Pause failed (HTTP " + std::to_string(status) + "): " + DescribeErrorBody(body)));
                            return;
                        }
                        // Queued behind a running command: the machine still runs; its registers now would mislead
                        if (body.get("status", "").asString() != "success")
                        {
                            const std::string message = body.get("message", "The pause is queued").asString();
                            done(ToolResult::Ok(message + " Call pause again or inspect_state when it has applied.",
                                                std::move(body)));
                            return;
                        }
                        // Append register snapshot — meaningful right after a pause
                        caller.Call("GET", Endpoint(id, "/registers"), nullptr, [body, done](int regStatus, Json::Value registers) mutable {
                            if (regStatus == 200)
                            {
                                // the text first: argument order is unspecified (gcc moves `registers` out first)
                                const std::string text = "Paused. " + FormatRegisters(registers);
                                done(ToolResult::Ok(text, std::move(registers)));
                            }
                            else
                            {
                                done(ToolResult::Ok("Paused", std::move(body)));
                            }
                        });
                    });
                    return;
                }

                if (action == "bp_list")
                {
                    // One line per breakpoint in the text: "#1 0x0038 X hits 3"
                    ForwardCall("GET", Endpoint(id, "/breakpoints" + cpuQuery), nullptr, caller, "", [id, done](ToolResult result) {
                        if (result.isError)
                        {
                            done(std::move(result));
                            return;
                        }
                        const Json::Value& list = result.structured["breakpoints"];
                        std::ostringstream out;
                        out << "Breakpoints of " << id;
                        if (result.structured["cpu"].isString() && result.structured["cpu"].asString() != "main")
                            out << " (" << result.structured["cpu"].asString() << " CPU)";
                        out << ": " << list.size();
                        for (const Json::Value& bp : list)
                        {
                            out << "\n#" << bp["id"].asUInt() << " "
                                << (bp["type"].asString() == "port" ? "port " : bp["type"].asString() == "nextreg" ? "NR " : bp["type"].asString() == "beam" ? "beam line "
                                    : bp["type"].asString() == "copper" ? "copper #" : bp["type"].asString() == "magic" ? "magic " : "");
                            if (bp["type"].asString() == "event")
                                out << "event " << bp["event"].asString();
                            else if (bp["type"].asString() == "chipreg")
                                out << "chip " << bp["chip"].asString() << " reg " << Hex16(bp["address"].asUInt());
                            else
                                out << Hex16(bp["address"].asUInt());
                            out << " "
                                << (bp["execute"].asBool() ? "X" : "") << (bp["read"].asBool() ? "R" : "")
                                << (bp["write"].asBool() ? "W" : "")
                                << " hits " << bp["hit_count"].asUInt();
                            if (bp["condition"].isString())
                                out << " matched " << bp["match_count"].asUInt() << " if " << bp["condition"].asString();
                            if (bp["condition_error"].isString())
                                out << " [condition failed: " << bp["condition_error"].asString() << "]";
                            if (!bp["active"].asBool())
                                out << " off";
                            if (bp["stop"].isBool() && !bp["stop"].asBool())
                                out << " count only";
                            if (bp["hit_log"].isObject())
                                out << " log " << bp["hit_log"]["keep"].asString() << " "
                                    << bp["hit_log"]["capacity"].asUInt();
                            if (bp["hit_mode"].isString() && bp["hit_mode"].asString() != "always")
                                out << " mode " << bp["hit_mode"].asString();
                            if (bp["group"].isString() && bp["group"].asString() != "default")
                                out << " group " << bp["group"].asString();
                            if (bp["note"].isString() && !bp["note"].asString().empty())
                                out << " \"" << bp["note"].asString() << "\"";
                        }
                        result.text = out.str();
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "bp_event_kinds")
                {
                    // The event-kind catalog (core EventKinds): one line per kind in the text, "-" = cannot fire here
                    ForwardCall("GET", Endpoint(id, "/debug/event-kinds"), nullptr, caller, "", [id, done](ToolResult result) {
                        if (!result.isError)
                            result.text = FormatEventKinds(id, result.structured);
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "bp_hits")
                {
                    // The counts and the per-hit record (monitoring::Call breakpoint_hits); one line per hit in the text
                    if (!args.isMember("bp_id"))
                    {
                        done(ToolResult::Error("bp_hits requires 'bp_id'"));
                        return;
                    }
                    std::string query = "?cpu=" + (args.isMember("cpu") ? args["cpu"].asString() : std::string("main"));
                    if (args.isMember("hit_from"))
                        query += "&from=" + args["hit_from"].asString();
                    if (args.isMember("hit_limit"))
                        query += "&limit=" + args["hit_limit"].asString();
                    ForwardCall("GET", Endpoint(id, "/breakpoints/" + args["bp_id"].asString() + "/hits" + query), nullptr,
                                caller, "", [done](ToolResult result) {
                        if (!result.isError)
                        {
                            const Json::Value& s = result.structured;
                            std::ostringstream out;
                            out << "Breakpoint " << s["id"].asUInt();
                            if (s["cpu"].asString() != "main")
                                out << " (" << s["cpu"].asString() << " CPU)";
                            out << ": " << s["hit_count"].asUInt64() << " hits";
                            if (s.isMember("match_count"))
                                out << ", " << s["match_count"].asUInt64() << " matched";
                            if (!s["log"].isObject())
                                out << (s["stop"].asBool() ? "; it stops, no per-hit record" : "; no per-hit record kept");
                            else
                            {
                                const Json::Value& log = s["log"];
                                out << "; record keeps the " << log["keep"].asString() << " " << log["capacity"].asUInt()
                                    << ", holds " << log["stored"].asUInt64() << ", dropped " << log["dropped"].asUInt64();
                                for (const Json::Value& hit : s["hits"])
                                {
                                    out << "\n[" << hit["index"].asUInt64() << "] hit " << hit["hit"].asUInt64() << " frame "
                                        << hit["frame"].asUInt64() << " t " << hit["t"].asUInt64() << " pc "
                                        << Hex16(hit["pc"].asUInt()) << " " << hit["kind"].asString() << " "
                                        << Hex16(hit["address"].asUInt());
                                    if (hit.isMember("value"))
                                        out << " = " << hit["value"].asUInt();
                                    if (hit.isMember("cpu_time"))
                                        out << " cpu_time " << hit["cpu_time"].asInt64();
                                }
                                if (s["more"].asBool())
                                    out << "\nmore: hit_from " << s["next_from"].asUInt64();
                            }
                            result.text = out.str();
                        }
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "bp_reset_hits")
                {
                    Json::Value body(Json::objectValue);
                    if (args.isMember("bp_id"))
                        body["id"] = args["bp_id"];
                    ForwardCall("POST", Endpoint(id, "/breakpoints/hits/reset" + cpuQuery), &body, caller,
                                args.isMember("bp_id") ? "Hit counter reset" : "All hit counters reset", done);
                    return;
                }
                if (action == "bp_clear")
                {
                    ForwardCall("DELETE", Endpoint(id, "/breakpoints" + cpuQuery), nullptr, caller, "Cleared all breakpoints on " + id, done);
                    return;
                }
                if (action == "bp_export" || action == "bp_import")
                {
                    // The breakpoint document (BreakpointIO): GET / POST .../breakpoints/export, POST .../import. No cpu:
                    // every CPU's; select all, a kind or group:<name>; path a host file instead of the document
                    Json::Value body(Json::objectValue);
                    for (const char* key : {"cpu", "select", "path", "replace"})
                        if (args.isMember(key))
                            body[key] = args[key];
                    const bool exporting = action == "bp_export";
                    if (!exporting)
                    {
                        if (args.isMember("document"))
                            body["document"] = args["document"].isString() ? ParseJsonText(args["document"].asString())
                                                                           : args["document"];
                        else if (!args.isMember("path"))
                        {
                            done(ToolResult::Error("bp_import requires 'document' (the bp_export document) or 'path'"));
                            return;
                        }
                    }
                    caller.Call("POST", Endpoint(id, exporting ? "/breakpoints/export" : "/breakpoints/import"), &body,
                                [id, &caller, done, exporting](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            // Every refused entry in the text: an agent may see nothing else
                            std::string text = std::string(exporting ? "bp_export" : "bp_import") + " failed (HTTP " +
                                               std::to_string(status) + "): " + DescribeErrorBody(response);
                            for (const Json::Value& e : response["errors"])
                                text += "\n  entry " + e["index"].asString() + ": " + e["message"].asString() +
                                        " (code: " + e["code"].asString() + ")";
                            ToolResult result = ToolResult::Error(text);
                            if (response.isObject())
                                result.structured = std::move(response);
                            done(std::move(result));
                            return;
                        }
                        if (exporting)
                        {
                            const std::string text =
                                response.isMember("path")
                                    ? "Exported " + response["count"].asString() + " breakpoint(s) to " +
                                          response["path"].asString()
                                    : std::to_string(response["breakpoints"].size()) +
                                          " breakpoint(s); the document (bp_import takes it back):\n" +
                                          CompactJson(response);
                            done(ToolResult::Ok(text, std::move(response)));
                            return;
                        }
                        std::string text = "Imported " + response["imported"].asString() + " breakpoint(s) on " + id;
                        if (response["removed"].asUInt())
                            text += ", " + response["removed"].asString() + " removed first";
                        if (response["skipped"].asUInt())
                            text += ", " + response["skipped"].asString() + " outside the selection skipped";
                        if (response["ids"].size())
                        {
                            text += ":";
                            for (const Json::Value& item : response["ids"])
                                text += " " + (item["cpu"].asString() == "main" ? std::string() : item["cpu"].asString() + ":") +
                                        "#" + item["id"].asString();
                        }
                        WithBreakpointsFeatureOn(caller, id, ToolResult::Ok(text, std::move(response)), done);
                    });
                    return;
                }
                if (action == "bp_add")
                {
                    const bool magic = args.isMember("type") && args["type"].asString().rfind("magic_", 0) == 0;
                    const bool keyboard = args.isMember("type") && (args["type"].asString() == "keyboard" ||
                                                                    args["type"].asString() == "event");
                    if (!magic && !keyboard && !args.isMember("address"))
                    {
                        done(ToolResult::Error("bp_add requires 'address' (not for magic_ed_ff / magic_dd_01 / keyboard / event)"));
                        return;
                    }
                    Json::Value body;
                    if (args.isMember("address"))
                        body["address"] = args["address"];
                    body["type"] = args.isMember("type") ? args["type"].asString() : "execution";
                    for (const char* key : {"address_end", "page", "slot_only", "port_mask", "hits", "hit_mode", "hit_target",
                                            "note", "group", "doors", "value", "value_mask", "hc", "key", "on", "stop",
                                            "hit_log", "hit_log_keep", "condition", "condition_dialect", "event", "chip",
                                            "unit"})
                        if (args.isMember(key))
                            body[key] = args[key];
                    // A breakpoint never fires while the breakpoints feature is off, and the add itself says nothing:
                    // switch the feature on (it switches debug mode on too) and say so
                    ForwardCall("POST", Endpoint(id, "/breakpoints" + cpuQuery), &body, caller, "Breakpoint added on " + id,
                                [id, &caller, done](ToolResult added) {
                        if (added.isError)
                        {
                            done(std::move(added));
                            return;
                        }
                        // An agent may see only the text: the id and the condition as it was understood
                        if (added.structured["id"].isUInt() || added.structured["id"].isInt())
                            added.text += ": #" + std::to_string(added.structured["id"].asUInt());
                        if (added.structured["condition"].isString())
                            added.text += " if " + added.structured["condition"].asString();
                        WithBreakpointsFeatureOn(caller, id, std::move(added), done);
                    });
                    return;
                }
                if (action == "run_until" || action == "watch_add")
                {
                    // The rules (and run_until's budget, watch_add's label / then / once) as the route's body
                    Json::Value body(Json::objectValue);
                    const bool run = action == "run_until";
                    if (args.isMember("condition"))
                        body["if"] = args["condition"];
                    for (const char* key : {"text", "screen", "stable_frames", "event", "match"})
                        if (args.isMember(key))
                            body[key] = args[key];
                    // Named arrays: an initializer_list in each arm of ?: had its backing array end before the loop
                    // ran (gcc 13 -O3 without LTO sent neither max_frames nor label)
                    static const std::vector<const char*> kRunKeys{"max_frames", "breakpoints", "keys", "record"};
                    static const std::vector<const char*> kWatchKeys{"label", "then", "once"};
                    for (const char* key : run ? kRunKeys : kWatchKeys)
                        if (args.isMember(key))
                            body[key] = args[key];
                    const std::string path = Endpoint(id, run ? "/run_until" : "/watches");
                    caller.Call("POST", path, &body, [done, run](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error(std::string(run ? "run_until" : "watch_add") + " failed (HTTP " +
                                                   std::to_string(status) + "): " + DescribeErrorBody(response)));
                            return;
                        }
                        std::string text = response.get("text", "").asString();
                        done(ToolResult::Ok(text, std::move(response)));
                    });
                    return;
                }
                if (action == "watch_list" || action == "watch_remove")
                {
                    const bool list = action == "watch_list";
                    if (!list && !args.isMember("watch_id"))
                    {
                        done(ToolResult::Error("watch_remove requires 'watch_id' (an id or all)"));
                        return;
                    }
                    const std::string watch = list ? std::string() : args["watch_id"].isString()
                                                                         ? args["watch_id"].asString()
                                                                         : std::to_string(args["watch_id"].asUInt());
                    const std::string path = Endpoint(id, list ? "/watches" : "/watches/" + watch);
                    caller.Call(list ? "GET" : "DELETE", path, nullptr, [done, action](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error(action + " failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        std::string text = response.get("text", "").asString();
                        done(ToolResult::Ok(text, std::move(response)));
                    });
                    return;
                }
                if (action == "wait")
                {
                    std::string path = Endpoint(id, "/debug/wait") + "?timeout_ms=" +
                                       std::to_string(args.isMember("timeout_ms") ? args["timeout_ms"].asUInt() : 10000u);
                    if (args.isMember("since"))
                        path += "&since=" + std::to_string(args["since"].asUInt64());
                    caller.Call("GET", path, nullptr, [done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("wait failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        const Json::Value& pause = response["pause"];
                        std::string text = response.get("changed", false).asBool() ? "Changed: seq " : "No change: seq ";
                        text += std::to_string(response.get("seq", 0).asUInt64()) + ", " +
                                response.get("state", "").asString();
                        if (pause.get("reason", "none").asString() == "breakpoint")
                        {
                            char where[80];
                            std::snprintf(where, sizeof(where), " at breakpoint #%u (%04X)", pause.get("breakpoint_id", 0).asUInt(),
                                          pause.get("address", 0).asUInt());
                            text += where;
                            // A card CPU's breakpoint: whose, and the card instruction of the access
                            if (pause.isMember("cpu_pc"))
                            {
                                std::snprintf(where, sizeof(where), " of the %s CPU, its instruction at %04X",
                                              pause.get("cpu", "").asString().c_str(), pause["cpu_pc"].asUInt());
                                text += where;
                            }
                            // Where the main CPU stood at the card's moment, its instruction's progress
                            if (pause.isMember("main"))
                                text += "; " + pause["main"].get("text", "").asString();
                        }
                        else if (pause.get("reason", "none").asString() == "step" && pause.isMember("main"))
                            text += " (a " + pause.get("cpu", "").asString() + " step; " +
                                    pause["main"].get("text", "").asString() + ")";
                        else if (pause.get("reason", "none").asString() == "watch")
                        {
                            // An armed frame watch held it: which one, where, and why
                            text += " at watch " + std::to_string(pause.get("watch_id", 0).asUInt());
                            if (pause.isMember("watch_label"))
                                text += " " + pause["watch_label"].asString();
                            text += ", frame " + std::to_string(pause.get("frame", 0).asUInt64()) + " (";
                            std::string reasons;
                            for (const Json::Value& reason : pause["reasons"])
                                reasons += (reasons.empty() ? "" : "+") + reason.asString();
                            text += reasons;
                            if (pause.isMember("text_line"))
                                text += ", row \"" + pause["text_line"].asString() + "\"";
                            text += ")";
                        }
                        else if (pause.get("reason", "none").asString() != "none")
                            text += " (last stop: " + pause.get("reason", "").asString() + ")";
                        done(ToolResult::Ok(text, std::move(response)));
                    });
                    return;
                }
                if (action == "select_cpu")
                {
                    // The CPU the front-ends show (GET / PUT /debug/selected_cpu, core CpuView::SetSelected)
                    const bool set = args.isMember("cpu") && args["cpu"].isString();
                    Json::Value body;
                    if (set)
                        body["cpu"] = args["cpu"];
                    caller.Call(set ? "PUT" : "GET", Endpoint(id, "/debug/selected_cpu"), set ? &body : nullptr,
                                [done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("select_cpu failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        const std::string text = "Selected cpu: " + response.get("cpu", "main").asString() +
                                                 (response.get("follows", false).asBool()
                                                      ? " (follows the main CPU's steps of the paused machine)"
                                                      : "");
                        done(ToolResult::Ok(text, std::move(response)));
                    });
                    return;
                }
                if (action == "port_out")
                {
                    if (!args.isMember("port") || !args.isMember("value"))
                    {
                        done(ToolResult::Error("port_out requires 'port' and 'value'"));
                        return;
                    }
                    Json::Value body;
                    body["port"] = args["port"];
                    body["value"] = args["value"];
                    caller.Call("POST", Endpoint(id, "/ports/out"), &body, [done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("port_out failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        const std::string text = "Port " + response.get("port", "").asString() + " <- " +
                                                 response.get("value", "").asString() + " (" +
                                                 response.get("moment", "").asString() + ")";
                        done(ToolResult::Ok(text, std::move(response)));
                    });
                    return;
                }
                if ((action == "bp_remove" || action == "bp_enable" || action == "bp_disable" || action == "bp_toggle") &&
                    (args.isMember("select") || action == "bp_toggle") && !args.isMember("bp_id"))
                {
                    // A selection: all, a kind, a group (PUT /breakpoints/active, POST /breakpoints/remove)
                    Json::Value body;
                    body["select"] = args.isMember("select") ? args["select"].asString() : std::string("all");
                    if (action == "bp_remove")
                    {
                        ForwardCall("POST", Endpoint(id, "/breakpoints/remove" + cpuQuery), &body, caller, "Breakpoints removed", done);
                        return;
                    }
                    if (action == "bp_toggle")
                        body["active"] = "toggle";
                    else
                        body["active"] = action == "bp_enable";
                    ForwardCall("PUT", Endpoint(id, "/breakpoints/active" + cpuQuery), &body, caller,
                                action == "bp_toggle" ? "Breakpoints toggled"
                                : action == "bp_enable" ? "Breakpoints enabled" : "Breakpoints disabled", done);
                    return;
                }
                if (action == "bp_toggle")
                {
                    Json::Value body;
                    body["select"] = args["bp_id"].asString();
                    body["active"] = "toggle";
                    ForwardCall("PUT", Endpoint(id, "/breakpoints/active" + cpuQuery), &body, caller, "Breakpoint toggled", done);
                    return;
                }
                if (action == "bp_groups")
                {
                    ForwardCall("GET", Endpoint(id, "/breakpoints/groups" + cpuQuery), nullptr, caller, "", [done](ToolResult result) {
                        if (!result.isError)
                        {
                            std::ostringstream out;
                            out << "Breakpoint groups";
                            if (result.structured["cpu"].asString() != "main")
                                out << " (" << result.structured["cpu"].asString() << " CPU)";
                            out << ": " << result.structured["groups"].size();
                            for (const Json::Value& group : result.structured["groups"])
                                out << "\n" << group["name"].asString() << ": " << group["active"].asUInt() << " of "
                                    << group["total"].asUInt() << " on";
                            result.text = out.str();
                        }
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "callbacks")
                {
                    // One line per callback in the text (an agent may see only the text): state, policy, statistics
                    ForwardCall("GET", Endpoint(id, "/callbacks"), nullptr, caller, "", [done](ToolResult result) {
                        if (!result.isError)
                            result.text = FormatCallbackList(result.structured);
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "callback_resume" || action == "callback_remove" || action == "callback_policy")
                {
                    if (!args.isMember("callback_id") || (action == "callback_policy" && !args.isMember("policy")))
                    {
                        done(ToolResult::Error(action + (action == "callback_policy" ? " requires 'callback_id' and 'policy'"
                                                                                      : " requires 'callback_id'")));
                        return;
                    }
                    const std::string path = Endpoint(id, "/callbacks/" + args["callback_id"].asString()) +
                                             (action == "callback_resume" ? "/resume"
                                              : action == "callback_policy" ? "/policy" : "");
                    Json::Value body(Json::objectValue);
                    if (action == "callback_policy")
                        body["policy"] = args["policy"].asString();
                    const char* method = action == "callback_resume" ? "POST" : action == "callback_policy" ? "PUT" : "DELETE";
                    ForwardCall(method, path, action == "callback_remove" ? nullptr : &body, caller, "",
                                [done](ToolResult result) {
                        if (!result.isError)
                        {
                            result.text = result.structured["message"].asString();
                            if (result.structured["callback"].isObject())
                                result.text += ": " + FormatCallbackLine(result.structured["callback"]);
                        }
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "bp_condition")
                {
                    if (!args.isMember("bp_id") || !args.isMember("condition"))
                    {
                        done(ToolResult::Error("bp_condition requires 'bp_id' and 'condition' ('' clears it)"));
                        return;
                    }
                    Json::Value body;
                    body["condition"] = args["condition"].asString();
                    if (args.isMember("condition_dialect"))
                        body["dialect"] = args["condition_dialect"].asString();
                    ForwardCall("PUT", Endpoint(id, "/breakpoints/" + args["bp_id"].asString() + "/condition" + cpuQuery), &body,
                                caller, "", [done](ToolResult result) {
                        if (!result.isError)
                            result.text = result.structured["condition"].isString()
                                              ? "Condition set: " + result.structured["condition"].asString()
                                              : std::string("Condition cleared");
                        done(std::move(result));
                    });
                    return;
                }
                if (action == "bp_group_set" || action == "bp_note")
                {
                    const char* field = action == "bp_note" ? "note" : "group";
                    if (!args.isMember("bp_id") || !args.isMember(field))
                    {
                        done(ToolResult::Error(action + " requires 'bp_id' and '" + field + "'"));
                        return;
                    }
                    Json::Value body;
                    body[field] = args[field].asString();
                    ForwardCall("PUT", Endpoint(id, "/breakpoints/" + args["bp_id"].asString() + "/" + field + cpuQuery), &body, caller,
                                action == "bp_note" ? "Note set" : "Group set", done);
                    return;
                }
                if (action == "set_register")
                {
                    if (!args.isMember("name") || !args.isMember("value"))
                    {
                        done(ToolResult::Error("set_register requires 'name' and 'value'"));
                        return;
                    }
                    Json::Value body;
                    body["value"] = args["value"];
                    const std::string name = args["name"].asString();
                    ForwardCall("PUT", Endpoint(id, "/registers/" + name + cpuQuery), &body, caller, "", [id, name, cpuQuery, &caller, done](ToolResult set) {
                        if (set.isError)
                        {
                            done(std::move(set));
                            return;
                        }
                        caller.Call("GET", Endpoint(id, "/registers" + cpuQuery), nullptr, [name, done](int status, Json::Value registers) {
                            if (status != 200)
                            {
                                done(ToolResult::Ok(name + " set", Json::Value(Json::objectValue)));
                                return;
                            }
                            const std::string text = name + " set. " + FormatRegisters(registers);
                            done(ToolResult::Ok(text, std::move(registers)));
                        });
                    });
                    return;
                }
                if (action == "bp_remove" || action == "bp_enable" || action == "bp_disable")
                {
                    if (!args.isMember("bp_id"))
                    {
                        done(ToolResult::Error(action + " requires 'bp_id' or 'select'"));
                        return;
                    }
                    std::string bpId = args["bp_id"].asString();
                    if (action == "bp_remove")
                    {
                        ForwardCall("DELETE", Endpoint(id, "/breakpoints/" + bpId + cpuQuery), nullptr, caller, "Breakpoint removed", done);
                    }
                    else
                    {
                        ForwardCall("PUT", Endpoint(id, "/breakpoints/" + bpId + (action == "bp_enable" ? "/enable" : "/disable") + cpuQuery),
                                    nullptr, caller, action == "bp_enable" ? "Breakpoint enabled" : "Breakpoint disabled", done);
                    }
                    return;
                }

                // The paced run (core RunPacer, POST /run_pace)
                if (action == "pace")
                {
                    const std::string op = args.isMember("pace_op") ? args["pace_op"].asString() : std::string("get");
                    // The text an agent reads: the message and the pace now
                    auto describe = [done](ToolResult result) {
                        if (!result.isError)
                        {
                            const Json::Value& pace = result.structured["pace"];
                            const std::string message = result.structured.get("message", "").asString();
                            result.text = (message.empty() ? std::string() : message + ". ") + "Pace " +
                                          pace["preset"].asString() + " (" + pace["label"].asString() + "), " +
                                          (pace["running"].asBool() ? "running" : "not running") + ", interval " +
                                          std::to_string(pace["effective_ms"].asInt()) + " ms" +
                                          (pace["stop_reason"].asString().empty()
                                               ? std::string()
                                               : ", last stop: " + pace["stop_reason"].asString());
                        }
                        done(std::move(result));
                    };
                    if (op == "get")
                    {
                        ForwardCall("GET", Endpoint(id, "/run_pace"), nullptr, caller, "", describe);
                        return;
                    }
                    Json::Value body;
                    body["op"] = op;
                    if (args.isMember("preset"))
                        body["preset"] = args["preset"];
                    if (args.isMember("interval_ms"))
                        body["interval_ms"] = args["interval_ms"];
                    ForwardCall("POST", Endpoint(id, "/run_pace"), &body, caller, "", describe);
                    return;
                }

                // A card CPU's run to a moment (POST /card_run_to): the server's message, then where both CPUs stand
                if (action == "card_run_to")
                {
                    if (!args.isMember("until"))
                    {
                        done(ToolResult::Error("card_run_to requires 'until': cycle, int, command or main_t"));
                        return;
                    }
                    Json::Value body;
                    body["cpu"] = args.isMember("cpu") ? args["cpu"] : Json::Value("gs");
                    body["until"] = args["until"];
                    if (args.isMember("value"))
                        body["value"] = args["value"];
                    caller.Call("POST", Endpoint(id, "/card_run_to"), &body, [done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            std::string hint;
                            if (status == 409 && !IsSessionRefusal(response))
                                hint = " Hint: the machine may need to be paused first — use action:'pause'.";
                            done(ToolResult::Error("card_run_to failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response) + hint));
                            return;
                        }
                        const Json::Value& stop = response["stop"];
                        std::ostringstream text;
                        text << response.get("message", "").asString() << ".";
                        if (stop.get("reason", "").asString() == "breakpoint")
                        {
                            char where[128];
                            std::snprintf(where, sizeof(where), " Stopped at breakpoint #%u of cpu %s (%s) at $%04X.",
                                          stop.get("breakpoint_id", 0).asUInt(), stop.get("cpu", "").asString().c_str(),
                                          stop.get("access", "").asString().c_str(), stop.get("address", 0).asUInt());
                            text << where;
                        }
                        else if (stop.get("reason", "").asString() != "step")
                            text << " Reason " << stop.get("reason", "").asString() << ".";
                        char where[160];
                        std::snprintf(where, sizeof(where), " Card CPU %s at $%04X", response.get("cpu", "").asString().c_str(),
                                      response.get("pc", 0).asUInt());
                        text << where;
                        if (response.isMember("card_cycle"))
                            text << " (card cycle " << response["card_cycle"].asInt64() << ")";
                        std::snprintf(where, sizeof(where), "; main CPU at $%04X", response.get("main_pc", 0).asUInt());
                        text << where;
                        if (response.isMember("main_t"))
                            text << " (T " << response["main_t"].asInt64() << ", frame " << response.get("frame", 0).asInt64()
                                 << ")";
                        text << ".";
                        done(ToolResult::Ok(text.str(), std::move(response)));
                    });
                    return;
                }

                // Execution-advancing actions: perform the call, then append registers. A card CPU (cpu gs / ms)
                // steps through the same routes with ?cpu=, and its registers follow
                const bool cardCpu = args.isMember("cpu") && args["cpu"].asString() != "main";
                const bool stepAction =
                    action == "step" || action == "step_n" || action == "step_over" || action == "step_out" ||
                    action == "run_until_pc";
                if (cardCpu && !stepAction)
                {
                    done(ToolResult::Error("cpu " + args["cpu"].asString() + ": a card CPU takes step, step_n, "
                                           "step_over, step_out and run_until_pc; '" + action + "' runs the machine's CPU"));
                    return;
                }
                auto execute = [action, &args, &caller, id, done, cardCpu, cpuQuery]() {
                    std::string method = "POST";
                    std::string path;
                    Json::Value body;
                    std::string summary;

                    if (action == "step")
                    {
                        path = Endpoint(id, "/step");
                        summary = "Stepped 1 instruction. ";
                    }
                    else if (action == "step_n")
                    {
                        path = Endpoint(id, "/steps");
                        body["count"] = args.isMember("count") ? args["count"] : Json::Value(1u);
                    }
                    else if (action == "step_over")
                    {
                        path = Endpoint(id, "/stepover");
                        summary = "Stepped over. ";
                    }
                    else if (action == "step_out")
                    {
                        path = Endpoint(id, "/stepout");
                        summary = "Stepped out of subroutine. ";
                    }
                    else if (action == "run_frame" || action == "run_frames")
                    {
                        path = Endpoint(id, "/run_frames");
                        body["frames"] = action == "run_frame" ? Json::Value(1u)
                                                               : (args.isMember("frames") ? args["frames"] : Json::Value(1u));
                        if (args.isMember("breakpoints"))
                            body["breakpoints"] = args["breakpoints"];
                    }
                    else if (action == "run_tstates")
                    {
                        path = Endpoint(id, "/run_tstates");
                        body["tstates"] = args.isMember("tstates") ? args["tstates"] : Json::Value(1u);
                        if (args.isMember("breakpoints"))
                            body["breakpoints"] = args["breakpoints"];
                    }
                    else if (action == "run_to_interrupt")
                    {
                        path = Endpoint(id, "/run_to_interrupt");
                        summary = "Ran to interrupt. ";
                    }
                    else if (action == "run_to_scanline")
                    {
                        if (!args.isMember("scanline"))
                        {
                            done(ToolResult::Error("run_to_scanline requires 'scanline'"));
                            return;
                        }
                        path = Endpoint(id, "/run_to_scanline");
                        body["scanline"] = args["scanline"].asUInt();
                        summary = "Ran to scanline " + std::to_string(body["scanline"].asUInt()) + ". ";
                    }
                    else if (action == "run_scanlines")
                    {
                        path = Endpoint(id, "/run_scanlines");
                        body["count"] = args.isMember("count") ? args["count"].asUInt() : 1u;
                        summary = "Ran " + std::to_string(body["count"].asUInt()) + " scanline(s). ";
                    }
                    else if (action == "run_to_pixel")
                    {
                        path = Endpoint(id, "/run_to_pixel");
                        summary = "Ran to the first paper pixel. ";
                    }
                    else if (action == "run_until_pc")
                    {
                        if (!args.isMember("pc"))
                        {
                            done(ToolResult::Error("run_until_pc requires 'pc'"));
                            return;
                        }
                        path = Endpoint(id, "/skip_until");
                        body["pc"] = args["pc"];
                        if (args.isMember("max_tstates"))
                            body["max_tstates"] = args["max_tstates"];
                        if (args.isMember("breakpoints"))
                            body["breakpoints"] = args["breakpoints"];
                        summary = "Ran until PC. ";
                    }
                    else
                    {
                        done(ToolResult::Error(UnknownValueText("action", action, ControlExecutionActions())));
                        return;
                    }

                    if (cardCpu)
                        path += cpuQuery;
                    // A counted run's text is the server's answer (what really ran, where it ended, why it stopped),
                    // never the request: an agent may read only the text
                    const bool counted = !cardCpu && (action == "step_n" || action == "run_frame" ||
                                                      action == "run_frames" || action == "run_tstates");
                    const Json::Value* bodyPtr = body.isNull() ? nullptr : &body;
                    caller.Call(method, path, bodyPtr, [summary, &caller, id, done, cardCpu, cpuQuery, counted](int status, Json::Value response) mutable {
                        if (counted && response.isObject() && response.isMember("message") &&
                            response.isMember("frames_run"))
                            summary = response["message"].asString() + ". ";
                        // A breakpoint that ended a step says so (the structured result carries `stop`)
                        else if (response.isObject() && response.isMember("stop") &&
                            response["stop"].get("reason", "").asString() == "breakpoint")
                        {
                            const Json::Value& stop = response["stop"];
                            char where[96];
                            std::snprintf(where, sizeof(where), "Stopped at breakpoint #%u (%s) at $%04X after %u instruction(s). ",
                                          stop.get("breakpoint_id", 0).asUInt(), stop.get("access", "").asString().c_str(),
                                          stop.get("address", 0).asUInt(), response.get("executed", 0).asUInt());
                            summary = where;
                            if (stop.isMember("cpu_pc"))
                            {
                                std::snprintf(where, sizeof(where), "Stopped at breakpoint #%u of cpu %s (%s) at $%04X, card instruction $%04X. ",
                                              stop.get("breakpoint_id", 0).asUInt(), stop.get("cpu", "").asString().c_str(),
                                              stop.get("access", "").asString().c_str(), stop.get("address", 0).asUInt(),
                                              stop.get("cpu_pc", 0).asUInt());
                                summary = where;
                            }
                        }
                        else if (cardCpu && response.isObject() && response.isMember("stop"))
                        {
                            // The card CPU's step: where it ended, and where the main CPU stands now
                            const Json::Value& stop = response["stop"];
                            const std::string reason = stop.get("reason", "").asString();
                            char where[160];
                            if (reason == "step")
                                std::snprintf(where, sizeof(where), "%s. Card CPU %s at $%04X; main CPU at $%04X. ",
                                              response.get("message", "").asString().c_str(),
                                              stop.get("cpu", "").asString().c_str(), stop.get("cpu_pc", 0).asUInt(),
                                              response.get("main_pc", 0).asUInt());
                            else
                                std::snprintf(where, sizeof(where), "%s (reason %s). Card CPU at $%04X; main CPU at $%04X. ",
                                              response.get("message", "").asString().c_str(), reason.c_str(),
                                              response.get("pc", 0).asUInt(), response.get("main_pc", 0).asUInt());
                            summary = where;
                        }
                        if (status < 200 || status >= 300)
                        {
                            std::string hint;
                            if (status == 409 && !IsSessionRefusal(response))
                            {
                                hint = " Hint: the machine may need to be paused first — use action:'pause'.";
                            }
                            done(ToolResult::Error("Execution action failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response) + hint));
                            return;
                        }
                        caller.Call("GET", Endpoint(id, "/registers") + (cardCpu ? cpuQuery : std::string()), nullptr,
                                    [summary, response, done](int regStatus, Json::Value registers) mutable {
                                        if (regStatus == 200)
                                        {
                                            Json::Value structured = response;
                                            structured["registers"] = registers;
                                            done(ToolResult::Ok(summary + FormatRegisters(registers), std::move(structured)));
                                        }
                                        else
                                        {
                                            done(ToolResult::Ok(summary, std::move(response)));
                                        }
                                    });
                    });
                };
                execute();
            });
        });
}

} // namespace

/// endregion </control_execution>

/// region <inspect_state>

namespace
{

/// A device board (GET /debug/boards/{id}) as lines: its groups, each control's label and value as the control type
/// shows it (hex, the set bits named, on / off), then its actions
std::string BoardText(const Json::Value& board)
{
    std::ostringstream out;
    out << board["title"].asString() << (board["available"].asBool() ? "" : " (not available)");
    for (const Json::Value& column : board["columns"])
    {
        for (const Json::Value& group : column["groups"])
        {
            out << "\n  " << group["title"].asString() << (group.isMember("raw") ? "  " + group["raw"].asString() : std::string());
            for (const Json::Value& c : group["controls"])
            {
                const std::string type = c["type"].asString();
                const Json::Value& v = c["value"];
                char hex[16];
                std::string value;
                if (type == "hex8" || type == "hex16" || type == "hex21" || type == "bits")
                {
                    std::snprintf(hex, sizeof(hex), "#%0*X", type == "hex16" ? 4 : type == "hex21" ? 6 : 2, v.asUInt());
                    value = hex;
                    if (type == "bits")
                    {
                        std::string set;
                        for (Json::ArrayIndex bit = 0; bit < c["names"].size() && bit < 8; bit++)
                            if ((v.asUInt() >> bit) & 1 && !c["names"][bit].asString().empty())
                                set += (set.empty() ? "" : " ") + c["names"][bit].asString();
                        value += " [" + set + "]";
                    }
                }
                else if (type == "bool" || type == "led")
                    value = v.asBool() ? (type == "led" ? "on" : "yes") : (type == "led" ? "off" : "no");
                else if (type == "bar")
                    value = std::to_string(v.asInt64()) + "/" + std::to_string(c["max"].asInt64());
                else if (v.isDouble())
                {
                    std::snprintf(hex, sizeof(hex), "%.2f", v.asDouble());
                    value = hex;
                }
                else
                    value = v.isString() ? v.asString() : std::to_string(v.asInt64());
                out << "\n    " << c["label"].asString() << ": " << value
                    << (c.isMember("note") ? "  (" + c["note"].asString() + ")" : std::string());
            }
        }
    }
    if (!board["actions"].empty())
    {
        out << "\n  actions (emulator_manage board_action):";
        for (const Json::Value& a : board["actions"])
            out << " " << a["id"].asString() << (a.isMember("param") ? " <" + a["param"].asString() + ">" : std::string());
    }
    return out.str();
}

/// One-line summary of a GET /ttd/status body (shared by inspect_state's
/// 'ttd' aspect and time_travel's 'status' action). When a GET /ttd/position
/// body was merged in as "position", the current frame is named too.
/// " on PENTAGON, General Sound z80, TurboSound turbosound" - the recorded machine of
/// a ttd/status or ttd/file-info answer ("" without one)
std::string FormatTtdMachine(const Json::Value& machine)
{
    if (!machine.isObject())
        return {};
    std::ostringstream out;
    out << " on " << (machine["model"].isString() ? machine["model"].asString()
                                                  : "model id " + std::to_string(machine["model_id"].asUInt()));
    out << ", General Sound " << machine["general_sound"].asString() << ", TurboSound "
        << machine["turbo_sound"].asString();
    return out.str();
}

/// One line for GET /api/v1/ttd/file-info
std::string FormatTtdFileInfo(const Json::Value& info)
{
    if (!info["ok"].asBool())
        return "cannot read " + info["path"].asString() + ": " + info["error"].asString();
    std::ostringstream out;
    out << info["path"].asString() << ": recorded" << FormatTtdMachine(info["machine"]) << ", frames "
        << info["session_start_frame"].asUInt64() << ".." << info["session_end_frame"].asUInt64() << ", "
        << info["checkpoint_count"].asUInt64() << " checkpoint(s), " << info["file_bytes"].asUInt64() << " bytes";
    const Json::Value& devices = info["machine"]["peripherals"];
    if (devices.isArray() && !devices.empty())
    {
        out << "; devices:";
        for (const Json::Value& d : devices)
            out << " " << d.asString();
    }
    if (info["recorded_by"].isString())
        out << "; recorded by " << info["recorded_by"].asString();
    return out.str();
}

/// What the write journal covers (D40), from a status / journal response
std::string DescribeJournalSegments(const Json::Value& status)
{
    const Json::Value& spans = status["write_journal_segments"];
    if (!spans.isArray() || spans.empty())
        return "covers nothing: write searches replay";
    if (status["write_journal_complete"].asBool())
        return "covers the whole session";
    std::ostringstream out;
    out << "covers " << spans.size() << " span(s):";
    for (Json::ArrayIndex i = 0; i < spans.size() && i < 4; ++i)
        out << (i ? "," : "") << " frames " << spans[i]["from_frame"].asUInt64() << ".." << spans[i]["to_frame"].asUInt64();
    if (spans.size() > 4)
        out << ", ...";
    out << "; write searches outside replay";
    return out.str();
}

std::string FormatTtdStatus(const Json::Value& status)
{
    if (!status["ttd_available"].asBool())
    {
        return "TTD engine not available in this build";
    }
    if (status["unavailable_reason"].isString())
    {
        return "not available for this machine: " + status["unavailable_reason"].asString();
    }
    const std::string state = status["state"].asString();
    const uint64_t checkpoints = status["checkpoint_count"].asUInt64();
    std::ostringstream out;
    if (state == "idle" && checkpoints == 0)
    {
        out << "idle, no history (action 'start' begins recording)";
        return out.str();
    }
    out << state << ", frames " << status["session_start_frame"].asUInt64() << ".." << status["current_end_frame"].asUInt64()
        << ", " << checkpoints << " checkpoint(s)";
    if (status["machine"].isObject())
        out << ", recorded" << FormatTtdMachine(status["machine"]);
    if (status.isMember("position") && status["position"].isMember("current"))
    {
        const Json::Value& current = status["position"]["current"];
        out << ", at frame " << current["frame"].asUInt64();
        if (current["tinframe"].asUInt() != 0)
        {
            out << " t=" << current["tinframe"].asUInt();
        }
    }
    out << ", write journal " << (status["write_journal_enabled"].asBool() ? "on" : "off");
    out << " (" << DescribeJournalSegments(status) << ")";
    if (status["bookmark_count"].asUInt64() > 0)
    {
        out << ", " << status["bookmark_count"].asUInt64() << " bookmark(s)";
    }
    if (status.isMember("branch_count") && status["branch"].isObject())
    {
        // Only a session with branches carries them
        out << ", on branch '" << status["branch"]["name"].asString() << "' (" << status["branch_count"].asUInt64()
            << " branches";
        if (status["viewed_branch"].isObject() && status["viewed_branch"]["id"] != status["branch"]["id"])
        {
            out << ", the current moment on '" << status["viewed_branch"]["name"].asString() << "'";
        }
        out << ")";
    }
    if (status["input_event_count"].asUInt64() > 0 || status["external_event_count"].asUInt64() > 0)
    {
        out << ", " << status["input_event_count"].asUInt64() << " input event(s), "
            << status["external_event_count"].asUInt64() << " replay barrier(s)";
    }
    if (status.isMember("input_history_complete") && !status["input_history_complete"].asBool())
    {
        out << " (loaded file predates saved input: in-frame replay may differ from the recording)";
    }
    if (status["history_limit_frames"].asUInt64() != 0 || status["history_limit_bytes"].asUInt64() != 0)
    {
        out << ", history limit";
        if (status["history_limit_frames"].asUInt64() != 0)
            out << " " << status["history_limit_frames"].asUInt64() << " frames";
        if (status["history_limit_bytes"].asUInt64() != 0)
            out << " " << status["history_limit_bytes"].asUInt64() / (1024 * 1024) << " MB";
        out << " (" << status["history_bytes"].asUInt64() / (1024 * 1024) << " MB held, "
            << status["evicted_checkpoints"].asUInt64() << " oldest checkpoint(s) released)";
    }
    if (status["disk_tier_active"].asBool() || status["evicted_to_disk_segments"].asUInt64() != 0 ||
        status["read_back_loads"].asUInt64() != 0)
    {
        // Two tiers: segments on disk stay seekable; a restore reads one back into the cache
        out << ", on disk " << status["evicted_to_disk_segments"].asUInt64() << " segment(s) ("
            << status["evicted_to_disk_checkpoints"].asUInt64() << " checkpoints, still seekable), read-back cache "
            << status["read_back_segments"].asUInt64() << "/" << status["read_back_capacity"].asUInt64()
            << " segment(s) " << status["read_back_bytes"].asUInt64() / 1024 << " KB, "
            << status["read_back_loads"].asUInt64() << " load(s) " << status["read_back_hits"].asUInt64()
            << " hit(s) " << status["read_back_failures"].asUInt64() << " failure(s)";
    }
    if (status["port_journal_active"].asBool())
    {
        out << ", port journals: " << status["port_read_count"].asUInt64() << " IN, "
            << status["port_write_count"].asUInt64() << " OUT (replay isolated from media and host devices; "
            << "'port_events' searches them)";
    }
    else if (status["port_journal_off_reason"].isString())
    {
        out << ", port journals off (" << status["port_journal_off_reason"].asString() << ")";
    }
    if (status["port_replay_value_mismatches"].asUInt64() > 0 || status["port_replay_divergences"].asUInt64() > 0)
    {
        out << ", replay: " << status["port_replay_value_mismatches"].asUInt64()
            << " device answer(s) differed (the CPU got the recorded values), "
            << status["port_replay_divergences"].asUInt64() << " divergence(s)";
    }
    if (status["last_drop_reason"].isString())
    {
        out << ", last session dropped: " << status["last_drop_reason"].asString();
    }
    if (status["loaded_from_file"].asBool())
    {
        out << ", loaded from " << status["source_path"].asString();
    }
    if (state == "recording")
    {
        out << " - speed held at 1x and fast disk off until stop (turbo and fast tape stay: a tape loads in turbo)";
    }
    else if (state == "detached")
    {
        out << " - positioned in history, emulator paused";
    }
    else
    {
        out << " - history retained, browse with seek/step";
    }
    return out.str();
}

/// The inspect_state aspects: the schema enum and the unknown-aspect answer read this one list
const std::vector<std::string>& InspectStateAspects()
{
    static const std::vector<std::string> aspects = {"machine", "registers", "memory", "memory_map", "disasm", "stack", "breakpoints", "memory_banks", "paging", "ports", "video",
                               "screen", "screen_flash", "screen_attributes", "screen_ocr", "screen_image", "screen_digest", "timing", "video_layout", "video_text", "rom", "audio_ay", "audio_fm", "audio_gs", "audio_covox", "audio_moonsound", "audio_opl4_fm", "audio_opl4_pcm", "fdc", "ide", "cdaudio", "rtc", "profi", "isa", "network", "mouse",
                               "ttd", "contention", "interrupts", "tsconf", "tsconf_tsu", "next", "next_regs", "next_mmu", "next_reg_journal", "next_sd", "next_divmmc", "next_nmi", "next_magic_port", "next_audio", "next_input", "next_uart", "next_dma", "next_video", "next_palette", "next_ports", "next_nextreg", "next_copper", "next_sprites", "next_pixel", "sprinter", "sprinter_ports", "sprinter_text",
                               "sprinter_video", "sprinter_palette", "sprinter_sound_ring", "sprinter_bios", "sprinter_zx_mode",
                               "sprinter_pld_journal", "memory_region", "video_changes", "audio_mixer", "snapshot", "pchist", "timeline", "slots",
                               "audio_multisound", "audio_midi", "execution", "monitor", "audio_wildsound", "devices",
                               "boards", "board.gs", "board.neogs", "board.neogs_dma", "board.neogs_sd", "board.neogs_mp3",
                               "board.neogs_flash", "board.gs_stats", "audio_gs_stats", "audio_gs_firmware",
                               "audio_gs_firmware_profiles", "audio_gs_zxdma", "audio_gs_profile", "audio_gs_events",
                               "debug_targets"};
    return aspects;
}

void RegisterInspectState(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["aspects"]["type"] = "array";
    schema["properties"]["aspects"]["items"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["aspects"]["items"], InspectStateAspects());
    schema["properties"]["aspects"]["default"] = Json::Value(Json::arrayValue);
    schema["properties"]["aspects"]["default"].append("registers");
    schema["properties"]["aspects"]["default"].append("disasm");
    schema["properties"]["aspects"]["default"].append("screen_ocr");
    schema["properties"]["aspects"]["description"] =
        "What to inspect. Default: registers + disasm + screen_ocr. 'stack' reads 32 bytes at SP; 'memory' needs address (hexdump default). "
        "'debug_targets' = the CPUs a debugger can name now (main, gs, ms: available, card). "
        "'memory_map' = sparse non-zero block overview of the 64K address space or physical RAM banks (view=address|ram, TD-3). "
        "'snapshot' = one coherent debugger picture read at one moment (GET /debug/snapshot): seq, state, last stop, regs, "
        "prev_regs, pages, stack, time, 'count' code lines from PC, the 'windows' memory windows (base64) and 'pchist' PC "
        "history entries. 'pchist' = the PC history alone (GET /debug/pchist): the newest 'count' instructions the CPU "
        "started with their window's page; the first request starts recording. "
        "'timeline' = the GS debugger's twin timeline (GET /debug/timeline): the main CPU and a sound card's CPU on one "
        "clock; paused: NOW (main T minus the gap to the card), each lane's recent blocks with their measured widths "
        "(at / duration in main T, the card's in its own cycles too), the next instructions, markers (breakpoints, host "
        "port accesses, INT/NMI, the NeoGS clock change); running: the density per frame. 'cpu' gs | ms picks the card "
        "lane; the request holds a 30 s lease that arms the histories it reads. "
        "'paging' = tagged paging latches + bank table (P1-2 design), 'ports' = static port map with semantic tags, "
        "latch bindings and live routing flags, "
        "'audio_ay' = every AY/SSG chip fully decoded, 'audio_fm' = TurboSound FM board + both YM2203 FM halves (mode, timers, "
        "channels, operators, envelopes, key-on), 'audio_gs' = General Sound card (mailbox flags, MPAG page, DAC channels, "
        "coprocessor core, and a 'neogs' object with windows, clock, SD card, MP3 decoder and DMA on the NeoGS card; on the "
        "lightweight player 'interpreter' (state idle/params/command/upload/reply/covox, command, upload received/total) and "
        "'player' (position, row, tick, speed, BPM, four channels, module and samples); "
        "reports unavailable when the card is not fitted), 'audio_covox' = Covox / SoundDrive (fitment, the ports this model "
        "decodes, ports shared with Beta-128, the four DAC latches), 'audio_moonsound' = MoonSound OPL4 overview (NEW/NEW2, "
        "address latches, #F8/#F9 mix, wave memory, keyed FM channels and PCM slots), 'audio_opl4_fm' = its 18 FM channels "
        "(F-number, block, Hz, key-on, feedback, route, timers, register banks), 'audio_opl4_pcm' = its 24 wavetable slots "
        "(wave, octave, playback rate, key-on, level, pan, addresses, envelope), 'fdc' = Beta Disk WD1793 registers, status, FSM, drives, "
        "'ide' = IDE board (scheme, latches, both units' task file, command in progress, CD sense; unavailable without a board), "
        "'cdaudio' = the ATAPI CD drives' audio (disc and tracks, status playing / paused / completed / error, head as LBA / MSF / "
        "track / index, play range, page 0Eh volume and routing, mixer row; control it with invoke_api POST "
        "/api/v1/emulator/{id}/cdaudio/{verb}: play track=N, pause, resume, stop, volume, mixer), "
        "'network' also lists the expansion slots (slots: the Sprinter's ISA NE2000 with its DP8390 registers, the 3C509B with its ID port, window, FIFOs, EEPROM and link) and the "
        "Ethernet gateway (ethernet_gateway: mode nat | bridge, leases, ARP, TCP / UDP, counters; in bridge its bridge part: "
        "adapter, open, error, library, frame counters); its frame capture and frame injection go "
        "through invoke_api GET /api/v1/emulator/{id}/network/frames?link=isa2.eth[&format=pcap] and POST "
        "/api/v1/emulator/{id}/network/frame {link, hex}; the host adapters for the bridge: GET "
        "/api/v1/emulator/{id}/network/adapters, and the mode through the network settings (ethernet_mode, bridge_adapter); "
        "its traffic section is the tap of everything every adapter sent and received (records through invoke_api GET "
        "/api/v1/emulator/{id}/network/traffic?since=&adapter=&kind=&last=[&format=pcapng], control with POST "
        "{action: clear | start (path: a pcapng file, unbounded) | stop | ring | stream (port: a live pcapng stream for "
        "Wireshark, 0 = any free port) | stream-stop}), "
        "'boards' = the device boards the machine has now (GET /debug/boards: a device's hardware as data, with the "
        "board's actions), 'board.<id>' = one board with its values, by groups (GET /debug/boards/{id}): board.gs (the "
        "classic GS card), board.neogs (GSCFG0, paging, clock, DAC, output, interrupts, SPI, SSTAT, LED, mailbox, "
        "firmware), board.neogs_dma (the DMA modules, ZX-DMA), board.neogs_sd (the slot sd.ngs: medium, protocol; "
        "emulator_manage board_action insert / eject), board.neogs_mp3 (the decoder, SCI registers), board.neogs_flash, "
        "board.gs_stats (the slot statistics below as a board), and a board per available device report (source "
        "catalog, id = the 'devices' id: board.screen, board.ay, board.fdc, board.next-regs, ...: the report's fields "
        "as controls, its nested objects and array elements as groups); "
        "'audio_gs_stats' = the GS slot's statistics (GET /state/audio/gs/stats): what the card did - both mailbox sides, "
        "resets, interrupts, cpu, audio; on NeoGS DMA transactions, SPI, SD commands and errors, MP3, flash; rates per "
        "second over 50 frames and the error counters; 'audio_gs_stats.<section>' one section (card, mailbox, "
        "interrupts, cpu, audio, dma, spi, sd, mp3, flash, rates, errors); 'gs_stats_since' a baseline from "
        "emulator_manage gs_reset_counters (the counters since then), 'gs_stats_fresh' a block from a frame end after "
        "the call; "
        "'audio_gs_firmware' = the GS card's firmware objects through its profile (GET /state/audio/gs/firmware): "
        "struct instances bound to a physical page as rows of fields, variables in memory, in a register over a PC "
        "range or in an instruction's operand; 'audio_gs_firmware.<object>' one instance or variable (the classic GS "
        "ROMs: fxChannels, moduleChannels, fx, fxHigh, moduleSamples); "
        "'gs_firmware_profile' reads through another profile by id; 'audio_gs_firmware_profiles' = the profiles known "
        "(built-in and the files of <symbols>/gs/profiles); "
        "'audio_gs_zxdma' = the NeoGS ZX-DMA trace (GET /state/audio/gs/zxdma): the bytes the Spectrum read from / "
        "wrote to card RAM through the ZX-DMA window, a line each: seq, host frame and T-state, card cycle, "
        "direction, card address and page, value, /WAIT T-states, host PC, DROPPED; recorded while the GS port trace "
        "captures (invoke_api POST /api/v1/emulator/{id}/control/audio/gs/porttrace {action: start}); "
        "'gs_zxdma_last' the newest N (default 256, 0: all), 'gs_zxdma_since' the rows after a seq (last_seq of the "
        "previous read); "
        "'audio_gs_profile' = the card CPU's profiler (GET /state/audio/gs/profile; start it with emulator_manage "
        "gs_profile_start): the ISR budget (min / avg / max cycles against the interrupt period, headroom, overruns, "
        "latency, lost requests) over the last frame and since the start, each host command's cost (count / avg / "
        "max cycles), the routines by inclusive cycles with firmware labels (interrupts excluded, the ISR its own "
        "root) and per-frame activity (ISR / idle / halted %, commands); 'gs_profile_routines' the top N (default "
        "32, 0: all); 'audio_gs_events' = the last complete host frame per card interrupt period (GET "
        "/state/audio/gs/events): ISR bars and the host #B3 / #BB accesses, DAC fetches, page and volume writes in "
        "card cycles (the ISR bars need the profiler on, the rest the GS port trace capturing); 'gs_events_first' / "
        "'gs_events_count' the period rows; both take 'gs_cpu'; "
        "'audio_wildsound' = the Sprinter ISA Wild Sound (mode AY / XM, stream command and position, storage, the "
        "uploaded track, the XM player's position and channels, both AY chips), "
        "'audio_multisound' = the ZX-MultiSound card (options, the built-ins its slot shadows, CPLD latches, the YM2203 "
        "pair as the TSFM report's chips, SAA1099 voices and envelopes, the General Sound report under 'gs' with the "
        "audio_gs fields (its firmware objects and statistics: audio_gs_firmware / audio_gs_stats with gs_cpu=ms), DACs, "
        "MIDI summary), "
        "'audio_midi' = its MIDI line and SAM2695 synthesizer (16 parts: program, preset name, volume, pan, voices, "
        "notes sounding; polyphony, counters, bank; a panic is invoke_api POST /api/v1/emulator/{id}/control/audio/midi "
        "{action: panic}), "
        "'devices' = the device catalog: the state reports this machine has (id, title, one-line summary, REST route, "
        "CLI command, Lua / Python function, and the aspect here that shows each), "
        "'execution' = the execution arbiter (phase; intent run / pause with who set it, why and when; main loop "
        "parked or not; the command holding the CPU and whether it drives the Z80; the queue behind it; the run-control "
        "claim; counters; driver_violations = moments two threads executed the Z80, 0 on a correct run), "
        "'slots' = the ZX-bus slot report (board, buses with kind / arbitration / retrofit note, every slot's card, "
        "options, adapter, fit real / adapter / unrealistic, state, functions, port claims, media, and the built-in "
        "devices: active, switched off, shadowed by a slot, replaced in their socket; change it with emulator_manage "
        "slots_plug / slots_remove / slots_set), "
        "'rtc' = CMOS clock (part, ports, NVRAM file, time base, time, registers A-D, alarms, every cell; unavailable without one - "
        "write cells with invoke_api POST /api/v1/emulator/{id}/rtc/cells {start, bytes}), "
        "'profi' = the ZX Profi's board chips (the port map in force, the 8255, the 8253 counters, the 8251 and the #B3 latch; "
        "unavailable on other machines), "
        "'isa' = the Sprinter's ISA-8 slots (the #9FBD latch, whether window 3 shows a slot, per slot the configured and "
        "fitted card - an NE2000's chip, base, MAC, registers; a 3C509B's also resources.id_port (#100-#1F0, its isolation "
        "state); the ZX-bus adapter's 'zx_bus' object: the General Sound / "
        "NeoGS behind it, its ports #B3 / #BB / #33 through ISA I/O #xxB3 / #xxBB / #xx33, its reset from ISA RESET DRV, "
        "its mailbox status - and cycle counters; per slot 'irq_line': the IRQ line's level, "
        "who drives it, its route to the Z84C15 PIO port B (PB0 / PB1), the PIO's bit-mode setup, pending / under service, "
        "whether it reaches the CPU, and edge / request / acknowledge counters ('irq_summary' in one line); "
        "unavailable on other machines - run an "
        "ISA cycle with invoke_api POST /api/v1/emulator/{id}/control/isa {action: io_read|io_write|io_peek|mem_read|"
        "mem_write|mem_peek|reset|latch, slot, address, value}; the access journal - who touched which card register, "
        "frame / T / PC, with the interrupt events (event: irq - line edges, PIO requests, acknowledges, RETI; also in "
        "irq_events, a ring that polling does not flush) - with "
        "invoke_api GET /api/v1/emulator/{id}/state/isa/journal?last=N), "
        "'screen_attributes' = per-cell ink/paper/bright/flash decoded from the classic ZX attribute memory layout "
        "(32x24 cells, read straight off the RAM page, not the Z80 bank mapping) - prefer this over a screenshot when "
        "you only need the color/attribute layout, 'video_layout' = the video mode's layers (surface size, beam window, "
        "dots per T) and framebuffer placement (works for ATM, Profi, AlCo modes too), 'video_text' = exact text of an ATM / "
        "ZX-Evo text mode (80x25 codes and attributes; unavailable in bitmap modes - use screen_ocr), 'mouse' = "
        "the machine's mouse (Kempston interface, Sprinter serial mouse, ZX-Evo PS/2: device, fitted, ports, serial line) incl. Kempston port routing, 'ttd' = time-travel session: state "
        "(idle/recording/detached), recorded frame range, checkpoint count, current position (use the time_travel tool to act on it). "
        "'tsconf' = the TS-Conf machine (memory map, video, TSU summary, interrupts, DMA, clock, SD), 'tsconf_tsu' = its TSU "
        "objects for debug views (tile layers, all 85 sprite descriptors decoded, the 256 CRAM cells); both unavailable on "
        "other machines. 'next' / 'next_regs' / 'next_mmu' = the ZX Spectrum Next (machine, CPU clock, DivMMC, interrupts, CTC, SPI; "
        "the NextREG table; the eight 8K MMU slots), 'next_reg_journal' = who wrote which NextREG and when (frame, T, PC) through the "
        "NEXTREG instruction, port #253B or the copper - the writes the port trace and the TTD I/O journal cannot see; off by "
        "default (invoke_api POST /api/v1/emulator/{id}/next/reg-journal {enabled:true, clear:true}; nr_journal_regs = '07,02', "
        "nr_journal_sources = 'nextreg,copper', nr_journal_since, nr_journal_limit); "
        "'next_sd' = the SD cards as the program sees them (type SDSC / SDHC, protocol state, blocks), the SPI engine and the SD journal - "
        "every command with its argument and R1, every block read / written, with frame, T and PC; the journal is off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/sd-journal {enabled:true, clear:true}; nr_sd_kinds = 'command,read,write', nr_sd_card, "
        "nr_sd_since, nr_sd_limit); "
        "'next_divmmc' = why the DivMMC is in: the state now (#E3, the automap latch, the DRIVE button's NMI entry), NR #B8-#BB decoded "
        "entry by entry, and the DivMMC journal - what paged it in and out (the fetch address, instant or delayed; #1FF8, RETN, NR #0A / "
        "#83, reset), the #E3 writes and, for an entry at #0008, the esxDOS call (F_OPEN, F_READ ...) with the registers; off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/divmmc-journal {enabled:true, clear:true}; nr_dm_kinds = 'map_in,esx_call', nr_dm_since, "
        "nr_dm_limit); "
        "'next_magic_port' = the magic debug port (jnext --magic-port): the bytes a program writes to one chosen port, as text in hex / dec / ascii / line mode "
        "- the program's console; off by default (invoke_api POST /api/v1/emulator/{id}/next/magic-port {enabled:true, port:N, mode:'line'}; nr_magic_since, nr_magic_limit); "
        "'next_nmi' = NMI, interrupts and reset: per NMI source (M1 button, DRIVE button, the +3 FDC I/O trap with its NR #DA cause) whether it would fire "
        "now and what blocks it, the NMI in service (Multiface session, DivMMC handler), the Multiface (type, ports, memory in, invisible), "
        "NR #02's generate and reset bits, the stackless NMI, the maskable interrupts pending / in service by name, and the journal - the "
        "interrupt accepted (source, vector), RETI, an NMI request (accepted, or refused and why), RETN, the reset; off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/nmi-journal {enabled:true, clear:true}; the DRIVE button is POST /api/v1/emulator/{id}/nmi {magic:true}, the M1 "
        "button NR #02 bit 3 via POST /next/nextreg; nr_nmi_kinds = 'int_ack,nmi_request', nr_nmi_since, nr_nmi_limit); "
        "'next_audio' = the Next's sound as configured: chip model (YM / AY), ABC / ACB, turbosound, the chip selected on #FFFD, per chip its "
        "pan, mono flag and the 16 registers with the tone / noise / envelope periods and volumes, and the four DAC channels with the left / right "
        "sums; 'next_input' = the joystick modes of NR #05 (left and right, which port each answers), the NR #0B I/O mode, the Kempston port #1F "
        "decoded (and whether NR #05 selects it) and whether ports #1F / #37 answer, the extended keys held (NR #B0 / #B1) and the pads' MODE X Y Z (NR #B2); "
        "'next_uart' = the two UARTs (ESP and Pi): prescaler / baud, frame, RTS, the Rx and Tx FIFOs, the status byte as a read gives it, "
        "the byte counters, the NR #C6 interrupt enables and requests and what is on the line (ComPort= / ComPort2=); "
        "'next_dma' = the DMA as programmed (mode zxn / z80, ports A / B, direction, burst, prescaler, counters, status byte; reading does not "
        "step its read sequence; with the zxnDDMA core the 'ddma' part: #DF flags, 22-bit addresses, 2D block, transparent / fill, "
        "Layer 2 X,Y, the board's SRAM range), 'next_video' = layer order, ULA / Layer 2 / tilemap / sprites switches, clip windows, transparency, raster "
        "position, 'next_palette' = the 9-bit palettes (nr_palette = '0'-'7' | name | 'all', default the selected one; nr_range = '16-31'), "
        "'next_ports' = the internal port enable word NR #82-#85 and, with nr_port = '6B' (nr_access = 'r' | 'w'), which device answers it, "
        "'next_nextreg' = one NextREG (nr_reg = '07') with its decoded bits or all (nr_changed = true: only the ones that differ from their "
        "reset), 'next_copper' = the copper list as a disassembly (nr_from, nr_count, nr_raw), its control mode, write address and pc, "
        "'next_sprites' = the 128 sprite attributes decoded (visible ones; nr_from, nr_count, nr_all), switches, flags, pattern memory, "
        "'next_pixel' = the pixel inspector of the last captured frame (nr_x 0-319, nr_y 0-255, nr_sx 0|1): which layer won the pixel, its colour, and "
        "per layer whether it painted, why it lost or did not (transparent index 15, clipped, layer order LSU: sprites above, below the ULA ...) and where "
        "its pixel byte came from (ULA bitmap / attribute byte, tile and definition byte, Layer 2 byte, sprite and pattern byte); the layer images are "
        "capture_media layer=ula|layer2|tilemap|sprites|ids; "
        "none of them with a side effect on the machine; write a NextREG with invoke_api POST /api/v1/emulator/{id}/next/nextreg "
        "{reg:'07', value:'03', door:'nextreg'|'port'|'internal'}; "
        "'sprinter' = the Sprinter Sp2000 (PLD configuration and module, CNF map / DOS / PN5, the four "
        "windows with physical page and kind, ALL_MODE / PORT_Y / RGMOD / HOLD, the cells #C0-#FF, turbo, frame "
        "length, a video summary of the mode table, the Z84C15 with the keyboard FIFO, the floppy density latch, BIOS "
        "images), 'sprinter_ports' = its decoded port table for the current map / DOS / PN5 (code, name, address "
        "pattern; one port or another map: invoke_api GET /api/v1/emulator/{id}/state/sprinter/ports/lookup?port=21BC "
        "and /state/sprinter/ports?map=0&dos=1&rw=r), 'sprinter_text' = its screen text (80 x 32 from the mode table's "
        "text squares: BIOS SETUP, DSS; video_text and screen_ocr fall back to it), 'sprinter_video' = the mode table "
        "per square as a map (one letter a square: G graphics 320, g 640, T text 40, t text 80, Z Spectrum cell, B border, . blank, * INT) "
        "with HOLD / frame length / RGMOD / PORT_Y and the palettes in use (every square decoded: invoke_api GET "
        "/api/v1/emulator/{id}/state/sprinter/video), 'sprinter_palette' = the palettes the picture uses (R, G, B per pen "
        "as video RAM holds them; ?k=0-7|all through invoke_api), 'sprinter_sound_ring' = the Covox-Blaster sample ring, "
        "'sprinter_bios' = the BIOS images, the one loaded (by CRC-32) and the start options (select: invoke_api POST "
        "/api/v1/emulator/{id}/sprinter/bios {bios: 3.06, reset: true}), 'sprinter_zx_mode' = the ZX (Spectrum) "
        "mode report: active, the launcher configuration (each .ZX option from the hardware: CNF turbo / map / clean "
        "bits, ALL_MODE, frame, INT; the launcher's own text and option table in RAM), the best-matching mode file "
        "(SP.ZX, P128.ZX, ORIGIN.ZX ...) with confidence, the clock (CNF request, F12, MHz, why), the ROM set by CRC, "
        "and the table decode of #7FFD / #1FFD / #01FD / #xxFD / #FE / #1F with each port's effect now, "
        "'sprinter_pld_journal' = who changed the PLD setup and when (frame, T, PC): port table writes with the decodes "
        "they changed, CNF / turbo, the clock, #7FFD / #1FFD by the port used, ALL_MODE, RGMOD, HOLD, frame length, the "
        "PLD load, F12, Ctrl+Alt+Del, resets (pld_journal_kinds = 'cnf,port_1ffd' filters; pld_journal_source = 'ttd' "
        "reads the TTD recording's OUTs to those codes instead); "
        "all unavailable on other machines. 'memory_region' = bytes of a device memory region outside the CPU's pages "
        "(region, default 'vram' = the Sprinter's 256 KB video RAM; address = offset, size = byte count; list, write, "
        "save, load: the memory_access tool). 'video_changes' = "
        "the video change log of every machine: latch changes (mode, #7FFD, border, #FF77, the Sprinter's RGMOD / HOLD / "
        "PORT_Y / ALL_MODE / frame height) with frame T, beam line, PC, and the palette / mode table writes per frame. "
        "'audio_mixer' = the per-device mixer (source key, muted, solo, volume, gain_db, peak, active; set: invoke_api "
        "PUT /api/v1/emulator/{id}/audio/mixer/{source} {muted, solo, volume}; capture one device: capture_media "
        "audio_capture with source).";
    schema["properties"]["pld_journal_kinds"]["type"] = "string";
    schema["properties"]["pld_journal_kinds"]["description"] =
        "'sprinter_pld_journal': comma list of kinds (port_table, cnf, clock, port_7ffd, port_1ffd, all_mode, rgmod, hold, "
        "frame_lines, pld_load, pld_configured, f12, ctrl_alt_del, reset); empty = all";
    schema["properties"]["nr_journal_regs"]["type"] = "string";
    schema["properties"]["nr_journal_regs"]["description"] =
        "'next_reg_journal' (who wrote which NextREG, through the NEXTREG instruction, port #253B or the copper; off by default - "
        "POST /api/v1/emulator/{id}/next/reg-journal {enabled:true} via invoke_api): comma list of register numbers, hex (07,02)";
    schema["properties"]["nr_journal_sources"]["type"] = "string";
    schema["properties"]["nr_journal_sources"]["description"] = "'next_reg_journal': comma list: nextreg, port, copper, internal";
    schema["properties"]["nr_journal_since"]["type"] = "integer";
    schema["properties"]["nr_journal_since"]["description"] = "'next_reg_journal': events after this seq";
    schema["properties"]["nr_journal_limit"]["type"] = "integer";
    schema["properties"]["nr_journal_limit"]["description"] = "'next_reg_journal': the newest N matches (default 40)";
    schema["properties"]["gs_stats_since"]["type"] = "integer";
    schema["properties"]["gs_stats_since"]["description"] = "'audio_gs_stats': a baseline id from emulator_manage gs_reset_counters";
    schema["properties"]["gs_firmware_profile"]["type"] = "string";
    schema["properties"]["gs_firmware_profile"]["description"] = "'audio_gs_firmware': a profile id (default: the card's)";
    schema["properties"]["gs_cpu"]["type"] = "string";
    schema["properties"]["gs_cpu"]["description"] =
        "'audio_gs_stats' / 'audio_gs_firmware' / 'audio_gs_profile' / 'audio_gs_events': the card by its debugger CPU: gs (default, the GS slot's) or ms (the "
        "ZX-MultiSound's GS; its hardware and protocol are in 'audio_multisound')";
    schema["properties"]["gs_zxdma_last"]["type"] = "integer";
    schema["properties"]["gs_zxdma_last"]["description"] = "'audio_gs_zxdma': the newest N bytes (default 256, 0: all)";
    schema["properties"]["gs_zxdma_since"]["type"] = "integer";
    schema["properties"]["gs_zxdma_since"]["description"] = "'audio_gs_zxdma': the rows after this seq";
    schema["properties"]["gs_profile_routines"]["type"] = "integer";
    schema["properties"]["gs_profile_routines"]["description"] = "'audio_gs_profile': the top N routines (default 32, 0: all)";
    schema["properties"]["gs_events_first"]["type"] = "integer";
    schema["properties"]["gs_events_first"]["description"] = "'audio_gs_events': the first period row (default 0)";
    schema["properties"]["gs_events_count"]["type"] = "integer";
    schema["properties"]["gs_events_count"]["description"] = "'audio_gs_events': rows from the first (default 0: to the frame's end)";
    schema["properties"]["gs_stats_fresh"]["type"] = "boolean";
    schema["properties"]["gs_stats_fresh"]["description"] = "'audio_gs_stats': a block from a frame end after this call";
    schema["properties"]["nr_sd_kinds"]["type"] = "string";
    schema["properties"]["nr_sd_kinds"]["description"] =
        "'next_sd' (the SD journal; off by default - POST /api/v1/emulator/{id}/next/sd-journal {enabled:true} via invoke_api): comma list: command, read, write";
    schema["properties"]["nr_sd_card"]["type"] = "integer";
    schema["properties"]["nr_sd_card"]["description"] = "'next_sd': 0 or 1; default both";
    schema["properties"]["nr_sd_since"]["type"] = "integer";
    schema["properties"]["nr_sd_since"]["description"] = "'next_sd': events after this seq";
    schema["properties"]["nr_sd_limit"]["type"] = "integer";
    schema["properties"]["nr_sd_limit"]["description"] = "'next_sd': the newest N events (default 40)";
    schema["properties"]["nr_dm_kinds"]["type"] = "string";
    schema["properties"]["nr_dm_kinds"]["description"] =
        "'next_divmmc' (the DivMMC journal; off by default - POST /api/v1/emulator/{id}/next/divmmc-journal {enabled:true} via invoke_api): comma list: "
        "map_in, map_out, retn, disabled, reset, program_start, port, mapram_clear, button, esx_call";
    schema["properties"]["nr_dm_since"]["type"] = "integer";
    schema["properties"]["nr_dm_since"]["description"] = "'next_divmmc': events after this seq";
    schema["properties"]["nr_dm_limit"]["type"] = "integer";
    schema["properties"]["nr_dm_limit"]["description"] = "'next_divmmc': the newest N events (default 40)";
    schema["properties"]["nr_nmi_kinds"]["type"] = "string";
    schema["properties"]["nr_nmi_kinds"]["description"] =
        "'next_nmi' (the interrupt / NMI / reset journal; off by default - POST /api/v1/emulator/{id}/next/nmi-journal {enabled:true} via invoke_api): "
        "comma list: int_ack, reti, nmi_request, retn, reset";
    schema["properties"]["nr_magic_since"]["type"] = "integer";
    schema["properties"]["nr_magic_since"]["description"] =
        "'next_magic_port' (the program's debug console; off by default - POST /api/v1/emulator/{id}/next/magic-port {enabled:true, port:N, mode:'line'} via invoke_api): items after this seq";
    schema["properties"]["nr_magic_limit"]["type"] = "integer";
    schema["properties"]["nr_magic_limit"]["description"] = "'next_magic_port': the newest N items (default 40)";
    schema["properties"]["nr_nmi_since"]["type"] = "integer";
    schema["properties"]["nr_nmi_since"]["description"] = "'next_nmi': events after this seq";
    schema["properties"]["nr_nmi_limit"]["type"] = "integer";
    schema["properties"]["nr_nmi_limit"]["description"] = "'next_nmi': the newest N events (default 40)";
    schema["properties"]["nr_palette"]["type"] = "string";
    schema["properties"]["nr_palette"]["description"] =
        "'next_palette': 0-7, a name (ula_1 layer2_1 sprites_1 tilemap_1 ula_2 layer2_2 sprites_2 tilemap_2) or 'all'; default = the palette NR #43 selects";
    schema["properties"]["nr_range"]["type"] = "string";
    schema["properties"]["nr_range"]["description"] = "'next_palette': the entries, 'N' or 'A-B' (0-255); default all 256";
    schema["properties"]["nr_port"]["type"] = "string";
    schema["properties"]["nr_port"]["description"] = "'next_ports': hex port to describe (6B, 0x253B, #E3); omit for the enable word only";
    schema["properties"]["nr_access"]["type"] = "string";
    schema["properties"]["nr_access"]["description"] = "'next_ports': 'r' (default) or 'w'";
    schema["properties"]["nr_reg"]["type"] = "string";
    schema["properties"]["nr_reg"]["description"] = "'next_nextreg': hex register number (07); omit for the whole table";
    schema["properties"]["nr_from"]["type"] = "string";
    schema["properties"]["nr_from"]["description"] = "'next_copper' (instruction 0-1023) / 'next_sprites' (sprite 0-127): the first of the page";
    schema["properties"]["nr_count"]["type"] = "string";
    schema["properties"]["nr_count"]["description"] = "'next_copper' (1-1024, default 64) / 'next_sprites' (1-128): how many";
    schema["properties"]["nr_raw"]["type"] = "boolean";
    schema["properties"]["nr_raw"]["description"] = "'next_copper': the whole 2048-byte list as hex";
    schema["properties"]["nr_all"]["type"] = "boolean";
    schema["properties"]["nr_all"]["description"] = "'next_sprites': list the invisible sprites too";
    schema["properties"]["nr_x"]["type"] = "string";
    schema["properties"]["nr_x"]["description"] = "'next_pixel': the grid pixel 0-319 (decimal or 0x / # hex); required";
    schema["properties"]["nr_y"]["type"] = "string";
    schema["properties"]["nr_y"]["description"] = "'next_pixel': the grid line 0-255; required";
    schema["properties"]["nr_sx"]["type"] = "string";
    schema["properties"]["nr_sx"]["description"] = "'next_pixel': sub-pixel 0 (left, default) or 1 of the grid pixel";
    schema["properties"]["nr_changed"]["type"] = "boolean";
    schema["properties"]["nr_changed"]["description"] = "'next_nextreg': only the registers that differ from their reset";
    schema["properties"]["pld_journal_source"]["type"] = "string";
    schema["properties"]["pld_journal_source"]["description"] = "'sprinter_pld_journal': live (default) or ttd (the recording)";
    schema["properties"]["region"]["type"] = "string";
    schema["properties"]["region"]["default"] = "vram";
    schema["properties"]["region"]["description"] = "'memory_region': the region name (GET /memory/regions)";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["address"]["type"] = "string";   // as debug_code: an integer works too
    schema["properties"]["address"]["description"] =
        "Start address for 'memory' and 'disasm' - integer or \"0x…\" / \"$…\" hex string (defaults: 0 and current PC)";
    schema["properties"]["size"]["type"] = "integer";
    schema["properties"]["size"]["default"] = 64;
    schema["properties"]["size"]["description"] = "Byte count for 'memory' (max 4096)";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["default"] = 8;
    schema["properties"]["count"]["description"] =
        "Instruction count for 'disasm' (and the code lines of 'snapshot'; the entries of 'pchist', at most 1024)";
    schema["properties"]["pchist"]["type"] = "integer";
    schema["properties"]["pchist"]["description"] = "For 'snapshot': PC history entries to include (0 = none, at most 1024)";
    schema["properties"]["windows"]["type"] = "array";
    schema["properties"]["windows"]["items"]["type"] = "string";
    schema["properties"]["windows"]["description"] =
        "'snapshot' memory windows '<space>:<address>:<length>' (space cpu | ram | ram5 | rom2 | cache0 | a region name; at most 8, each "
        "at most 65536 bytes, returned as base64)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["default"] = "hexdump";
    schema["properties"]["format"]["description"] = "Read format for 'memory': 'hexdump' (default), 'full' (JSON byte array) or 'sparse' (fill-run segments)";
    schema["properties"]["view"]["type"] = "string";
    schema["properties"]["view"]["default"] = "address";
    schema["properties"]["view"]["description"] = "'memory_map' view: 'address' (64K CPU space) or 'ram' (physical RAM pages)";
    schema["properties"]["min_run"]["type"] = "integer";
    schema["properties"]["min_run"]["default"] = 64;
    schema["properties"]["min_run"]["description"] = "'memory_map' zero-run merge threshold (short zero runs fold into data blocks)";
    schema["properties"]["max_blocks"]["type"] = "integer";
    schema["properties"]["max_blocks"]["default"] = 48;
    schema["properties"]["max_blocks"]["description"] = "'memory_map' block budget before zero-run granularity coarsens";
    schema["properties"]["cpu"]["type"] = "string";
    schema["properties"]["cpu"]["description"] =
        "Whose 'registers', 'memory', 'disasm', 'memory_map', 'memory_banks', 'stack', 'snapshot' and 'breakpoints': "
        "main (default), gs (the CPU of the General Sound / NeoGS card: its registers, its address space, its code "
        "from its PC, its four 16K windows) or ms (the General Sound on a MultiSound card). 'pchist' is the main "
        "CPU's only (a card CPU is refused, code not_supported). 'debug_targets' lists which CPUs are there now";
    schema["properties"]["include_image"]["type"] = "boolean";
    schema["properties"]["include_image"]["default"] = false;
    schema["properties"]["include_image"]["description"] = "Include base64 image data for 'screen_image' (large payload)";
    schema["properties"]["screen"]["type"] = "integer";
    schema["properties"]["screen"]["description"] =
        "'screen_attributes': which screen to read (0 = page 5, 1 = page 7 on shadow-capable models). Omitted reads both when shadow-capable, else just the one.";

    registry.Register(
        "inspect_state",
        "Inspect emulator state in one call: registers, memory ranges, disassembly, stack words, breakpoints, memory banks, "
        "paging state (tagged latches + bank table), static port map with tags (ports), video mode (video: resolution, colour depth, "
        "memory layout, displayed RAM pages, #EFF7/#DFFD/#FF77), screen state (screen: active screen and RAM pages, per-screen "
        "Z80 mapping, #7FFD, contention), FLASH timing (screen_flash), per-cell ink/paper/bright/flash (screen_attributes), "
        "screen OCR text (screen_ocr: the screen the picture shows, inverse glyphs included; '> ' marks the highlighted row of a menu), screen image metadata, screen digest hash, raster timing (timing: the beam and the layer pixel under it), "
        "the mode's layers and beam windows (video_layout), the exact text of ATM / ZX-Evo text modes (video_text; the pixel "
        "behind a point and the pixels a byte feeds: GET /video/pixel and /video/address through invoke_api), "
        "ROM signatures, AY/SSG chips (audio_ay), TurboSound FM YM2203 halves (audio_fm), General Sound card (audio_gs), Covox / SoundDrive (audio_covox), MoonSound OPL4 (audio_moonsound, audio_opl4_fm, audio_opl4_pcm), Beta Disk WD1793 (fdc), IDE board (ide), CMOS clock (rtc), ZX Profi board chips (profi), "
        "the machine's mouse device + port routing (mouse), time-travel session state and position (ttd), memory contention: rule, switch, "
        "interface, contended slots, per-kind waits while debugging (contention), frame INT pulses: raised, accepted, "
        "retriggered, missed by reason, latency (interrupts), the TS-Conf (tsconf, tsconf_tsu) and the "
        "Sprinter Sp2000 machines (sprinter, sprinter_ports, sprinter_text, sprinter_video, sprinter_palette, sprinter_sound_ring, "
        "sprinter_zx_mode, sprinter_pld_journal). "
        "'monitor' = monitoring (GET /api/v1/monitor?instance=): the host process (CPU %, resident memory, threads), the "
        "clients per plane, and this instance's emulator.stats (measured fps, real-time speed %, frame time, CPU MHz, "
        "interrupts per frame), breakpoint counts by kind and groups, media slots with unsaved changes, recording, "
        "labels, TTD sizes, profiler states, controllers, the host input devices (controllers.devices: id, name, battery, "
        "notice per device), the game's events (game.events: the play profile's events, "
        "how often each fired, its last frame and watched value), the device access watch's summary (devices.access: active, "
        "frames, channel_count; the channels through the monitor name itself); the WebSocket topics of the same names "
        "push them. "
        "Combine aspects to reduce round-trips.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn& progress) {
            // Collect aspects
            std::vector<std::string> aspects;
            if (args.isMember("aspects") && args["aspects"].isArray() && args["aspects"].size() > 0)
            {
                for (const auto& aspect : args["aspects"])
                {
                    aspects.push_back(aspect.asString());
                }
            }
            else
            {
                aspects = {"registers", "disasm", "screen_ocr"};
            }

            for (const std::string& aspect : aspects)
            {
                if (aspect != "machine" && aspect != "registers" && aspect != "memory" && aspect != "memory_map" && aspect != "disasm" && aspect != "stack" &&
                    aspect != "breakpoints" && aspect != "memory_banks" && aspect != "paging" && aspect != "ports" && aspect != "video" &&
                    aspect != "screen" && aspect != "screen_flash" && aspect != "screen_attributes" && aspect != "screen_ocr" && aspect != "screen_image" && aspect != "screen_digest" && aspect != "timing" && aspect != "video_layout" && aspect != "video_text" && aspect != "rom" && aspect != "audio_ay" &&
                    aspect != "audio_fm" && aspect != "audio_gs" && aspect != "audio_covox" && aspect != "audio_moonsound" && aspect != "audio_opl4_fm" &&
                    aspect != "audio_opl4_pcm" && aspect != "fdc" && aspect != "ide" && aspect != "cdaudio" && aspect != "rtc" && aspect != "profi" && aspect != "isa" && aspect != "network" && aspect != "mouse" && aspect != "ttd" && aspect != "contention" && aspect != "interrupts" &&
                    aspect != "tsconf" && aspect != "tsconf_tsu" && aspect != "next" && aspect != "next_regs" && aspect != "next_mmu" && aspect != "next_reg_journal" && aspect != "next_sd" && aspect != "next_divmmc" && aspect != "next_nmi" && aspect != "next_magic_port" && aspect != "next_audio" && aspect != "next_input" && aspect != "next_uart" && aspect != "next_dma" && aspect != "next_video" && aspect != "next_palette" && aspect != "next_ports" && aspect != "next_nextreg" && aspect != "next_copper" && aspect != "next_sprites" && aspect != "next_pixel" && aspect != "sprinter" && aspect != "sprinter_ports" && aspect != "sprinter_text" &&
                    aspect != "sprinter_video" && aspect != "sprinter_palette" && aspect != "sprinter_sound_ring" && aspect != "sprinter_bios" &&
                    aspect != "sprinter_zx_mode" && aspect != "sprinter_pld_journal" &&
                    aspect != "memory_region" && aspect != "video_changes" && aspect != "audio_mixer" && aspect != "snapshot" && aspect != "pchist" && aspect != "timeline" &&
                    aspect != "slots" && aspect != "audio_multisound" && aspect != "audio_midi" && aspect != "execution" &&
                    aspect != "monitor" && aspect != "audio_wildsound" && aspect != "devices" && aspect != "boards" &&
                    aspect.rfind("board.", 0) != 0 && aspect != "audio_gs_stats" && aspect.rfind("audio_gs_stats.", 0) != 0 &&
                    aspect != "audio_gs_firmware" && aspect.rfind("audio_gs_firmware.", 0) != 0 &&
                    aspect != "audio_gs_firmware_profiles" && aspect != "audio_gs_zxdma" && aspect != "audio_gs_profile" &&
                    aspect != "audio_gs_events" && aspect != "debug_targets")
                {
                    done(ToolResult::Error(UnknownValueText("aspect", aspect, InspectStateAspects()) +
                                            "; also board.<id>, audio_gs_stats.<section>, audio_gs_firmware.<object>"));
                    return;
                }
            }

            // Agents write addresses in hex ("0x11CB", "$11CB") as debug_code takes them: asUInt() threw on a string
            const Json::Value addressArg = args.isMember("address") ? NumericOrHex(args["address"]) : Json::Value(0u);
            const Json::Value sizeArg = args.isMember("size") ? NumericOrHex(args["size"]) : Json::Value(64u);
            const Json::Value countArg = args.isMember("count") ? NumericOrHex(args["count"]) : Json::Value(8u);
            if (!addressArg.isUInt() || addressArg.asUInt() > 0xFFFF || !sizeArg.isUInt() || !countArg.isUInt())
            {
                done(ToolResult::Error("address (0-65535), size and count are numbers: an integer or a \"0x…\" / \"$…\" / "
                                       "decimal string"));
                return;
            }
            unsigned address = addressArg.asUInt();
            const bool hasAddress = args.isMember("address");
            unsigned size = sizeArg.asUInt();
            if (size < 1) size = 1;
            if (size > 4096) size = 4096;
            unsigned count = countArg.asUInt();
            if (count < 1) count = 1;
            if (count > 256) count = 256;
            bool includeImage = args.isMember("include_image") && args["include_image"].asBool();
            std::string format = args.isMember("format") ? args["format"].asString() : "hexdump";
            if (format != "hexdump" && format != "full" && format != "sparse") format = "hexdump";
            std::string view = args.isMember("view") ? args["view"].asString() : "address";
            if (view != "address" && view != "ram") view = "address";
            unsigned minRun = args.isMember("min_run") ? args["min_run"].asUInt() : 64u;
            if (minRun < 1) minRun = 1;
            unsigned maxBlocks = args.isMember("max_blocks") ? args["max_blocks"].asUInt() : 48u;
            if (maxBlocks < 1) maxBlocks = 1;
            const std::string region = args.isMember("region") && args["region"].isString() ? args["region"].asString() : "vram";
            // The PLD journal query (sprinter_pld_journal)
            std::string pldQuery = "?limit=40";
            if (args.isMember("pld_journal_kinds") && args["pld_journal_kinds"].isString())
                pldQuery += "&kinds=" + args["pld_journal_kinds"].asString();
            if (args.isMember("pld_journal_source") && args["pld_journal_source"].isString())
                pldQuery += "&source=" + args["pld_journal_source"].asString();
            // The NextREG write journal query (next_reg_journal)
            std::string nrQuery = "?limit=40";
            if (args.isMember("nr_journal_regs") && args["nr_journal_regs"].isString())
                nrQuery += "&regs=" + args["nr_journal_regs"].asString();
            if (args.isMember("nr_journal_sources") && args["nr_journal_sources"].isString())
                nrQuery += "&sources=" + args["nr_journal_sources"].asString();
            if (args.isMember("nr_journal_since") && args["nr_journal_since"].isIntegral())
                nrQuery += "&since=" + std::to_string(args["nr_journal_since"].asUInt64());
            if (args.isMember("nr_journal_limit") && args["nr_journal_limit"].isIntegral())
                nrQuery += "&limit=" + std::to_string(args["nr_journal_limit"].asUInt64());
            // The Next report queries (next_palette, next_ports, next_nextreg): WebAPI query strings from the nr_ parameters
            std::map<std::string, std::string> nrReports;
            {
                auto text = [&](const char* key) -> std::string {
                    if (!args.isMember(key))
                        return std::string();
                    return args[key].isBool() ? (args[key].asBool() ? "true" : "false") : args[key].asString();
                };
                std::string q;
                auto add = [&](const char* name, const std::string& value) {
                    if (!value.empty())
                        q += (q.empty() ? "?" : "&") + std::string(name) + "=" + value;
                };
                add("palette", text("nr_palette"));
                add("range", text("nr_range"));
                nrReports["next_palette"] = q;
                q.clear();
                add("port", text("nr_port"));
                add("access", text("nr_access"));
                nrReports["next_ports"] = q;
                q.clear();
                add("reg", text("nr_reg"));
                add("changed", text("nr_changed"));
                nrReports["next_nextreg"] = q;
                q.clear();
                add("from", text("nr_from"));
                add("count", text("nr_count"));
                add("raw", text("nr_raw"));
                nrReports["next_copper"] = q;
                q.clear();
                add("from", text("nr_from"));
                add("count", text("nr_count"));
                add("all", text("nr_all"));
                nrReports["next_sprites"] = q;
                q.clear();
                add("x", text("nr_x"));
                add("y", text("nr_y"));
                add("sx", text("nr_sx"));
                nrReports["next_pixel"] = q;
                q.clear();
                add("kinds", text("nr_sd_kinds"));
                add("card", text("nr_sd_card"));
                add("since", text("nr_sd_since"));
                add("limit", text("nr_sd_limit").empty() ? std::string("40") : text("nr_sd_limit"));
                nrReports["next_sd"] = q;
                q.clear();
                add("kinds", text("nr_dm_kinds"));
                add("since", text("nr_dm_since"));
                add("limit", text("nr_dm_limit").empty() ? std::string("40") : text("nr_dm_limit"));
                nrReports["next_divmmc"] = q;
                q.clear();
                add("since", text("gs_stats_since"));
                if (text("gs_stats_fresh") == "true")
                    add("fresh", "1");
                add("cpu", text("gs_cpu"));
                nrReports["audio_gs_stats"] = q;
                q.clear();
                add("profile", text("gs_firmware_profile"));
                add("cpu", text("gs_cpu"));
                nrReports["audio_gs_firmware"] = q;
                q.clear();
                add("last", text("gs_zxdma_last"));
                add("since", text("gs_zxdma_since"));
                nrReports["audio_gs_zxdma"] = q;
                q.clear();
                add("cpu", text("gs_cpu"));
                add("routines", text("gs_profile_routines"));
                add("activity", "16");  // the text shows the newest frames; the agent reads the rest by REST
                nrReports["audio_gs_profile"] = q;
                q.clear();
                add("cpu", text("gs_cpu"));
                add("first", text("gs_events_first"));
                add("count", text("gs_events_count"));
                nrReports["audio_gs_events"] = q;
                q.clear();
                add("kinds", text("nr_nmi_kinds"));
                add("since", text("nr_nmi_since"));
                add("limit", text("nr_nmi_limit").empty() ? std::string("40") : text("nr_nmi_limit"));
                nrReports["next_nmi"] = q;
                q.clear();
                add("since", text("nr_magic_since"));
                add("limit", text("nr_magic_limit").empty() ? std::string("40") : text("nr_magic_limit"));
                nrReports["next_magic_port"] = q;
            }
            const bool hasScreenArg = args.isMember("screen");
            const int screenArg = hasScreenArg ? args["screen"].asInt() : -1;
            // The snapshot's memory windows (GET /debug/snapshot?memory=...)
            std::string snapshotWindows;
            if (args.isMember("windows") && args["windows"].isArray())
                for (const Json::Value& window : args["windows"])
                    if (window.isString())
                        snapshotWindows += "&memory=" + window.asString();
            if (args.isMember("pchist") && args["pchist"].isIntegral())
                snapshotWindows += "&pchist=" + std::to_string(args["pchist"].asUInt());
            // The CPU of the register, memory, code and breakpoint aspects (the routes' ?cpu=); its refusal is shown
            const std::string cpu = args.isMember("cpu") && args["cpu"].isString() ? args["cpu"].asString() : std::string();

            TargetResolver::ResolveFromArgs(
                args, caller,
                [aspects, address, hasAddress, size, count, includeImage, format, view, minRun, maxBlocks, hasScreenArg, screenArg, region, pldQuery, nrQuery, nrReports, snapshotWindows, cpu, &caller, done, progress](
                    bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    const std::string& id = idOrError;

                    // Build one series step per aspect
                    std::vector<SeriesStep> steps;
                    for (const std::string& aspect : aspects)
                    {
                        if (aspect == "machine")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "registers" || aspect == "breakpoints" || aspect == "memory_banks")
                        {
                            // memory_banks of a card CPU: its windows and page counts (GET /memory/info?cpu=)
                            const bool cardBanks = aspect == "memory_banks" && !cpu.empty() && cpu != "main";
                            std::string suffix = aspect == "registers" ? "/registers"
                                                 : aspect == "breakpoints" ? "/breakpoints"
                                                 : cardBanks ? "/memory/info" : "/state/memory";
                            const std::string cpuQuery =
                                cpu.empty() || (aspect == "memory_banks" && !cardBanks) ? std::string() : "?cpu=" + cpu;
                            steps.push_back([&caller, id, aspect, suffix, cpuQuery](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, suffix + cpuQuery), nullptr, [&caller, id, aspect, cpuQuery, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpuQuery.empty()) acc[aspect]["unavailable"] = body["message"];
                                    if (aspect != "breakpoints" || !acc[aspect].isObject())
                                    {
                                        next(true);
                                        return;
                                    }
                                    // The breakpoints' groups (name, total, active, ids) beside the list: within this
                                    // aspect's one step (the progress reports one label per step)
                                    caller.Call("GET", Endpoint(id, "/breakpoints/groups" + cpuQuery), nullptr, [aspect, &acc, next](int groupsStatus, Json::Value groups) mutable {
                                        if (groupsStatus == 200) acc[aspect]["groups"] = groups["groups"];
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "memory")
                        {
                            steps.push_back([&caller, id, aspect, address, size, format, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/memory/" + std::to_string(address)) + "?len=" + std::to_string(size) +
                                                   "&format=" + format + (cpu.empty() ? std::string() : "&cpu=" + cpu);
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "memory_map")
                        {
                            steps.push_back([&caller, id, aspect, view, minRun, maxBlocks, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/memory/map") + "?view=" + view + "&min_run=" + std::to_string(minRun) +
                                                   "&max_blocks=" + std::to_string(maxBlocks) + (cpu.empty() ? std::string() : "&cpu=" + cpu);
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "disasm")
                        {
                            steps.push_back([&caller, id, aspect, address, hasAddress, count, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/disasm") + "?count=" + std::to_string(count);
                                if (hasAddress)
                                {
                                    path += "&address=" + std::to_string(address);
                                }
                                if (!cpu.empty())
                                    path += "&cpu=" + cpu;
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "pchist")
                        {
                            // A card CPU is refused (the PC history is the main CPU's: 400 not_supported)
                            const std::string path = Endpoint(id, "/debug/pchist") + "?depth=" +
                                                     std::to_string(std::min(count, 1024u)) +
                                                     (cpu.empty() ? std::string() : "&cpu=" + cpu);
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "debug_targets")
                        {
                            // The CPUs a debugger can name now (GET /debug/targets): {selected, targets}
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/debug/targets"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "timeline")
                        {
                            // The twin timeline (twintimeline.h): a card lane named by `cpu` (gs | ms), else the first
                            std::string path = Endpoint(id, "/debug/timeline") + "?client=mcp";
                            if (cpu == "gs" || cpu == "ms")
                                path += "&cpu=" + cpu;
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "snapshot")
                        {
                            // One coherent picture (GET /debug/snapshot): registers, previous registers, pages, stack,
                            // time, code from PC and the asked memory windows, read at one moment
                            // `cpu` gs / ms: the card CPU's snapshot (debug_cpu names it)
                            const std::string path = Endpoint(id, "/debug/snapshot") + "?disasm=" +
                                                     std::to_string(std::min(count, 100u)) + snapshotWindows +
                                                     (cpu.empty() ? std::string() : "&cpu=" + cpu);
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "stack")
                        {
                            // Two chained calls: registers (for SP), then 32 bytes at SP decoded as words; `cpu` gs /
                            // ms: the card CPU's SP and view
                            const std::string cpuQuery = cpu.empty() ? std::string() : "cpu=" + cpu;
                            steps.push_back([&caller, id, aspect, cpu, cpuQuery](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/registers") + (cpuQuery.empty() ? std::string() : "?" + cpuQuery), nullptr, [&caller, id, aspect, cpu, cpuQuery, &acc, next](int status, Json::Value registers) mutable {
                                    if (status != 200 || !registers.isObject() || !registers["special"].isObject())
                                    {
                                        if (!cpu.empty())
                                            acc[aspect]["unavailable"] = registers["message"];
                                        next(true);
                                        return;
                                    }
                                    unsigned sp = registers["special"]["sp"].asUInt() & 0xFFFFu;
                                    // format=full: the stack aspect machine-parses the byte
                                    // array; the TD-3 hexdump default would drop data[]
                                    std::string path = Endpoint(id, "/memory/" + std::to_string(sp)) + "?len=32&format=full" +
                                                       (cpuQuery.empty() ? std::string() : "&" + cpuQuery);
                                    caller.Call("GET", path, nullptr, [sp, aspect, cpu, &acc, next](int memStatus, Json::Value memory) mutable {
                                        if (memStatus == 200 && memory["data"].isArray())
                                        {
                                            Json::Value stack;
                                            if (!cpu.empty())
                                                stack["cpu"] = cpu;
                                            stack["sp"] = sp;
                                            Json::Value words(Json::arrayValue);
                                            const Json::Value& data = memory["data"];
                                            for (Json::ArrayIndex i = 0; i + 1 < data.size(); i += 2)
                                            {
                                                Json::Value word;
                                                word["address"] = (sp + i) & 0xFFFFu;
                                                word["value"] = (data[i].asUInt() & 0xFFu) | ((data[i + 1].asUInt() & 0xFFu) << 8);
                                                words.append(word);
                                            }
                                            stack["words"] = words;
                                            acc[aspect] = std::move(stack);
                                        }
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "screen_ocr")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/capture/ocr"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_image")
                        {
                            steps.push_back([&caller, id, aspect, includeImage](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/capture/screen"), nullptr, [aspect, includeImage, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200)
                                    {
                                        if (!includeImage && body.isMember("data"))
                                        {
                                            Json::Value meta = body;
                                            std::string sizeNote = "Set include_image:true to receive the base64 payload.";
                                            meta["_note"] = sizeNote;
                                            meta.removeMember("data");
                                            acc[aspect] = std::move(meta);
                                        }
                                        else
                                        {
                                            acc[aspect] = std::move(body);
                                        }
                                    }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_digest")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/screen/digest"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen" || aspect == "screen_flash")
                        {
                            // Screen state (verbose: per-screen RAM page + Z80 mapping, #7FFD) and FLASH timing
                            const std::string path = aspect == "screen" ? "/state/screen?verbose=true" : "/state/screen/flash";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_mixer")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/audio/mixer"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video_changes")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/video/changes"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video_layout" || aspect == "video_text")
                        {
                            // Video debug translation (PLAN #42): the mode's layers / the exact text of a text mode.
                            // Pixel sources and byte -> pixels take arguments: GET /video/pixel, /video/address via invoke_api
                            const std::string path = aspect == "video_layout" ? "/video/layout" : "/video/text";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_attributes")
                        {
                            // Per-cell ink/paper/bright/flash decoded from screen attribute memory
                            std::string path = "/state/screen/attributes";
                            if (hasScreenArg)
                                path += "?screen=" + std::to_string(screenArg);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video")
                        {
                            // Video mode: resolution, color depth, EFF7 state for Pentagon 16col/HWMC modes, PROFIHR 512x240 for Profi
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/screen/mode"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "timing")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/video/beam"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200)
                                    {
                                        acc[aspect] = std::move(body);
                                        next(true);
                                    }
                                    else
                                    {
                                        // Beam endpoint missing (older build) — still report model timing basics
                                        acc[aspect] = Json::Value();
                                        next(true);
                                    }
                                });
                            });
                        }
                        else if (aspect == "rom")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/memory/rom"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "fdc")
                        {
                            // Core DeviceState::Fdc via the WebAPI (WD1793, or the uPD765A on a +3); 404 = no disk controller
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/fdc"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "ide")
                        {
                            // Core DeviceState::Ide via the WebAPI; 404 = no IDE board
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/ide"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "cdaudio")
                        {
                            // Core CdAudioControl::State via the WebAPI (available false without a CD drive)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/cdaudio"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "tsconf_tsu")
                        {
                            // Core DeviceState::TsConfTsu via the WebAPI; 404 = not a TS-Conf machine
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/tsconf/tsu"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "tsconf")
                        {
                            // Core DeviceState::TsConf via the WebAPI; 404 = not a TS-Conf machine
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/tsconf"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "next" || aspect == "next_regs" || aspect == "next_mmu" || aspect == "next_reg_journal" || aspect == "next_sd" || aspect == "next_divmmc" || aspect == "next_nmi" || aspect == "next_magic_port" || aspect == "next_audio" || aspect == "next_input" || aspect == "next_uart" ||
                                 aspect == "next_dma" || aspect == "next_video" || aspect == "next_palette" || aspect == "next_ports" ||
                                 aspect == "next_nextreg" || aspect == "next_copper" || aspect == "next_sprites" || aspect == "next_pixel")
                        {
                            // Core DeviceState::Next / NextRegs / NextMmu / NextRegJournalReport / NextDma / NextVideo / NextPalette / NextPorts /
                            // NextRegRead via the WebAPI ("available": false elsewhere)
                            const auto report = nrReports.find(aspect);
                            const std::string path = aspect == "next"            ? "/state/next"
                                                     : aspect == "next_regs"    ? "/state/next/regs"
                                                     : aspect == "next_reg_journal" ? "/state/next/reg-journal" + nrQuery
                                                     : aspect == "next_magic_port" ? "/state/next/magic-port" + (report != nrReports.end() ? report->second : std::string())
                                                     : aspect == "next_mmu"     ? "/state/next/mmu"
                                                                                : "/state/next/" + aspect.substr(5) + (report != nrReports.end() ? report->second : std::string());
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "sprinter" || aspect == "sprinter_ports" || aspect == "sprinter_text" ||
                                 aspect == "sprinter_video" || aspect == "sprinter_palette" || aspect == "sprinter_sound_ring" ||
                                 aspect == "sprinter_bios" || aspect == "sprinter_zx_mode" || aspect == "sprinter_pld_journal")
                        {
                            // Core DeviceState::Sprinter / SprinterPortTable / SprinterText / SprinterVideo /
                            // SprinterPalette / SprinterSoundRing via the WebAPI; 404 = not a Sprinter
                            const std::string path = aspect == "sprinter"            ? "/state/sprinter"
                                                     : aspect == "sprinter_ports"    ? "/state/sprinter/ports"
                                                     : aspect == "sprinter_video"    ? "/state/sprinter/video?squares=0"
                                                     : aspect == "sprinter_palette"  ? "/state/sprinter/palette"
                                                     : aspect == "sprinter_sound_ring" ? "/state/sprinter/sound/ring"
                                                     : aspect == "sprinter_bios"     ? "/state/sprinter/bios"
                                                     : aspect == "sprinter_zx_mode"  ? "/state/sprinter/zx-mode"
                                                     : aspect == "sprinter_pld_journal" ? "/state/sprinter/pld-journal" + pldQuery
                                                                                     : "/state/sprinter/text";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "memory_region")
                        {
                            // Core DeviceState::MemoryRegionRead via the WebAPI; 404 / 400 = no such region or range
                            const std::string path = "/memory/region/" + region + "?offset=" + std::to_string(address) +
                                                     "&length=" + std::to_string(size) + "&format=hex";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "monitor")
                        {
                            // monitoring::Call `all` for this instance: the process and the instance's values
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", "/api/v1/monitor?instance=" + UrlEncodeSegment(id), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "devices")
                        {
                            // Core DeviceState::Catalog via the WebAPI: the state reports this machine has
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/devices"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "execution")
                        {
                            // Core DeviceState::Execution via the WebAPI: the execution arbiter
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/execution"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "rtc")
                        {
                            // Core DeviceState::Rtc via the WebAPI; 404 = no CMOS clock
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/rtc"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "profi")
                        {
                            // Core DeviceState::ProfiPeripherals via the WebAPI; 404 = not a ZX Profi
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/profi"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "isa")
                        {
                            // Core DeviceState::Isa via the WebAPI; 404 = no ISA slots
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/isa"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "network")
                        {
                            // Core DeviceState::Network via the WebAPI; available=false without an adapter
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/network"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "interrupts")
                        {
                            // Core DeviceState::Interrupts via the WebAPI
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/interrupts"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "contention")
                        {
                            // Core DeviceState::Contention via the WebAPI
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/contention"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "mouse")
                        {
                            // /mouse/status: fitment + counters + the routing answer (fitted vs
                            // shadowed by TR-DOS / registered peripherals - design Q4)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/mouse/status"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "paging")
                        {
                            // /state/paging: tagged paging latches + bank table (P1-2 design)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/paging"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "ports")
                        {
                            // /ports: static port map with semantic tags + latch bindings
                            // and the live routing flags (P1-5 + tagged registry)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/ports"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_ay" || aspect == "audio_fm")
                        {
                            // Overview first, then every chip's full report (core DeviceState::AyChip / FmChip)
                            const std::string base = aspect == "audio_ay" ? "/state/audio/ay" : "/state/audio/fm";
                            steps.push_back([&caller, id, aspect, base](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, base), nullptr, [&caller, id, aspect, base, &acc, next](int status, Json::Value body) mutable {
                                    if (status != 200)
                                    {
                                        acc[aspect] = Json::Value(Json::objectValue);
                                        acc[aspect]["available"] = false;
                                        acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable");
                                        next(true);
                                        return;
                                    }
                                    Json::Value overview = std::move(body);
                                    const unsigned count = overview.isMember("chips") && overview["chips"].isArray() ? overview["chips"].size() : 0u;
                                    acc[aspect] = std::move(overview);
                                    acc[aspect]["chip_details"] = Json::Value(Json::arrayValue);
                                    // Fetch chips sequentially (0..count-1)
                                    auto fetch = std::make_shared<std::function<void(unsigned)>>();
                                    // Weak self-reference, the pending call holds it (BUGS.md 2026-10-11 #7)
                                    *fetch = [&caller, id, aspect, base, &acc, next, count,
                                              weakSelf = std::weak_ptr<std::function<void(unsigned)>>(fetch)](unsigned index) {
                                        if (index >= count) { next(true); return; }
                                        const auto fetch = weakSelf.lock();
                                        caller.Call("GET", Endpoint(id, base + "/" + std::to_string(index)), nullptr,
                                                    [aspect, &acc, index, fetch](int st, Json::Value detail) mutable {
                                                        if (st == 200) acc[aspect]["chip_details"].append(std::move(detail));
                                                        (*fetch)(index + 1);
                                                    });
                                    };
                                    (*fetch)(0);
                                });
                            });
                        }
                        else if (aspect == "ttd")
                        {
                            // TTD session: GET /ttd/status, then GET /ttd/position merged
                            // in as "position" (skipped when the engine is not compiled in)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/ttd/status"), nullptr, [&caller, id, aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status != 200)
                                    {
                                        next(true);
                                        return;
                                    }
                                    const bool available = body["ttd_available"].asBool();
                                    acc[aspect] = std::move(body);
                                    if (!available)
                                    {
                                        next(true);
                                        return;
                                    }
                                    caller.Call("GET", Endpoint(id, "/ttd/position"), nullptr, [aspect, &acc, next](int posStatus, Json::Value position) mutable {
                                        if (posStatus == 200)
                                        {
                                            acc[aspect]["position"] = std::move(position);
                                        }
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "audio_gs")
                        {
                            // GS card state via the WebAPI (GS design §10.1);
                            // 404 = no GS fitted ([SOUND] GSType selects the card)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/audio/gs"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_stats" || aspect.rfind("audio_gs_stats.", 0) == 0)
                        {
                            // The GS slot's statistics via the WebAPI (gsslotstats.h); the server waits for a frame end
                            const std::string path = "/state/audio/gs/stats" +
                                                     (aspect.size() > 14 ? "/" + aspect.substr(15) : std::string()) +
                                                     nrReports.at("audio_gs_stats");
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_zxdma" || aspect == "audio_gs_profile" || aspect == "audio_gs_events")
                        {
                            // The NeoGS ZX-DMA trace (gszxdmatrace.h; 404 without a NeoGS), the card CPU's profiler and
                            // frame map (gsprofilereport.h; 404 without a card CPU) via the WebAPI
                            const std::string path = "/state/audio/gs/" + aspect.substr(9) + nrReports.at(aspect);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_firmware" || aspect.rfind("audio_gs_firmware.", 0) == 0 ||
                                 aspect == "audio_gs_firmware_profiles")
                        {
                            // The firmware objects through the profile via the WebAPI (gsfirmwareobjects.h)
                            std::string path = "/state/audio/gs/firmware/profiles";
                            if (aspect != "audio_gs_firmware_profiles")
                            {
                                std::string query = nrReports.at("audio_gs_firmware");
                                if (aspect.size() > 17)
                                    query += (query.empty() ? "?" : "&") + std::string("object=") + aspect.substr(18);
                                path = "/state/audio/gs/firmware" + query;
                            }
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "boards" || aspect.rfind("board.", 0) == 0)
                        {
                            // Device boards via the WebAPI (core DebugBoards); a missing board answers 404 with the list
                            const std::string path = aspect == "boards" ? "/debug/boards" : "/debug/boards/" + aspect.substr(6);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_moonsound" || aspect == "audio_opl4_fm" || aspect == "audio_opl4_pcm")
                        {
                            // MoonSound via the WebAPI (DeviceState::MoonSound*); 404 = not fitted
                            const std::string path = aspect == "audio_opl4_fm"    ? "/state/audio/moonsound/fm"
                                                     : aspect == "audio_opl4_pcm" ? "/state/audio/moonsound/pcm"
                                                                                  : "/state/audio/moonsound";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_multisound" || aspect == "audio_midi" || aspect == "audio_wildsound")
                        {
                            // ZX-MultiSound / its MIDI synthesizer / the Sprinter's Wild Sound via the WebAPI
                            // (DeviceState::MultiSound / Midi / WildSound); 404 = not fitted
                            const std::string path = aspect == "audio_midi"        ? "/state/audio/midi"
                                                     : aspect == "audio_wildsound" ? "/state/audio/wildsound"
                                                                                   : "/state/audio/multisound";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "slots")
                        {
                            // The slot report via the WebAPI (SlotControl list = DeviceState::Slots)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/slots"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_covox")
                        {
                            // Covox / SoundDrive via the WebAPI (DeviceState::Covox); 404 = not fitted
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/audio/covox"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                    }

                    RunSeries(ReportSeriesProgress(std::move(steps), progress, aspects), [aspects, done, id](Json::Value acc) {
                        std::ostringstream out;
                        out << "State of " << id << ":";
                        for (const std::string& aspect : aspects)
                        {
                            if (!acc.isMember(aspect) || acc[aspect].isNull())
                            {
                                out << "\n[" << aspect << "] unavailable";
                                continue;
                            }
                            const Json::Value& value = acc[aspect];
                            if (value.isMember("unavailable"))
                            {
                                // A card CPU that is not there (the routes' 404) or a bad cpu name
                                out << "\n[" << aspect << "] unavailable: " << value["unavailable"].asString();
                                continue;
                            }
                            if (value.isMember("cpu") && value["cpu"].isString() && aspect != "timeline")  // both lanes
                                out << "\n[" << aspect << "] cpu " << value["cpu"].asString() << ":";
                            if (aspect == "registers")
                            {
                                out << "\n[registers] " << FormatRegisters(value, true);
                            }
                            else if (aspect == "memory_map" && value.isMember("windows"))
                            {
                                out << "\n[memory_map] the CPU's windows:";
                                for (const Json::Value& window : value["windows"])
                                {
                                    out << "\n  " << Hex16(window["start"].asUInt()) << " " << window["kind"].asString();
                                    if (window.isMember("page"))
                                        out << " page " << window["page"].asUInt();
                                }
                            }
                            else if (aspect == "disasm" && value["instructions"].isArray())
                            {
                                out << "\n[disasm] " << value["instructions"].size() << " instruction(s) at "
                                    << Hex16(value["address"].asUInt()) << "\n" << FormatDisasmListing(value);
                            }
                            else if (aspect == "screen_ocr")
                            {
                                // The whole screen as a block (24 x 32 on the ZX screen, ~800 characters): an agent may see
                                // only this text. A text mode bigger than the cap says where the rest is
                                static constexpr size_t kOcrTextCap = 4096;
                                std::string text = value["text"].asString();
                                while (!text.empty() && text.back() == '\n')
                                    text.pop_back();
                                // Trailing blanks of each row carry nothing (a ZX screen is 24 rows of 32 cells: ~800
                                // characters, mostly spaces); the rows stay, so row numbers do
                                {
                                    std::string trimmed;
                                    trimmed.reserve(text.size());
                                    size_t start = 0;
                                    while (start <= text.size())
                                    {
                                        size_t end = text.find('\n', start);
                                        if (end == std::string::npos)
                                            end = text.size();
                                        size_t last = end;
                                        while (last > start && text[last - 1] == ' ')
                                            --last;
                                        trimmed.append(text, start, last - start);
                                        if (end < text.size())
                                            trimmed += '\n';
                                        start = end + 1;
                                    }
                                    text = std::move(trimmed);
                                }
                                // The menu bar (highlighted_rows): "> " before its row, "  " before the others
                                const Json::Value& highlighted = value["highlighted_rows"];
                                if (highlighted.isArray() && !highlighted.empty())
                                {
                                    std::vector<bool> marked;
                                    for (const Json::Value& row : highlighted)
                                    {
                                        const Json::UInt r = row.asUInt();
                                        if (marked.size() <= r)
                                            marked.resize(r + 1, false);
                                        marked[r] = true;
                                    }
                                    std::string prefixed;
                                    size_t row = 0, start = 0;
                                    while (start <= text.size())
                                    {
                                        size_t end = text.find('\n', start);
                                        if (end == std::string::npos)
                                            end = text.size();
                                        prefixed += (row < marked.size() && marked[row]) ? "> " : "  ";
                                        prefixed += text.substr(start, end - start);
                                        if (end < text.size())
                                            prefixed += '\n';
                                        start = end + 1;
                                        row++;
                                    }
                                    text = prefixed;
                                }
                                const bool truncated = text.size() > kOcrTextCap;
                                if (truncated)
                                    text.resize(kOcrTextCap);
                                out << "\n[screen_ocr]\n" << text;
                                if (truncated)
                                    out << "\n(truncated; response_format \"json\" gives the full text, screen_ocr.text)";
                                if (value["screen_page"].isUInt() && value["screen_page"].asUInt() == 7)
                                    out << "\n(the shadow screen: page 7)";
                                const Json::Value& inverse = value["inverse"];
                                if (inverse.isArray() && !inverse.empty())
                                {
                                    out << "\n(inverse text on row";
                                    out << (inverse.size() > 1 ? "s" : "");
                                    for (Json::ArrayIndex i = 0; i < inverse.size(); i++)
                                        out << (i ? ", " : " ") << inverse[i]["row"].asUInt();
                                    out << ")";
                                }
                            }
                            else if (aspect == "memory")
                            {
                                out << "\n[memory] " << value["length"].asUInt() << " bytes at " << Hex16(value["address"].asUInt()) << ": ";
                                if (value.isMember("hexdump"))
                                {
                                    // First two hexdump lines (32 bytes) keep the summary compact
                                    const std::string dump = value["hexdump"].asString();
                                    size_t cut = dump.find('\n');
                                    cut = cut == std::string::npos ? dump.size() : dump.find('\n', cut + 1);
                                    out << dump.substr(0, cut == std::string::npos ? dump.size() : cut);
                                }
                                else if (value.isMember("segments"))
                                {
                                    out << value["segments"].size() << " sparse segment(s), "
                                        << value["non_zero"].asUInt() << " non-zero bytes";
                                }
                                else
                                {
                                    out << value["hex"].asString().substr(0, 96);
                                }
                            }
                            else if (aspect == "snapshot" && value.isMember("regs"))
                            {
                                const Json::Value& special = value["regs"]["special"];
                                char pc[8];
                                std::snprintf(pc, sizeof(pc), "%04X", special["pc"].asUInt());
                                out << "\n[snapshot] seq " << value["seq"].asUInt64() << ", " << value["state"].asString()
                                    << " (read " << value["consistency"].asString() << "), last stop "
                                    << value["pause"]["reason"].asString() << ", PC=" << pc << ", frame "
                                    << value["time"]["frame"].asUInt64() << " t " << value["time"]["t"].asUInt64() << " of "
                                    << value["time"]["frame_t"].asUInt64() << " (global t "
                                    << value["time"]["frame"].asUInt64() * value["time"]["frame_t"].asUInt64() +
                                           value["time"]["t"].asUInt64()
                                    << "), " << value["disasm"].size() << " code line(s), " << value["memory"].size() << " memory window(s)";
                            }
                            else if (aspect == "pchist" && value.isMember("entries"))
                            {
                                out << "\n[pchist] " << value["entries"].size() << " of " << value["total"].asUInt64()
                                    << (value["started_now"].asBool() ? " (recording started now)" : "") << ":";
                                for (const Json::Value& entry : value["entries"])
                                {
                                    char item[24];
                                    std::snprintf(item, sizeof(item), " %04X %s%u", entry["address"].asUInt(),
                                                  entry["kind"].asString().c_str(), entry["page"].asUInt());
                                    out << item;
                                }
                            }
                            else if (aspect == "timeline" && value.isMember("text"))
                                out << "\n[timeline]\n" << value["text"].asString();
                            else if (aspect == "timeline" && value.isMember("message"))
                                out << "\n[timeline] unavailable: " << value["message"].asString();
                            else if (aspect == "snapshot" && value.isMember("message"))
                                out << "\n[snapshot] refused: " << value["message"].asString();
                            else if (aspect == "memory_map" && value.isMember("blocks"))
                            {
                                out << "\n[memory_map] " << value["model"].asString() << " " << value["view"].asString()
                                    << " view: " << value["block_count"].asUInt() << " block(s), "
                                    << value["non_zero_bytes"].asUInt() << "/" << value["total_size"].asUInt() << " non-zero bytes";
                                const Json::Value& blocks = value["blocks"];
                                for (Json::ArrayIndex i = 0; i < blocks.size() && i < 8; ++i)
                                {
                                    out << "\n  " << blocks[i]["address"].asString() << " " << blocks[i]["type"].asString() << " "
                                        << blocks[i]["status"].asString() << ", size " << blocks[i]["size"].asUInt()
                                        << ", non_zero " << blocks[i]["non_zero"].asUInt();
                                    if (!blocks[i]["hash"].asString().empty())
                                        out << ", hash " << blocks[i]["hash"].asString().substr(0, 8);
                                }
                                if (blocks.size() > 8)
                                    out << "\n  ... " << (blocks.size() - 8) << " more block(s)";
                            }
                            else if (aspect == "stack" && value["words"].isArray())
                            {
                                out << "\n[stack] top of stack (SP=" << Hex16(value["sp"].asUInt()) << "): ";
                                const Json::Value& words = value["words"];
                                for (Json::ArrayIndex i = 0; i < words.size() && i < 6; ++i)
                                {
                                    if (i > 0) out << ", ";
                                    out << Hex16(words[i]["value"].asUInt());
                                }
                            }
                            else if (aspect == "breakpoints")
                            {
                                out << "\n[breakpoints] " << value["count"].asUInt() << " active";
                            }
                            else if (aspect == "screen_digest" && value.isMember("combined"))
                            {
                                out << "\n[screen_digest] " << value["combined"].asString();
                            }
                            else if (aspect == "interrupts")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[interrupts] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& r = value["missed_by_reason"];
                                    out << "\n[interrupts] " << value["tracking"].asString() << ": raised " << value["raised"].asUInt64()
                                        << ", accepted " << value["accepted"].asUInt64() << ", retriggered " << value["retriggered"].asUInt64()
                                        << ", missed " << value["missed"].asUInt64() << " (di " << r["di"].asUInt64() << ", di_halt "
                                        << r["di_halt"].asUInt64() << ", ei_shadow " << r["ei_shadow"].asUInt64() << ", iff1_set "
                                        << r["iff1_set"].asUInt64() << ", nmi " << r["nmi"].asUInt64() << "), masked " << value["masked"].asUInt64();
                                    if (value["latency"].isObject())
                                        out << ", latency " << value["latency"]["min"].asUInt64() << ".." << value["latency"]["max"].asUInt64() << " T";
                                }
                            }
                            else if (aspect == "contention")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[contention] " << value["description"].asString();
                                else
                                {
                                    out << "\n[contention] rule " << value["rule"].asString() << ", switch " << value["switch"].asString()
                                        << (value["effective"].asBool() ? ", in effect" : ", not in effect") << ", interface "
                                        << value["memory_interface"].asString() << ", io " << value["io_rule"].asString() << ", slots";
                                    const Json::Value& slots = value["slots"];
                                    for (Json::ArrayIndex i = 0; i < slots.size(); ++i)
                                        out << " " << (slots[i]["contended"].asBool() ? "C" : "-");
                                    if (value["even_m1"].asBool())
                                        out << ", Even M1";
                                    if (value.isMember("scorpion_turbo_logic"))
                                        out << ", Turbo+ logic " << value["scorpion_turbo_logic"].asString();
                                    if (value.isMember("atm710_turbo_waits"))
                                        out << ", 7 MHz RAM waits " << value["atm710_turbo_waits"].asString();
                                    if (value["statistics"].isObject())
                                    {
                                        const Json::Value& last = value["statistics"]["last_frame"];
                                        out << "; last frame " << last["accesses"].asUInt64() << " contended accesses, "
                                            << last["wait_t"].asUInt64() << " T waited";
                                    }
                                }
                            }
                            else if (aspect == "network")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[network] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& card = value["card"];
                                    const Json::Value& net = value["virtual_network"];
                                    const Json::Value& com = value["com_port"];
                                    if (card["kind"].asString() != "none")
                                        out << "\n[network] " << card["kind"].asString() << (card["w5300_running"].asBool() ? " running" : " in reset")
                                            << (card["int_to_z80"].asBool() ? ", /INT low" : "") << ", ip " << card["ip"].asString() << ", " << net["sockets"].size() << " socket(s), "
                                            << net["dhcp_leases"].size() << " lease(s), host access " << (net["host_access"].asBool() ? "on" : "off")
                                            << ", guest servers listen on " << net["listen_address"].asString()
                                            << (net["remote_access"].asBool() ? " (remote access on)" : " (this computer only)");
                                    if (com["fitted"].asBool())
                                        out << "\n[com] " << com["flavor"].asString()
                                            << (com.isMember("avr_firmware") ? " (" + com["avr_firmware"].asString() + ")" : std::string())
                                            << " UART, " << com["peer"].asString()
                                            << (com.isMember("target") ? " " + com["target"].asString() : std::string())
                                            << (com["connected"].asBool() ? "" : " (not connected)") << ", " << com["baud"].asUInt() << " baud, rx "
                                            << com["rx_fifo"].asInt() << " / tx " << com["tx_fifo"].asInt() << " in FIFO, in " << com["bytes_in"].asUInt64()
                                            << " / out " << com["bytes_out"].asUInt64() << " bytes";
                                    const Json::Value& machineSerial = value["machine_serial"];
                                    if (machineSerial["fitted"].asBool())
                                        out << (machineSerial["flavor"].asString() == "usart8251"
                                                    ? std::string("\n[com] 8251 COM port, ")
                                                    : "\n[com] keyboard controller " + machineSerial["kbc_firmware"].asString() + " RS-232, ")
                                            << machineSerial["peer"].asString()
                                            << (machineSerial.isMember("target") ? " " + machineSerial["target"].asString() : std::string())
                                            << (machineSerial["connected"].asBool() ? "" : " (not connected)") << ", " << machineSerial["baud"].asUInt()
                                            << " baud"
                                            << (machineSerial.isMember("peer_baud") ? " (module " + std::to_string(machineSerial["peer_baud"].asUInt()) + ")" : std::string())
                                            << ", RTS " << (machineSerial["rts"].asBool() ? "on" : "off") << ", in "
                                            << machineSerial["bytes_in"].asUInt64() << " / out " << machineSerial["bytes_out"].asUInt64() << " bytes, lost "
                                            << machineSerial["lost"].asUInt64();
                                    const Json::Value& ioEsp = value["atm2ioesp"];
                                    if (ioEsp["fitted"].asBool())
                                        out << "\n[com] ATM2IOESP at " << ioEsp["address"].asString() << ", " << ioEsp["peer"].asString()
                                            << (ioEsp.isMember("target") ? " " + ioEsp["target"].asString() : std::string())
                                            << (ioEsp["connected"].asBool() ? "" : " (not connected)") << ", " << ioEsp["baud"].asUInt()
                                            << " baud, rx " << ioEsp["rx_fifo"].asInt() << " / tx " << ioEsp["tx_fifo"].asInt() << " in FIFO, in "
                                            << ioEsp["bytes_in"].asUInt64() << " / out " << ioEsp["bytes_out"].asUInt64() << " bytes, overruns "
                                            << ioEsp["overruns"].asUInt64();
                                    const Json::Value& zifi = value["zifi"];
                                    if (zifi["fitted"].asBool())
                                        out << "\n[zifi] " << zifi["avr_firmware"].asString() << " API " << zifi["api"].asInt() << ", data register "
                                            << zifi["data_register"].asString() << ", ISR " << zifi["isr"].asString() << " IMR " << zifi["imr"].asString()
                                            << ", rings zifi " << zifi["zifi_rx"].asInt() << " in / " << zifi["zifi_tx"].asInt() << " out, rs232 "
                                            << zifi["rs232_rx"].asInt() << " / " << zifi["rs232_tx"].asInt() << "; line "
                                            << (zifi.isMember("peer") ? zifi["peer"].asString() : std::string("none"))
                                            << (zifi.isMember("target") ? " " + zifi["target"].asString() : std::string())
                                            << (zifi.isMember("esp") ? " [" + zifi["esp"]["firmware"].asString() +
                                                                           (zifi["esp"].isMember("native_session")
                                                                                ? ", " + zifi["esp"]["native_session"]["activity"].asString() +
                                                                                      (zifi["esp"]["native_session"]["last_error"].asString().empty()
                                                                                           ? std::string()
                                                                                           : ", last error \"" + zifi["esp"]["native_session"]["last_error"].asString() + "\"") +
                                                                                      (zifi["esp"]["native_session"]["file_bridge"]["ftp"]["running"].asBool()
                                                                                           ? ", FTP on " + zifi["esp"]["native_session"]["file_bridge"]["ftp"]["port"].asString() +
                                                                                                 " (host " + zifi["esp"]["native_session"]["file_bridge"]["ftp"]["host_port"].asString() +
                                                                                                 "), " + std::to_string(zifi["esp"]["native_session"]["file_bridge"]["ftp"]["sessions"].size()) +
                                                                                                 " session(s)"
                                                                                           : std::string()) +
                                                                                      (zifi["esp"]["native_session"]["file_bridge"]["wc_update"]["running"].asBool()
                                                                                           ? ", WC update: " + zifi["esp"]["native_session"]["file_bridge"]["wc_update"]["state"].asString()
                                                                                           : std::string())
                                                                                : std::string()) +
                                                                           "]"
                                                                     : std::string())
                                            << ", in " << zifi["bytes_in"].asUInt64() << " / out " << zifi["bytes_out"].asUInt64() << " bytes, dropped "
                                            << zifi["dropped"].asUInt64();
                                    // A UART line at a glance: its peer, and a Hayes modem's mode, call and lines
                                    auto uartLine = [](const Json::Value& ch, const std::string& name) {
                                        std::string line = "; " + name + " " + ch["base"].asString() + ", UART " +
                                                           std::to_string(ch["uart"]["baud"].asUInt64()) + " baud MCR " +
                                                           ch["uart"]["mcr"].asString() + ", " + ch["peer"]["kind"].asString();
                                        if (ch.isMember("modem"))
                                        {
                                            const Json::Value& m = ch["modem"];
                                            line += " " + m["mode"].asString() + " " + m["call"]["dialed"].asString() + ", DCD " +
                                                    (m["lines"]["dcd"].asBool() ? "on" : "off") +
                                                    (m["lines"]["ri"].asBool() ? ", RINGING" : "") + ", last " +
                                                    m["last_result"].asString();
                                        }
                                        else if (!ch["peer"]["target"].asString().empty())
                                            line += " " + ch["peer"]["target"].asString();
                                        return line;
                                    };
                                    for (const Json::Value& slot : value["slots"])
                                        out << "\n[network] " << slot["label"].asString() << ": " << slot["card"].asString()
                                            << (slot.isMember("chip") ? " " + slot["chip"].asString() + " at " + slot["base"].asString() +
                                                                            (slot.isMember("mac") ? ", MAC " + slot["mac"].asString() : std::string())
                                                                      : std::string())
                                            << (slot.isMember("esp")
                                                    ? ", IRQ " + std::to_string(slot["irq"].asInt()) + ", UART " + std::to_string(slot["uart"]["baud"].asUInt64()) +
                                                          " baud MCR " + slot["uart"]["mcr"].asString() + "; ESP " + slot["esp"]["firmware"].asString() + " " +
                                                          slot["esp"]["state"].asString() + ", Wi-Fi " + slot["esp"]["wifi"].asString() + " " +
                                                          slot["esp"]["ip"].asString() + ", " + std::to_string(slot["esp"]["at_session"]["links"].size()) +
                                                          " links, " + std::to_string(slot["esp"]["requests"].asUInt64()) + " AT requests"
                                                    : std::string())
                                            << (slot.isMember("id_port") ? "; " + slot["summary"].asString() : std::string())
                                            << (slot["card"].asString() == "modem" ? uartLine(slot, "line") : std::string())
                                            << (slot["card"].asString() == "dual16552"
                                                    ? uartLine(slot, "COM1") + uartLine(slot["channel_b"], "COM2")
                                                    : std::string());
                                    if (value.isMember("ethernet_gateway"))
                                    {
                                        const Json::Value& gw = value["ethernet_gateway"];
                                        out << "\n[network] ethernet gateway " << gw["router_ip"].asString() << ": "
                                            << gw["tcp"].size() << " TCP, " << gw["udp"].size() << " UDP flows, frames "
                                            << gw["counters"]["frames_from_cards"].asUInt64() << " from / "
                                            << gw["counters"]["frames_to_cards"].asUInt64() << " to the cards";
                                        for (const Json::Value& port : gw["ports"])
                                            out << "; " << port["port"].asString() << " lease " << port["dhcp_lease"].asString();
                                    }
                                    for (const Json::Value& note : value["not_fitted"])
                                        out << "\n[network] " << note.asString();
                                    const Json::Value& set = value["settings"];
                                    if (set.isObject())
                                        out << "\n[network] settings: card " << set["card"].asString() << ", com_port " << set["com_port"].asString()
                                            << ", zx_wifi " << set["zx_wifi"].asString() << ", esp_chip " << set["esp_chip"].asString()
                                            << (value["machine"]["serial_port"].asString() == "evo-avr" ? ", avr_firmware " + set["avr_firmware"].asString() : std::string())
                                            << (set.isMember("kbc_firmware") ? ", kbc_firmware " + set["kbc_firmware"].asString() : std::string())
                                            << (value["machine"]["zifi"].asBool() ? ", zifi " + set["zifi"].asString() : std::string());
                                }
                            }
                            else if (aspect == "isa")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[isa] " << value["description"].asString();
                                else
                                {
                                    out << "\n[isa] latch " << value["latch"]["value"].asString()
                                        << (value["window"]["mapped"].asBool() ? ", window 3 = slot " + std::to_string(value["window"]["slot"].asInt()) + " " + value["window"]["space"].asString() : std::string(", window 3 not mapped"));
                                    for (const Json::Value& slot : value["slots"])
                                        out << "; slot " << slot["slot"].asInt() << ": " << slot["card"].asString()
                                            << (slot.isMember("not_fitted") ? " (" + slot["configured"].asString() + " not fitted: " + slot["not_fitted"].asString() + ")" : std::string());
                                    // What each card uses and how the Z80 reaches it; conflicts; the access journal's size
                                    for (const Json::Value& slot : value["slots"])
                                    {
                                        if (!slot["enabled"].asBool())
                                            continue;
                                        out << "\n[isa] slot " << slot["slot"].asInt() << " " << slot["card"].asString() << ": I/O "
                                            << slot["resources"]["io"].asString() << ", memory " << slot["resources"]["memory"].asString()
                                            << ", IRQ " << slot["resources"]["irq"].asString() << " (" << slot["resources"]["irq_route"].asString() << ")";
                                        if (slot["z80_access"].isMember("io"))
                                            out << "\n[isa]   Z80: " << slot["z80_access"]["io"].asString();
                                        if (slot["resources"].isMember("id_port"))
                                            out << "\n[isa]   ID port " << slot["resources"]["id_port"]["io"].asString() << " ("
                                                << slot["resources"]["id_port"]["z80"].asString() << "): "
                                                << slot["resources"]["id_port"]["note"].asString();
                                        // The ZX-bus adapter: the card behind it, its ports and reset (ISA phase I2)
                                        if (slot.isMember("zx_bus"))
                                        {
                                            out << "\n[isa]   " << slot["summary_line"].asString();
                                            for (const Json::Value& card : slot["zx_bus"]["cards"])
                                                out << "\n[isa]   " << card["device"].asString() << ": status "
                                                    << card["status"].asString() << ", " << card["sound"].asString() << "; "
                                                    << card["machine_reset"].asString();
                                            if (slot["zx_bus"].isMember("empty"))
                                                out << "\n[isa]   ZX-bus empty: " << slot["zx_bus"]["empty"].asString();
                                        }
                                    }
                                    if (value.isMember("irq_summary"))
                                        out << "\n[isa] irq: " << value["irq_summary"].asString();
                                    for (const Json::Value& conflict : value["conflicts"])
                                        out << "\n[isa] conflict: " << (conflict.isString() ? conflict.asString() : conflict.toStyledString());
                                    out << "\n[isa] journal: " << value["journal_entries"].asUInt64() << " accesses (GET /state/isa/journal via invoke_api)";
                                }
                            }
                            else if (aspect == "monitor")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[monitor] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& host = value["host"];
                                    out << "\n[monitor] host CPU " << host["cpu_percent"].asDouble() << " %, RSS "
                                        << host["rss_bytes"].asUInt64() / (1024 * 1024) << " MB, threads "
                                        << host["threads"].asUInt() << "; clients ws " << value["clients"]["ws"]["connections"].asInt64()
                                        << ", rest requests " << value["clients"]["rest"]["requests"].asUInt64();
                                    // The host input devices (controllers.devices): what the topic pushes
                                    const Json::Value& devices = value["devices"];
                                    if (devices["available"].asBool())
                                    {
                                        out << "\n[monitor] host devices (revision " << devices["revision"].asUInt64()
                                            << "):";
                                        if (devices["devices"].empty())
                                            out << " none connected";
                                        for (const Json::Value& device : devices["devices"])
                                        {
                                            out << " " << device["name"].asString() << " (" << device["id"].asString()
                                                << ", battery " << device["battery"]["text"].asString();
                                            if (device.isMember("notice"))
                                                out << ", " << device["notice"].asString();
                                            out << ");";
                                        }
                                    }
                                    for (const Json::Value& instance : value["instances"])
                                    {
                                        const Json::Value& stats = instance["emulator.stats"];
                                        const Json::Value& bps = instance["debug.breakpoints"];
                                        out << "\n  " << instance["model"].asString() << " " << stats["state"].asString() << ", "
                                            << stats["fps"].asDouble() << " fps, speed " << stats["speed_percent"].asDouble()
                                            << " %, frame " << stats["frame_time_us"]["avg"].asDouble() << " us, CPU "
                                            << stats["cpu"]["mhz"].asDouble() << " MHz, " << stats["interrupts_per_frame"].asDouble()
                                            << " int/frame; breakpoints " << bps["total"].asUInt() << " (" << bps["active"].asUInt()
                                            << " active); media dirty " << (instance["media.slots"]["dirty"].asBool() ? "yes" : "no")
                                            << "; recording " << (instance["recording.state"]["recording"].asBool() ? "yes" : "no")
                                            << "; ttd " << instance["ttd.status"]["state"].asString();
                                        const Json::Value& game = instance["game.events"];
                                        if (game["available"].asBool())
                                        {
                                            out << "\n  game events (" << game["profile"].asString() << ", frame "
                                                << game["frame"].asUInt64() << "):";
                                            for (const std::string& name : game["events"].getMemberNames())
                                            {
                                                const Json::Value& event = game["events"][name];
                                                out << " " << name << " " << event["fires"].asUInt64();
                                                if (event["last_frame"].asUInt64() != 0)
                                                    out << " (last frame " << event["last_frame"].asUInt64() << ")";
                                                if (!event["value"].isNull())
                                                    out << " = " << event["value"].asInt64();
                                                out << ";";
                                            }
                                        }
                                    }
                                }
                            }
                            else if (aspect == "execution")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[execution] " << value["description"].asString();
                                else
                                {
                                    out << "\n[execution] " << value["phase"].asString() << ", intent "
                                        << value["intent"].asString() << " (set by "
                                        << value["intent_set_by"]["origin"].asString() << ": "
                                        << value["intent_reason"].asString() << "), "
                                        << (value["parked"].asBool() ? "parked" : "running");
                                    if (value["serving"].isObject())
                                        out << ", serving '" << value["serving"]["tag"].asString() << "' ("
                                            << value["serving"]["by"]["origin"].asString() << ")";
                                    out << ", queue " << value["queue"].size();
                                    if (value["claim"].isObject())
                                        out << ", claim held by " << value["claim"]["origin"].asString();
                                    if (value["driver_violations"].asUInt64() != 0)
                                        out << ", DRIVER VIOLATIONS " << value["driver_violations"].asUInt64();
                                }
                            }
                            else if (aspect == "devices")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[devices] " << value["description"].asString();
                                else
                                {
                                    out << "\n[devices] " << value["reports"].size() << " reports";
                                    for (const Json::Value& r : value["reports"])
                                    {
                                        out << "\n  " << r["id"].asString() << ": " << r["title"].asString();
                                        if (!r["summary"].asString().empty())
                                            out << " (" << r["summary"].asString() << ")";
                                        out << ", aspect " << r["mcp"].asString();
                                    }
                                }
                            }
                            else if (aspect == "rtc")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[rtc] " << value["description"].asString();
                                else
                                    out << "\n[rtc] " << value["chip"].asString() << ", " << value["time"]["text"].asString()
                                        << " (" << value["time_mode"].asString() << " time), " << value["cells"].asInt() << " cells";
                            }
                            else if (aspect == "profi")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[profi] " << value["description"].asString();
                                else
                                    out << "\n[profi] board " << value["board"].asString() << ", ExtPorts="
                                        << value["port_map"]["ext_ports"].asString() << ", extended map "
                                        << (value["port_map"]["extended_map"].asBool() ? "open" : "closed") << ", 8255 control #"
                                        << std::hex << value["ppi8255"]["control"].asInt() << std::dec;
                            }
                            else if (aspect == "next" || aspect == "next_regs" || aspect == "next_mmu" || aspect == "next_reg_journal" || aspect == "next_sd" || aspect == "next_divmmc" || aspect == "next_nmi" || aspect == "next_magic_port" || aspect == "next_audio" || aspect == "next_input" || aspect == "next_uart" ||
                                     aspect == "next_dma" || aspect == "next_video" || aspect == "next_palette" || aspect == "next_ports" ||
                                     aspect == "next_nextreg" || aspect == "next_copper" || aspect == "next_sprites" || aspect == "next_pixel")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else if (aspect == "next_dma")
                                {
                                    out << "\n[next_dma] " << value["mode"].asString() << " mode, " << (value["enabled"].asBool() ? "enabled" : "idle")
                                        << ", " << value["direction"].asString() << ", A " << value["a"]["address"].asString() << " ("
                                        << value["a"]["type"].asString() << ") B " << value["b"]["address"].asString() << " (" << value["b"]["type"].asString()
                                        << "), " << value["burst"].asString() << ", counter " << value["counter"].asInt() << "/" << value["block_length"].asInt()
                                        << ", status " << value["status"].asString();
                                    if (value.isMember("ddma"))
                                    {
                                        // zxnDDMA (core 3.03): the #DF flags that are on, the 22-bit working addresses, the 2D block, the SRAM range
                                        const Json::Value& d = value["ddma"];
                                        std::string flags;
                                        for (const char* f : {"physical", "two_d", "transparent", "fill", "layer2_xy", "hidden"})
                                            if (d[f].asBool())
                                                flags += (flags.empty() ? "" : "+") + std::string(f);
                                        out << "\n[next_dma] zxnDDMA " << (flags.empty() ? std::string("no flags") : flags) << ", src " << d["src"].asString()
                                            << " dst " << d["dst"].asString();
                                        if (d["two_d"].asBool())
                                            out << ", 2D " << d["row_length"].asInt() << "x" << d["rows"].asInt() << " at row " << d["row"].asInt()
                                                << " column " << d["column"].asInt() << ", strides " << d["stride_a"].asInt() << "/" << d["stride_b"].asInt();
                                        if (d["transparent"].asBool())
                                            out << ", transparent " << d["transparent_value"].asString();
                                        if (d["fill"].asBool())
                                            out << ", fill " << d["fill_value"].asString();
                                        if (d["layer2_xy"].asBool())
                                            out << ", Layer 2 X " << d["layer2"]["x"].asInt() << " Y " << d["layer2"]["y"].asInt();
                                        out << ", SRAM " << d["sram"]["range"].asString() << " (" << d["sram"]["board"].asString() << ")";
                                    }
                                }
                                else if (aspect == "next_video")
                                    out << "\n[next_video] order " << value["layer_order"]["name"].asString() << ", ULA " << value["ula"]["mode"].asString()
                                        << (value["ula"]["enabled"].asBool() ? "" : " (off)") << ", Layer 2 "
                                        << (value["layer2"]["enabled"].asBool() ? value["layer2"]["resolution"].asString() : std::string("off")) << ", tilemap "
                                        << (value["tilemap"]["enabled"].asBool() ? "on" : "off") << ", sprites " << (value["sprites"]["enabled"].asBool() ? "on" : "off")
                                        << ", raster vc " << value["raster"]["vc"].asInt() << " hc " << value["raster"]["hc"].asInt()
                                        << ", layer capture " << (value["layer_capture"]["enabled"].asBool() ? "on" : "OFF (POST /next/layer-capture {enabled:true})");
                                else if (aspect == "next_palette")
                                    out << "\n[next_palette] selected " << value["selected"]["name"].asString() << " index " << value["selected"]["index"].asInt() << ", "
                                        << value["palettes"].size() << " palette(s) listed";
                                else if (aspect == "next_ports")
                                {
                                    out << "\n[next_ports] enable word " << value["enable_word"]["value"].asString();
                                    if (value.isMember("describe"))
                                        out << ", " << value["describe"]["port"].asString() << " " << value["describe"]["access"].asString() << " -> "
                                            << value["describe"]["device"].asString() << (value["describe"]["enabled"].asBool() ? "" : " (DISABLED)");
                                }
                                else if (aspect == "next_copper")
                                    out << "\n[next_copper] " << value["control"]["name"].asString() << ", pc " << value["pc"].asInt() << ", address "
                                        << value["address"].asInt() << ", " << value["list_length"].asInt() << " word(s) in the list";
                                else if (aspect == "next_sprites")
                                    out << "\n[next_sprites] " << (value["enabled"].asBool() ? "on" : "off") << ", " << value["visible_count"].asInt()
                                        << " visible, " << value["sprites"].size() << " listed, pattern memory "
                                        << value["pattern_memory"]["non_zero_bytes"].asInt() << " non-zero byte(s)"
                                        << (value["flags"]["collision"].asBool() ? ", COLLISION" : "")
                                        << (value["flags"]["too_many"].asBool() ? ", TOO MANY" : "");
                                else if (aspect == "next_pixel")
                                {
                                    out << "\n[next_pixel] (" << value["pixel"]["x"].asInt() << "," << value["pixel"]["y"].asInt() << ") sub " << value["pixel"]["subpixel"].asInt()
                                        << ": " << value["winner"]["layer"].asString() << " " << value["colour"]["rgb"].asString() << ", layer order "
                                        << value["layer_order"].asString();
                                    for (const char* layer : {"ula", "layer2", "tilemap", "sprites"})
                                        out << "\n  " << layer << ": " << (value["layers"][layer]["opaque"].asBool() ? "painted " + value["layers"][layer]["rgb"].asString() : std::string("-"))
                                            << " - " << value["layers"][layer]["why"].asString();
                                }
                                else if (aspect == "next_nextreg")
                                {
                                    if (value.isMember("reg"))
                                        out << "\n[next_nextreg] NR" << value["reg"].asString() << " " << value["name"].asString() << " = "
                                            << value["value"].asString() << (value.isMember("decoded") ? " (" + value["decoded"].asString() + ")" : "");
                                    else
                                        out << "\n[next_nextreg] " << value["registers"].size() << " register(s)";
                                }
                                else if (aspect == "next")
                                    out << "\n[next] type " << value["machine"]["machine_type"].asInt() << " (" << value["machine"]["timing"].asString()
                                        << " timing), " << value["machine"]["cpu_clock_hz"].asDouble() / 1e6 << " MHz, "
                                        << (value["machine"]["config_mode"].asBool() ? "config mode" : "running") << ", interrupts "
                                        << value["interrupts"]["mode"].asString() << ", DivMMC " << (value["divmmc"]["mapped"].asBool() ? "mapped" : "out");
                                else if (aspect == "next_reg_journal")
                                {
                                    out << "\n[next_reg_journal] " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/reg-journal {enabled:true})")
                                        << ", " << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["source"].asString() << " NR" << e["reg"].asString() << " " << e["previous"].asString() << " -> "
                                            << e["value"].asString() << (e.isMember("decoded") ? "  (" + e["decoded"].asString() + ")" : "");
                                }
                                else if (aspect == "next_sd")
                                {
                                    out << "\n[next_sd]";
                                    for (const auto& card : value["cards"])
                                        out << " card" << card["card"].asInt() << ": "
                                            << (card["present"].asBool() ? card["type"].asString() + " " + card["state"].asString() : std::string("none"));
                                    out << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/sd-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " card"
                                            << e["card"].asInt() << " ";
                                        if (e["kind"].asString() == "command")
                                            out << e["command"].asString() << " " << e["argument"].asString() << " -> R1 " << e["r1"].asString();
                                        else
                                            out << e["kind"].asString() << " block " << e["block"].asUInt64();
                                    }
                                }
                                else if (aspect == "next_audio")
                                {
                                    const auto& cfg = value["config"];
                                    out << "\n[next_audio] " << cfg["chip_model"].asString() << " " << cfg["stereo_mode"].asString()
                                        << ", turbosound " << (cfg["turbosound"].asBool() ? "on" : "off") << ", DAC " << (cfg["dac"].asBool() ? "on" : "off")
                                        << ", selected chip " << value["selected_chip"].asInt();
                                    for (const auto& chip : value["chips"])
                                    {
                                        out << "\n  chip " << chip["index"].asInt() << (chip["selected"].asBool() ? "*" : "") << " pan " << chip["pan"].asString()
                                            << (chip["mono"].asBool() ? " mono" : "") << " tones";
                                        for (const auto& tone : chip["tone_periods"])
                                            out << " " << tone.asInt();
                                        out << " mixer " << chip["mixer"].asString() << " volumes";
                                        for (const auto& volume : chip["volumes"])
                                            out << " " << volume.asInt();
                                    }
                                    const auto& dac = value["dac"];
                                    out << "\n  DAC A " << dac["a"].asString() << " B " << dac["b"].asString() << " C " << dac["c"].asString() << " D "
                                        << dac["d"].asString() << " (left " << dac["left_sum"].asInt() << ", right " << dac["right_sum"].asInt() << ")";
                                }
                                else if (aspect == "next_uart")
                                {
                                    out << "\n[next_uart] selected " << value["selected_name"].asString() << (value["ports"]["enabled"].asBool() ? "" : " (ports off: NR #83 bit 4)");
                                    for (const auto& c : value["channels"])
                                    {
                                        const auto& rx = c["rx"];
                                        const auto& tx = c["tx"];
                                        const auto& peer = c["peer"];
                                        out << "\n  " << c["name"].asString() << ": " << c["baud"].asInt() << " baud " << c["frame"]["data_bits"].asInt()
                                            << c["frame"]["parity"].asString() << c["frame"]["stop_bits"].asInt() << (c["frame"]["hardware_flow"].asBool() ? " flow" : "")
                                            << ", status " << c["status"]["value"].asString() << ", rx " << rx["count"].asInt() << "/" << rx["capacity"].asInt()
                                            << ", tx " << tx["count"].asInt() << "/" << tx["capacity"].asInt() << (tx["busy"].asBool() ? " busy" : "")
                                            << ", sent " << c["bytes"]["sent"].asInt64() << " received " << c["bytes"]["received"].asInt64() << " lost "
                                            << c["bytes"]["lost"].asInt64() << ", peer " << (peer["attached"].asBool() ? peer["kind"].asString() : std::string("none"));
                                    }
                                }
                                else if (aspect == "next_input")
                                {
                                    const auto& modes = value["joystick_modes"];
                                    const auto& k = value["kempston_1f"];
                                    out << "\n[next_input] left " << modes["left"]["name"].asString() << " (" << modes["left"]["port"].asString() << "), right "
                                        << modes["right"]["name"].asString() << " (" << modes["right"]["port"].asString() << "); NR #05 " << modes["nr_05"].asString()
                                        << "; I/O mode " << (value["io_mode"]["enabled"].asBool() ? value["io_mode"]["mode"].asString() : std::string("off"))
                                        << "; port #1F " << k["value"].asString() << (k["selected_by_nr_05"].asBool() ? "" : " (not selected by NR #05)")
                                        << "; #1F " << (value["kempston_1f"]["answers_here"].asBool() ? "answers" : "idle") << ", #37 " << (value["kempston_37"]["answers_here"].asBool() ? "answers" : "idle") << "; extended keys " << (value["extended_keys"]["pressed"].empty() ? std::string("none") : [&] {
                                               std::string held;
                                               for (const auto& k : value["extended_keys"]["pressed"])
                                                   held += (held.empty() ? "" : ",") + k.asString();
                                               return held;
                                           }())
                                        << "; pad extras NR #B2 " << value["md_pad_extra"]["nr_b2"].asString();
                                }
                                else if (aspect == "next_magic_port")
                                {
                                    out << "\n[next_magic_port] " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/magic-port {enabled:true, port:N})") << ", port "
                                        << value["port"].asString() << ", mode " << value["mode"].asString() << ", " << value["bytes"].asUInt64() << " bytes";
                                    for (const auto& item : value["items"])
                                        out << "\n  #" << item["seq"].asUInt64() << " f" << item["frame"].asUInt64() << " pc " << item["pc"].asString() << " "
                                            << item["text"].asString();
                                    if (value.isMember("partial") && !value["partial"].asString().empty())
                                        out << "\n  (not ended) " << value["partial"].asString();
                                }
                                else if (aspect == "next_nmi")
                                {
                                    const auto& mf = value["multiface"];
                                    out << "\n[next_nmi] NMI in service: " << (value["in_service"]["any"].asBool() ? "yes" : "no") << "; sources:";
                                    for (const auto& src : value["sources"])
                                        out << " " << src["name"].asString() << (src["modelled"].asBool() ? (src["would_fire"].asBool() ? " ready" : " blocked (" + src["blocked_by"].asString() + ")") : " (not modelled)");
                                    out << "; multiface " << (mf["enabled"].asBool() ? "on" : "off") << " " << mf["type_name"].asString() << ", memory "
                                        << (mf["memory_in"].asBool() ? "in" : "out") << (mf["nmi_active"].asBool() ? ", NMI session open" : "")
                                        << "; reset " << value["reset"]["last"].asString() << "; interrupts " << value["interrupts"]["mode"].asString()
                                        << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/nmi-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["kind"].asString() << " " << e["source"].asString();
                                        if (e.isMember("vector"))
                                            out << " vector " << e["vector"].asString();
                                        if (e.isMember("accepted"))
                                            out << (e["accepted"].asBool() ? " accepted" : " REFUSED: " + e["reason"].asString());
                                        if (e.isMember("reset_last"))
                                            out << " (" << e["reset_last"].asString() << ")";
                                    }
                                }
                                else if (aspect == "next_divmmc")
                                {
                                    const auto& st = value["state"];
                                    out << "\n[next_divmmc] " << (st["mapped"].asBool() ? "in" : "out") << ", automap latch "
                                        << (st["automap_latch"].asBool() ? "set" : "clear") << ", #E3 " << st["control"].asString()
                                        << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/divmmc-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["kind"].asString();
                                        if (e.isMember("address"))
                                            out << " " << e["address"].asString();
                                        if (e["kind"].asString() == "esx_call")
                                            out << " " << (e.isMember("name") ? e["name"].asString() : e["call"].asString())
                                                << " (return " << e["return_address"].asString() << ", A,F " << e["af"].asString() << ", BC "
                                                << e["bc"].asString() << ", DE " << e["de"].asString() << ", HL " << e["hl"].asString() << ")"
                                                << (e["basic_rom"].asBool() ? " BASIC ROM: error report" : "");
                                    }
                                }
                                else if (aspect == "next_mmu")
                                {
                                    out << "\n[next_mmu]";
                                    for (const auto& slot : value["slots"])
                                        out << " " << slot["mmu"].asString() << ":" << slot["kind"].asString();
                                }
                                else
                                    out << "\n[next_regs] " << value["registers"].size() << " registers";
                            }
                            else if (aspect == "tsconf_tsu")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[tsconf_tsu] " << value["description"].asString();
                                else
                                    out << "\n[tsconf_tsu] t_config " << value["t_config"].asInt() << ", " << value["active_sprites"].asInt()
                                        << " active sprites, sprite page " << value["sprite_page"].asInt() << ", tilemap page "
                                        << value["tilemap_page"].asInt();
                            }
                            else if (aspect == "sprinter")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter] PLD " << value["pld"]["state"].asString() << " (" << value["pld"]["module"].asString()
                                        << "), map " << value["decoder"]["map"].asInt() << ", DOS " << (value["decoder"]["dos"].asBool() ? "on" : "off")
                                        << ", " << value["clock"]["mhz"].asString() << " MHz, " << value["frame"]["lines"].asInt() << " lines, "
                                        << value["video"]["picture_mode"].asString();
                                    for (const Json::Value& window : value["windows"])
                                        out << "\n  window " << window["window"].asInt() << ": " << window["kind"].asString() << " "
                                            << window["page_hex"].asString();
                                    const Json::Value& accel = value["accelerator"];
                                    if (accel["available"].asBool())
                                        out << "\n  accelerator " << (accel["enabled"].asBool() ? "enabled" : "disabled") << ", mode "
                                            << accel["mode_name"].asString() << ", length " << accel["length"].asUInt() << ", "
                                            << accel["function"].asString() << (accel["blocked"].asBool() ? ", blocked by INT" : "")
                                            << ", " << accel["operations"].asUInt64() << " operations";
                                    const Json::Value& cbl = value["sound"]["covox_blaster"];
                                    if (cbl.isObject())
                                    {
                                        out << "\n  sound: " << (cbl["mode"].asString() == "covox-blaster" ? "CBL" : "Covox");
                                        if (cbl["mode"].asString() == "covox-blaster")
                                            out << " " << cbl["bits"].asInt() << "-bit " << (cbl["stereo"].asBool() ? "stereo" : "mono") << " "
                                                << cbl["rate_hz"].asDouble() << " Hz, ring play " << cbl["play_index"].asString() << " / write "
                                                << cbl["write_index"].asString() << (cbl["int_pending"].asBool() ? ", INT pending" : "");
                                        out << ", DAC " << cbl["dac_left"].asString() << " / " << cbl["dac_right"].asString() << ", AY "
                                            << value["sound"]["ay"]["stereo"].asString();
                                    }
                                    const Json::Value& waits = value["clock"]["waits"];
                                    if (waits["active"].asBool())
                                        out << "\n  21 MHz waits on main RAM windows";
                                    if (value["clock"]["original_waits"]["active"].asBool())
                                        out << "\n  original waits (ALL_MODE bit 2 = 0): screen memory waits on the 4-T CT5 period";
                                    if (value["tape"]["time_base"].asString() == "base_clock")
                                        out << "\n  tape in real time (load in a 3.5 MHz mode)";
                                }
                            }
                            else if (aspect == "audio_mixer")
                            {
                                out << "\n[audio_mixer] master " << (value["master"]["muted"].asBool() ? "muted" : "on");
                                for (const Json::Value& d : value["devices"])
                                    out << "\n  " << d["source"].asString() << " (" << d["name"].asString() << "): "
                                        << (d["muted"].asBool() ? "muted" : "on") << (d["solo"].asBool() ? ", solo" : "") << ", volume "
                                        << d["volume"].asDouble() << ", peak " << d["peak"].asDouble() << (d["active"].asBool() ? ", active" : "");
                            }
                            else if (aspect == "video_changes")
                            {
                                out << "\n[video_changes]" << (value["running"].asBool() ? " (running: the last completed frame)" : "");
                                for (const Json::Value& frame : value["frames"])
                                {
                                    const Json::Value& tables = frame["tables"];
                                    out << "\n  frame " << frame["frame"].asUInt64() << (frame["current"].asBool() ? " (current)" : "") << ": "
                                        << frame["writes"].size() << " latch changes" << (frame["partial"].asBool() ? " (log full)" : "")
                                        << ", palette writes " << tables["palette"]["count"].asUInt() << ", mode table writes "
                                        << tables["mode_table"]["count"].asUInt();
                                    Json::ArrayIndex shown = 0;
                                    for (const Json::Value& w : frame["writes"])
                                    {
                                        if (++shown > 24)
                                        {
                                            out << "\n    ... (" << frame["writes"].size() << " in the JSON)";
                                            break;
                                        }
                                        out << "\n    T " << w["t"].asUInt() << " (line " << w["line"].asUInt() << ", T " << w["t_in_line"].asUInt()
                                            << ") PC " << w["pc"].asString() << ":";
                                        for (const std::string& key : w["changes"].getMemberNames())
                                            out << " " << key << " " << w["changes"][key].asString();
                                    }
                                }
                            }
                            else if (aspect == "memory_region")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[memory_region] " << value["description"].asString();
                                else
                                {
                                    out << "\n[memory_region] " << value["region"].asString() << " " << value["offset"].asString() << ", "
                                        << value["length"].asUInt() << " bytes";
                                    const std::string hex = value["hex"].asString();
                                    unsigned base = 0;
                                    try { base = static_cast<unsigned>(std::stoul(value["offset"].asString(), nullptr, 16)); } catch (...) {}
                                    for (size_t i = 0; i < hex.size() && i < 512; i += 32)
                                    {
                                        char at[16];
                                        std::snprintf(at, sizeof at, "%05X:", static_cast<unsigned>(base + i / 2));
                                        out << "\n  " << at;
                                        for (size_t j = i; j < i + 32 && j + 1 < hex.size(); j += 2)
                                            out << " " << hex.substr(j, 2);
                                    }
                                    if (hex.size() > 512)
                                        out << "\n  ... (" << hex.size() / 2 << " bytes in the JSON)";
                                }
                            }
                            else if (aspect == "sprinter_video")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_video] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_video] page " << value["mode_page"].asInt() << (value["displayed"].asBool() ? "" : " (not displayed)")
                                        << ", RGMOD " << value["rgmod"].asString() << ", HOLD " << value["hold"]["value"].asString() << ", "
                                        << value["frame"]["lines"].asInt() << " lines, PORT_Y " << value["port_y"].asString() << ", palettes";
                                    for (const Json::Value& k : value["palettes_used"])
                                        out << " " << k.asInt();
                                    out << "\n  " << value["legend"].asString();
                                    for (const Json::Value& line : value["map"])
                                        out << "\n  " << line.asString();
                                }
                            }
                            else if (aspect == "sprinter_palette")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_palette] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_palette] " << value["selection"].asString() << " (R G B per pen)";
                                    for (const Json::Value& p : value["palettes"])
                                        out << "\n  " << p["k"].asInt() << " " << p["role"].asString() << ": "
                                            << p["rgb_row"].asString().substr(0, 16 * 7 - 1) << " ...";
                                }
                            }
                            else if (aspect == "sprinter_bios")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_bios] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_bios] loaded " << value["loaded"].asString() << ", configured "
                                        << value["rom_file"].asString() << (value["reload_pending"].asBool() ? " (loads at the next reset)" : "")
                                        << ", fast_start " << (value["options"]["fast_start"].asBool() ? "on" : "off")
                                        << ", accel_int_suspend " << (value["options"]["accel_int_suspend"].asBool() ? "on" : "off");
                                    for (const Json::Value& image : value["images"])
                                        out << "\n  " << image["alias"].asString() << " " << image["file"].asString()
                                            << (image["present"].asBool() ? "" : " (not installed)") << (image["loaded"].asBool() ? " [loaded]" : "");
                                    for (const Json::Value& issue : value["known_issues"])
                                        out << "\n  KNOWN ISSUE: " << issue.asString();
                                }
                            }
                            else if (aspect == "sprinter_zx_mode")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_zx_mode] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& best = value["config"]["best_match"];
                                    out << "\n[sprinter_zx_mode] " << value["summary"].asString() << "; best match "
                                        << best["file"].asString() << " (" << best["name"].asString() << ", " << best["launcher"].asString()
                                        << "), confidence " << best["confidence"].asString() << ": " << best["explanation"].asString();
                                    out << "\n  options " << value["config"]["option_line"].asString() << ", CNF "
                                        << value["config"]["cnf"].asString() << ", ALL_MODE " << value["config"]["all_mode"].asString();
                                    out << "\n  clock " << value["clock"]["why"].asString();
                                    out << "\n  frame " << value["frame"]["lines"].asInt() << " lines, INT "
                                        << value["frame"]["int"]["kind"].asString() << " line " << value["frame"]["int"]["line"].asInt()
                                        << " T " << value["frame"]["int"]["t_in_line"].asInt() << "; ROMs " << value["rom"]["set_name"].asString();
                                    if (value["launcher"]["mode_text_found"].asBool())
                                        out << "\n  launcher RAM: \"" << value["launcher"]["mode_name"].asString() << "\" "
                                            << value["launcher"]["option_line"].asString();
                                    for (const Json::Value& row : value["ports"]["rows"])
                                        out << "\n  OUT " << row["port"].asString() << " -> " << row["tr_dos_off"]["out"]["code"].asString() << " "
                                            << row["tr_dos_off"]["out"]["name"].asString() << ": " << row["tr_dos_off"]["out"]["effect"].asString();
                                }
                            }
                            else if (aspect == "sprinter_pld_journal")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_pld_journal] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_pld_journal] source " << value["source"].asString() << ", "
                                        << value["events"].size() << " event(s)";
                                    if (value.isMember("error"))
                                        out << ": " << value["error"].asString();
                                    for (const Json::Value& e : value["events"])
                                        out << "\n  frame " << e["frame"].asUInt64() << " T " << e["t"].asUInt() << " PC " << e["pc"].asString()
                                            << " " << e["kind"].asString() << ": " << e["text"].asString();
                                }
                            }
                            else if (aspect == "sprinter_sound_ring")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_sound_ring] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_sound_ring] " << value["mode"].asString() << ", play " << value["play_index"].asString()
                                        << ", write " << value["write_index"].asString();
                                    for (const Json::Value& row : value["rows"])
                                        out << "\n  " << row.asString();
                                }
                            }
                            else if (aspect == "sprinter_text")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_text] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_text] " << value["text_squares"].asInt() << " text squares, mode page "
                                        << value["mode_page"].asInt();
                                    for (const Json::Value& line : value["lines"])
                                        if (!line["text"].asString().empty())
                                            out << "\n  " << line["text"].asString();
                                }
                            }
                            else if (aspect == "sprinter_ports")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_ports] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_ports] map " << value["map"].asInt() << ", DOS " << (value["dos"].asBool() ? "on" : "off")
                                        << ", PN5 " << (value["pn5"].asBool() ? 1 : 0) << ": " << value["rows"].size() << " rows";
                                    for (const Json::Value& row : value["rows"])
                                        out << "\n  " << row["code"].asString() << " " << row["direction"].asString() << " " << row["pattern"].asString()
                                            << "  " << row["name"].asString();
                                }
                            }
                            else if (aspect == "tsconf")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[tsconf] " << value["description"].asString();
                                else
                                    out << "\n[tsconf] " << value["video"]["mode"].asString() << " " << value["video"]["geometry"].asString()
                                        << ", page " << value["video"]["v_page"].asInt() << ", " << value["cpu_clock"].asString()
                                        << ", DMA " << (value["dma"]["busy"].asBool() ? value["dma"]["task"].asString() : std::string("idle"))
                                        << ", sprites " << value["video"]["tsu"]["active_sprites"].asInt();
                            }
                            else if (aspect == "cdaudio")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[cdaudio] " << (value.isMember("reason") ? value["reason"] : value["description"]).asString();
                                else
                                {
                                    for (const Json::Value& drive : value["drives"])
                                    {
                                        const Json::Value& audio = drive["audio"];
                                        out << "\n[cdaudio] " << drive["slot"].asString() << ": ";
                                        if (drive["disc"].isObject())
                                        {
                                            out << drive["disc"]["format"].asString() << " tracks " << drive["disc"]["first_track"].asInt() << "-"
                                                << drive["disc"]["last_track"].asInt();
                                            if (drive["disc"]["sessions"].asInt() > 1)
                                                out << " in " << drive["disc"]["sessions"].asInt() << " sessions";
                                            out << ", ";
                                        }
                                        else
                                            out << "no disc, ";
                                        out << audio["status"].asString() << " at " << audio["msf"].asString();
                                        if (audio.isMember("track"))
                                            out << " (track " << audio["track"].asInt() << " index " << audio["index"].asInt() << ", "
                                                << audio["relative_msf"].asString() << ")";
                                        out << ", volume L" << drive["drive_volume"]["left"].asInt() << " R" << drive["drive_volume"]["right"].asInt();
                                    }
                                }
                            }
                            else if (aspect == "ide")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[ide] " << value["description"].asString();
                                else
                                {
                                    out << "\n[ide] " << value["scheme"].asString() << ", selected ";
                                    if (value.isMember("selected_channel"))
                                        out << value["selected_channel"].asString() << " ";
                                    out << value["selected"].asString();
                                    if (value["adapter"].isMember("data_latch"))
                                        out << ", data latch #" << std::hex << value["adapter"]["data_latch"].asUInt() << std::dec;
                                    for (const Json::Value& unit : value["units"])
                                    {
                                        out << "\n  " << unit["slot"].asString() << " (" << unit["kind"].asString() << "): ";
                                        if (unit["medium"].isObject())
                                            out << unit["medium"]["description"].asString();
                                        else
                                            out << "no medium";
                                        out << ", status #" << std::hex << unit["task_file"]["status"].asUInt() << std::dec
                                            << ", last " << unit["command"]["name"].asString();
                                    }
                                }
                            }
                            else if (aspect == "fdc")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[fdc] " << value["description"].asString();
                                else if (value.isMember("ram_disk"))
                                {
                                    // Pentagon 2.666 LE: the FPGA's WD1793 imitation on the RAM disk (no floppy controller)
                                    const Json::Value& regs = value["registers"];
                                    const Json::Value& sys = value["system_register"];
                                    char line[256];
                                    snprintf(line, sizeof(line),
                                             ": phase %s, command #%02X, status #%02X track %u sector %u data #%02X%s%s, "
                                             "system_register #%02X (drive %u side %u%s), head cylinder %u, ram_disk pages #%02X-#%02X",
                                             value["phase"].asCString(), regs["command"].asUInt(), regs["status"].asUInt(),
                                             regs["track"].asUInt(), regs["sector"].asUInt(), regs["data"].asUInt(),
                                             value["signals"]["intrq"].asBool() ? ", INTRQ" : "",
                                             value["signals"]["drq"].asBool() ? ", DRQ" : "", sys["value"].asUInt(),
                                             sys["drive"].asUInt(), sys["side"].asUInt(), sys["reset_held"].asBool() ? ", reset held" : "",
                                             value["head_cylinder"].asUInt(), value["ram_disk"]["first_page"].asUInt(),
                                             value["ram_disk"]["last_page"].asUInt());
                                    out << "\n[fdc] " << value["controller"].asString() << line;
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  " << drives[i]["letter"].asString() << ": " << drives[i]["path"].asString()
                                                << " track " << drives[i]["track"].asInt()
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                }
                                else if (value.isMember("phase"))
                                {
                                    // +3 uPD765A
                                    const Json::Value& cmd = value["command"];
                                    out << "\n[fdc] " << value["controller"].asString() << ": " << value["phase"].asString()
                                        << " phase, last " << cmd["name"].asString();
                                    if (cmd.isMember("r"))
                                        out << " C" << cmd["c"].asInt() << " H" << cmd["h"].asInt() << " R" << cmd["r"].asInt()
                                            << " N" << cmd["n"].asInt();
                                    out << ", MSR " << value["main_status"]["value"].asUInt() << ", ST0 "
                                        << value["status"]["st0"].asUInt() << " (" << value["status"]["interrupt_code"].asString()
                                        << ")" << (value["motor_on"].asBool() ? ", motor on" : ", motor off");
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  " << drives[i]["letter"].asString() << ": " << drives[i]["path"].asString()
                                                << " track " << drives[i]["track"].asInt()
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                }
                                else
                                {
                                    out << "\n[fdc] ";
                                    // The controller when the report names it (a card: "WD1772 (MGT +D)")
                                    if (value.isMember("controller"))
                                        out << value["controller"].asString() << ": ";
                                    out << value["fsm_state"].asString() << ", last " << value["last_command"].asString()
                                        << ", status " << value["registers"]["status"].asUInt() << " track " << value["registers"]["track"].asUInt()
                                        << " sector " << value["registers"]["sector"].asUInt() << ", drive ";
                                    // -1: no drive on the select lines (the MGT +D after a reset); asUInt would throw
                                    if (value["selected_drive"].asInt() < 0)
                                        out << "none";
                                    else
                                        out << value["selected_drive"].asInt();
                                    out << " side " << value["side"].asUInt() << ", " << value["density"].asString();
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  "
                                                << (drives[i].isMember("letter") ? drives[i]["letter"].asString()
                                                                                 : drives[i]["media_slot"].asString())
                                                << ":" << (drives[i].isMember("path") ? " " + drives[i]["path"].asString() : std::string())
                                                << " track " << drives[i]["track"].asInt() << (drives[i]["motor_on"].asBool() ? " motor on" : "")
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                    // The MGT +D disk autostart: its plan and BASIC, the stage, the steps done with their frames
                                    if (value.isMember("autostart"))
                                    {
                                        const Json::Value& a = value["autostart"];
                                        out << "\n  autostart " << a["plan"].asString();
                                        if (!a["basic"].asString().empty())
                                            out << ", " << a["basic"].asString() << " BASIC";
                                        out << ", " << a["command"].asString();
                                        if (a["active"].asBool())
                                            out << ", running (stage " << a["stage"].asString() << ")";
                                        else if (a["finished"].asBool())
                                            out << (a["ok"].asBool() ? ", done" : ", failed");
                                        if (!a["message"].asString().empty())
                                            out << ": " << a["message"].asString();
                                        const Json::Value& steps = a["steps"];
                                        for (Json::ArrayIndex i = 0; i < steps.size(); ++i)
                                            out << (i == 0 ? "; steps " : ", ") << steps[i]["step"].asString() << " @"
                                                << steps[i]["frame"].asInt64();
                                    }
                                    // The last commands of the history (the report keeps up to 64)
                                    const Json::Value& history = value["history"];
                                    if (history.isArray() && !history.empty())
                                    {
                                        out << "\n  commands " << value["history_state"]["written"].asInt64() << " ("
                                            << value["history_state"]["mode"].asString() << "), the last:";
                                        const Json::ArrayIndex first = history.size() > 8 ? history.size() - 8 : 0;
                                        for (Json::ArrayIndex i = first; i < history.size(); ++i)
                                        {
                                            const Json::Value& h = history[i];
                                            char line[96];
                                            snprintf(line, sizeof(line), "\n    #%02X %s T%u S%u drive %u side %u pc #%04X ",
                                                     h["command"].asUInt(), h["name"].asCString(), h["track"].asUInt(),
                                                     h["sector"].asUInt(), h["drive"].asUInt(), h["side"].asUInt(), h["pc"].asUInt());
                                            out << line;
                                            if (h["done"].asBool())
                                                out << "status " << h["status"].asUInt() << " in " << h["duration"].asInt64() << " T";
                                            else
                                                out << "not done";
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_ay")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_ay] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_ay] " << value["description"].asString();
                                    const Json::Value& chips = value["chip_details"];
                                    for (Json::ArrayIndex i = 0; i < chips.size(); ++i)
                                    {
                                        const Json::Value& ch = chips[i]["channels"];
                                        out << "\n  chip " << i << ":";
                                        for (Json::ArrayIndex c = 0; c < ch.size(); ++c)
                                            out << " " << ch[c]["name"].asString() << "=" << ch[c]["volume"].asUInt()
                                                << (ch[c]["tone_enabled"].asBool() ? "T" : "") << (ch[c]["noise_enabled"].asBool() ? "N" : "")
                                                << (ch[c]["envelope_enabled"].asBool() ? "E" : "") << "@" << int(ch[c]["frequency_hz"].asDouble()) << "Hz";
                                        // The register file R0..R15 (keys are " R0 - Channel A - fine tune" ..., in order)
                                        const Json::Value& regs = chips[i]["registers"];
                                        if (regs.isObject() && !regs.empty())
                                        {
                                            out << "\n    R0-R15 hex:";
                                            std::vector<std::string> names = regs.getMemberNames();
                                            std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
                                                return std::stoi(a.substr(a.find('R') + 1)) < std::stoi(b.substr(b.find('R') + 1));
                                            });
                                            for (const std::string& n : names)
                                            {
                                                char cell[4];
                                                std::snprintf(cell, sizeof(cell), "%02X", regs[n].asUInt() & 0xFFu);
                                                out << " " << cell;
                                            }
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_gs")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_gs] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_gs] " << value["device"].asString()
                                        << ", page " << value["page"].asUInt() << ", ram " << value["ram_kb"].asUInt() << " KB"
                                        << (value["rom_loaded"].asBool() ? ", rom ok" : ", rom missing")
                                        << (!value["firmware_profile"].isObject() ? std::string()
                                            : value["firmware_profile"]["known"].asBool()
                                                ? ", firmware " + value["firmware_profile"]["title"].asString()
                                                : ", unknown firmware " + value["firmware_profile"]["sha256"].asString().substr(0, 16) + "…, no symbols")
                                        << (value["command_pending"].asBool() ? ", cmd pending" : "")
                                        << (value["data_pending"].asBool() ? ", data pending" : "");
                                    if (value["protocol"].isObject())
                                        out << "\n  protocol: " << value["protocol"]["text"].asString()
                                            << (value["protocol"].isMember("device")
                                                    ? " (device_history config " + value["protocol"]["device"].asString() + ")"
                                                    : std::string());
                                    if (value["last_send"].isObject())
                                        out << "\n  last send " << value["last_send"]["id"].asUInt() << ": "
                                            << value["last_send"]["text"].asString();
                                    const Json::Value& gsChannels = value["channels"];
                                    for (Json::ArrayIndex i = 0; i < gsChannels.size(); ++i)
                                        out << "\n  ch" << i << ": sample " << gsChannels[i]["sample"].asUInt()
                                            << " vol " << gsChannels[i]["volume"].asUInt();
                                    // The lightweight player (no CPU): its interpreter and player, read-only
                                    if (value["interpreter"].isObject())
                                    {
                                        const Json::Value& in = value["interpreter"];
                                        char command[8];
                                        std::snprintf(command, sizeof(command), "#%02X", in["command"].asUInt() & 0xFF);
                                        out << "\n  interpreter: " << in["text"].asString() << " (state "
                                            << in["state"].asString() << ", last command " << command
                                            << (in.isMember("command_name") ? " " + in["command_name"].asString() : std::string())
                                            << ", params " << in["params_queued"].asUInt() << ", replies "
                                            << in["replies_queued"].asUInt() << ")";
                                    }
                                    if (value["player"].isObject())
                                    {
                                        const Json::Value& pl = value["player"];
                                        out << "\n  player: " << pl["state"].asString();
                                        if (pl["loaded"].asBool())
                                        {
                                            out << " '" << pl["modules"][0]["name"].asString() << "', pos "
                                                << pl["position"].asUInt() << "/" << pl["song_length"].asUInt() << " pattern "
                                                << pl["pattern"].asUInt() << " row " << pl["row"].asUInt() << " tick "
                                                << pl["tick"].asUInt() << ", speed " << pl["speed"].asUInt() << ", "
                                                << pl["bpm"].asUInt() << " BPM, " << pl["samples"].size() << " sample(s)";
                                            for (const Json::Value& c : pl["channels"])
                                                out << "\n    voice" << c["channel"].asUInt() << ": sample " << c["sample"].asUInt()
                                                    << " vol " << c["volume"].asUInt() << " period " << c["period"].asUInt()
                                                    << (c["note"].asString().empty() ? std::string() : " " + c["note"].asString());
                                        }
                                        out << "; FX " << pl["fx"]["count"].asUInt() << " counted, none stored";
                                    }
                                }
                            }
                            else if (aspect == "boards")
                            {
                                out << "\n[boards]";
                                for (const Json::Value& b : value["boards"])
                                {
                                    out << "\n  " << b["id"].asString() << " - " << b["title"].asString() << " (cpu "
                                        << b["cpu"].asString() << (b["available"].asBool() ? "" : ", not available") << ")";
                                    if (b["source"].asString() == "catalog" && !b["device"].asString().empty())
                                        out << ": " << b["device"].asString();
                                    for (const Json::Value& a : b["actions"])
                                        out << (&a == &b["actions"][0] ? "; actions:" : ",") << " " << a["id"].asString()
                                            << (a.isMember("param") ? " <" + a["param"].asString() + ">" : std::string());
                                }
                                if (value["boards"].empty())
                                    out << value.get("description", " none (no device publishes a board on this machine)").asString();
                            }
                            else if (aspect == "audio_gs_stats" || aspect.rfind("audio_gs_stats.", 0) == 0 ||
                                     aspect == "audio_gs_firmware" || aspect.rfind("audio_gs_firmware.", 0) == 0 ||
                                     aspect == "audio_gs_firmware_profiles" || aspect == "audio_gs_zxdma" ||
                                     aspect == "audio_gs_profile" || aspect == "audio_gs_events")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else
                                    out << "\n[" << aspect << "] " << value.get("text", "").asString();
                            }
                            else if (aspect.rfind("board.", 0) == 0)
                            {
                                if (value.isMember("available") && !value["available"].asBool() && !value.isMember("columns"))
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else
                                    out << "\n[" << aspect << "] " << BoardText(value);
                            }
                            else if (aspect == "audio_moonsound" || aspect == "audio_opl4_fm" || aspect == "audio_opl4_pcm")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else if (aspect == "audio_moonsound")
                                {
                                    out << "\n[audio_moonsound] NEW " << (value["new_mode"].asBool() ? "on" : "off") << ", NEW2 "
                                        << (value["new2_mode"].asBool() ? "on" : "off") << ", FM keyed "
                                        << value["fm_keyed_channels"].size() << ", PCM keyed " << value["pcm_keyed_slots"].size()
                                        << ", wave RAM " << value["wave_memory"]["ram_bytes"].asUInt64() / 1024 << " KB";
                                }
                                else if (aspect == "audio_opl4_fm")
                                {
                                    unsigned keyed = 0;
                                    for (const Json::Value& ch : value["channels"])
                                        keyed += ch["key_on"].asBool() ? 1u : 0u;
                                    out << "\n[audio_opl4_fm] " << value["channels"].size() << " channel(s), keyed " << keyed
                                        << ", NEW " << (value["new_mode"].asBool() ? "on" : "off") << ", rhythm "
                                        << (value["rhythm"].asBool() ? "on" : "off") << ", 4-op connections "
                                        << value["four_op_connections"].asUInt() << ", status " << value["status"].asUInt();
                                    for (const Json::Value& ch : value["channels"])
                                        if (ch["key_on"].asBool())
                                            out << "\n  ch" << ch["channel"].asUInt() << ": " << ch["frequency_hz"].asDouble()
                                                << " Hz (fnum " << ch["fnum"].asUInt() << ", block " << ch["block"].asUInt() << ")";
                                }
                                else
                                {
                                    unsigned keyed = 0;
                                    for (const Json::Value& slot : value["slots"])
                                        keyed += slot["key_on"].asBool() ? 1u : 0u;
                                    out << "\n[audio_opl4_pcm] " << value["slots"].size() << " slot(s), keyed " << keyed << ", wave "
                                        << (value["wave_enabled"].asBool() ? "enabled" : "disabled") << ", memory address "
                                        << value["memory_address"].asUInt();
                                    for (const Json::Value& slot : value["slots"])
                                        if (slot["key_on"].asBool())
                                            out << "\n  slot" << slot["slot"].asUInt() << ": wave " << slot["wave"].asUInt()
                                                << ", " << slot["playback_rate_hz"].asDouble() << " Hz, "
                                                << slot["envelope"]["phase"].asString();
                                }
                            }
                            else if (aspect == "audio_wildsound")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_wildsound] " << value["description"].asString();
                                for (const Json::Value& card : value["cards"])
                                {
                                    const Json::Value& ws = card["wild_sound"];
                                    out << "\n[audio_wildsound] slot " << card["slot"].asInt() << ": " << ws["mode"].asString()
                                        << " mode, " << (ws["unlocked"].asBool() ? "unlocked" : "locked") << ", stream "
                                        << ws["stream"]["command_name"].asString() << " " << ws["stream"]["pos"].asUInt64() << "/"
                                        << ws["stream"]["size"].asUInt64() << ", storage " << ws["storage"]["used"].asUInt64()
                                        << " bytes";
                                    if (ws.isMember("track"))
                                        out << ", track \"" << ws["track"]["name"].asString() << "\" "
                                            << ws["track"]["channels"].asInt() << " ch";
                                    const Json::Value& p = card["player"];
                                    if (p["playing"].asBool())
                                        out << "\n  playing order " << p["order"].asInt() << " pattern " << p["pattern"].asInt()
                                            << " row " << p["row"].asInt() << ", speed " << p["speed"].asInt() << " BPM "
                                            << p["bpm"].asInt();
                                }
                            }
                            else if (aspect == "audio_multisound")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_multisound] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_multisound] " << value["card"].asString() << " in " << value["slot"].asString()
                                        << ", " << value["options"]["text"].asString() << "; FM "
                                        << (value["logic"]["fm_muted"].asBool() ? "muted" : "on") << ", SAA "
                                        << (value["saa"]["sound_enabled"].asBool() ? "on" : "off") << ", GS "
                                        << (value["gs"]["firmware_ready"].asBool() ? "ready" : "booting") << ", MIDI "
                                        << value["midi"]["bytes_received"].asUInt64() << " byte(s), "
                                        << value["midi"]["active_voices"].asUInt() << " voice(s)";
                                    for (const Json::Value& device : value["shadowed_devices"])
                                        out << "\n  built-in " << device["id"].asString() << ": " << device["state"].asString();
                                    // Its General Sound: the GS slot report's fields under `gs` (debugger CPU `ms`)
                                    const Json::Value& msGs = value["gs"];
                                    if (msGs.isMember("device"))
                                    {
                                        out << "\n  gs (cpu ms): " << msGs["strip"].asString() << "; " << msGs["device"].asString()
                                            << ", ram " << msGs["ram_kb"].asUInt() << " KB"
                                            << (msGs["command_pending"].asBool() ? ", cmd pending" : "")
                                            << (msGs["data_pending"].asBool() ? ", data pending" : "");
                                        if (msGs["protocol"].isObject())
                                            out << "\n  gs protocol: " << msGs["protocol"]["text"].asString();
                                        out << "\n  gs panes: audio_gs_firmware / audio_gs_stats with gs_cpu=ms, "
                                               "device_history " << value["slot"].asString() << ".gs.commands";
                                    }
                                }
                            }
                            else if (aspect == "audio_midi")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_midi] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_midi] bank " << value["bank"]["status"].asString() << ", voices "
                                        << value["active_voices"].asUInt() << "/" << value["polyphony_limit"].asUInt()
                                        << ", bytes " << value["counters"]["bytes_received"].asUInt64() << ", framing errors "
                                        << value["counters"]["framing_errors"].asUInt64();
                                    for (const Json::Value& part : value["parts"])
                                    {
                                        if (part["active_voices"].asUInt() == 0)
                                            continue;
                                        out << "\n  ch" << part["channel"].asUInt() << " prog " << part["program"].asUInt() << " "
                                            << part["preset"].asString() << ":";
                                        for (const Json::Value& note : part["notes"])
                                            out << " " << note.asString();
                                    }
                                }
                            }
                            else if (aspect == "slots")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[slots] " << value["description"].asString();
                                else
                                {
                                    out << "\n[slots] " << value["model"].asString() << " (" << value["board"].asString()
                                        << "), cards from " << value["source"].asString();
                                    for (const Json::Value& slot : value["slots"])
                                    {
                                        out << "\n  " << slot["slot"].asString() << " = " << slot["card"].asString();
                                        if (!slot["options"].asString().empty())
                                            out << " [" << slot["options"].asString() << "]";
                                        if (slot.isMember("host"))
                                            out << " on " << slot["bus"].asString() << " (behind "
                                                << slot["adapter"].asString() << ")";
                                        out << " fit " << slot["fit"].asString() << ", " << slot["state"].asString();
                                    }
                                    // The board's own slots (the Sprinter's ISA slots, SL-8)
                                    for (const Json::Value& slot : value["machineSlots"])
                                    {
                                        out << "\n  machine slot " << slot["slot"].asString() << " = "
                                            << slot["card"].asString() << " (" << slot["name"].asString() << ", "
                                            << slot["source"].asString() << ")";
                                        if (slot.isMember("hostsBus"))
                                            out << " hosts " << slot["hostsBus"].asString() << ": "
                                                << slot["hostedCard"].asString();
                                    }
                                    for (const Json::Value& builtIn : value["builtIns"])
                                    {
                                        out << "\n  built-in " << builtIn["id"].asString() << ": " << builtIn["state"].asString();
                                        // Its ports: the claims a port access is attributed by
                                        if (builtIn["ports"].isArray() && !builtIn["ports"].empty())
                                        {
                                            out << ", ports";
                                            for (const Json::Value& port : builtIn["ports"])
                                                out << " " << port["range"].asString();
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_covox")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_covox] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_covox] " << value["device"].asString() << ", latches";
                                    const Json::Value& dac = value["channels"];
                                    for (Json::ArrayIndex i = 0; i < dac.size(); ++i)
                                        out << " " << dac[i]["name"].asString() << "=" << dac[i]["latch"].asUInt();
                                    if (value["shared_with_beta128"].size() > 0)
                                        out << "\n  shared with Beta-128: " << value["shared_port_rule"].asString();
                                }
                            }
                            else if (aspect == "mouse")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[mouse] " << value["description"].asString();
                                else if (value.isMember("device") && value["device"].isObject())
                                {
                                    // The machine's own mouse (Kempston, Sprinter serial, ZX-Evo PS/2)
                                    const Json::Value& device = value["device"];
                                    out << "\n[mouse] " << device["id"].asString() << " (" << device["kind"].asString()
                                        << ")" << (device["in_use"].asBool() ? ", in use" : "") << ", x "
                                        << device["x"].asInt() << " y " << device["y"].asInt()
                                        << (device["wheel"].asBool() ? ", wheel" : "");
                                    if (device.isMember("serial"))
                                        out << ", serial receiver " << device["serial"]["receiver_baud"].asDouble() << " baud"
                                            << (device["serial"]["receiver_in_tune"].asBool() ? " (in tune)" : " (out of tune)")
                                            << ", " << device["serial"]["packets_sent"].asUInt64() << " packets";
                                    if (device["id"].asString() == "kempston" && value.isMember("routing"))
                                        out << ", ports " << (value["routing"]["ports_decoded"].asBool() ? "decoded" : "shadowed")
                                            << " (" << value["routing"]["note"].asString() << ")";
                                }
                                else if (value.isMember("mouse_fitted") && !value["mouse_fitted"].asBool())
                                    out << "\n[mouse] no mouse fitted (input refused)";
                                else
                                {
                                    out << "\n[mouse] " << (value["present"].asBool() ? "fitted" : "not fitted")
                                        << ", x " << value["x"].asInt() << " y " << value["y"].asInt()
                                        << (value["wheel_enabled"].asBool() ? ", wheel" : "");
                                    if (value.isMember("routing"))
                                        out << ", ports " << (value["routing"]["ports_decoded"].asBool() ? "decoded" : "shadowed")
                                            << " (" << value["routing"]["note"].asString() << ")";
                                }
                            }
                            else if (aspect == "video_layout")
                            {
                                out << "\n[video_layout] " << value["video_mode"].asString() << ", family "
                                    << value["family"].asString();
                                if (!value["mapped"].asBool())
                                    out << " (not mapped)";
                                const Json::Value& layers = value["layers"];
                                for (Json::ArrayIndex i = 0; i < layers.size(); ++i)
                                {
                                    const Json::Value& w = layers[i]["window"];
                                    out << "\n  " << layers[i]["id"].asString() << " " << layers[i]["surface"]["width"].asInt()
                                        << "x" << layers[i]["surface"]["height"].asInt() << ", lines " << w["first_line"].asInt()
                                        << "+" << w["line_count"].asInt() << ", T " << w["first_t"].asInt() << "+"
                                        << w["t_count"].asInt() << " at " << w["dots_per_t"].asInt() << " dots/T";
                                }
                            }
                            else if (aspect == "video_text")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[video_text] " << value["description"].asString();
                                else
                                {
                                    out << "\n[video_text] " << value["layer"].asString() << " " << value["columns"].asInt()
                                        << "x" << value["rows"].asInt();
                                    const Json::Value& lines = value["lines"];
                                    for (Json::ArrayIndex i = 0; i < lines.size(); ++i)
                                    {
                                        std::string text = lines[i]["text"].asString();
                                        const size_t end = text.find_last_not_of(" .");
                                        if (end != std::string::npos)
                                            out << "\n  " << text.substr(0, end + 1);
                                    }
                                }
                            }
                            else if (aspect == "paging")
                            {
                                out << "\n[paging] model " << value["model"].asString()
                                    << ", locked " << (value["paging_locked"].asBool() ? "yes" : "no")
                                    << ", trdos " << (value["trdos_active"].asBool() ? "active" : "inactive");
                                const Json::Value& latches = value["latches"];
                                for (Json::ArrayIndex i = 0; i < latches.size(); ++i)
                                {
                                    out << "\n  " << latches[i]["latch"].asString() << "=" << latches[i]["value"].asString();
                                    if (latches[i].isMember("decoded"))
                                    {
                                        const Json::Value& d = latches[i]["decoded"];
                                        for (auto it = d.begin(); it != d.end(); ++it)
                                            out << " " << it.name() << "=" << ((*it).isBool() ? ((*it).asBool() ? "1" : "0") : (*it).asString());
                                    }
                                }
                                const Json::Value& banks = value["banks"];
                                for (Json::ArrayIndex i = 0; i < banks.size(); ++i)
                                    out << "\n  bank" << banks[i]["bank"].asInt() << " " << banks[i]["address_range"].asString()
                                        << " " << banks[i]["type"].asString() << " p" << banks[i]["page"].asInt();
                                // Pentagon 2.666 LE: the board latches and the window map (DeviceState::P2666Paging)
                                if (value.isMember("p2666") && value["p2666"]["available"].asBool())
                                {
                                    const Json::Value& b = value["p2666"];
                                    const Json::Value& x77 = b["port_xx77"];
                                    const Json::Value& eff7 = b["port_eff7"];
                                    out << "\n  p2666: cpu_mhz " << b["cpu_mhz"].asString() << ", dos " << (b["dos"].asBool() ? "on" : "off")
                                        << ", bf0 " << (b["dos_kept_in_ram_bf0"].asBool() ? "1" : "0") << ", map " << b["map"].asInt()
                                        << "\n    port_xx77=" << x77["value"].asString() << " video_mode=" << x77["video_mode"].asString()
                                        << " turbo1_28mhz=" << (x77["turbo1_28mhz"].asBool() ? "1" : "0") << " cpm=" << (x77["cpm"].asBool() ? "1" : "0")
                                        << " palette_blocked_in_dos=" << (x77["palette_blocked_in_dos"].asBool() ? "1" : "0")
                                        << "\n    port_eff7=" << eff7["value"].asString() << " p16=" << (eff7["p16"].asBool() ? "1" : "0")
                                        << " mode128=" << (eff7["mode128"].asBool() ? "1" : "0") << " ram0=" << (eff7["ram0"].asBool() ? "1" : "0")
                                        << " turbo0_3_5mhz=" << (eff7["turbo0_3_5mhz"].asBool() ? "1" : "0") << " cmos=" << (eff7["cmos"].asBool() ? "1" : "0");
                                    const Json::Value& windows = b["windows"];
                                    for (Json::ArrayIndex w = 0; w < windows.size(); ++w)
                                        out << "\n    window" << w << " " << windows[w]["kind"].asString() << " register=" << windows[w]["register"].asString()
                                            << " page=" << windows[w]["page"].asInt();
                                    out << "\n    other_map";
                                    for (const Json::Value& reg : b["other_map"])
                                        out << " " << reg.asString();
                                    out << "\n    palette";
                                    for (const Json::Value& word : b["palette"])
                                        out << " " << word.asString();
                                }
                            }
                            else if (aspect == "ports" && value["entries"].isArray())
                            {
                                out << "\n[ports] model " << value["model"].asString();
                                const Json::Value& portEntries = value["entries"];
                                for (Json::ArrayIndex i = 0; i < portEntries.size(); ++i)
                                {
                                    out << "\n  " << portEntries[i]["port"].asString() << " " << portEntries[i]["device"].asString();
                                    const Json::Value& tagNames = portEntries[i]["tags"];
                                    if (tagNames.isArray() && tagNames.size() > 0)
                                    {
                                        out << " [";
                                        for (Json::ArrayIndex t = 0; t < tagNames.size(); ++t)
                                            out << (t > 0 ? "," : "") << tagNames[t].asString();
                                        out << "]";
                                    }
                                    if (!portEntries[i]["latch"].isNull())
                                        out << " latch=" << portEntries[i]["latch"].asString();
                                    if (!portEntries[i]["gate"].isNull())
                                        out << " gate: " << portEntries[i]["gate"].asString();
                                }
                                if (value.isMember("live"))
                                {
                                    const Json::Value& live = value["live"];
                                    out << "\n  live: trdos " << (live["trdos_active"].asBool() ? "active" : "inactive")
                                        << ", mouse ports " << (live["mouse_ports_decoded"].asBool() ? "decoded" : "shadowed");
                                }
                            }
                            else if (aspect == "audio_fm")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_fm] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_fm] board chip " << value["board"]["selected_chip"].asUInt()
                                        << (value["board"]["fm_enabled"].asBool() ? ", FM on" : ", FM muted");
                                    const Json::Value& chips = value["chip_details"];
                                    for (Json::ArrayIndex i = 0; i < chips.size(); ++i)
                                    {
                                        out << "\n  chip " << i << ": ch3 " << chips[i]["mode"]["channel3_mode"].asString()
                                            << ", keyed " << chips[i]["keyed_channels"].asUInt() << ", sounding " << chips[i]["sounding_channels"].asUInt();
                                        const Json::Value& ch = chips[i]["channels"];
                                        for (Json::ArrayIndex c = 0; c < ch.size(); ++c)
                                            if (ch[c]["sounding"].asBool() || ch[c]["key_on"].asBool())
                                                out << "\n    ch" << c << (ch[c]["key_on"].asBool() ? " key-on" : " releasing") << " mask " << ch[c]["key_on_mask"].asUInt()
                                                    << " alg " << ch[c]["algorithm"].asUInt() << " " << ch[c]["frequency_hz"].asDouble() << " Hz";
                                    }
                                }
                            }
                            else if (aspect == "ttd")
                            {
                                out << "\n[ttd] " << FormatTtdStatus(value);
                            }
                            else if (aspect == "rom" && value.isMember("pages"))
                            {
                                out << "\n[rom] " << value["pages"].size() << " page(s)";
                                const Json::Value& pages = value["pages"];
                                for (Json::ArrayIndex i = 0; i < pages.size() && i < 4; ++i)
                                {
                                    const Json::Value& page = pages[i];
                                    out << "\n  [" << i << "] ";
                                    if (page.isMember("title") && !page["title"].asString().empty())
                                        out << page["title"].asString();
                                    else
                                        out << "(unknown)";
                                    if (page.isMember("sha256"))
                                        out << " sha256:" << page["sha256"].asString().substr(0, 16) << "...";
                                }
                            }
                            else if (aspect == "screen_attributes" && value["screens"].isArray())
                            {
                                // The attribute grid as bytes, one row per line (FLASH<<7 | BRIGHT<<6 | PAPER<<3 | INK)
                                const unsigned cols = value["cols"].asUInt();
                                out << "\n[screen_attributes] " << value["model"].asString() << ", " << cols << "x"
                                    << value["rows"].asUInt() << " cells, byte = FLASH<<7 | BRIGHT<<6 | PAPER<<3 | INK";
                                for (Json::ArrayIndex n = 0; n < value["screens"].size(); ++n)
                                {
                                    const Json::Value& cells = value["screens"][n]["cells"];
                                    out << "\n  screen " << n << ":";
                                    char byte[4];
                                    for (Json::ArrayIndex i = 0; cols && i < cells.size(); ++i)
                                    {
                                        const Json::Value& c = cells[i];
                                        const unsigned attr = (c["flash"].asBool() ? 0x80u : 0u) | (c["bright"].asBool() ? 0x40u : 0u) |
                                                              ((c["paper"].asUInt() & 7u) << 3) | (c["ink"].asUInt() & 7u);
                                        if (i % cols == 0)
                                            out << "\n  ";
                                        std::snprintf(byte, sizeof(byte), "%02X", attr);
                                        out << byte;
                                    }
                                }
                            }
                            else
                            {
                                out << "\n[" << aspect << "] " << FlatFields(value);
                            }
                        }
                        done(ToolResult::Ok(out.str(), std::move(acc)));
                    });
                });
        });
}

} // namespace

/// endregion </inspect_state>

/// region <type_input>

namespace
{

/// The type_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& TypeInputActions()
{
    static const std::vector<std::string> actions = {"type", "tap", "press", "release", "set", "combo", "schedule", "macro", "release_all", "status", "list_keys", "route"};
    return actions;
}

void RegisterTypeInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], TypeInputActions());
    schema["properties"]["action"]["description"] =
        "Input operation. 'type' sends text (auto-shift; a line end presses ENTER; a character no key types refuses the text); 'tap' presses a key for N frames (count: N taps in a row); 'combo' presses several keys at once; "
        "'set' makes exactly the keys of 'keys' held and releases every other injected key in one call ([] releases all; a "
        "game's control state per step without a press and a release per key; an unknown name changes nothing); "
        "'schedule' queues timed keys the next run plays (keys [\"10:p*20\", \"40:o*30\"]: p pressed after 10 frames, held 20; "
        "then one run_frames / run_until plays a whole input sequence instead of press, run, release); "
        "'route' sets where keys go (route = auto | matrix | ps2 | both: the ZX matrix, the PS/2 keyboard controller of a ZX-Evo / "
        "ATM Turbo 2+, both); 'status' shows it.";
    schema["properties"]["route"]["type"] = "string";
    schema["properties"]["route"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* route : {"auto", "matrix", "ps2", "both"})
        schema["properties"]["route"]["enum"].append(route);
    schema["properties"]["route"]["description"] = "For 'route': where host and injected keys go";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["text"]["type"] = "string";
    schema["properties"]["text"]["description"] = "Text for 'type' (BASIC command when tokenized=true)";
    schema["properties"]["key"]["type"] = "string";
    schema["properties"]["key"]["description"] =
        "Key name for tap/press/release (see list_keys), or keys held together joined with '+' (\"w+o\", \"caps+1\")";
    schema["properties"]["keys"]["type"] = "array";
    schema["properties"]["keys"]["items"]["type"] = "string";
    schema["properties"]["keys"]["description"] =
        "Key names for 'combo' and 'set': a list, one name per item ([\"w\", \"o\"]); 'set': the complete held state, [] = none; "
        "'schedule': items F:KEY[+KEY][*H] (pressed F frames on, held H, default 2), e.g. [\"10:p*20\", \"40:caps+1\"]";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] = "Macro name for 'macro'";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold duration in frames for tap/combo";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["default"] = 1;
    schema["properties"]["count"]["description"] = "tap/combo: taps in a row, 1..100 (move a menu cursor N rows in one call)";
    schema["properties"]["gap_frames"]["type"] = "integer";
    schema["properties"]["gap_frames"]["default"] = 0;
    schema["properties"]["gap_frames"]["description"] =
        "tap/combo: frames to wait after each release before the next tap. Repeats of the same key are already spaced "
        "for the ROM (5 released frames: its KSTATE takes a press as new only then); raise it for a game with a slower scan";
    schema["properties"]["delay_frames"]["type"] = "integer";
    schema["properties"]["delay_frames"]["default"] = 2;
    schema["properties"]["delay_frames"]["description"] = "Inter-key delay for 'type'";
    schema["properties"]["tokenized"]["type"] = "boolean";
    schema["properties"]["tokenized"]["default"] = false;
    schema["properties"]["tokenized"]["description"] =
        "Type a BASIC line into the ROM editor (48K: keywords as keys; 128K: letters), every key verified on the "
        "ROM's control points; ENTER is not pressed. The reply names what happened (outcome/failure)";
    schema["required"].append("action");

    registry.Register(
        "type_input",
        "Send keyboard input to the emulator: type text or tokenized BASIC commands, tap/press/release keys, chords "
        "(combo), set the whole held-key state in one call (set), named macros, release_all for stuck keys. Use "
        "list_keys to discover key names.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            if (action == "status")
            {
                ResolveAndForward(args, "GET", "/keyboard/status", nullptr, caller, "Keyboard status", AppendFields(done));
                return;
            }
            if (action == "route")
            {
                if (!args.isMember("route"))
                {
                    done(ToolResult::Error("route requires 'route' (auto | matrix | ps2 | both)"));
                    return;
                }
                Json::Value body;
                body["route"] = args["route"].asString();
                ResolveAndForward(args, "POST", "/keyboard/route", &body, caller, "Keyboard route set", done);
                return;
            }
            if (action == "list_keys")
            {
                ResolveAndForward(args, "GET", "/keyboard/keys", nullptr, caller, "Known key names", AppendFields(done));
                return;
            }
            if (action == "release_all")
            {
                // The route says whether a queued schedule went with the keys (it would press them again)
                ResolveAndForward(args, "POST", "/keyboard/release_all", nullptr, caller, "Released all keys",
                                  [done](ToolResult result) {
                                      if (!result.isError && result.structured.isObject() &&
                                          result.structured.get("sequence_dropped", false).asBool())
                                          result.text += "; the queued key schedule was dropped too";
                                      done(std::move(result));
                                  });
                return;
            }
            if (action == "type")
            {
                if (!args.isMember("text"))
                {
                    done(ToolResult::Error("type requires 'text'"));
                    return;
                }
                Json::Value body;
                body["text"] = args["text"].asString();
                if (args.isMember("delay_frames")) body["delay_frames"] = args["delay_frames"].asUInt();
                if (args.isMember("tokenized")) body["tokenized"] = args["tokenized"].asBool();
                // tokenized: the route answers once the line is in the editor (it waits for keys queued before it)
                const bool tokenized = args.isMember("tokenized") && args["tokenized"].asBool();
                ResolveAndForward(args, "POST", "/keyboard/type", &body, caller,
                                  tokenized ? "Typed into the BASIC editor; ENTER not pressed (tap ENTER enters the line)"
                                            : "Text queued for typing (typed over the next frames while the machine runs)",
                                  done);
                return;
            }
            if (action == "tap" || action == "press" || action == "release")
            {
                if (!args.isMember("key"))
                {
                    done(ToolResult::Error(action + " requires 'key'"));
                    return;
                }
                Json::Value body;
                body["key"] = args["key"].asString();
                if (action == "tap" && args.isMember("frames")) body["frames"] = args["frames"].asUInt();
                if (action == "tap" && args.isMember("count")) body["count"] = args["count"].asUInt();
                if (action == "tap" && args.isMember("gap_frames")) body["gap_frames"] = args["gap_frames"].asUInt();
                std::string suffix = action == "tap" ? "/keyboard/tap" : (action == "press" ? "/keyboard/press" : "/keyboard/release");
                ResolveAndForward(args, "POST", suffix, &body, caller, "Key " + action + ": " + args["key"].asString(), done);
                return;
            }
            if (action == "set")
            {
                // The complete held state: a list (or one "w+o" text); [] releases every injected key
                if (!args.isMember("keys") || !(args["keys"].isArray() || args["keys"].isString()))
                {
                    done(ToolResult::Error("set requires 'keys': the keys to hold ([\"w\", \"o\"]; [] releases all)"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                auto bodyCopy = std::make_shared<Json::Value>(body);
                TargetResolver::ResolveFromArgs(args, caller, [bodyCopy, &caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    const std::string id = idOrError;
                    caller.Call("POST", Endpoint(id, "/keyboard/set"), bodyCopy.get(), [bodyCopy, id, done](int status, Json::Value response) {
                        if (status >= 200 && status < 300)
                        {
                            // The route's message names the keys now held. Read before the move: the order of a
                            // call's arguments is unspecified (gcc moved the response first: "Keys set")
                            std::string text = response.get("message", "Keys set").asString() + " [target " + id + "]";
                            done(ToolResult::Ok(text, std::move(response)));
                            return;
                        }
                        done(ToolResult::Error(status == 0 ? "WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?"
                                                           : "WebAPI returned HTTP " + std::to_string(status) + ": " +
                                                                 DescribeErrorBody(response)));
                    });
                });
                return;
            }
            if (action == "schedule")
            {
                if (!args.isMember("keys") || !(args["keys"].isArray() || args["keys"].isString()))
                {
                    done(ToolResult::Error("schedule requires 'keys': items F:KEY[+KEY][*H], e.g. [\"10:p*20\", \"40:o*30\"] "
                                           "(p pressed after 10 frames, held 20)"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                ResolveAndForward(args, "POST", "/keyboard/schedule", &body, caller,
                                  "Key schedule queued: the next run_frames / run_until / resume plays it", done);
                return;
            }
            if (action == "combo")
            {
                if (!args.isMember("keys") || !args["keys"].isArray() || args["keys"].size() == 0)
                {
                    done(ToolResult::Error("combo requires 'keys' array"));
                    return;
                }
                Json::Value body;
                body["keys"] = args["keys"];
                if (args.isMember("frames")) body["frames"] = args["frames"].asUInt();
                if (args.isMember("count")) body["count"] = args["count"].asUInt();
                if (args.isMember("gap_frames")) body["gap_frames"] = args["gap_frames"].asUInt();
                ResolveAndForward(args, "POST", "/keyboard/combo", &body, caller, "Key combo tapped", done);
                return;
            }
            if (action == "macro")
            {
                if (!args.isMember("name"))
                {
                    done(ToolResult::Error("macro requires 'name'"));
                    return;
                }
                Json::Value body;
                body["name"] = args["name"].asString();
                ResolveAndForward(args, "POST", "/keyboard/macro", &body, caller, "Macro executed", done);
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, TypeInputActions())));
        });
}

} // namespace

/// endregion </type_input>

/// region <mouse_input>

namespace
{

/// The mouse_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& MouseInputActions()
{
    static const std::vector<std::string> actions = {"move", "glide", "press", "release", "click", "buttons", "wheel", "release_all", "status"};
    return actions;
}

void RegisterMouseInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], MouseInputActions());
    schema["properties"]["action"]["description"] =
        "The machine's own mouse (relative device): Kempston interface, the Sprinter's serial mouse, the ZX-Evo / "
        "TS-Conf PS/2 mouse; a machine without a mouse refuses with 409. 'move' shifts by dx/dy emulated pixels "
        "(-127..127); 'glide' moves up to -4096..4096 in steps the program follows (one per frame; input sent "
        "meanwhile queues behind it, so a click after a glide lands where it ended); 'click' presses a button for N "
        "frames. Input is applied immediately; call control_execution run_frames to let the program react. 'status' "
        "names the device and what it gives the guest (ports, serial line, PS/2). The Kempston mouse is on by default "
        "(feature kempstonmouse, [INPUT] Mouse=KEMPSTON in every shipped machine config) and answers ports #FADF "
        "(buttons) / #FBDF (X) / #FFDF (Y) outside TR-DOS - the standard decode is A9 = 1 with A5-A0 = #1F, so a program "
        "that reads a stick or keys at #DF gets the mouse counters; emulator_manage action=feature name=kempstonmouse "
        "enabled=false takes the mouse off the bus and frees those ports.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["dx"]["type"] = "integer";
    schema["properties"]["dx"]["minimum"] = -4096;
    schema["properties"]["dx"]["maximum"] = 4096;
    schema["properties"]["dx"]["description"] = "+ = right (move: -127..127; glide: -4096..4096; optional pre-move for click)";
    schema["properties"]["dy"]["type"] = "integer";
    schema["properties"]["dy"]["minimum"] = -4096;
    schema["properties"]["dy"]["maximum"] = 4096;
    schema["properties"]["dy"]["description"] = "+ = UP (move: -127..127; glide: -4096..4096; optional pre-move for click)";
    schema["properties"]["device"]["type"] = "string";
    schema["properties"]["device"]["description"] =
        "status: report this device of the machine (kempston, sprinter, evo-ps2, amx - the AMX mouse card); default the "
        "first fitted one";
    Json::Value buttonEnum(Json::arrayValue);
    for (const char* button : {"left", "right", "middle"})
    {
        buttonEnum.append(button);
    }
    schema["properties"]["button"]["type"] = "string";
    schema["properties"]["button"]["enum"] = buttonEnum;
    schema["properties"]["pressed"]["type"] = "array";
    schema["properties"]["pressed"]["items"]["type"] = "string";
    schema["properties"]["pressed"]["items"]["enum"] = buttonEnum;
    schema["properties"]["pressed"]["description"] = "Exact pressed set for 'buttons' ([] = none)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["minimum"] = 1;
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold time for 'click'";
    schema["properties"]["steps"]["type"] = "integer";
    schema["properties"]["steps"]["minimum"] = -7;
    schema["properties"]["steps"]["maximum"] = 7;
    schema["properties"]["steps"]["description"] = "Wheel notches, + = away from user";
    schema["required"].append("action");

    registry.Register(
        "mouse_input",
        "Send mouse input to the machine's own mouse (Kempston, Sprinter serial, ZX-Evo PS/2): relative move (dx/dy), "
        "glide (long moves the program can follow), press/release/click buttons, set the exact pressed set, wheel "
        "steps, release_all, status. Values are forwarded as-is; the WebAPI validates ranges. The Kempston mouse is on "
        "by default and answers ports #FADF / #FBDF / #FFDF; emulator_manage action=feature name=kempstonmouse "
        "enabled=false frees them (a game that reads #DF for its own input).",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();

            if (action == "status")
            {
                const std::string device = args.isMember("device") ? args["device"].asString() : std::string();
                ResolveAndForward(args, "GET", device.empty() ? "/mouse/status" : "/mouse/status?device=" + device,
                                  nullptr, caller, "Mouse status", AppendFields(done));
                return;
            }
            if (action == "glide")
            {
                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    done(ToolResult::Error("glide requires 'dx' or 'dy'"));
                    return;
                }
                Json::Value body;
                body["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                body["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                ResolveAndForward(args, "POST", "/mouse/glide", &body, caller, "Mouse glide started", done);
                return;
            }
            if (action == "release_all")
            {
                ResolveAndForward(args, "POST", "/mouse/release_all", nullptr, caller, "Released all mouse buttons", done);
                return;
            }
            if (action == "move")
            {
                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    done(ToolResult::Error("move requires 'dx' or 'dy'"));
                    return;
                }
                Json::Value body;
                body["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                body["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                ResolveAndForward(args, "POST", "/mouse/move", &body, caller, "Mouse moved", done);
                return;
            }
            if (action == "press" || action == "release")
            {
                if (!args.isMember("button"))
                {
                    done(ToolResult::Error(action + " requires 'button'"));
                    return;
                }
                Json::Value body;
                body["button"] = args["button"];
                ResolveAndForward(args, "POST", "/mouse/" + action, &body, caller,
                                  "Mouse " + action + ": " + args["button"].asString(), done);
                return;
            }
            if (action == "buttons")
            {
                if (!args.isMember("pressed"))
                {
                    done(ToolResult::Error("buttons requires 'pressed'"));
                    return;
                }
                Json::Value body;
                body["pressed"] = args["pressed"];
                ResolveAndForward(args, "POST", "/mouse/buttons", &body, caller, "Mouse buttons set", done);
                return;
            }
            if (action == "wheel")
            {
                if (!args.isMember("steps"))
                {
                    done(ToolResult::Error("wheel requires 'steps'"));
                    return;
                }
                Json::Value body;
                body["steps"] = args["steps"];
                ResolveAndForward(args, "POST", "/mouse/wheel", &body, caller, "Mouse wheel moved", done);
                return;
            }
            if (action == "click")
            {
                if (!args.isMember("button"))
                {
                    done(ToolResult::Error("click requires 'button'"));
                    return;
                }
                Json::Value clickBody;
                clickBody["button"] = args["button"];
                if (args.isMember("frames")) clickBody["frames"] = args["frames"];
                const std::string okText = "Mouse click: " + args["button"].asString();

                if (!args.isMember("dx") && !args.isMember("dy"))
                {
                    ResolveAndForward(args, "POST", "/mouse/click", &clickBody, caller, okText, done);
                    return;
                }

                // Pre-move then click, in order; the click is skipped if the move fails. A pre-move beyond
                // -127..127 glides: the click queues behind the glide and lands where it ended
                Json::Value moveBody;
                moveBody["dx"] = args.isMember("dx") ? args["dx"] : Json::Value(0);
                moveBody["dy"] = args.isMember("dy") ? args["dy"] : Json::Value(0);
                const auto beyondMove = [](const Json::Value& v) { return v.isInt() && (v.asInt() > 127 || v.asInt() < -127); };
                const std::string moveSuffix = beyondMove(moveBody["dx"]) || beyondMove(moveBody["dy"]) ? "/mouse/glide" : "/mouse/move";

                TargetResolver::ResolveFromArgs(
                    args, caller, [&caller, moveBody, moveSuffix, clickBody, okText, done](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string id = idOrError;

                        // Each step records its response under its name; a failure records
                        // the HTTP status and body under "failed" and stops the series.
                        auto makeStep = [&caller, id](const std::string& name, const std::string& suffix, Json::Value body) -> SeriesStep {
                            auto bodyHolder = std::make_shared<Json::Value>(std::move(body));
                            return [&caller, id, name, suffix, bodyHolder](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("POST", Endpoint(id, suffix), bodyHolder.get(), [bodyHolder, name, &acc, next](int status, Json::Value response) {
                                    if (status >= 200 && status < 300)
                                    {
                                        acc[name] = std::move(response);
                                        next(true);
                                        return;
                                    }
                                    acc["failed"]["step"] = name;
                                    acc["failed"]["status"] = status;
                                    acc["failed"]["body"] = std::move(response);
                                    next(false);
                                });
                            };
                        };

                        std::vector<SeriesStep> steps;
                        steps.push_back(makeStep("move", moveSuffix, moveBody));
                        steps.push_back(makeStep("click", "/mouse/click", clickBody));

                        RunSeries(std::move(steps), [done, okText, id](Json::Value acc) {
                            if (acc.isMember("failed"))
                            {
                                const Json::Value& failed = acc["failed"];
                                const int status = failed["status"].asInt();
                                if (status == 0)
                                {
                                    done(ToolResult::Error("WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?"));
                                    return;
                                }
                                std::string text = "Mouse " + failed["step"].asString() + " failed: WebAPI returned HTTP " +
                                                   std::to_string(status);
                                const std::string details = DescribeErrorBody(failed["body"]);
                                if (!details.empty())
                                {
                                    text += ": " + details;
                                }
                                done(ToolResult::Error(text));
                                return;
                            }
                            done(ToolResult::Ok(okText + " (after pre-move) [target " + id + "]", std::move(acc)));
                        });
                    });
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, MouseInputActions())));
        });
}

} // namespace

/// endregion </mouse_input>

/// region <joystick_input>

namespace
{

/// The joystick_input actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& JoystickInputActions()
{
    static const std::vector<std::string> actions = {"press", "release", "set", "tap", "status"};
    return actions;
}

void RegisterJoystickInput(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], JoystickInputActions());
    schema["properties"]["action"]["description"] =
        "Kempston joystick (reads at IN #1F on the machines whose board decodes it: Pentagon, Scorpion, Profi, ZX-Evo "
        "BaseConf, TS-Conf, Sprinter, Next; not the 48K / 128K / +2 / +2A / +3 or the ATM Turbo 2+). 'press' holds buttons, 'release' lets them go, "
        "'set' makes exactly the given buttons (or state byte) held, 'tap' presses for N frames then releases. Input is "
        "applied immediately; call control_execution run_frames to let the program react. On a machine without the "
        "built-in port the stick is read at #1F only with the card: emulator_manage action=slots_plug slot=edge.1 "
        "card=kempston (48K / 128K / +2 / +2A / +3; a slot change restarts the machine with a new id). 'status' says "
        "whether #1F is decoded right now (port_decoded, port_source board | card) and whether the Kempston mouse is on "
        "(kempston_mouse_feature / kempston_mouse_fitted): the mouse is on by default and answers #FADF / #FBDF / #FFDF, "
        "so a game that reads its stick at #DF gets the mouse; emulator_manage action=feature name=kempstonmouse "
        "enabled=false frees those ports.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    Json::Value nameEnum(Json::arrayValue);
    for (const char* button : {"up", "down", "left", "right", "fire", "b5", "b6", "b7"})
    {
        nameEnum.append(button);
    }
    schema["properties"]["buttons"]["oneOf"][0]["type"] = "string";
    schema["properties"]["buttons"]["oneOf"][1]["type"] = "array";
    schema["properties"]["buttons"]["oneOf"][1]["items"]["type"] = "string";
    schema["properties"]["buttons"]["oneOf"][1]["items"]["enum"] = nameEnum;
    schema["properties"]["buttons"]["description"] =
        "Button names: one string ('up+fire', 'up,fire') or an array. Required for press / release / tap; for 'set' it is the "
        "exact held set ([] = none)";
    schema["properties"]["state"]["type"] = "integer";
    schema["properties"]["state"]["minimum"] = 0;
    schema["properties"]["state"]["maximum"] = 255;
    schema["properties"]["state"]["description"] =
        "Raw device byte for 'set' (active high: right 1, left 2, down 4, up 8, fire 0x10, D5..D7 free)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["minimum"] = 1;
    schema["properties"]["frames"]["default"] = 2;
    schema["properties"]["frames"]["description"] = "Hold time for 'tap'";
    schema["properties"]["connector"]["type"] = "string";
    schema["properties"]["connector"]["description"] =
        "Any joystick connector instead of the Kempston joystick (sinclair-1, keyjoy.1, next.left, fuller; see the "
        "controllers tool): press / release / set go to its device; tap and status are Kempston only";
    schema["required"].append("action");

    registry.Register(
        "joystick_input",
        "Send Kempston joystick input to the emulator: press / release buttons, set the exact held set or state byte, tap "
        "for N frames, status (device byte, fitted / wired, host keys). Values are forwarded as-is; the WebAPI validates "
        "names and ranges and warns when the machine has no Kempston interface (48K, 128K, +2, +2A, +3, ATM): the warning "
        "names the slot card `kempston` and the emulator_manage slots_plug call that fits it (slot=edge.1 card=kempston). "
        "The Kempston mouse (on by default, ports #FADF / #FBDF / #FFDF) is switched off with emulator_manage "
        "action=feature name=kempstonmouse enabled=false.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();
            // 'get' reads like the other tools' read action: the status
            if (action == "get")
                action = "status";

            if (args.isMember("connector"))
            {
                // A connector's device through ControllerControl's input verb (the controllers tool's input)
                if (action != "press" && action != "release" && action != "set")
                {
                    done(ToolResult::Error(action + " takes no connector: press, release or set"));
                    return;
                }
                if (!args.isMember("buttons"))
                {
                    done(ToolResult::Error(action + " with a connector requires 'buttons'"));
                    return;
                }
                Json::Value body;
                body[action] = args["buttons"];
                ResolveAndForward(args, "POST", "/controllers/" + args["connector"].asString() + "/input", &body, caller,
                                  "Joystick " + action + " on " + args["connector"].asString(), done);
                return;
            }

            if (action == "status")
            {
                // The port facts first (ports_text: is #1F decoded, is the Kempston mouse on), then every field
                ResolveAndForward(args, "GET", "/joystick", nullptr, caller, "Joystick status", [done](ToolResult result) {
                    if (!result.isError && result.structured.isObject())
                    {
                        Json::Value fields = result.structured;
                        if (const std::string ports = fields.get("ports_text", "").asString(); !ports.empty())
                        {
                            result.text += "\n" + ports;
                            fields.removeMember("ports_text");  // said once, in full
                        }
                        result.text += "\n" + FlatFields(fields);
                    }
                    done(std::move(result));
                });
                return;
            }
            if (action == "press" || action == "release" || action == "tap")
            {
                if (!args.isMember("buttons"))
                {
                    done(ToolResult::Error(action + " requires 'buttons'"));
                    return;
                }
                Json::Value body;
                body["buttons"] = args["buttons"];
                if (action == "tap" && args.isMember("frames"))
                {
                    body["frames"] = args["frames"];
                }
                ResolveAndForward(args, "POST", "/joystick/" + action, &body, caller, "Joystick " + action, done);
                return;
            }
            if (action == "set")
            {
                if (!args.isMember("state") && !args.isMember("buttons"))
                {
                    done(ToolResult::Error("set requires 'state' or 'buttons'"));
                    return;
                }
                Json::Value body;
                if (args.isMember("state"))
                {
                    body["state"] = args["state"];
                }
                else
                {
                    body["buttons"] = args["buttons"];
                }
                ResolveAndForward(args, "POST", "/joystick/set", &body, caller, "Joystick state set", done);
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, JoystickInputActions())));
        });
}

} // namespace

/// endregion </joystick_input>

/// region <time_travel>

namespace
{

/// Sparkline representation for coverage summary heatmap display.
static std::string MakeSparkline(const std::vector<uint32_t>& values)
{
    static const char* kBars[] = {" ", " ", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    if (values.empty()) return "";
    uint32_t maxVal = *std::max_element(values.begin(), values.end());
    if (maxVal == 0) maxVal = 1;
    std::string spark;
    for (uint32_t v : values)
    {
        size_t idx = static_cast<size_t>((static_cast<uint64_t>(v) * 8) / maxVal);
        if (idx > 8) idx = 8;
        spark += kBars[idx];
    }
    return spark;
}

/// Formats a TTD time point ({frame, tinframe}) as "frame F" or "frame F t=T".
std::string FormatTimePoint(const Json::Value& frame, const Json::Value& tinframe)
{
    std::string text = "frame " + std::to_string(frame.asUInt64());
    if (tinframe.asUInt() != 0)
    {
        text += " t=" + std::to_string(tinframe.asUInt());
    }
    return text;
}

/// Formats a replay-barrier marker ({frame, tinframe, kind, reason}).
std::string FormatMarker(const Json::Value& marker)
{
    return marker["kind"].asString() + " '" + marker["reason"].asString() + "' at " +
           FormatTimePoint(marker["frame"], marker["tinframe"]);
}

/// One branch as a line: "* '+00:00:02.160' (id 1) - 12 frames, forked at frame 108, ends at frame 120 [a, b] pinned,
/// color 3: note"
std::string FormatTtdBranchLine(const Json::Value& b)
{
    std::string line = std::string(b["active"].asBool() ? "* " : "  ") + "'" + b["name"].asString() + "' (id " +
                       std::to_string(b["id"].asUInt64()) + ") - " + std::to_string(b["length"].asUInt64()) + " frames";
    if (b["fork"].isObject())
    {
        line += ", forked at " + FormatTimePoint(b["fork"]["frame"], b["fork"]["tinframe"]);
    }
    if (b["end"].isObject())
    {
        line += ", ends at " + FormatTimePoint(b["end"]["frame"], b["end"]["tinframe"]);
    }
    if (b["tags"].isArray() && b["tags"].size() > 0)
    {
        std::string tags;
        for (const Json::Value& t : b["tags"])
        {
            tags += (tags.empty() ? "" : ", ") + t.asString();
        }
        line += " [" + tags + "]";
    }
    if (b["pinned"].asBool())
    {
        line += " pinned";
    }
    if (b["color"].isIntegral())
    {
        line += ", color " + std::to_string(b["color"].asInt());
    }
    if (!b["created_by"].asString().empty())
    {
        line += ", by " + b["created_by"].asString();
    }
    const std::string note = b["note"].asString();
    if (!note.empty())
    {
        const size_t eol = note.find('\n');
        line += ": " + (eol == std::string::npos ? note : note.substr(0, eol) + " ...");
    }
    return line;
}

/// @p text without its trailing newlines, at most @p limit lines; the rest summarised (the structured result keeps them)
std::string CapTextLines(const std::string& text, size_t limit)
{
    std::string out;
    size_t lines = 0;
    size_t pos = 0;
    size_t more = 0;
    while (pos < text.size())
    {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos)
        {
            eol = text.size();
        }
        if (lines < limit)
        {
            out += (lines ? "\n" : "") + text.substr(pos, eol - pos);
        }
        else
        {
            ++more;
        }
        ++lines;
        pos = eol + 1;
    }
    if (more > 0)
    {
        out += "\n... " + std::to_string(more) + " more line(s) (response_format \"json\" lists them all)";
    }
    return out;
}

/// The branch list as text: a heading naming the active branch, at most 20 rows (the rest summarised), the lineage
std::string FormatTtdBranches(const Json::Value& b, const std::string& id)
{
    const Json::Value& list = b["branches"];
    if (list.size() == 0 && b["count"].asUInt64() <= 1)
    {
        return "No branches on " + id + ": the history is one line (the trunk). A resume in the past keeps the old "
               "future as a branch.";
    }
    std::map<uint64_t, std::string> names;
    for (const Json::Value& row : list)
    {
        names[row["id"].asUInt64()] = row["name"].asString();
    }
    auto nameOf = [&names](uint64_t branch) {
        const auto it = names.find(branch);
        return it != names.end() ? "'" + it->second + "'" : "branch " + std::to_string(branch);
    };
    std::ostringstream out;
    out << b["count"].asUInt64() << " branch(es) on " << id << ", active " << nameOf(b["active"].asUInt64());
    if (b["viewed"].asUInt64() != b["active"].asUInt64())
    {
        out << ", the current moment on " << nameOf(b["viewed"].asUInt64());
    }
    out << "; " << b["total"].asUInt64() << " match:";
    constexpr Json::ArrayIndex kShown = 20;
    for (Json::ArrayIndex i = 0; i < list.size() && i < kShown; ++i)
    {
        out << "\n" << FormatTtdBranchLine(list[i]);
    }
    const uint64_t total = b["total"].asUInt64();
    if (total > std::min<uint64_t>(list.size(), kShown))
    {
        out << "\n  ... " << (total - std::min<uint64_t>(list.size(), kShown)) << " more"
            << (list.size() > kShown ? " (response_format \"json\" lists them all)" : "")
            << " (narrow with tag / created_by / name_prefix / pinned, or page with offset / limit)";
    }
    if (b["lineage"].isArray() && b["lineage"].size() > 0)
    {
        out << "\nLineage:";
        for (Json::ArrayIndex i = 0; i < b["lineage"].size(); ++i)
        {
            const Json::Value& span = b["lineage"][i];
            out << (i ? " ->" : "") << " " << nameOf(span["branch"].asUInt64());
            if (i > 0)
            {
                out << " from " << FormatTimePoint(span["from"]["frame"], span["from"]["tinframe"]);
            }
        }
    }
    return out.str();
}

/// " Not exact (status): message." from a moving verb's check, or "" when the position came back exactly.
std::string FormatCheck(const Json::Value& b)
{
    if (!b.isMember("check") || b["check"]["status"].asString() == "exact")
    {
        return {};
    }
    return " Not exact (" + b["check"]["status"].asString() + "): " + b["check"]["message"].asString() + ".";
}

/// TD-8: " Searched frame A .. frame B." from covered_from/covered_to, or "" when absent.
std::string FormatSearchWindow(const Json::Value& b)
{
    if (!b.isMember("covered_from"))
    {
        return {};
    }
    return " Searched " + FormatTimePoint(b["covered_from"], b["covered_from_tinframe"]) + " .. " +
           FormatTimePoint(b["covered_to"], b["covered_to_tinframe"]) + ".";
}

/// memory_series as text (an agent may read only this): the moment, the ranges, then one line per row with each
/// range's bytes (hex shown up to 64 digits per range; the full bytes in the data)
std::string FormatMemorySeries(const Json::Value& b)
{
    std::ostringstream out;
    out << b["row_count"].asUInt64() << " row(s) of " << b["frames_read"].asUInt64() << " frame(s) read";
    if (b.isMember("from_frame"))
        out << " (frames " << b["from_frame"].asUInt64() << ".." << b["to_frame"].asUInt64() << " step "
            << b["step"].asUInt64() << ")";
    if (b["changes_only"].asBool())
        out << ", changes only";
    out << "; the machine did not move. Each row: " << b["moment_text"].asString() << ".";
    out << "\nRanges:";
    Json::ArrayIndex index = 0;
    for (const Json::Value& r : b["ranges"])
    {
        std::ostringstream offset;
        offset << "0x" << std::uppercase << std::hex << r["offset"].asUInt64();
        out << " [" << index++ << "] " << r["space"].asString() << ":" << offset.str() << "+" << r["length"].asUInt64();
    }
    const Json::Value& rows = b["rows"];
    const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(rows.size(), 200);
    for (Json::ArrayIndex i = 0; i < shown; ++i)
    {
        const Json::Value& row = rows[i];
        out << "\n  frame " << row["frame"].asUInt64();
        if (!row["exact"].asBool())
            out << " (as at frame " << row["at_frame"].asUInt64() << ")";
        if (row.isMember("changed"))
        {
            std::string changed;
            for (const Json::Value& c : row["changed"])
                changed += (changed.empty() ? "" : ",") + std::to_string(c.asUInt());
            out << " changed [" << changed << "]";
        }
        out << ":";
        for (const Json::Value& d : row["data"])
        {
            std::string text = d.isString() ? d.asString() : std::string("[") + std::to_string(d.size()) + " values]";
            if (text.size() > 64)
                text = text.substr(0, 64) + "...";
            out << " " << text;
        }
    }
    if (rows.size() > shown)
        out << "\n  ... " << (rows.size() - shown) << " more row(s) (response_format \"json\" lists them all)";
    if (b["restored_frames"].asUInt64() > 0)
        out << "\n" << b["restored_frames"].asUInt64() << " frame(s) read by restoring their checkpoint (their paging is "
            << "not stored)";
    if (b["truncated"].asBool())
        out << "\n[TRUNCATED] limit or max_bytes reached: go on with from_frame=" << b["next_from_frame"].asUInt64();
    return out.str();
}

/// screen_at as text: what the picture is, which screen was shown and where it flipped
std::string FormatScreenAt(const Json::Value& b)
{
    std::ostringstream out;
    const Json::Value& shown = b["shown"];
    if (b.get("mime", "").asString() == "image/png")
        out << "Frame " << b["frame"].asUInt64() << " " << b["width"].asUInt() << "x" << b["height"].asUInt() << " png ("
            << b["which"].asString() << "): " << b["moment_text"].asString() << ".";
    else
        out << "Frame " << b["frame"].asUInt64() << ": " << b["length"].asUInt64() << " bytes of the " << b["screen"].asString()
            << " screen (" << b["format"].asString() << ", " << b["encoding"].asString() << "): "
            << b["moment_text"].asString() << ".";
    out << " Shown at the start: " << shown["at_start"]["screen"].asString() << " (page " << shown["at_start"]["page"].asUInt()
        << "), at the end: " << shown["at_end"]["screen"].asString() << " (page " << shown["at_end"]["page"].asUInt() << ")";
    if (shown["changed_during_frame"].asBool())
    {
        std::string flips;
        for (const Json::Value& f : shown["flips"])
            flips += (flips.empty() ? "" : ", ") + f["screen"].asString() + " at t=" + std::to_string(f["tinframe"].asUInt64());
        out << "; it changed during the frame (" << flips << ")";
    }
    else
        out << "; no change during the frame";
    out << ". Border " << b["border"].asUInt() << ". The machine did not move.";
    if (b.get("mime", "").asString() != "image/png" && b["data"].isString())
    {
        const std::string data = b["data"].asString();
        out << "\n" << (data.size() > 256 ? data.substr(0, 256) + "... (full in the data)" : data);
    }
    return out.str();
}

/// Like ForwardCall, but the text summary is built from the 2xx body. A 2xx
/// body with "ok": false (dump) is a failure. A 409 (a history operation
/// while recording) gets the MCP-side remedy appended.
void CallAndSummarize(const std::string& method, const std::string& path, const Json::Value* body, IApiCaller& caller,
                      std::function<std::string(const Json::Value&)> summarize, ToolCallback done)
{
    caller.Call(method, path, body, [summarize, done](int status, Json::Value responseBody) {
        if (status == 202 && responseBody.isObject() && responseBody.isMember("job"))
        {
            // async=true: queued as a job; the body is {job, state, status_url, text}, not the verb's answer
            const std::string text = responseBody.get("text", "").asString();
            done(ToolResult::Ok(text, std::move(responseBody)));
            return;
        }
        if (status >= 200 && status < 300 && responseBody.isObject() && responseBody.isMember("ok") &&
            !responseBody["ok"].asBool())
        {
            done(ToolResult::Error("Failed: " + responseBody["error"].asString()));
            return;
        }
        if (status >= 200 && status < 300)
        {
            const std::string text = summarize(responseBody);
            done(ToolResult::Ok(text, std::move(responseBody)));
            return;
        }
        if (status == 0)
        {
            done(ToolResult::Error("WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?"));
            return;
        }
        std::string text = "WebAPI returned HTTP " + std::to_string(status);
        const std::string details = DescribeErrorBody(responseBody);
        if (!details.empty())
        {
            text += ": " + details;
        }
        if (status == 409 && responseBody["state"].asString() == "recording")
        {
            text += " (MCP: call time_travel action 'stop' first)";
        }
        done(ToolResult::Error(text));
    });
}

/// Copies an optional numeric argument into a request body, accepting an
/// integer or a "0x.."/"$.."/decimal string. Returns false (and sets error)
/// when the value is present but not a number.
bool CopyNumber(const Json::Value& args, const char* field, Json::Value& body, std::string& error)
{
    if (!args.isMember(field))
    {
        return true;
    }
    Json::Value number = NumericOrHex(args[field]);
    if (number.isNull() || !(number.isUInt() || number.isUInt64()))
    {
        error = std::string("'") + field + "' must be a non-negative number (integer, or a \"0x..\" / \"$..\" / decimal string)";
        return false;
    }
    body[field] = number;
    return true;
}

/// phys_page: a page number (integer or "0x.." string) or "rom"; the WebAPI checks the range
bool CopyPhysPage(const Json::Value& args, Json::Value& body, std::string& error)
{
    if (!args.isMember("phys_page"))
        return true;
    const Json::Value& v = args["phys_page"];
    if (v.isString() && (v.asString() == "rom" || v.asString() == "ROM"))
    {
        body["phys_page"] = "rom";
        return true;
    }
    return CopyNumber(args, "phys_page", body, error);
}

/// phys_page as a query parameter: the number, or rom
std::string PhysPageParam(const Json::Value& v)
{
    if (v.isString())
        return UrlEncodeSegment(v.asString());
    return std::to_string(v.asUInt());
}

/// The reverse searches' list options: all, changes_only, limit, before, from_frame (verbatim; the WebAPI checks them)
bool CopySearchListOptions(const Json::Value& args, Json::Value& body, std::string& error)
{
    for (const char* flag : {"all", "changes_only", "first_per_pc"})
        if (args.isMember(flag))
        {
            if (!args[flag].isBool())
            {
                error = std::string("'") + flag + "' must be true or false";
                return false;
            }
            body[flag] = args[flag];
        }
    return CopyNumber(args, "limit", body, error) && CopyNumber(args, "before", body, error) &&
           CopyNumber(args, "from_frame", body, error) && CopyPhysPage(args, body, error);
}

/// Frame numbers as runs: "10-14, 20, 31-32"
std::string FormatFrameRuns(const Json::Value& frames)
{
    std::string out;
    for (Json::ArrayIndex i = 0; i < frames.size();)
    {
        const uint64_t from = frames[i].asUInt64();
        uint64_t to = from;
        Json::ArrayIndex j = i + 1;
        int step = 0;   // a run: consecutive frames, ascending (+1) or descending (-1)
        while (j < frames.size())
        {
            const uint64_t next = frames[j].asUInt64();
            if (step == 0)
                step = next == to + 1 ? 1 : next + 1 == to ? -1 : 0;
            if (step == 0 || (step > 0 ? next != to + 1 : next + 1 != to))
                break;
            to = next;
            ++j;
        }
        out += (out.empty() ? "" : ", ") + std::to_string(from) + (to != from ? "-" + std::to_string(to) : "");
        i = j;
    }
    return out;
}

/// A card CPU's readout (the position verb's cards[], a card move's card), one line
std::string FormatCardReadout(const Json::Value& card)
{
    std::string text = "Card " + card["cpu"].asString() + ": ";
    if (!card.get("known", false).asBool())
        return text + "no instruction count (a recording made before them)";
    const Json::Value& main = card["main"];
    text += "instruction " + std::to_string(card["instruction"].asUInt64()) + ", PC " + Hex16(card["pc"].asUInt());
    if (card.get("card_position", false).asBool())
    {
        text += " (card position; main CPU at " + FormatTimePoint(main["frame"], main["tinframe"]) + " PC " +
                Hex16(main["pc"].asUInt());
        if (main.get("inside", false).asBool())
            text += ", " + std::to_string(main["t_offset"].asUInt()) + " T into its next instruction";
        text += ")";
    }
    else
        text += " (as the card last ran)";
    return text;
}

/// A card move's reply (seek / step-instruction / reverse-continue with cpu)
std::string FormatCardMove(const Json::Value& b)
{
    std::string text;
    if (b.get("reached", false).asBool())
    {
        text = b["cpu"].asString() + " at card instruction " + std::to_string(b["target"].asUInt64()) + " (from " +
               std::to_string(b["from"].asUInt64()) + ")";
        if (b.get("over_call", false).asBool())
            text += ", stepped back over a routine of " + std::to_string(b["skipped"].asUInt64()) + " instruction(s)";
        else if (b.get("call_out_of_reach", false).asBool())
            text += ", on the return: the routine's start is out of reach";
        const bool toCursor = b.get("kind", "").asString() == "to";
        if (toCursor && b.get("hit", false).asBool())
            text += ", at the cursor " + Hex16(b["cursor"].asUInt());
        if (b.get("history_end", false).asBool())
            text += b.isMember("kind") ? ", the step did not end in the history: at its end (the next step runs on live)"
                                       : ", from past the history (stepped on live): at its end";
        else if (b.isMember("kind") && !toCursor && b.get("truncated", false).asBool())
            text += ", the step did not end in the frames searched (step again to go on)";
        if (b.isMember("breakpoint"))
            text += ": breakpoint " + std::to_string(b["breakpoint"]["id"].asUInt()) + " (" +
                    b["breakpoint"]["kind"].asString() + " " + Hex16(b["breakpoint"]["address"].asUInt()) + ")";
    }
    else
        text = b["cpu"].asString() + " did not move (" + b["status"].asString() + "): " + b["message"].asString();
    if (b.isMember("searched_frames"))
        text += "; searched " + std::to_string(b["searched_frames"].asUInt64()) + " frame(s)" +
                (b.get("truncated", false).asBool() && (!b.isMember("kind") || b.get("kind", "").asString() == "to")
                     ? " (max_frames reached)"
                     : "");
    if (b.isMember("card"))
        text += "\n" + FormatCardReadout(b["card"]);
    return text;
}

/// The time_travel actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& TimeTravelActions()
{
    static const std::vector<std::string> actions = {"status", "start", "stop", "invalidate", "position", "markers", "seek", "step_back_frame",
                               "step_forward_frame", "step_back_instruction", "step_forward_instruction", "reverse_step",
                               "reverse_step_over", "reverse_continue", "find_last", "port_events", "probe_frames", "resume", "dump", "load", "file_info",
                               "bookmark_add", "bookmark_list", "bookmark_note", "bookmark_export",
                               "bookmark_delete", "seek_bookmark", "branch_list", "branch_info", "branch_create",
                               "branch_switch", "branch_update", "branch_delete", "branch_prune", "coverage_probe", "coverage_scan", "coverage_rare", "coverage_summary", "timeline",
                               "cause_chain", "backtrace", "find_event", "explain_frame", "inputs", "activity", "watches", "diff", "replay_check", "seek_check_on", "seek_check_off", "history_limit", "journal_on", "journal_off", "journal_build", "journal_build_cancel",
                               "export_clip",
                               "memory_at", "memory_series", "memory_diff", "screen_at", "card_seek", "card_step", "card_reverse_continue",
                               "card_reverse_step_over", "card_step_over", "card_step_out", "card_run_to_cursor",
                               "card_position"};
    return actions;
}

void RegisterTimeTravel(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], TimeTravelActions());
    schema["properties"]["action"]["description"] =
        "Session: 'status' (state, recorded frame range, checkpoints, memory), 'start' (begin recording; journal=true "
        "also records the write journal; black_box=true records the last 'minutes' and leaves turbo free), "
        "'stop' (end recording, history kept and browsable), 'invalidate' (drop all history), 'position' (current point + "
        "session end), 'markers' (replay barriers: tape control, disk writes, tool memory edits made while recording; "
        "the hardware_reset kind is reserved and never written - a reset stops the recording instead). "
        "Navigate (while recording they pause the recording: state detached, status recording_paused; 'resume' at the "
        "paused point continues it, 'stop' ends it): "
        "'seek' (frame + optional tinframe), "
        "'step_back_frame'/'step_forward_frame', 'step_back_instruction'/'step_forward_instruction', "
        "on a sound card's CPU ('cpu' gs / neogs / ms / multisound; the main CPU follows by replay, shown at its last "
        "completed instruction with the T-states into the next): 'card_seek' (to card 'instruction', its count), "
        "'card_step' ('count' card instructions, negative: back), 'card_reverse_continue' (back to the card's "
        "previous breakpoint hit, its own breakpoints; 'max_frames' bounds the search, default 1000), "
        "'card_reverse_step_over' (the card's step over back: one card instruction back, or past a whole card routine "
        "to its CALL / RST when that instruction is its return), "
        "'card_step_over' / 'card_step_out' (the card's step over / step out through the history, as a live card step "
        "would go; its breakpoints end it first; not ended in the history: the card at its end, history_end), "
        "'card_run_to_cursor' (the card's run to the cursor 'addr' through the history: its next instruction there "
        "after the card's position, its breakpoints first; not reached in the history or in 'max_frames' frames "
        "(default 1000): reached false, status no_hit, nothing moved; at the history's end: at_end, run it live with "
        "control_execution run_until_pc), "
        "'card_position' (each card's instruction, PC and where the main CPU stands), "
        "'reverse_step' (count instructions, tstates OR scanlines back), 'reverse_step_over' (one instruction back, "
        "or back past a whole routine to its CALL / RST when the instruction before is the routine's return), 'reverse_continue' (run backward until PC hits one of pcs; "
        "phys_page keeps only runs on that page; all=true lists every hit newest first up to limit and leaves the machine "
        "where it is; next_before pages on; first_per_pc=true lists one hit per PC, its newest, and names the PCs that "
        "did not run; condition keeps only hits where a breakpoint condition holds; async=true: the search as a job), "
        "'find_last' (latest write/read/execute/io at an address before the current point, or before before_frame; "
        "changes_only=true skips writes that store the byte already there and gives old_value; all=true lists the hits "
        "newest first up to limit, the machine stays; next_before pages on; async=true: the search as a job). "
        "'probe_frames' (in which frames did a game profile's probe fire: probes, a list of up to 16 {probe: exec|read|"
        "write|port-in|port-out, address, end?, page?, port_mask?, if?}, the profile's shape; each complete frame of "
        "from_frame..to_frame is replayed with the probes armed as in real time, the coverage index skipping frames no "
        "memory probe can hit; per probe its frames and hits there; the machine stays; limit frames per probe, "
        "next_from_frame pages on; replays never drive haptics, sound or the deck). "
        "'port_events' answers 'when did the program ...' from the port journals without replay (also while recording: "
        "it holds the CPU for the search; works on a loaded file): event 'key' (saw a key down; event_arg a key name such as 'a', "
        "'enter', 'space'), 'ear' (saw the tape signal change), 'ay-read' / 'ay-write' / 'ay-select' (event_arg an AY "
        "register), 'border', 'beeper', 'in' / 'out' (narrow with port / port_mask / value / value_mask). A keyboard "
        "read names the half-rows it selected (rows) and the keys it saw down (keys, one half-row only); each hit "
        "carries the registers at its IN / OUT instruction and the word at SP (stack_top: the caller's return address "
        "when the routine pushed nothing), replayed with the machine put back - on by default, except on a running "
        "recording (context=true pauses it) and for a file. "
        "'resume' continues recording from the current (or given) point; the history after it is kept as a branch "
        "(see branch_list); it needs the machine positioned in history (seek or step first - it fails right after "
        "'stop'). "
        "Files: 'dump' / 'load' a .ttd session (path on the emulator's machine; load needs the same machine model, ROM "
        "set and General Sound / TurboSound card), 'file_info' describes a .ttd file without loading it and without an "
        "emulator: frame range, sections and the recorded machine (model, ROM signature, devices, general_sound card to "
        "fit before 'load'); 'export_clip' writes frames from_frame..to_frame as a lossless clip into the directory path "
        "(final picture, plane B when zxdlss is on, frame meta; chunk = frames per zstd chunk, default 500) in one "
        "call instead of a seek and a capture per frame (not while recording). "
        "Bookmarks: 'bookmark_add'/'bookmark_list'/'bookmark_delete'/'seek_bookmark' (advisory labels, never barriers); "
        "bookmark_add keeps a note, tags and the moment's context (PC, code page, instruction, registers, the "
        "watched bytes) taken once, without moving the machine; 'bookmark_note' edits the note / tags / label; "
        "'bookmark_export' writes them all up in one call (format markdown = a WALKTHROUGH section, profile = a game "
        "profile's header comment, json; tag filters; path also writes a file) - instead of a seek + registers + "
        "disassembly + memory read per bookmark. "
        "Branches (a resume in the past keeps the old future as a branch named 'resume N'; the trunk is id 0; "
        "'branch' names one by id, GUID or name): 'branch_list' (the tree, '*' the active one, and the active "
        "lineage; scope lineage, created_by, tag, name_prefix, pinned, run, min_length / max_length, created_after / "
        "created_before filter; limit / offset page), 'branch_info' (one branch: its fork, creator, note, children, "
        "ancestors from the trunk, files), 'branch_create' (an explicit branch at frame / tinframe - default the "
        "current moment - or on 'branch', default its end; it stays even while empty; with run_frames it runs that many "
        "frames there pressing the keys of 'input', reads the bytes of 'read' and with go_back=true returns where it "
        "was: one call per what-if probe instead of seek + resume + key presses + run + memory reads), 'branch_switch' "
        "(continue on a branch at frame / tinframe on it, default its end; or to=previous: the branch left last, "
        "to=next_sibling / prev_sibling: the next / previous branch at the nearest fork), 'branch_update' "
        "(rename, note, tags / add_tags / remove_tags, pinned, color; kept on disk at once), 'branch_delete' (the branch and its descendants; not "
        "the trunk or the active lineage; force=true deletes pinned ones), 'branch_prune' (delete the branches a filter "
        "selects - run, created_by, tag, name_prefix, min_length / max_length, created_after / created_before - "
        "keeping the active lineage and pinned ones; dry_run defaults to true: it lists what would go). 'dump' saves every branch; lineage=true "
        "saves only the active lineage as one linear history. "
        "History limit: 'history_limit' sets (history_frames / history_bytes, 0 = none, a missing one is kept) or "
        "reports the bound on the recorded history in memory - with a recording folder older segments move to disk and "
        "stay seekable (read back on a seek); without one, while recording, the oldest frames are released beyond it, "
        "the session start moves forward and a file saved afterwards replays its remaining frames exactly. 'start' "
        "takes the same two fields. "
        "Coverage index: 'coverage_probe' (did frame X touch an address range), 'coverage_scan' (which frames did: the "
        "list, oldest first or order=newest, ranges=true for runs of frames, next_from_frame / next_to_frame page on; "
        "exact=false means the offset matched on any page - give phys_page), "
        "'coverage_rare' (rare code in one call: the addresses of a range executed - or kind written / read - in at "
        "most max_frames frames of from_frame..to_frame, as blocks with those frames, rarest first; addr_from / "
        "addr_to where the page was mapped at the first frame's start, else phys_page and page offsets), "
        "'coverage_summary' (bucketed activity heatmap). "
        "'timeline' (start here on an unknown recording: the history cut into phases of the same activity - tags tape, "
        "disk, input, net, sound, screen, burst, halt, paging - each with its frames, facts, keys, devices used and the "
        "busiest frame to seek to; one call instead of a loop of coverage_summary / port_events / memory_diff; reads "
        "what the session stores, no replay; facts it cannot give are listed as missing; from_frame, to_frame, "
        "buckets=true adds an overview of limit buckets (default 20; bucket_size sets their size), ports=false skips the "
        "per-device port counts, min_phase_ms the shortest phase, default 200; file reads a .ttd file or a recording's "
        "folder without loading it - the answer a load would give - and branch picks its line). "
        "'find_event' (when did it happen: one call instead of memory_at / coverage_scan / seek loops; find = mem "
        "(addr, cond changed | increased | decreased | equals | becomes | differs | bit_set | bit_clear with value / "
        "bit, size 1 or 2, exact=true follows every CPU write), screen (cond change with min_changed % of the picture, "
        "default 50, or cleared), exec (addr [addr_to]), port (dir in | out, port, port_mask, value), border (value: a "
        "colour) or key (key name, pressed=false for releases); order first (default) or last, from_frame / to_frame, "
        "limit 1..100; the answer is one line per hit: frame+tinframe, PC, the instruction, before -> after and why; "
        "'more' gives the frame to continue from; frames are filtered from the stored history, only hit frames are "
        "replayed, the machine stays where it was). "
        "'explain_frame' (what one frame did: one call instead of memory_diff + find_last per range + port_events + "
        "stepping; frame (default: the current one); the answer: the time split (ISR / HALT / code), the routines by "
        "time from the call structure (calls, inclusive and own T, instructions, caller), the interrupt (IM, vector, "
        "entry, T, where it returned), paging changes, ports per device (count, values, keys seen down), the memory "
        "changed per range (screen pixels / attributes, stack, RAM) with its writers, the screen % changed and the "
        "border colours, keys held / pressed, markers; sections picks some ('routines,memory'), limit entries per "
        "list (default 8); one replay of the frame, the machine stays where it was). "
        "'inputs' (the recorded input of from_frame..to_frame on branch's lineage, default the active branch's whole "
        "history: the holds as spans from press to release - keyboard keys, kempston / pad / connector buttons, mouse "
        "buttons, panel switches; held = not released by the end - and the events with the controls each pressed or "
        "released; input_kinds picks event kinds ('key,joystick'), limit events and spans each (default 1000); reads "
        "the journals only: nothing moves, a recording goes on). "
        "'watches' (the session's watch list, at most 16 memory variables kept with the recording - TTD Studio draws "
        "each as a track, memory_series ranges reads them: watch_op list (default) | add (name, addr, space cpu or "
        "ramN, size 1|2, watch_signed, watch_format dec|hex|bin, watch_view values|graph, position) | update (name, "
        "rename and the fields to change) | remove (name) | move (name, position; 0 is the first) | set (watches: the "
        "whole list as objects {name, space, address, page, size, signed, format, view}) | clear; every answer is the "
        "list with its revision). "
        "'activity' (memory activity as an address x time grid from the coverage index: from_frame..to_frame, default "
        "the whole history, in columns time buckets (default 200) and address bands (rows over 64 KB for space cpu, "
        "default 32; page_rows per page for space ram, default 8), "
        "per cell the distinct addresses written / read / executed; space cpu = the 64 KB as the CPU saw it, ram = per "
        "physical page touched, omitted = cpu when the frames carry the CPU's mapping (a live recording) else ram; "
        "activity_kinds picks kinds ('written,read'); the text names the busiest bands per kind and their frames; "
        "reads the index only). "
        "'diff' (what differs between two moments: one call instead of seek + registers + memory reads at each end "
        "+ memory_diff + find_last per range; from_frame (from_tinframe) and to_frame (to_tinframe; default: the "
        "current position), any T inside a frame; the answer: the registers, latches and 8K slot mapping that "
        "differ, the RAM changed in ranges (screen pixels / attributes, RAM per page) with the bytes of short ranges "
        "and the last CPU write in between (time, PC, instruction), the screen % changed and the border, the devices "
        "whose state differs with the fields that changed in each (values of short ones; free-running counters such "
        "as AY tone phases listed apart, 'only counters' when nothing else moved), the frames / T / keys / markers in between; sections picks some ('cpu,memory'), limit "
        "entries per list (default 16), writers=false skips the write search; the machine stays where it was). "
        "'replay_check' (does the replay reproduce the recording: each frame of from_frame..to_frame (default: the "
        "whole history) replayed from its checkpoint and compared with the next checkpoint, taken live; stride checks "
        "every n-th frame; the answer counts checked / matched / diverged / skipped frames (a barrier inside, a cut at "
        "the end, no next checkpoint) and lists up to limit diverged frames (default 8) with what differs: cpu and "
        "chipset fields with both values, ram pages, devices and device regions with the bytes that differ; stops "
        "after limit diverged frames; the machine stays where it was). "
        "'seek_check_on' / 'seek_check_off' (off by default): every seek also replay-checks the frame it lands in, "
        "its answer says whether that frame's replay diverged; status counts seek_checks and seek_check_divergences. "
        "'cause_chain' (why does a byte or a register hold its value: one call instead of find_last + disassemble + "
        "reverse_step loops; addr (with phys_page) or reg (A, HL, IX, SP, E'...), at frame / tinframe (default: the "
        "current position); the answer is the chain back from the value, one line per link: the instruction that "
        "wrote it (time, PC, text) and its inputs, followed as deep as depth (default 4) and max_links (default 32) "
        "allow, down to constants, port reads, interrupt pushes and the session's initial memory; a register's "
        "producer is searched back up to max_frames frames (default 50); flags=true follows F too; the machine "
        "stays where it was). "
        "'backtrace' (the call stack at frame / tinframe, default the current position: one call instead of "
        "reverse_step + reverse_continue loops; each return address above SP with the CALL / RST / interrupt that "
        "pushed it, when, and the routine it entered, innermost first, one line per frame; depth frames (default 16, "
        "at most 64), max_slots stack words (default 256); the machine stays where it was). "
        "Write journal (who wrote an address last, answered at once; off by default): 'journal_on' / 'journal_off' "
        "switch it at any moment, also while recording (each on-off span is a segment); 'journal_build' builds it by "
        "replaying frames from_frame..to_frame (default: the whole session; about 2-4 ms per frame; not while "
        "recording); 'journal_build_cancel' stops a build that runs. find_last works without it too: outside the journal it replays one frame. "
        "Reads of the past (the machine does not move; memory_at at a frame start, memory_diff and memory_series read "
        "the store: a running machine runs on and a recording keeps recording, while a tinframe read or screen_at "
        "pauses both): 'memory_at' (bytes of space at frame: the state at the start of "
        "that frame, before its first instruction - the answer says so in words, with at_tinframe where the CPU "
        "stood; with tinframe: inside the frame; space cpu without frame: the machine now), 'memory_series' (one call "
        "instead of a memory_at loop: memory_ranges at the start of every frame from_frame..to_frame by step (default: "
        "the whole history) or of the frames listed, in one walk of the checkpoints; changes_only keeps only the frames "
        "where a range changed; limit rows (default 1000), max_bytes; past them the answer says next_from_frame), "
        "'screen_at' (a past frame as a picture: which shown (default: the frame's final picture, as seeking there "
        "shows it), normal or shadow (RAM page 5 / 7 at the frame's end); screen_format png (an image) or bitmap / "
        "attributes / raw bytes; names the screen shown at the frame's start and end and where it flipped).";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["target"]["description"] = "Emulator id, or 'auto' to reuse the single instance";
    schema["properties"]["journal"]["type"] = "boolean";
    schema["properties"]["journal"]["description"] =
        "start: also record the write journal (default false). find_last for writes then answers at once; without "
        "it, it replays one frame";
    schema["properties"]["black_box"]["type"] = "boolean";
    schema["properties"]["black_box"]["description"] =
        "start: record as the black box (the engine): keep the last 'minutes'; turbo and a host speed above 1x stay "
        "free (the recording stops before them, history kept). Default false: an explicit recording, which holds 1x "
        "and records through turbo";
    schema["properties"]["minutes"]["type"] = "integer";
    schema["properties"]["minutes"]["minimum"] = 1;
    schema["properties"]["minutes"]["maximum"] = 1440;
    schema["properties"]["minutes"]["description"] = "start with black_box: the minutes the black box keeps (default 5)";
    schema["properties"]["history_frames"]["type"] = "integer";
    schema["properties"]["history_frames"]["minimum"] = 0;
    schema["properties"]["history_frames"]["description"] =
        "start / history_limit: keep at most this many frames of history (one checkpoint each); 0 = no limit";
    schema["properties"]["history_bytes"]["type"] = "integer";
    schema["properties"]["history_bytes"]["minimum"] = 0;
    schema["properties"]["history_bytes"]["description"] =
        "start / history_limit: keep the history's checkpoint data under this many bytes; 0 = no limit";
    schema["properties"]["reason"]["type"] = "string";
    schema["properties"]["reason"]["description"] =
        "invalidate: free-text reason echoed back and logged; branch_create: why the branch was made (kept as "
        "'create: <reason>')";
    schema["properties"]["label"]["type"] = "string";
    schema["properties"]["label"]["description"] =
        "Bookmark label for bookmark_add / bookmark_note / bookmark_delete / seek_bookmark (non-empty, at most 63 "
        "characters)";
    schema["properties"]["note"]["type"] = "string";
    schema["properties"]["note"]["description"] =
        "bookmark_add / bookmark_note: what the agent learned at this moment (at most 4096 characters); bookmark_note "
        "replaces it, or appends it as a new line with append=true. branch_update: the branch's note (replaces it); "
        "branch_create: the new branch's note";
    schema["properties"]["append"]["type"] = "boolean";
    schema["properties"]["append"]["description"] = "bookmark_note: add 'note' as a new line instead of replacing it";
    schema["properties"]["tags"]["type"] = "array";
    schema["properties"]["tags"]["items"]["type"] = "string";
    schema["properties"]["tags"]["description"] =
        "bookmark_add / bookmark_note / branch_update / branch_create: tags (at most 8, each 1..31 of A-Z a-z 0-9 _ . -); "
        "bookmark_note and branch_update replace them";
    schema["properties"]["add_tags"]["type"] = "array";
    schema["properties"]["add_tags"]["items"]["type"] = "string";
    schema["properties"]["add_tags"]["description"] = "bookmark_note / branch_update: tags to add";
    schema["properties"]["remove_tags"]["type"] = "array";
    schema["properties"]["remove_tags"]["items"]["type"] = "string";
    schema["properties"]["remove_tags"]["description"] = "bookmark_note / branch_update: tags to remove";
    schema["properties"]["color"]["type"] = "integer";
    schema["properties"]["color"]["description"] =
        "bookmark_add / bookmark_note: the bookmark's color; branch_update: the branch's color. An index 0..31 into "
        "the tag palette; -1 clears it";
    schema["properties"]["rename"]["type"] = "string";
    schema["properties"]["rename"]["description"] =
        "bookmark_note: the bookmark's new label; branch_update: the branch's new name";
    schema["properties"]["branch"]["type"] = "string";
    schema["properties"]["branch"]["description"] =
        "branch_info / branch_switch / branch_update / branch_delete: the branch - its id (0 = the trunk), its GUID or "
        "its name; branch_create: fork on this branch (at frame / tinframe on it, default its end); timeline with "
        "file: the file's branch to read (default the one it saved as active); inputs: whose lineage (default the active "
        "branch)";
    schema["properties"]["to"]["type"] = "string";
    schema["properties"]["to"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* to : {"previous", "next_sibling", "prev_sibling"})
        schema["properties"]["to"]["enum"].append(to);
    schema["properties"]["to"]["description"] =
        "branch_switch without 'branch': previous = the branch left last (repeated calls walk further back), "
        "next_sibling / prev_sibling = the next / previous branch at the nearest fork of the active lineage, by creation";
    schema["properties"]["scope"]["type"] = "string";
    schema["properties"]["scope"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["scope"]["enum"].append("all");
    schema["properties"]["scope"]["enum"].append("lineage");
    schema["properties"]["scope"]["description"] =
        "branch_list: all branches (default) or only the active branch's lineage";
    schema["properties"]["created_by"]["type"] = "string";
    schema["properties"]["created_by"]["description"] =
        "branch_list / branch_prune: only the branches whose creator starts with it (user, agent, analyzer, mcp); "
        "branch_create: who creates it (default mcp)";
    schema["properties"]["name_prefix"]["type"] = "string";
    schema["properties"]["name_prefix"]["description"] = "branch_list: only the branches whose name starts with it";
    schema["properties"]["pinned"]["type"] = "boolean";
    schema["properties"]["pinned"]["description"] =
        "branch_list / branch_prune: only the pinned (true) or unpinned (false) branches; branch_update / "
        "branch_create: pin or unpin (a pinned "
        "branch survives a delete without force)";
    schema["properties"]["force"]["type"] = "boolean";
    schema["properties"]["force"]["description"] = "branch_delete: pinned branches go too";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] = "branch_create: the new branch's name (default 'branch N')";
    schema["properties"]["run"]["type"] = "string";
    schema["properties"]["run"]["description"] =
        "branch_create: a run id grouping the branches of one analysis (1..63 of A-Z a-z 0-9 _ . -); branch_list / "
        "branch_prune: only the branches of that run";
    schema["properties"]["run_frames"]["type"] = "integer";
    schema["properties"]["run_frames"]["minimum"] = 0;
    schema["properties"]["run_frames"]["maximum"] = 10000;
    schema["properties"]["run_frames"]["description"] =
        "branch_create: frames to run on the new branch (recorded into it; default 0, at most 10000)";
    schema["properties"]["input"]["type"] = "array";
    schema["properties"]["input"]["items"]["type"] = "string";
    schema["properties"]["input"]["description"] =
        "branch_create with run_frames: the keys to press, each 'frame:key[+key][:hold|:down|:up]' - frame counted from "
        "the branch start (0 = the first run frame), key names as the keyboard action ('a', 'enter', 'space', "
        "'caps', 'sym') or joy.<button> (up, down, left, right, fire), hold in frames (default 2, 1..1000), down / up "
        "hold or release until told; 'frame:release_all' lets every key and button go";
    schema["properties"]["poke"]["type"] = "array";
    schema["properties"]["poke"]["items"]["type"] = "string";
    schema["properties"]["poke"]["description"] =
        "branch_create: bytes written at the fork before the run, each 'address=byte' (a tool edit the branch records)";
    schema["properties"]["regs"]["type"] = "array";
    schema["properties"]["regs"]["items"]["type"] = "string";
    schema["properties"]["regs"]["description"] =
        "branch_create: CPU registers set at the fork before the run, each 'name=value' ('pc=0x8000', 'a=5')";
    schema["properties"]["read"]["type"] = "array";
    schema["properties"]["read"]["items"]["type"] = "string";
    schema["properties"]["read"]["description"] =
        "branch_create: Z80 memory to read after the run, each 'addr[:len]' (len 1..256, default 1; '0x..' / '#..' "
        "hex)";
    schema["properties"]["go_back"]["type"] = "boolean";
    schema["properties"]["go_back"]["description"] =
        "branch_create: return to the branch and moment the call started from afterwards (default false: stay at the "
        "new branch's end)";
    schema["properties"]["media"]["type"] = "string";
    schema["properties"]["media"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* media : {"ask", "empty", "keep"})
        schema["properties"]["media"]["enum"].append(media);
    schema["properties"]["media"]["description"] =
        "branch_create: when the inserted media changed after the fork - 'ask' (default: the answer names the choice), "
        "'empty' (the media of the fork moment) or 'keep' (the media inserted now)";
    schema["properties"]["dry_run"]["type"] = "boolean";
    schema["properties"]["dry_run"]["description"] =
        "branch_prune: list what would be deleted without deleting (default true)";
    for (const char* key : {"min_length", "max_length", "created_after", "created_before"})
    {
        schema["properties"][key]["type"] = "integer";
        schema["properties"][key]["minimum"] = 0;
    }
    schema["properties"]["min_length"]["description"] = "branch_list / branch_prune: only branches at least this many frames long";
    schema["properties"]["max_length"]["description"] = "branch_list / branch_prune: only branches at most this many frames long";
    schema["properties"]["created_after"]["description"] =
        "branch_list / branch_prune: only branches created at or after this time (Unix seconds)";
    schema["properties"]["created_before"]["description"] =
        "branch_list / branch_prune: only branches created before this time (Unix seconds)";
    schema["properties"]["async"]["type"] = "boolean";
    schema["properties"]["async"]["description"] =
        "dump, load, probe_frames, memory_series, journal_build, export_clip, find_last, reverse_continue: run it "
        "as a job (default false): the answer is the job id at once; the jobs tool (action 'wait', job=<id>) waits "
        "for the result. find_last / reverse_continue: use it for a search that may replay a long window (an "
        "address or PC that is rarely touched, a condition that rarely holds, no from_frame: about 1 ms per "
        "frame of history); the job shows frames done of the window and hits so far, jobs action 'cancel' stops it "
        "at the next frame with what it found (cancelled, next_before to go on) and the machine where it stood. "
        "Other long verbs: jobs action 'start'";
    schema["properties"]["lineage"]["type"] = "boolean";
    schema["properties"]["lineage"]["description"] =
        "dump: only the active branch's lineage, as one linear history (default false: every branch)";
    schema["properties"]["watch"]["type"] = "array";
    schema["properties"]["watch"]["items"]["type"] = "string";
    schema["properties"]["watch"]["description"] =
        "bookmark_add: addresses whose bytes are kept with the bookmark, 'address[:length]' ('#A130', '0xA140:4'; "
        "at most 8, length 1..16)";
    schema["properties"]["tag"]["type"] = "string";
    schema["properties"]["tag"]["description"] =
        "bookmark_list / bookmark_export: only the bookmarks with this tag; branch_list / branch_prune: only the "
        "branches with it";
    schema["properties"]["title"]["type"] = "string";
    schema["properties"]["title"]["description"] = "bookmark_export: the heading (the game or the task)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* format : {"markdown", "profile", "json"})
    {
        schema["properties"]["format"]["enum"].append(format);
    }
    schema["properties"]["format"]["description"] =
        "bookmark_export: markdown (a WALKTHROUGH section, default), profile (comment lines for a game profile's "
        "header) or json";
    schema["properties"]["frame"]["type"] = "integer";
    schema["properties"]["frame"]["description"] =
        "Frame number: target for seek (required), optional start point for resume (default: the current point), optional position for bookmark_add "
        "(default: current position), frame to test for coverage_probe, the moment for cause_chain (default: the "
        "current position), the frame for explain_frame (default: the current one), the moment for backtrace (default: "
        "the current position), the moment on the branch for branch_switch (default: its end), the fork moment for "
        "branch_create (default: the current one)";
    schema["properties"]["tinframe"]["type"] = "integer";
    schema["properties"]["tinframe"]["description"] =
        "T-states within 'frame' for seek / resume / bookmark_add / branch_switch / branch_create (default 0). A seek without it lands at the frame's end "
        "on the engine (the frame's final state and picture); give 0 for the frame's start. memory_at: a point inside "
        "'frame' (default 0 = the frame's start; ram, vram and cache only: the frame's writes up to it are applied)";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["description"] = "reverse_step: number of instructions to step back (give count, tstates OR scanlines); "
                                                   "card_step: card instructions to step (negative: back; default 1)";
    schema["properties"]["cpu"]["type"] = "string";
    schema["properties"]["cpu"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* cpu : {"gs", "neogs", "ms", "multisound"})
        schema["properties"]["cpu"]["enum"].append(cpu);
    schema["properties"]["cpu"]["description"] =
        "card_seek / card_step / card_reverse_continue / card_reverse_step_over / card_step_over / card_step_out / "
        "card_run_to_cursor / card_position (reverse_step_over "
        "with cpu: as card_reverse_step_over): the sound card's CPU (gs and neogs: the "
        "General Sound slot; ms and multisound: the ZX-MultiSound's GS)";
    schema["properties"]["instruction"]["type"] = "integer";
    schema["properties"]["instruction"]["description"] =
        "card_seek: the card CPU's instruction count to stand at (card_position and every card reply name it)";
    schema["properties"]["max_frames"]["type"] = "integer";
    schema["properties"]["max_frames"]["description"] =
        "card_reverse_continue: frames searched back at most (default 1000); card_run_to_cursor: frames searched "
        "forward at most (default 1000); truncated in the reply when reached";
    schema["properties"]["scanlines"]["type"] = "integer";
    schema["properties"]["scanlines"]["description"] =
        "reverse_step: scanlines to step back (the machine's line length each); lands on the nearest instruction start "
        "at or before the target";
    schema["properties"]["tstates"]["type"] = "integer";
    schema["properties"]["tstates"]["description"] =
        "reverse_step: T-states to step back; lands on the nearest instruction start at or before the target";
    schema["properties"]["pcs"]["type"] = "array";
    schema["properties"]["pcs"]["items"]["type"] = "string";
    schema["properties"]["pcs"]["description"] =
        "reverse_continue: reverse breakpoints - PC addresses as integers or '0x8000' strings (non-empty)";
    schema["properties"]["all"]["type"] = "boolean";
    schema["properties"]["all"]["description"] =
        "reverse_continue / find_last: every hit newest first (up to limit, default 100, at most 10000) instead of the "
        "newest one; the machine is not moved. A truncated list gives next_before: pass it as 'before' for the next page";
    schema["properties"]["first_per_pc"]["type"] = "boolean";
    schema["properties"]["first_per_pc"]["description"] =
        "reverse_continue: the list as with all, one hit per PC (its newest) - when did each of these PCs last run; "
        "the walk ends once every PC has its hit";
    schema["properties"]["condition"]["type"] = "string";
    schema["properties"]["condition"]["description"] =
        "reverse_continue: only hits where this breakpoint condition holds at the instruction's start (the language "
        "of breakpoint conditions, e.g. 'A == 5 && M(#5C78) > 3'); x@prev is refused, HITS reads 0";
    schema["properties"]["changes_only"]["type"] = "boolean";
    schema["properties"]["changes_only"]["description"] =
        "find_last (access write): skip writes that store the byte already there; each hit gives old_value. "
        "memory_series: only the frames where a range differs from the frame read before (the first always)";
    schema["properties"]["before"]["type"] = "integer";
    schema["properties"]["before"]["description"] =
        "find_last / reverse_continue: at or before this machine time (T-states, the hits' 't'); instead of before_frame";
    schema["properties"]["order"]["type"] = "string";
    schema["properties"]["order"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["order"]["enum"].append("oldest");
    schema["properties"]["order"]["enum"].append("newest");
    schema["properties"]["order"]["enum"].append("first");
    schema["properties"]["order"]["enum"].append("last");
    schema["properties"]["order"]["description"] =
        "coverage_scan: the list keeps the first 'limit' matches oldest first (default) or newest first; find_event: "
        "first (default, = oldest) or last (= newest)";
    schema["properties"]["sections"]["type"] = "string";
    schema["properties"]["sections"]["description"] =
        "explain_frame: comma list of time, routines, interrupt, paging, ports, memory, screen, input, markers "
        "(default all); diff: cpu, paging, memory, screen, devices, between (default all)";
    schema["properties"]["from_tinframe"]["type"] = "integer";
    schema["properties"]["from_tinframe"]["description"] = "diff: T inside from_frame (default 0)";
    schema["properties"]["to_tinframe"]["type"] = "integer";
    schema["properties"]["to_tinframe"]["description"] = "diff: T inside to_frame (default 0)";
    schema["properties"]["writers"]["type"] = "boolean";
    schema["properties"]["writers"]["description"] = "diff: the last write in between per memory range (default true)";
    schema["properties"]["find"]["type"] = "string";
    schema["properties"]["find"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* e : {"mem", "screen", "exec", "port", "border", "key"})
        schema["properties"]["find"]["enum"].append(e);
    schema["properties"]["find"]["description"] = "find_event: the kind of event (see 'action')";
    schema["properties"]["cond"]["type"] = "string";
    schema["properties"]["cond"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* e : {"changed", "increased", "decreased", "equals", "becomes", "differs", "bit_set", "bit_clear",
                          "change", "cleared"})
        schema["properties"]["cond"]["enum"].append(e);
    schema["properties"]["cond"]["description"] =
        "find_event: mem - changed (default), increased, decreased, equals / becomes / differs (value), bit_set / "
        "bit_clear (bit); screen - change (default), cleared";
    schema["properties"]["size"]["type"] = "integer";
    schema["properties"]["size"]["description"] = "find_event mem: 1 or 2 bytes, little endian (default 1)";
    schema["properties"]["bit"]["type"] = "integer";
    schema["properties"]["bit"]["description"] = "find_event mem: the bit of bit_set / bit_clear";
    schema["properties"]["exact"]["type"] = "boolean";
    schema["properties"]["exact"]["description"] =
        "find_event mem: every CPU write instead of frame boundaries (also a change undone within one frame)";
    schema["properties"]["min_changed"]["type"] = "integer";
    schema["properties"]["min_changed"]["description"] = "find_event screen: percent of the picture's bytes, 0..100 (default 50)";
    schema["properties"]["dir"]["type"] = "string";
    schema["properties"]["dir"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["dir"]["enum"].append("in");
    schema["properties"]["dir"]["enum"].append("out");
    schema["properties"]["dir"]["description"] = "find_event port: in or out (default out)";
    schema["properties"]["key"]["type"] = "string";
    schema["properties"]["key"]["description"] = "find_event key: a ZX key name (SPACE, Q, CAPS, ENTER, ...; default any key)";
    schema["properties"]["pressed"]["type"] = "boolean";
    schema["properties"]["pressed"]["description"] = "find_event key: presses (default true) or releases";
    schema["properties"]["ranges"]["type"] = "boolean";
    schema["properties"]["ranges"]["description"] =
        "coverage_scan: runs of consecutive matching frames [from, to] instead of single frames (limit counts runs)";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "dump / load / file_info: .ttd file path (load also takes a recording's folder under ~/.unreal-ng/ttd/, or "
        "one of its segment files: the segments are joined); export_clip: the clip's directory (created if missing); "
        "bookmark_export: the file the text is also written to. Resolved by the emulator process (its machine and "
        "working directory)";
    schema["properties"]["addr"]["type"] = "string";
    schema["properties"]["addr"]["description"] =
        "find_last: single Z80 address (integer, '0x5800', '#5800' or '$5800'); with space vram / cache an offset in "
        "that memory. cause_chain: the memory byte to explain. memory_at / memory_series: a Z80 address (space cpu, "
        "with length) instead of space + offset / memory_ranges. card_run_to_cursor: the cursor's address on the card";
    schema["properties"]["space"]["type"] = "string";
    schema["properties"]["space"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* space : {"ram", "vram", "cache", "cpu"})
        schema["properties"]["space"]["enum"].append(space);
    schema["properties"]["space"]["description"] =
        "find_last / coverage_probe / coverage_scan: the memory searched - ram (Z80 addresses, default), vram (the "
        "Sprinter's 256 KB video RAM) or cache (its 64 KB fast RAM); for vram / cache addr / addr_from / addr_to are "
        "offsets inside one 16 KB page. memory_at / memory_diff (required): ram (all RAM pages back to back, page N at "
        "N x 0x4000 - on a 48K machine Z80 0xC000 is page 0), ramN, or any memory the session records by name or alias "
        "(sprinter.vram / vram, cache, neogs.ram, gs.ram, moonsound.wave, evo.flash ...). memory_at space cpu: Z80 "
        "addresses as the CPU saw them at frame / tinframe, with the four windows' ROM / RAM pages; without frame (or at "
        "the machine's own frame past the history) the machine as it stands now - no recording needed. activity: cpu or ram "
        "(omitted: cpu when mapped, else ram)";
    schema["properties"]["offset"]["type"] = "string";
    schema["properties"]["offset"]["description"] =
        "memory_at: byte offset in the space (number, '0x..', '#..'), default 0; space cpu: the Z80 address. "
        "branch_list: rows to skip";
    schema["properties"]["length"]["type"] = "integer";
    schema["properties"]["length"]["description"] = "memory_at: bytes, default 256, at most 65536; memory_series with addr: bytes, default 1";
    schema["properties"]["memory_ranges"]["type"] = Json::Value(Json::arrayValue);
    schema["properties"]["memory_ranges"]["type"].append("string");
    schema["properties"]["memory_ranges"]["type"].append("array");
    schema["properties"]["memory_ranges"]["description"] =
        "memory_series (required): '[space:]offset:length' items, e.g. '0x5B00:32, ram7:0x1800:768' (space cpu when "
        "absent: Z80 addresses through the paging then; ram, ramN or a memory's name), or a list of such strings or of "
        "{space, address | offset, page, length}; at most 16 ranges, 65536 bytes per frame";
    schema["properties"]["step"]["type"] = "integer";
    schema["properties"]["step"]["description"] = "memory_series: frames between rows (default 1)";
    schema["properties"]["frames"]["type"] = "array";
    schema["properties"]["frames"]["items"]["type"] = "integer";
    schema["properties"]["frames"]["description"] =
        "memory_series: the frames to read, ascending (instead of from_frame / to_frame / step)";
    schema["properties"]["data_format"]["type"] = "string";
    schema["properties"]["data_format"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* f : {"hex", "base64", "values"})
        schema["properties"]["data_format"]["enum"].append(f);
    schema["properties"]["data_format"]["description"] =
        "memory_series: the bytes as hex (default here: readable in the text), base64 or a list of numbers";
    schema["properties"]["max_bytes"]["type"] = "integer";
    schema["properties"]["max_bytes"]["description"] =
        "memory_series: row bytes per answer before encoding (default 1 MiB, at most 16 MiB)";
    schema["properties"]["which"]["type"] = "string";
    schema["properties"]["which"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* w : {"shown", "normal", "shadow"})
        schema["properties"]["which"]["enum"].append(w);
    schema["properties"]["which"]["description"] =
        "screen_at: shown (default: the frame's final picture with the border), normal (RAM page 5) or shadow (RAM "
        "page 7, 128K-class machines) at the frame's end";
    schema["properties"]["screen_format"]["type"] = "string";
    schema["properties"]["screen_format"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* f : {"png", "bitmap", "attributes", "raw"})
        schema["properties"]["screen_format"]["enum"].append(f);
    schema["properties"]["screen_format"]["description"] =
        "screen_at: png (default: an image) or the screen's bytes - bitmap (6144), attributes (768), raw (6912)";
    schema["properties"]["area"]["type"] = "string";
    schema["properties"]["area"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* a : {"full", "screen"})
        schema["properties"]["area"]["enum"].append(a);
    schema["properties"]["area"]["description"] = "screen_at (which shown, png): full (with the border, default) or screen";
    schema["properties"]["access"]["type"] = "string";
    schema["properties"]["access"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* access : {"write", "read", "execute", "io"})
    {
        schema["properties"]["access"]["enum"].append(access);
    }
    schema["properties"]["access"]["description"] = "find_last: access kind to search for (default 'write')";
    schema["properties"]["value"]["type"] = "string";
    schema["properties"]["value"]["description"] =
        "find_last: only accesses of this byte value (0..255; for writes the value written); port_events: "
        "(value & value_mask) == value";
    schema["properties"]["event"]["type"] = "string";
    schema["properties"]["event"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* e : {"key", "ear", "ay-read", "ay-write", "ay-select", "border", "beeper", "in", "out"})
        schema["properties"]["event"]["enum"].append(e);
    schema["properties"]["event"]["description"] = "port_events: what to find (see 'action')";
    schema["properties"]["event_arg"]["type"] = "string";
    schema["properties"]["event_arg"]["description"] =
        "port_events: key name for 'key' (a named key counts only in reads of its half-row alone; none = any key), "
        "AY register 0..15 for the ay events";
    schema["properties"]["newest"]["type"] = "boolean";
    schema["properties"]["newest"]["description"] = "port_events: the last hits, newest first, instead of the first";
    schema["properties"]["port"]["type"] = "string";
    schema["properties"]["port"]["description"] = "port_events: (port & port_mask) == port; alone: an exact port";
    schema["properties"]["port_mask"]["type"] = "string";
    schema["properties"]["value_mask"]["type"] = "string";
    schema["properties"]["match"]["type"] = "string";
    schema["properties"]["match"]["description"] = "port_events value test: any | equals | any-clear | any-set";
    schema["properties"]["trigger"]["type"] = "string";
    schema["properties"]["trigger"]["description"] =
        "port_events: every | rising (the test starts passing) | change (the masked value changes), per port";
    schema["properties"]["ay_register"]["type"] = "integer";
    schema["properties"]["ay_register"]["description"] = "port_events: only while this AY register is selected";
    schema["properties"]["stream_mask"]["type"] = "string";
    schema["properties"]["stream_mask"]["description"] =
        "port_events: address bits that separate streams for rising/change (0xFFFF every port, 0x0001 the ULA)";
    schema["properties"]["context"]["type"] = "boolean";
    schema["properties"]["context"]["description"] =
        "port_events: each hit's registers and stack_top at its instruction (replayed; default on, off while a "
        "recording runs - true pauses it; not with file). bookmark_add: take the moment's registers, instruction "
        "and watched bytes (default true)";
    schema["properties"]["file"]["type"] = "string";
    schema["properties"]["file"]["description"] =
        "port_events / timeline: a .ttd file on the emulator's machine (timeline: or a recording's folder) to read "
        "instead of the current session - it is not loaded, the session is untouched (works while recording)";
    schema["properties"]["pc_from"]["type"] = "string";
    schema["properties"]["pc_from"]["description"] = "find_last: only accesses made by code with PC >= pc_from";
    schema["properties"]["pc_to"]["type"] = "string";
    schema["properties"]["pc_to"]["description"] = "find_last: only accesses made by code with PC <= pc_to";
    schema["properties"]["before_frame"]["type"] = "integer";
    schema["properties"]["before_frame"]["description"] =
        "find_last / reverse_continue: search backward from this frame (at or before it, with before_tin) instead of "
        "the current position";
    schema["properties"]["before_tin"]["type"] = "integer";
    schema["properties"]["before_tin"]["description"] = "find_last / reverse_continue: T-states within before_frame (default 0)";
    schema["properties"]["from_frame"]["type"] = "integer";
    schema["properties"]["from_frame"]["description"] =
        "Starting frame for coverage_scan / coverage_rare / coverage_summary / port_events / probe_frames / journal_build / export_clip / inputs; the "
        "oldest frame find_last / reverse_continue look at; diff: the first moment";
    schema["properties"]["to_frame"]["type"] = "integer";
    schema["properties"]["to_frame"]["description"] =
        "Ending frame for coverage_scan / coverage_rare / coverage_summary / port_events / probe_frames / journal_build / export_clip / inputs; diff: "
        "the second moment (default: the current position)";
    schema["properties"]["chunk"]["type"] = "integer";
    schema["properties"]["chunk"]["description"] = "export_clip: frames per zstd chunk (default 500)";
    schema["properties"]["kind"]["type"] = "string";
    schema["properties"]["kind"]["description"] = "Coverage kind: 'executed', 'written', or 'read'";
    schema["properties"]["activity_kinds"]["type"] = "string";
    schema["properties"]["activity_kinds"]["description"] = "activity: comma list of executed, written, read (default all)";
    schema["properties"]["columns"]["type"] = "integer";
    schema["properties"]["columns"]["description"] = "activity: time buckets, 1..2000 (default 200)";
    schema["properties"]["rows"]["type"] = "integer";
    schema["properties"]["rows"]["description"] = "activity: bands over 64 KB for space cpu, a power of two 1..1024 (default 32)";
    schema["properties"]["page_rows"]["type"] = "integer";
    schema["properties"]["page_rows"]["description"] =
        "activity: bands per 16 KB page for space ram, a power of two 1..1024 (default 8)";
    schema["properties"]["watch_op"]["type"] = "string";
    schema["properties"]["watch_op"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* op : {"list", "add", "update", "remove", "move", "set", "clear"})
        schema["properties"]["watch_op"]["enum"].append(op);
    schema["properties"]["watch_op"]["description"] = "watches: what to do with the list (default list)";
    schema["properties"]["watch_page"]["type"] = "integer";
    schema["properties"]["watch_page"]["description"] = "watches: the page of a paged memory (or space 'ram7')";
    schema["properties"]["watch_signed"]["type"] = "boolean";
    schema["properties"]["watch_signed"]["description"] = "watches: the value is signed (default false)";
    schema["properties"]["watch_format"]["type"] = "string";
    schema["properties"]["watch_format"]["description"] = "watches: dec (default), hex or bin";
    schema["properties"]["watch_view"]["type"] = "string";
    schema["properties"]["watch_view"]["description"] = "watches: values (default, a bus view) or graph (a step line)";
    schema["properties"]["position"]["type"] = "integer";
    schema["properties"]["position"]["description"] = "watches add / move: the place in the list, 0 is the first";
    schema["properties"]["watches"]["type"] = "array";
    schema["properties"]["watches"]["items"]["type"] = "object";
    schema["properties"]["watches"]["description"] =
        "watches set: the whole list, objects {name, space, address, page, size, signed, format, view}";
    schema["properties"]["input_kinds"]["type"] = "string";
    schema["properties"]["input_kinds"]["description"] =
        "inputs: comma list of event kinds (default all): key, pc-key, joystick, mouse-buttons, mouse-move, "
        "mouse-wheel, mouse-counters, keyboard-reset, next-pad, connector-state, host-keys, front-panel-switch, "
        "gs-command, gs-data, gs-nmi, gs-reset-card, gs-reset, gs-read-data, net-event, net-frame, net-link-reset, "
        "midi-panic";
    schema["properties"]["addr_from"]["type"] = "string";
    schema["properties"]["addr_from"]["description"] =
        "Start Z80 address of a range for find_last or a coverage query (e.g. '0xBF00' or 48896)";
    schema["properties"]["addr_to"]["type"] = "string";
    schema["properties"]["addr_to"]["description"] =
        "End Z80 address (inclusive) of a range for find_last or a coverage query (e.g. '0xBFFF' or 49151)";
    schema["properties"]["phys_page"]["type"] = Json::Value(Json::arrayValue);
    schema["properties"]["phys_page"]["type"].append("integer");
    schema["properties"]["phys_page"]["type"].append("string");
    schema["properties"]["phys_page"]["description"] =
        "Optional physical RAM page (0..255), or 'rom' (code / data with no RAM page), for find_last, reverse_continue "
        "or a coverage query - picks the bank on paged machines; without it an address matches on every page";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["description"] =
        "Max results for coverage_scan and blocks for coverage_rare (default 200, at most 10000), port_events (default 100), find_last / "
        "reverse_continue with all (default 100, at most 10000), frames per probe for probe_frames (default 1000, at most "
        "10000), or max buckets for coverage_summary (default 100), entries per list for explain_frame (default 8, at "
        "most 100), events and spans each for inputs (default 1000, at most 100000) and diff (default 16, at most 200), diverged frames for replay_check (default 8, at most 200), "
        "rows for branch_list (default 1000; the answer text shows the first 20)";
    schema["properties"]["stride"]["type"] = "integer";
    schema["properties"]["stride"]["description"] = "replay_check: check every n-th frame of the range (default 1)";
    schema["properties"]["max_frames"]["type"] = "integer";
    schema["properties"]["max_frames"]["description"] =
        "coverage_rare: an address is rare when at most this many frames touched it (default 1, at most 1000); "
        "cause_chain: frames searched back for a register's producer (default 50, at most 1000); "
        "card_reverse_continue / card_run_to_cursor: frames searched at most (default 1000), truncated in the reply "
        "when reached";
    schema["properties"]["bucket_size"]["type"] = "integer";
    schema["properties"]["bucket_size"]["description"] = "Frames per bucket for coverage_summary / timeline (default: auto)";
    schema["properties"]["buckets"]["type"] = "boolean";
    schema["properties"]["buckets"]["description"] = "timeline: also return an overview of limit buckets (default false: the phases)";
    schema["properties"]["ports"]["type"] = "boolean";
    schema["properties"]["ports"]["description"] = "timeline: count the port records per device (default true)";
    schema["properties"]["min_phase_ms"]["type"] = "integer";
    schema["properties"]["min_phase_ms"]["description"] =
        "timeline: the shortest phase in ms of machine time, also the window frames are tagged over (default 200)";
    schema["properties"]["reg"]["type"] = "string";
    schema["properties"]["reg"]["description"] =
        "cause_chain: the register to explain - A F B C D E H L IXH IXL IYH IYL I R, a pair AF BC DE HL IX IY SP, or "
        "primed A' ... L' / AF' ... HL'";
    schema["properties"]["depth"]["type"] = "integer";
    schema["properties"]["depth"]["description"] =
        "cause_chain: links from the target to a leaf, 1..16 (default 4); backtrace: frames listed, 1..64 (default 16)";
    schema["properties"]["max_slots"]["type"] = "integer";
    schema["properties"]["max_slots"]["description"] = "backtrace: stack words looked at, 1..4096 (default 256)";
    schema["properties"]["max_links"]["type"] = "integer";
    schema["properties"]["max_links"]["description"] = "cause_chain: links in the whole tree, 1..256 (default 32)";
    schema["properties"]["flags"]["type"] = "boolean";
    schema["properties"]["flags"]["description"] = "cause_chain: follow F as an input too (default false: listed only)";
    schema["properties"]["probes"]["type"] = "array";
    schema["properties"]["probes"]["items"]["type"] = "object";
    schema["properties"]["probes"]["description"] =
        "probe_frames: the probes, as a game profile writes them - {probe: 'exec'|'read'|'write'|'port-in'|'port-out', "
        "address (a Z80 address, a RAM page offset with page, or the port), end (memory, inclusive), page (a RAM page), "
        "port_mask (ports), if (a condition such as 'VAL == 1' or 'A > 3')}; at most 16";
    schema["required"].append("action");

    registry.Register(
        "time_travel",
        "Time-travel debugging (TTD): record execution, then move backward and forward through it. Typical flow: "
        "'start' -> run the program (control_execution) -> 'stop' -> 'find_last' / 'reverse_continue' / 'seek' / step "
        "actions to inspect the past (inspect_state shows the machine at that point) -> 'resume' to continue live from "
        "there. While recording, the host speed is held at 1x and fast disk is off; turbo, turbo tape and fast tape stay "
        "on (a tape from zero loads in turbo inside the recording). A tape or disk load while "
        "recording is an event of the recording, and wipes a stopped session's history; a reset or a snapshot load "
        "ends the session and keeps its history; a ROM reload or model switch ends it and drops it; seek / step / "
        "find_last while recording pause it. Also: agent bookmarks and coverage index queries.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();

            // A file, not a session: no emulator instance to resolve
            if (action == "file_info")
            {
                const std::string path = args["path"].asString();
                if (path.empty())
                {
                    done(ToolResult::Error("Action 'file_info' requires 'path' (a .ttd file on the emulator's machine)"));
                    return;
                }
                CallAndSummarize("GET", "/api/v1/ttd/file-info?path=" + UrlEncodeSegment(path), nullptr, caller,
                                 [](const Json::Value& b) { return FormatTtdFileInfo(b); }, done);
                return;
            }

            const bool relativeSwitch = action == "branch_switch" && args["to"].isString() && !args["to"].asString().empty();
            if (!relativeSwitch && (action == "branch_info" || action == "branch_switch" || action == "branch_update" ||
                                    action == "branch_delete"))
            {
                const Json::Value& branch = args["branch"];
                if (!(branch.isIntegral() && !branch.isBool()) && !(branch.isString() && !branch.asString().empty()))
                {
                    done(ToolResult::Error("Action '" + action +
                                           "' requires 'branch' (an id, a GUID or a name; branch_list lists them)" +
                                           (action == "branch_switch" ? std::string(", or 'to'") : std::string())));
                    return;
                }
            }

            if (action == "bookmark_add" || action == "bookmark_note" || action == "bookmark_delete" ||
                action == "seek_bookmark")
            {
                const std::string label = args["label"].asString();
                if (label.empty())
                {
                    done(ToolResult::Error("Action '" + action + "' requires a non-empty 'label'"));
                    return;
                }
            }

            // Request bodies for the session / navigation actions are built and
            // validated here, before target resolution, so a malformed call
            // costs no HTTP round-trip
            auto body = std::make_shared<Json::Value>(Json::objectValue);
            std::string error;
            if (action == "start")
            {
                if (args.isMember("journal"))
                {
                    if (!args["journal"].isBool())
                    {
                        done(ToolResult::Error("'journal' must be true or false"));
                        return;
                    }
                    (*body)["journal"] = args["journal"].asBool();
                }
                if (args.isMember("black_box"))
                {
                    if (!args["black_box"].isBool())
                    {
                        done(ToolResult::Error("'black_box' must be true or false"));
                        return;
                    }
                    (*body)["black_box"] = args["black_box"].asBool();
                }
                if (args.isMember("minutes"))
                    (*body)["minutes"] = args["minutes"];
                if (args.isMember("history_frames"))
                    (*body)["history_limit_frames"] = args["history_frames"];
                if (args.isMember("history_bytes"))
                    (*body)["history_limit_bytes"] = args["history_bytes"];
            }
            else if (action == "journal_on" || action == "journal_off")
            {
                (*body)["enabled"] = action == "journal_on";
            }
            else if (action == "seek_check_on" || action == "seek_check_off")
            {
                (*body)["enabled"] = action == "seek_check_on";
            }
            else if (action == "journal_build")
            {
                if (args.isMember("from_frame"))
                    (*body)["from_frame"] = args["from_frame"];
                if (args.isMember("to_frame"))
                    (*body)["to_frame"] = args["to_frame"];
            }
            else if (action == "export_clip")
            {
                if (!args.isMember("from_frame") || !args.isMember("to_frame") || args["path"].asString().empty())
                {
                    done(ToolResult::Error("Action 'export_clip' requires 'from_frame', 'to_frame' and 'path' (a directory on "
                                           "the emulator's machine)"));
                    return;
                }
                (*body)["from"] = args["from_frame"];
                (*body)["to"] = args["to_frame"];
                (*body)["path"] = args["path"].asString();
                if (args.isMember("chunk"))
                    (*body)["chunk"] = args["chunk"];
            }
            else if (action == "history_limit")
            {
                if (args.isMember("history_frames"))
                    (*body)["frames"] = args["history_frames"];
                if (args.isMember("history_bytes"))
                    (*body)["bytes"] = args["history_bytes"];
            }
            else if (action == "invalidate")
            {
                if (args.isMember("reason"))
                {
                    (*body)["reason"] = args["reason"].asString();
                }
            }
            else if (action == "seek")
            {
                if (!args.isMember("frame"))
                {
                    done(ToolResult::Error("Action 'seek' requires 'frame' (use 'seek_bookmark' to seek by label)"));
                    return;
                }
                if (!CopyNumber(args, "frame", *body, error) || !CopyNumber(args, "tinframe", *body, error))
                {
                    done(ToolResult::Error(error));
                    return;
                }
            }
            else if (action == "resume")
            {
                if (!CopyNumber(args, "frame", *body, error) || !CopyNumber(args, "tinframe", *body, error))
                {
                    done(ToolResult::Error(error));
                    return;
                }
            }
            else if (action == "reverse_step")
            {
                if ((args.isMember("count") ? 1 : 0) + (args.isMember("tstates") ? 1 : 0) +
                        (args.isMember("scanlines") ? 1 : 0) != 1)
                {
                    done(ToolResult::Error("Action 'reverse_step' needs exactly one of 'count' (instructions), 'tstates' "
                                           "or 'scanlines'"));
                    return;
                }
                if (!CopyNumber(args, "count", *body, error) || !CopyNumber(args, "tstates", *body, error) ||
                    !CopyNumber(args, "scanlines", *body, error))
                {
                    done(ToolResult::Error(error));
                    return;
                }
            }
            else if (action == "reverse_continue")
            {
                if (!args["pcs"].isArray() || args["pcs"].empty())
                {
                    done(ToolResult::Error("Action 'reverse_continue' requires 'pcs': a non-empty array of PC addresses"));
                    return;
                }
                Json::Value pcs(Json::arrayValue);
                for (const Json::Value& pc : args["pcs"])
                {
                    Json::Value number = NumericOrHex(pc);
                    if (number.isNull() || !number.isUInt() || number.asUInt() > 0xFFFF)
                    {
                        done(ToolResult::Error("'pcs' entries must be addresses 0..65535 (integer or '0x....' string)"));
                        return;
                    }
                    pcs.append(number);
                }
                (*body)["pcs"] = pcs;
                if (!CopySearchListOptions(args, *body, error) || !CopyNumber(args, "before_frame", *body, error) ||
                    !CopyNumber(args, "before_tin", *body, error))
                {
                    done(ToolResult::Error(error));
                    return;
                }
                if (args.isMember("condition"))
                {
                    if (!args["condition"].isString())
                    {
                        done(ToolResult::Error("'condition' must be a string (a breakpoint condition)"));
                        return;
                    }
                    (*body)["condition"] = args["condition"];
                }
                if (args.isMember("changes_only"))
                {
                    done(ToolResult::Error("'changes_only' is a find_last option"));
                    return;
                }
            }
            else if (action == "card_seek" || action == "card_step" || action == "card_reverse_continue" ||
                     action == "card_reverse_step_over" || action == "card_step_over" || action == "card_step_out" ||
                     action == "card_run_to_cursor" || action == "card_position")
            {
                const std::string cpu = args.get("cpu", "").asString();
                if (cpu.empty() && action != "card_position")
                {
                    done(ToolResult::Error("Action '" + action + "' requires 'cpu': gs, neogs, ms or multisound"));
                    return;
                }
                if (!cpu.empty())
                    (*body)["cpu"] = cpu;
                if (action == "card_seek")
                {
                    if (!args.isMember("instruction"))
                    {
                        done(ToolResult::Error("Action 'card_seek' requires 'instruction' (the card CPU's instruction "
                                               "count; card_position shows the current one)"));
                        return;
                    }
                    if (!CopyNumber(args, "instruction", *body, error))
                    {
                        done(ToolResult::Error(error));
                        return;
                    }
                }
                else if (action == "card_step")
                {
                    const Json::Value count = args.isMember("count") ? NumericOrHex(args["count"]) : Json::Value(1);
                    if (count.isNull() || !count.isInt64() || count.asInt64() == 0)
                    {
                        done(ToolResult::Error("'count' must be a non-zero integer (negative: back)"));
                        return;
                    }
                    const int64_t n = count.asInt64();
                    (*body)["dir"] = n < 0 ? "back" : "forward";
                    (*body)["count"] = static_cast<Json::UInt64>(n < 0 ? 0 - static_cast<uint64_t>(n) : static_cast<uint64_t>(n));
                }
                else if (action == "card_step_over" || action == "card_step_out")
                {
                    (*body)["dir"] = "forward";
                    (*body)["kind"] = action == "card_step_over" ? "over" : "out";
                }
                else if (action == "card_run_to_cursor")
                {
                    const Json::Value addr = args.isMember("addr") ? NumericOrHex(args["addr"]) : Json::Value();
                    if (addr.isNull() || !(addr.isUInt() || addr.isUInt64()) || addr.asUInt64() > 0xFFFF)
                    {
                        done(ToolResult::Error("Action 'card_run_to_cursor' requires 'addr': the cursor's address on "
                                               "the card, 0..65535 (integer, '0x8000', '#8000' or '$8000')"));
                        return;
                    }
                    (*body)["dir"] = "forward";
                    (*body)["kind"] = "to";
                    (*body)["pc"] = addr;
                    if (!CopyNumber(args, "max_frames", *body, error))
                    {
                        done(ToolResult::Error(error));
                        return;
                    }
                }
                else if (action == "card_reverse_continue")
                {
                    if (!CopyNumber(args, "max_frames", *body, error))
                    {
                        done(ToolResult::Error(error));
                        return;
                    }
                }
            }
            else if (action == "reverse_step_over")
            {
                // With a card CPU: as card_reverse_step_over (main or none: the main CPU's)
                const std::string cpu = args.get("cpu", "").asString();
                if (!cpu.empty() && cpu != "main")
                    (*body)["cpu"] = cpu;
            }
            else if (action == "probe_frames")
            {
                if (!args["probes"].isArray() || args["probes"].empty())
                {
                    done(ToolResult::Error("Action 'probe_frames' requires 'probes': a non-empty array such as "
                                           "[{\"probe\": \"exec\", \"address\": \"0x8A14\"}]"));
                    return;
                }
                (*body)["probes"] = args["probes"];
                for (const char* field : {"from_frame", "to_frame", "limit"})
                    if (!CopyNumber(args, field, *body, error))
                    {
                        done(ToolResult::Error(error));
                        return;
                    }
            }
            else if (action == "memory_series")
            {
                // addr (+ length, default 1) as find_last and memory_access take it: one CPU range. Agents send it so
                Json::Value ranges = args["memory_ranges"];
                const Json::Value cpuAddr = args.isMember("addr") ? NumericOrHex(args["addr"]) : Json::Value();
                if (!args.isMember("memory_ranges") && (cpuAddr.isUInt() || cpuAddr.isUInt64()) && cpuAddr.asUInt64() <= 0xFFFF)
                {
                    const Json::Value length = args.isMember("length") ? NumericOrHex(args["length"]) : Json::Value(1u);
                    if (!(length.isUInt() || length.isUInt64()) || length.asUInt64() == 0 || length.asUInt64() > 65536)
                    {
                        done(ToolResult::Error("Action 'memory_series': 'length' must be 1..65536"));
                        return;
                    }
                    ranges = Hex16(cpuAddr.asUInt()) + ":" + std::to_string(length.asUInt64());
                }
                if (!(ranges.isString() || ranges.isArray()) || ranges.empty())
                {
                    done(ToolResult::Error("Action 'memory_series' requires 'memory_ranges', e.g. '0x5B00:32, "
                                           "ram7:0x1800:768' (from_frame / to_frame / step or frames optional)"));
                    return;
                }
                (*body)["ranges"] = ranges;
                (*body)["format"] = args.isMember("data_format") ? args["data_format"] : Json::Value("hex");
                for (const char* field : {"from_frame", "to_frame", "step", "frames", "changes_only", "limit", "max_bytes"})
                    if (args.isMember(field))
                        (*body)[field] = args[field];
            }
            else if (action == "screen_at")
            {
                if (!args.isMember("frame"))
                {
                    done(ToolResult::Error("Action 'screen_at' requires 'frame' (which, screen_format, area optional)"));
                    return;
                }
                (*body)["frame"] = args["frame"];
                if (args.isMember("which"))
                    (*body)["which"] = args["which"];
                if (args.isMember("screen_format"))
                    (*body)["format"] = args["screen_format"];
                if (args.isMember("area"))
                    (*body)["area"] = args["area"];
            }
            else if (action == "memory_at" || action == "memory_diff")
            {
                const bool at = action == "memory_at";
                // addr without space (as find_last and memory_access take it): the CPU's address space
                Json::Value space = args["space"];
                Json::Value offset = args["offset"];
                if (at && !args.isMember("space") && args.isMember("addr"))
                {
                    const Json::Value cpuAddr = NumericOrHex(args["addr"]);
                    if (!(cpuAddr.isUInt() || cpuAddr.isUInt64()) || cpuAddr.asUInt64() > 0xFFFF)
                    {
                        done(ToolResult::Error("Action 'memory_at': 'addr' must be a CPU address 0..65535 (or give 'space' and "
                                               "'offset')"));
                        return;
                    }
                    space = "cpu";
                    offset = cpuAddr;
                }
                // space cpu without frame: the machine now
                const bool cpuNow = at && space.isString() && space.asString() == "cpu";
                if (!space.isString() ||
                    (at ? !args.isMember("frame") && !cpuNow : !(args.isMember("from_frame") && args.isMember("to_frame"))))
                {
                    done(ToolResult::Error(at ? "Action 'memory_at' requires 'addr' (a CPU address) or 'space' + 'offset', "
                                                "and 'frame' (length optional; without frame a CPU address reads the "
                                                "machine now)"
                                              : "Action 'memory_diff' requires 'space', 'from_frame' and 'to_frame'"));
                    return;
                }
                (*body)["space"] = space;
                if (!offset.isNull())
                    (*body)["offset"] = offset;
                for (const char* field : {"frame", "tinframe", "length", "from_frame", "to_frame", "limit"})
                    if (args.isMember(field))
                        (*body)[field] = args[field];
                if (!at && args.isMember("tinframe"))
                {
                    done(ToolResult::Error("Action 'memory_diff' compares frame starts: it takes no 'tinframe'"));
                    return;
                }
            }
            else if (action == "find_last")
            {
                if (!args.isMember("addr") && !args.isMember("addr_from") && !args.isMember("addr_to") && !args.isMember("pc_from") &&
                    !args.isMember("pc_to") && !args.isMember("value"))
                {
                    done(ToolResult::Error("Action 'find_last' needs a search criterion: 'addr', 'addr_from'/'addr_to', "
                                           "'pc_from'/'pc_to' or 'value'"));
                    return;
                }
                // Address / value / PC fields go through verbatim: the WebAPI
                // parses numbers and "0x.."/"#.."/"$.." strings with range checks
                for (const char* field : {"addr", "addr_from", "addr_to", "value", "pc_from", "pc_to", "access", "space"})
                {
                    if (args.isMember(field))
                    {
                        (*body)[field] = args[field];
                    }
                }
                if (!CopySearchListOptions(args, *body, error) || !CopyNumber(args, "before_frame", *body, error) ||
                    !CopyNumber(args, "before_tin", *body, error))
                {
                    done(ToolResult::Error(error));
                    return;
                }
                if (args.isMember("first_per_pc"))
                {
                    done(ToolResult::Error("'first_per_pc' is a reverse_continue option"));
                    return;
                }
            }
            else if (action == "port_events")
            {
                if (!args["event"].isString())
                {
                    done(ToolResult::Error("Action 'port_events' requires 'event': key, ear, ay-read, ay-write, "
                                           "ay-select, border, beeper, in or out"));
                    return;
                }
                (*body)["event"] = args["event"];
                if (args.isMember("event_arg"))
                    (*body)["arg"] = args["event_arg"];
                if (args.isMember("from_frame"))
                    (*body)["from"] = args["from_frame"];
                if (args.isMember("to_frame"))
                    (*body)["to"] = args["to_frame"];
                // The rest go through verbatim: the WebAPI checks them
                for (const char* field : {"limit", "newest", "port", "port_mask", "value", "value_mask", "match",
                                          "trigger", "stream_mask", "ay_register", "file", "context"})
                {
                    if (args.isMember(field))
                        (*body)[field] = args[field];
                }
            }
            else if (action == "dump" || action == "load")
            {
                if (args["path"].asString().empty())
                {
                    done(ToolResult::Error("Action '" + action + "' requires 'path' (a .ttd file on the emulator's machine)"));
                    return;
                }
                (*body)["path"] = args["path"].asString();
                if (action == "dump" && args.isMember("lineage"))
                {
                    if (!args["lineage"].isBool())
                    {
                        done(ToolResult::Error("'lineage' must be true or false"));
                        return;
                    }
                    (*body)["lineage"] = args["lineage"].asBool();
                }
            }

            // A long action as a job (PLAN #122 S2): async=true answers {job, state} at once, `jobs` waits for it
            if (args.isMember("async"))
            {
                static const std::set<std::string> asyncActions = {"dump",          "load",          "probe_frames",
                                                                   "memory_series", "journal_build", "export_clip",
                                                                   "find_last",     "reverse_continue"};
                if (!args["async"].isBool())
                {
                    done(ToolResult::Error("'async' must be true or false"));
                    return;
                }
                if (args["async"].asBool() && asyncActions.count(action) == 0)
                {
                    done(ToolResult::Error("'async' is for dump, load, probe_frames, memory_series, journal_build, "
                                           "export_clip, find_last and reverse_continue; other long verbs: the jobs "
                                           "tool, action 'start'"));
                    return;
                }
                if (asyncActions.count(action) != 0)
                    (*body)["async"] = args["async"].asBool();
            }

            auto forward = [&caller, &args, action, body, done](const std::string& id) {
                if (action == "status")
                {
                    CallAndSummarize("GET", Endpoint(id, "/ttd/status"), nullptr, caller,
                                     [id](const Json::Value& b) { return "TTD on " + id + ": " + FormatTtdStatus(b); }, done);
                }
                else if (action == "start")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/start"), body.get(), caller, [id](const Json::Value& b) {
                        std::string text = b["already_active"].asBool() ? "TTD was already recording on " + id
                                                                        : "TTD recording started on " + id;
                        if (b["start_pending"].asBool())
                            text += " from the next frame boundary (the machine is stopped inside the sound card's "
                                    "run; state stays idle until it runs on)";
                        text += " (write journal ";
                        text += b["write_journal_enabled"].asBool() ? "on" : "off";
                        if (b["black_box"].asBool())
                            text += ", the black box: the last minutes are kept; turbo and host speed stay free - the "
                                    "recording stops before them, history kept). Run the program now "
                                    "(control_execution), then 'stop' to browse the history.";
                        else
                            text += "). Host speed is held at 1x and fast disk is off until 'stop'; turbo and fast "
                                    "tape stay (a tape loads in turbo). "
                                    "Run the program now (control_execution), then 'stop' to browse the history.";
                        return text;
                    }, done);
                }
                else if (action == "journal_on" || action == "journal_off")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/journal"), body.get(), caller, [id](const Json::Value& b) {
                        return "TTD write journal on " + id + ": " +
                               (b["write_journal_enabled"].asBool() ? "on" : "off") + ", " +
                               DescribeJournalSegments(b);
                    }, done);
                }
                else if (action == "seek_check_on" || action == "seek_check_off")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/seek-check"), body.get(), caller, [id](const Json::Value& b) {
                        std::string text = "TTD seek check on " + id + ": " + (b["enabled"].asBool() ? "on" : "off") +
                                           ", " + std::to_string(b["seek_checks"].asUInt64()) + " seek(s) checked, " +
                                           std::to_string(b["seek_check_divergences"].asUInt64()) + " diverged";
                        if (b["last_seek_divergence"].isString())
                            text += "\nlast divergence:\n" + b["last_seek_divergence"].asString();
                        return text;
                    }, done);
                }
                else if (action == "journal_build_cancel")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/journal/build/cancel"), body.get(), caller,
                                     [id](const Json::Value& b) {
                                         return std::string(b.get("cancelling", b.get("cancelled", false)).asBool()
                                                                ? "TTD write journal build cancelled on "
                                                                : "No write journal build ran on ") + id;
                                     },
                                     done);
                }
                else if (action == "journal_build")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/journal/build"), body.get(), caller, [id](const Json::Value& b) {
                        if (!b["ok"].asBool())
                            return "TTD write journal not built on " + id + ": " + b["error"].asString();
                        std::ostringstream text;
                        text << "TTD write journal built on " << id << " for " << b["frames_built"].asUInt64()
                             << " frame(s), " << b["records"].asUInt64() << " writes";
                        if (b["frames_covered"].asUInt64())
                            text << "; " << b["frames_covered"].asUInt64() << " already covered";
                        if (b["frames_refused"].asUInt64())
                            text << "; " << b["frames_refused"].asUInt64() << " not replayable (a marker without its data)";
                        if (b["cancelled"].asBool())
                            text << "; cancelled";
                        text << ". It " << DescribeJournalSegments(b) << ".";
                        return text.str();
                    }, done);
                }
                else if (action == "export_clip")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/export-clip"), body.get(), caller, [](const Json::Value& b) {
                        std::ostringstream text;
                        text << "Clip written to " << b["path"].asString() << ": " << b["frames"].asUInt64() << " frame(s), "
                             << b["width"].asUInt() << "x" << b["height"].asUInt() << ", " << b["bytes"].asUInt64()
                             << " bytes" << (b["planeb"].asBool() ? ", plane B included" : "") << " in "
                             << b["seconds"].asDouble() << " s";
                        return text.str();
                    }, done);
                }
                else if (action == "history_limit")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/history-limit"), body.get(), caller, [id](const Json::Value& b) {
                        std::ostringstream text;
                        text << "TTD history limit on " << id << ": ";
                        const uint64_t frames = b["history_limit_frames"].asUInt64();
                        const uint64_t bytes = b["history_limit_bytes"].asUInt64();
                        if (frames == 0 && bytes == 0)
                            text << "none";
                        if (frames != 0)
                            text << frames << " frames ";
                        if (bytes != 0)
                            text << bytes << " bytes ";
                        text << "- history frames " << b["session_start_frame"].asUInt64() << ".."
                             << b["current_end_frame"].asUInt64() << ", " << b["history_bytes"].asUInt64() << " bytes held, "
                             << b["evicted_checkpoints"].asUInt64() << " oldest checkpoint(s) released, "
                             << b["evicted_to_disk_segments"].asUInt64() << " segment(s) ("
                             << b["evicted_to_disk_checkpoints"].asUInt64()
                             << " checkpoints) on disk only, read-back cache " << b["read_back_segments"].asUInt64()
                             << "/" << b["read_back_capacity"].asUInt64() << " (state " << b["state"].asString()
                             << ")";
                        return text.str();
                    }, done);
                }
                else if (action == "stop")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/stop"), nullptr, caller, [id](const Json::Value& b) {
                        return b["stopped"].asBool() ? "TTD recording stopped on " + id + "; history kept (state " +
                                                           b["state"].asString() + ") - seek/step/find_last are available now"
                                                     : "TTD was not recording on " + id + " (state " + b["state"].asString() + ")";
                    }, done);
                }
                else if (action == "invalidate")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/invalidate"), body.get(), caller, [id](const Json::Value& b) {
                        return "TTD history dropped on " + id + " (reason '" + b["reason"].asString() + "')";
                    }, done);
                }
                else if (action == "position")
                {
                    CallAndSummarize("GET", Endpoint(id, "/ttd/position"), nullptr, caller, [](const Json::Value& b) {
                        std::string text = "At " + FormatTimePoint(b["current"]["frame"], b["current"]["tinframe"]) +
                                           ", session ends at " +
                                           FormatTimePoint(b["session_end"]["frame"], b["session_end"]["tinframe"]) +
                                           " (state " + b["state"].asString() +
                                           (b.get("paused", false).asBool() ? ", paused" : "") + ")";
                        if (b.get("history", false).asBool())
                            text += "; history from frame " + std::to_string(b["first_frame"].asUInt64());
                        if (b.isMember("fps"))
                        {
                            std::ostringstream fps;
                            fps.precision(4);
                            fps << b["fps"].asDouble();
                            text += "; " + fps.str() + " frames/s";
                        }
                        return text;
                    }, done);
                }
                else if (action == "markers")
                {
                    CallAndSummarize("GET", Endpoint(id, "/ttd/markers"), nullptr, caller, [](const Json::Value& b) {
                        std::ostringstream out;
                        out << b["count"].asUInt64() << " marker(s)";
                        const Json::Value& markers = b["markers"];
                        for (Json::ArrayIndex i = 0; i < markers.size() && i < 32; ++i)
                        {
                            out << "\n- " << FormatMarker(markers[i]);
                        }
                        if (markers.size() > 32)
                        {
                            out << "\n... " << (markers.size() - 32) << " more (response_format \"json\" lists them all)";
                        }
                        out << "\n(replay barriers: seek and reverse search stop at them)";
                        return out.str();
                    }, done);
                }
                else if (action == "seek")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/seek"), body.get(), caller, [](const Json::Value& b) {
                        std::string text = std::string(b["reached"].asBool() ? "Reached " : "Stopped at ") +
                                           FormatTimePoint(b["arrived_at"]["frame"], b["arrived_at"]["tinframe"]) + " (" +
                                           b["halt_reason"].asString() + ")";
                        if (b.isMember("blocking_marker"))
                        {
                            text += " - blocked by marker " + FormatMarker(b["blocking_marker"]);
                        }
                        // check_seeks on: whether the frame landed in replays as recorded
                        if (b.isMember("replay_check"))
                            text += b["replay_check"]["diverged"].asBool()
                                        ? "\nThe frame's replay DIVERGED from the recording:\n" + b["replay_check"]["text"].asString()
                                        : std::string("; the frame's replay matches the recording");
                        return text + FormatCheck(b);
                    }, [done](ToolResult result) {
                        // Outside the history nothing moved: an error the model cannot read as "now at frame N"
                        if (!result.isError && result.structured.get("halt_reason", "").asString() == "out_of_range")
                        {
                            const std::string message = result.structured.get("message", "").asString();
                            result = ToolResult::Error("Seek out of range: " +
                                                       (message.empty() ? std::string("the frame is outside the history") : message) +
                                                       " (time_travel status shows the recorded range)");
                        }
                        done(std::move(result));
                    });
                }
                else if (action == "step_back_frame" || action == "step_forward_frame")
                {
                    const std::string route = action == "step_back_frame" ? "/ttd/step-back" : "/ttd/step-forward";
                    CallAndSummarize("POST", Endpoint(id, route), nullptr, caller, [](const Json::Value& b) {
                        return std::string(b["stepped"].asBool() ? "Stepped to " : "Could not step; still at ") +
                               FormatTimePoint(b["frame"], b["tinframe"]) + FormatCheck(b);
                    }, done);
                }
                else if (action == "step_back_instruction" || action == "step_forward_instruction")
                {
                    Json::Value stepBody;
                    stepBody["dir"] = action == "step_back_instruction" ? "back" : "forward";
                    CallAndSummarize("POST", Endpoint(id, "/ttd/step-instruction"), &stepBody, caller, [](const Json::Value& b) {
                        return std::string(b["stepped"].asBool() ? "Stepped one instruction " : "Could not step ") +
                               b["dir"].asString() + ", at " + FormatTimePoint(b["frame"], b["tinframe"]) + FormatCheck(b);
                    }, done);
                }
                else if (action == "reverse_step")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/reverse-step"), body.get(), caller, [](const Json::Value& b) {
                        return std::string(b["reached"].asBool() ? "Stepped back to " : "Could not step back fully; at ") +
                               FormatTimePoint(b["frame"], b["tinframe"]) + FormatCheck(b);
                    }, done);
                }
                else if (action == "card_position")
                {
                    const std::string wanted = body->get("cpu", "").asString();
                    CallAndSummarize("GET", Endpoint(id, "/ttd/position"), nullptr, caller, [wanted](const Json::Value& b) {
                        std::string text = "Main CPU at " + FormatTimePoint(b["current"]["frame"], b["current"]["tinframe"]) +
                                           " (state " + b["state"].asString() + ")";
                        bool any = false;
                        for (const Json::Value& card : b["cards"])
                        {
                            const std::string cpu = card["cpu"].asString();
                            const bool match = wanted.empty() || wanted == cpu ||
                                               (cpu == "gs" && wanted == "neogs") || (cpu == "ms" && wanted == "multisound");
                            if (!match)
                                continue;
                            any = true;
                            text += "\n" + FormatCardReadout(card);
                        }
                        if (!any)
                            text += wanted.empty() ? "\nNo sound card with a CPU" : "\nNo card CPU '" + wanted + "'";
                        return text;
                    }, done);
                }
                else if (action == "card_seek" || action == "card_step" || action == "card_reverse_continue" ||
                         action == "card_reverse_step_over" || action == "card_step_over" ||
                         action == "card_step_out" || action == "card_run_to_cursor" ||
                         (action == "reverse_step_over" && body->isMember("cpu")))
                {
                    const bool stepForward = action == "card_step" || action == "card_step_over" ||
                                             action == "card_step_out" || action == "card_run_to_cursor";
                    const std::string route = action == "card_seek"               ? "/ttd/seek"
                                              : stepForward                       ? "/ttd/step-instruction"
                                              : action == "card_reverse_continue" ? "/ttd/reverse-continue"
                                                                                  : "/ttd/reverse-step-over";
                    CallAndSummarize("POST", Endpoint(id, route), body.get(), caller, [](const Json::Value& b) {
                        return FormatCardMove(b) + FormatCheck(b);
                    }, [done](ToolResult result) {
                        // Nothing moved (the history's end, no hit): an error the model cannot read as a move
                        if (!result.isError && !result.structured.get("reached", true).asBool())
                            result = ToolResult::Error(FormatCardMove(result.structured));
                        done(std::move(result));
                    });
                }
                else if (action == "reverse_step_over")
                {
                    Json::Value overBody(Json::objectValue);
                    CallAndSummarize("POST", Endpoint(id, "/ttd/reverse-step-over"), &overBody, caller, [](const Json::Value& b) {
                        return b["text"].asString() + ", at " + FormatTimePoint(b["frame"], b["tinframe"]) + FormatCheck(b);
                    }, done);
                }
                else if (action == "reverse_continue")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/reverse-continue"), body.get(), caller, [](const Json::Value& b) {
                        if (b.isMember("hits"))
                        {
                            // all: the list itself, newest first (an agent may read only this text)
                            std::ostringstream out;
                            const Json::Value& hits = b["hits"];
                            out << b["count"].asUInt64() << " PC hit(s), newest first, the machine did not move";
                            const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(hits.size(), 200);
                            for (Json::ArrayIndex i = 0; i < shown; i++)
                            {
                                const Json::Value& h = hits[i];
                                out << "\n  " << FormatTimePoint(h["frame"], h["tinframe"]) << " PC " << Hex16(h["pc"].asUInt())
                                    << " page " << (h["phys_page"].isString() ? h["phys_page"].asString() : std::to_string(h["phys_page"].asUInt()));
                            }
                            if (hits.size() > shown)
                                out << "\n  ... " << (hits.size() - shown) << " more (response_format \"json\" lists them all)";
                            if (b.isMember("pcs_without_hit") && b["pcs_without_hit"].size() > 0)
                            {
                                // first_per_pc: one hit per PC above; these did not run in the window
                                out << "\nNo hit in the window:";
                                for (const Json::Value& pc : b["pcs_without_hit"])
                                    out << " " << Hex16(pc.asUInt());
                            }
                            if (b["truncated"].asBool())
                                out << "\n[TRUNCATED] older hits remain: go on with before=" << b["next_before"].asUInt64();
                            if (b.isMember("blocked_by_marker"))
                                out << "\nBlocked by marker " << FormatMarker(b["blocked_by_marker"]) << ": no hits older than it";
                            return out.str() + FormatSearchWindow(b) + FormatCheck(b);
                        }
                        std::string text = b["matched"].asBool()
                                               ? "Hit PC " + Hex16(b["pc"].asUInt()) + " at " + FormatTimePoint(b["frame"], b["tinframe"])
                                               : std::string("No PC match");
                        if (b.isMember("blocked_by_marker"))
                        {
                            text += " - blocked by marker " + FormatMarker(b["blocked_by_marker"]);
                        }
                        return text + "." + FormatSearchWindow(b) + FormatCheck(b);
                    }, done);
                }
                else if (action == "probe_frames")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/probe-frames"), body.get(), caller, [](const Json::Value& b) {
                        // Every probe's frames in the text: an agent may read only this
                        std::ostringstream out;
                        out << "Frames " << b["from_frame"].asUInt64() << ".." << b["to_frame"].asUInt64() << ": "
                            << b["replayed_frames"].asUInt64() << " replayed, " << b["pruned_frames"].asUInt64()
                            << " ruled out by the coverage index; the machine did not move";
                        for (const Json::Value& p : b["probes"])
                        {
                            out << "\n" << p["probe"].asString() << " " << p["address"].asString();
                            if (p.isMember("end"))
                                out << ".." << p["end"].asString();
                            if (p.isMember("page"))
                                out << " page " << p["page"].asUInt();
                            if (p.isMember("port_mask"))
                                out << " mask " << p["port_mask"].asString();
                            if (p.isMember("if"))
                                out << " if " << p["if"].asString();
                            if (p.isMember("error"))
                            {
                                out << ": not armed - " << p["error"].asString();
                                continue;
                            }
                            out << ": " << p["frame_count"].asUInt64() << " frame(s), " << p["hit_count"].asUInt64()
                                << " hit(s)";
                            if (p["frames"].size() > 0)
                                out << "; frames " << FormatFrameRuns(p["frames"]);
                            if (p["truncated"].asBool())
                                out << " (the first " << p["frames"].size() << " listed)";
                        }
                        if (b["barrier_frames"].size() > 0)
                            out << "\nNot searched: " << b["barrier_frames"].size() << " frame(s) a replay barrier cuts ("
                                << FormatFrameRuns(b["barrier_frames"]) << "; first " << FormatMarker(b["blocked_by_marker"]) << ")";
                        if (b["truncated"].asBool())
                            out << "\n[TRUNCATED] every list is full: go on with from_frame=" << b["next_from_frame"].asUInt64();
                        return out.str();
                    }, done);
                }
                else if (action == "memory_at")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/memory-at"), body.get(), caller, [](const Json::Value& b) {
                        const std::string hex = b["hex"].asString();
                        const bool live = b["live"].asBool();
                        std::string text = std::to_string(b["length"].asUInt64()) + " bytes of " + b["space"].asString() +
                                           " at offset " + std::to_string(b["offset"].asUInt64()) + " as at frame " +
                                           std::to_string(b["at_frame"].asUInt64()) +
                                           (live ? " t=" + std::to_string(b["at_tinframe"].asUInt64()) + " (the machine now)"
                                                 : b["tinframe"].asUInt64() ? " t=" + std::to_string(b["tinframe"].asUInt64()) : std::string()) +
                                           (b["exact"].asBool() ? ""
                                                                : live ? " (not the asked T-state: where the machine stands)"
                                                                       : " (the checkpoint before the frame asked)");
                        if (b.isMember("banks"))
                        {
                            // space cpu: how the Z80's 64 KB was paged there
                            std::string banks;
                            for (const Json::Value& w : b["banks"])
                                banks += (banks.empty() ? "" : ", ") + w["addr"].asString() + " " + w["name"].asString();
                            text += " [" + banks + "]";
                        }
                        // E4: the moment the bytes stand for, in words
                        if (b.isMember("moment_text"))
                            text += " - " + b["moment_text"].asString();
                        text += ": ";
                        return text + (hex.size() > 128 ? hex.substr(0, 128) + "... (full in the data)" : hex);
                    }, done);
                }
                else if (action == "memory_series")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/memory-series"), body.get(), caller, [](const Json::Value& b) {
                        return FormatMemorySeries(b);
                    }, done);
                }
                else if (action == "screen_at")
                {
                    caller.Call("POST", Endpoint(id, "/ttd/screen-at"), body.get(), [done](int status, Json::Value b) {
                        if (status < 200 || status >= 300)
                        {
                            const std::string details = DescribeErrorBody(b);
                            done(ToolResult::Error(status == 0 ? std::string("WebAPI unreachable — is the emulator running "
                                                                             "with WebAPI enabled (port 8090)?")
                                                               : "WebAPI returned HTTP " + std::to_string(status) +
                                                                     (details.empty() ? "" : ": " + details)));
                            return;
                        }
                        const std::string text = FormatScreenAt(b);
                        // A picture goes as an MCP image block: the model looks at it instead of base64 text
                        std::string image;
                        if (b.get("mime", "").asString() == "image/png" && b["data"].isString())
                            image = b["data"].asString();
                        ToolResult result = ToolResult::Ok(text, std::move(b));
                        if (!image.empty())
                        {
                            result.imageData = std::move(image);
                            result.imageMimeType = "image/png";
                        }
                        done(std::move(result));
                    });
                }
                else if (action == "memory_diff")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/memory-diff"), body.get(), caller, [](const Json::Value& b) {
                        std::string text = b["space"].asString() + ": " + std::to_string(b["changed_bytes"].asUInt64()) +
                                           " bytes differ between frame " + std::to_string(b["at_from"].asUInt64()) +
                                           " and frame " + std::to_string(b["at_to"].asUInt64());
                        std::string ranges;
                        for (const Json::Value& r : b["ranges"])
                            if (ranges.size() < 200)
                                ranges += (ranges.empty() ? "" : ", ") + std::to_string(r["offset"].asUInt64()) + "+" +
                                          std::to_string(r["length"].asUInt64());
                        return text + (ranges.empty() ? "." : " (offset+length: " + ranges + ").");
                    }, done);
                }
                else if (action == "find_last")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/find-last"), body.get(), caller, [](const Json::Value& b) {
                        auto oldValue = [](const Json::Value& h) {
                            if (!h.isMember("old_value"))
                                return std::string();
                            return h["old_value"].isNull() ? std::string(" (was unknown)") : " (was " + std::to_string(h["old_value"].asUInt()) + ")";
                        };
                        if (b.isMember("hits"))
                        {
                            // all: the list itself, newest first (an agent may read only this text)
                            std::ostringstream out;
                            const Json::Value& hits = b["hits"];
                            out << b["count"].asUInt64() << " access(es), newest first, the machine did not move";
                            const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(hits.size(), 200);
                            for (Json::ArrayIndex i = 0; i < shown; i++)
                            {
                                const Json::Value& h = hits[i];
                                out << "\n  " << FormatTimePoint(h["frame"], h["tinframe"]) << " " << h["access"].asString() << " PC "
                                    << Hex16(h["pc"].asUInt()) << " value " << h["value"].asUInt() << oldValue(h);
                                if (h.isMember("addr"))
                                    out << " addr " << Hex16(h["addr"].asUInt());
                                else if (h.isMember("offset"))
                                    out << " " << h["space"].asString() << " offset " << h["offset"].asUInt();
                                if (!h["phys_page"].isNull())
                                    out << " page " << h["phys_page"].asUInt();
                            }
                            if (hits.size() > shown)
                                out << "\n  ... " << (hits.size() - shown) << " more (response_format \"json\" lists them all)";
                            if (b["truncated"].asBool())
                                out << "\n[TRUNCATED] older accesses remain: go on with before=" << b["next_before"].asUInt64();
                            if (b["blocked"].asBool())
                            {
                                Json::Value marker;
                                marker["frame"] = b["marker_frame"];
                                marker["tinframe"] = b["marker_tinframe"];
                                marker["kind"] = b["marker_kind"];
                                marker["reason"] = b["marker_reason"];
                                out << "\nStopped at the replay barrier " << FormatMarker(marker) << ": nothing older is searched";
                            }
                            return out.str() + FormatSearchWindow(b);
                        }
                        if (b["found"].asBool())
                        {
                            std::string text = "Last " + b["access"].asString() + " at " + FormatTimePoint(b["frame"], b["tinframe"]) +
                                               " by PC " + Hex16(b["pc"].asUInt()) + ", value " + std::to_string(b["value"].asUInt()) +
                                               oldValue(b);
                            if (!b["phys_page"].isNull())
                            {
                                text += ", RAM page " + std::to_string(b["phys_page"].asUInt());
                            }
                            if (b.isMember("offset"))
                            {
                                text += ", " + b["space"].asString() + " offset " + std::to_string(b["offset"].asUInt());
                            }
                            return text + "." + FormatSearchWindow(b) + " Seek to that frame/tinframe to inspect the machine there.";
                        }
                        if (b["blocked"].asBool())
                        {
                            Json::Value marker;
                            marker["frame"] = b["marker_frame"];
                            marker["tinframe"] = b["marker_tinframe"];
                            marker["kind"] = b["marker_kind"];
                            marker["reason"] = b["marker_reason"];
                            return "Not found after the replay barrier " + FormatMarker(marker) +
                                   "; the search cannot look past it." + FormatSearchWindow(b);
                        }
                        return "Not found in the recorded history." + FormatSearchWindow(b);
                    }, done);
                }
                else if (action == "port_events")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/port-events"), body.get(), caller, [](const Json::Value& b) {
                        std::ostringstream out;
                        out << b["count"].asUInt64() << " hit(s)" << (b["truncated"].asBool() ? " (more than the limit)" : "")
                            << " among " << b["scanned"].asUInt64() << " " << b["direction"].asString() << " record(s)";
                        const Json::Value& hits = b["hits"];
                        const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(hits.size(), 40);
                        for (Json::ArrayIndex i = 0; i < shown; i++)
                        {
                            const Json::Value& h = hits[i];
                            out << "\n  " << FormatTimePoint(h["frame"], h["tinframe"]) << " PC " << Hex16(h["pc"].asUInt())
                                << " port " << Hex16(h["port"].asUInt()) << " value " << h["value"].asUInt();
                            if (h.isMember("ay_register"))
                                out << " (R" << h["ay_register"].asInt() << ")";
                            if (h.isMember("rows"))
                            {
                                out << " rows " << Hex8(h["rows"].asUInt());
                                std::string keys;
                                for (const Json::Value& k : h["keys"])
                                    keys += (keys.empty() ? "" : "+") + k.asString();
                                if (!keys.empty())
                                    out << " keys " << keys;
                            }
                            if (h.isMember("what"))
                                out << " - " << h["what"].asString();
                            if (h.isMember("registers"))
                            {
                                const Json::Value& r = h["registers"];
                                out << " | HL " << Hex16(r["hl"].asUInt()) << " DE " << Hex16(r["de"].asUInt()) << " BC "
                                    << Hex16(r["bc"].asUInt()) << " A " << Hex8(r["af"].asUInt() >> 8) << " SP "
                                    << Hex16(r["sp"].asUInt()) << " (SP) " << Hex16(h["stack_top"].asUInt());
                            }
                            else if (h.isMember("context_error"))
                                out << " | no context: " << h["context_error"].asString();
                        }
                        if (hits.size() > shown)
                            out << "\n  ... " << (hits.size() - shown) << " more (response_format \"json\" lists them all)";
                        if (hits.size() > 0)
                            out << "\nSeek to a hit's frame/tinframe to inspect the machine there.";
                        return out.str();
                    }, done);
                }
                else if (action == "resume")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/resume"), body.get(), caller, [id](const Json::Value& b) {
                        return b["resumed"].asBool()
                                   ? "Recording resumed on " + id + " from " + FormatTimePoint(b["frame"], b["tinframe"]) +
                                         "; the history after that point is kept as a branch (branch_list) and the "
                                         "emulator is running"
                                   : "Could not resume from " + FormatTimePoint(b["frame"], b["tinframe"]) + " (state " +
                                         b["state"].asString() + "); resume needs the machine positioned in history - " +
                                         "seek or step there first";
                    }, done);
                }
                else if (action == "dump")
                {
                    const bool lineage = (*body)["lineage"].asBool();
                    CallAndSummarize("POST", Endpoint(id, "/ttd/dump"), body.get(), caller, [lineage](const Json::Value& b) {
                        return "Session written to " + b["path"].asString() + " (" + std::to_string(b["bytes"].asInt64()) +
                               " bytes" + (lineage ? ", the active lineage only" : "") + ")";
                    }, done);
                }
                else if (action == "load")
                {
                    CallAndSummarize("POST", Endpoint(id, "/ttd/load"), body.get(), caller, [](const Json::Value& b) {
                        return "Loaded " + b["path"].asString() + ": frames " + std::to_string(b["session_start_frame"].asUInt64()) +
                               ".." + std::to_string(b["current_end_frame"].asUInt64()) + ", " +
                               std::to_string(b["checkpoint_count"].asUInt64()) + " checkpoint(s), state " + b["state"].asString() +
                               ". Use 'seek' to position the machine inside it.";
                    }, done);
                }
                else if (action == "bookmark_add")
                {
                    Json::Value body;
                    for (const char* key : {"label", "frame", "tinframe", "note", "tags", "watch", "context", "color"})
                    {
                        if (args.isMember(key))
                        {
                            body[key] = args[key];
                        }
                    }
                    CallAndSummarize("POST", Endpoint(id, "/ttd/bookmarks"), &body, caller,
                                     [](const Json::Value& b) { return b["text"].asString(); }, done);
                }
                else if (action == "bookmark_list")
                {
                    std::string path = "/ttd/bookmarks?text=true";
                    if (args.isMember("tag"))
                    {
                        path += "&tag=" + UrlEncodeSegment(args["tag"].asString());
                    }
                    CallAndSummarize("GET", Endpoint(id, path), nullptr, caller, [](const Json::Value& b) {
                        return b["text"].asString() + "(advisory - never a replay barrier)";
                    }, done);
                }
                else if (action == "bookmark_note")
                {
                    Json::Value body;
                    for (const char* key : {"note", "append", "tags", "add_tags", "remove_tags", "rename", "color"})
                    {
                        if (args.isMember(key))
                        {
                            body[key] = args[key];
                        }
                    }
                    CallAndSummarize("PUT", Endpoint(id, "/ttd/bookmarks/" + UrlEncodeSegment(args["label"].asString())),
                                     &body, caller, [](const Json::Value& b) { return b["text"].asString(); }, done);
                }
                else if (action == "bookmark_export")
                {
                    Json::Value body;
                    for (const char* key : {"format", "tag", "title", "path"})
                    {
                        if (args.isMember(key))
                        {
                            body[key] = args[key];
                        }
                    }
                    CallAndSummarize("POST", Endpoint(id, "/ttd/export-bookmarks"), &body, caller,
                                     [](const Json::Value& b) {
                                         std::string text = b["text"].asString();
                                         if (!b["path"].asString().empty())
                                         {
                                             text += "\n(written to " + b["path"].asString() + ", " +
                                                     std::to_string(b["bytes"].asUInt64()) + " bytes)";
                                         }
                                         return text;
                                     }, done);
                }
                else if (action == "bookmark_delete")
                {
                    ForwardCall("DELETE", Endpoint(id, "/ttd/bookmarks/" + UrlEncodeSegment(args["label"].asString())),
                                nullptr, caller, "Bookmark '" + args["label"].asString() + "' removed from " + id, done);
                }
                else if (action == "seek_bookmark")
                {
                    Json::Value body;
                    body["bookmark"] = args["label"].asString();
                    ForwardCall("POST", Endpoint(id, "/ttd/seek"), &body, caller,
                                "Seek to bookmark '" + args["label"].asString() + "' on " + id, done);
                }
                else if (action == "branch_list")
                {
                    std::string query;
                    for (const char* key : {"scope", "created_by", "tag", "name_prefix", "pinned", "run", "min_length",
                                            "max_length", "created_after", "created_before", "limit", "offset"})
                    {
                        if (args.isMember(key) && !args[key].isNull())
                        {
                            const std::string value = args[key].isBool() ? (args[key].asBool() ? "true" : "false")
                                                                          : args[key].asString();
                            query += (query.empty() ? "?" : "&") + std::string(key) + "=" + UrlEncodeSegment(value);
                        }
                    }
                    CallAndSummarize("GET", Endpoint(id, "/ttd/branches" + query), nullptr, caller,
                                     [id](const Json::Value& b) { return FormatTtdBranches(b, id); }, done);
                }
                else if (action == "branch_info")
                {
                    CallAndSummarize("GET", Endpoint(id, "/ttd/branches/" + UrlEncodeSegment(args["branch"].asString())),
                                     nullptr, caller, [](const Json::Value& b) {
                                         return CapTextLines(b["text"].asString(), 20);
                                     }, done);
                }
                else if (action == "branch_create")
                {
                    Json::Value body(Json::objectValue);
                    for (const char* key : {"branch", "frame", "tinframe", "name", "reason", "tags", "note", "pinned",
                                            "run", "media", "run_frames", "input", "read", "go_back", "poke", "regs"})
                    {
                        if (args.isMember(key) && !args[key].isNull())
                        {
                            body[key] = args[key];
                        }
                    }
                    if (args.isMember("created_by") && args["created_by"].isString() && !args["created_by"].asString().empty())
                    {
                        body["created_by"] = args["created_by"];
                    }
                    else
                    {
                        body["created_by"] = "mcp";
                    }
                    CallAndSummarize("POST", Endpoint(id, "/ttd/branches"), &body, caller, [id](const Json::Value& b) {
                        if (b["needs_decision"].asBool())
                        {
                            return "No branch created on " + id + ": " + b["text"].asString() +
                                   " Call again with media 'empty' or 'keep'.";
                        }
                        return CapTextLines(b["text"].asString(), 20) + "\n(on " + id + ", state " +
                               b["state"].asString() + ")";
                    }, done);
                }
                else if (action == "branch_prune")
                {
                    Json::Value body(Json::objectValue);
                    for (const char* key : {"run", "created_by", "tag", "name_prefix", "pinned", "min_length",
                                            "max_length", "created_after", "created_before", "dry_run"})
                    {
                        if (args.isMember(key) && !args[key].isNull())
                        {
                            body[key] = args[key];
                        }
                    }
                    CallAndSummarize("POST", Endpoint(id, "/ttd/branches/prune"), &body, caller,
                                     [](const Json::Value& b) { return CapTextLines(b["text"].asString(), 20); }, done);
                }
                else if (action == "branch_switch")
                {
                    Json::Value body(Json::objectValue);
                    const bool relative = args["to"].isString() && !args["to"].asString().empty();
                    if (relative)
                    {
                        body["to"] = args["to"];
                    }
                    for (const char* key : {"frame", "tinframe"})
                    {
                        if (!relative && args.isMember(key))
                        {
                            body[key] = args[key];
                        }
                    }
                    const std::string path =
                        relative ? std::string("/ttd/branches/switch")
                                 : "/ttd/branches/" + UrlEncodeSegment(args["branch"].asString()) + "/switch";
                    CallAndSummarize("POST", Endpoint(id, path),
                                     &body, caller, [id](const Json::Value& b) {
                                         std::string text = b["text"].asString();
                                         while (!text.empty() && text.back() == '\n')
                                         {
                                             text.pop_back();
                                         }
                                         return text + " on " + id + " (state " + b["state"].asString() + ")." +
                                                FormatCheck(b);
                                     }, done);
                }
                else if (action == "branch_update")
                {
                    Json::Value body(Json::objectValue);
                    for (const char* key : {"note", "tags", "add_tags", "remove_tags", "pinned", "color"})
                    {
                        if (args.isMember(key))
                        {
                            body[key] = args[key];
                        }
                    }
                    if (args.isMember("rename"))
                    {
                        body["name"] = args["rename"];
                    }
                    CallAndSummarize("PATCH", Endpoint(id, "/ttd/branches/" + UrlEncodeSegment(args["branch"].asString())),
                                     &body, caller, [](const Json::Value& b) {
                                         return FormatTtdBranchLine(b["branch"]) + " (updated)";
                                     }, done);
                }
                else if (action == "branch_delete")
                {
                    std::string path = "/ttd/branches/" + UrlEncodeSegment(args["branch"].asString());
                    if (args["force"].asBool())
                    {
                        path += "?force=true";
                    }
                    CallAndSummarize("DELETE", Endpoint(id, path), nullptr, caller, [id](const Json::Value& b) {
                        std::string text = b["text"].asString();
                        while (!text.empty() && text.back() == '\n')
                        {
                            text.pop_back();
                        }
                        const Json::ArrayIndex n = b["removed"].size();
                        return text + " on " + id + " (" + std::to_string(n) + " branch" + (n == 1 ? "" : "es") +
                               " removed)";
                    }, done);
                }
                else if (action == "coverage_probe")
                {
                    std::string query = "/ttd/coverage/probe?";
                    if (args.isMember("space")) query += "space=" + UrlEncodeSegment(args["space"].asString()) + "&";
                    if (args.isMember("frame")) query += "frame=" + std::to_string(args["frame"].asUInt64()) + "&";
                    if (args.isMember("kind")) query += "kind=" + UrlEncodeSegment(args["kind"].asString()) + "&";
                    if (args.isMember("addr_from")) query += "addr_from=" + UrlEncodeSegment(args["addr_from"].asString()) + "&";
                    if (args.isMember("addr_to")) query += "addr_to=" + UrlEncodeSegment(args["addr_to"].asString()) + "&";
                    if (args.isMember("phys_page")) query += "phys_page=" + PhysPageParam(args["phys_page"]) + "&";
                    if (query.back() == '&' || query.back() == '?') query.pop_back();

                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200) {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        bool available = body["index_available"].asBool();
                        bool touched = body["touched"].asBool();
                        std::string msg = available ? (touched ? "Touched: TRUE" : "Touched: FALSE")
                                                    : "Index not available for this session";
                        done(ToolResult::Ok(msg, std::move(body)));
                    });
                }
                else if (action == "coverage_scan")
                {
                    std::string query = "/ttd/coverage/scan?";
                    if (args.isMember("space")) query += "space=" + UrlEncodeSegment(args["space"].asString()) + "&";
                    if (args.isMember("from_frame")) query += "from_frame=" + std::to_string(args["from_frame"].asUInt64()) + "&";
                    if (args.isMember("to_frame")) query += "to_frame=" + std::to_string(args["to_frame"].asUInt64()) + "&";
                    if (args.isMember("kind")) query += "kind=" + UrlEncodeSegment(args["kind"].asString()) + "&";
                    if (args.isMember("addr_from")) query += "addr_from=" + UrlEncodeSegment(args["addr_from"].asString()) + "&";
                    if (args.isMember("addr_to")) query += "addr_to=" + UrlEncodeSegment(args["addr_to"].asString()) + "&";
                    if (args.isMember("phys_page")) query += "phys_page=" + PhysPageParam(args["phys_page"]) + "&";
                    if (args.isMember("limit")) query += "limit=" + std::to_string(args["limit"].asUInt()) + "&";
                    if (args.isMember("order")) query += "order=" + UrlEncodeSegment(args["order"].asString()) + "&";
                    if (args.isMember("ranges")) query += std::string("ranges=") + (args["ranges"].asBool() ? "true" : "false") + "&";
                    if (query.back() == '&' || query.back() == '?') query.pop_back();

                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200) {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        if (!body["index_available"].asBool()) {
                            done(ToolResult::Ok("Index not available for this session", std::move(body)));
                            return;
                        }
                        std::ostringstream out;
                        const uint64_t matched = body["matching_frames"].asUInt64();
                        out << "Matched " << matched << " / " << body["scanned_frames"].asUInt64() << " scanned frames";
                        if (matched > 0)
                            out << " (first=" << body["first_match"].asUInt64() << ", last=" << body["last_match"].asUInt64() << ")";
                        if (body.isMember("covered_from")) {
                            out << " [index covers " << body["covered_from"].asUInt64() << ".." << body["covered_to"].asUInt64() << "]";
                        }
                        // The list itself: an agent may read only this text
                        if (body.isMember("ranges")) {
                            std::string runs;
                            for (const Json::Value& r : body["ranges"])
                                runs += (runs.empty() ? "" : ", ") + std::to_string(r[0].asUInt64()) +
                                        (r[1].asUInt64() != r[0].asUInt64() ? "-" + std::to_string(r[1].asUInt64()) : "");
                            out << "\nRuns (" << body["ranges"].size() << ", " << body["order"].asString() << " first): " << runs;
                        } else if (body["frames"].size() > 0) {
                            out << "\nFrames (" << body["frames"].size() << ", " << body["order"].asString()
                                << " first): " << FormatFrameRuns(body["frames"]);
                        }
                        if (body["truncated"].asBool()) {
                            out << "\n[TRUNCATED] the list holds the first " << (body.isMember("ranges") ? body["ranges"].size() : body["frames"].size())
                                << "; go on with ";
                            if (body.isMember("next_from_frame"))
                                out << "from_frame=" << body["next_from_frame"].asUInt64();
                            else
                                out << "to_frame=" << body["next_to_frame"].asUInt64();
                        }
                        if (!body["exact"].asBool() && matched > 0)
                            out << "\nNot exact: without phys_page the offset matched on every page and 16 KB window - a frame "
                                   "may hold another page's access. Give phys_page (or 'rom') for exact frames.";
                        done(ToolResult::Ok(out.str(), std::move(body)));
                    });
                }
                else if (action == "coverage_rare")
                {
                    std::string query = "/ttd/coverage/rare?";
                    if (args.isMember("space")) query += "space=" + UrlEncodeSegment(args["space"].asString()) + "&";
                    if (args.isMember("from_frame")) query += "from_frame=" + std::to_string(args["from_frame"].asUInt64()) + "&";
                    if (args.isMember("to_frame")) query += "to_frame=" + std::to_string(args["to_frame"].asUInt64()) + "&";
                    if (args.isMember("kind")) query += "kind=" + UrlEncodeSegment(args["kind"].asString()) + "&";
                    if (args.isMember("addr_from")) query += "addr_from=" + UrlEncodeSegment(args["addr_from"].asString()) + "&";
                    if (args.isMember("addr_to")) query += "addr_to=" + UrlEncodeSegment(args["addr_to"].asString()) + "&";
                    if (args.isMember("phys_page")) query += "phys_page=" + PhysPageParam(args["phys_page"]) + "&";
                    if (args.isMember("max_frames")) query += "max_frames=" + std::to_string(args["max_frames"].asUInt()) + "&";
                    if (args.isMember("limit")) query += "limit=" + std::to_string(args["limit"].asUInt()) + "&";
                    if (query.back() == '&' || query.back() == '?') query.pop_back();

                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200) {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        if (!body["index_available"].asBool()) {
                            done(ToolResult::Ok("Index not available for this session", std::move(body)));
                            return;
                        }
                        std::ostringstream out;
                        out << body["rare_keys"].asUInt64() << " of " << body["distinct_keys"].asUInt64() << " "
                            << body["kind"].asString() << " addresses in at most " << body["max_frames"].asUInt()
                            << " frames, " << body["rare_blocks"].asUInt64() << " blocks ("
                            << body["scanned_frames"].asUInt64() << " frames scanned";
                        if (body["unindexed_frames"].asUInt64() > 0)
                            out << ", " << body["unindexed_frames"].asUInt64() << " not indexed";
                        out << ")";
                        // The blocks themselves: an agent may read only this text
                        for (const Json::Value& b : body["blocks"]) {
                            out << "\n";
                            if (b.isMember("addr_from"))
                                out << b["addr_from"].asString() << ".." << b["addr_to"].asString();
                            else
                                out << "offset " << b["page_offset_from"].asString() << ".." << b["page_offset_to"].asString();
                            if (b.isMember("phys_page"))
                                out << " page " << (b["phys_page"].isString() ? b["phys_page"].asString()
                                                                               : std::to_string(b["phys_page"].asUInt()));
                            else if (b.isMember("space"))
                                out << " " << b["space"].asString() << " " << b["offset_from"].asString();
                            out << " (" << b["keys"].asUInt() << " addr): frames " << FormatFrameRuns(b["frames"]);
                        }
                        if (body["truncated"].asBool())
                            out << "\n[TRUNCATED] the list holds the rarest " << body["blocks"].size()
                                << "; narrow the range or raise limit";
                        done(ToolResult::Ok(out.str(), std::move(body)));
                    });
                }
                else if (action == "cause_chain")
                {
                    if (args.isMember("addr") == args.isMember("reg"))
                    {
                        done(ToolResult::Error("Action 'cause_chain' needs 'addr' (a memory byte) or 'reg' (a register)"));
                        return;
                    }
                    auto text = [](const Json::Value& v) {
                        return v.isString() ? v.asString() : std::to_string(v.asUInt64());
                    };
                    std::string query = "/ttd/cause-chain?text=true";
                    for (const char* field : {"addr", "phys_page", "reg"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + UrlEncodeSegment(text(args[field]));
                    // A number or its digits ("5": agents send both); the WebAPI refuses anything else with a reason
                    for (const char* field : {"frame", "tinframe", "depth", "max_links", "max_frames"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + UrlEncodeSegment(text(args[field]));
                    if (args.isMember("flags"))
                        query += std::string("&flags=") + (args["flags"].asBool() ? "true" : "false");
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // The chain as indented lines: an agent may read only this
                        std::string out = body["text"].asString();
                        bool cut = false;
                        for (const Json::Value& l : body["links"])
                            cut = cut || l["stop"].asString() == "depth" || l["stop"].asString() == "max_links";
                        if (cut)
                            out += "Links marked [stop: depth] / [stop: max_links] go further: ask again with a larger "
                                   "depth / max_links, or at that link's name and frame.\n";
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "backtrace")
                {
                    std::string query = "/ttd/backtrace?text=true";
                    for (const auto& [field, name] : {std::pair<const char*, const char*>{"frame", "frame"},
                                                      {"tinframe", "tinframe"}, {"depth", "max_depth"},
                                                      {"max_slots", "max_slots"}})
                        if (args.isMember(field))
                            query += std::string("&") + name + "=" + std::to_string(args[field].asUInt64());
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // The stack as lines: an agent may read only this
                        std::string out = body["text"].asString() + "\n";
                        const std::string stop = body["stop"].asString();
                        if (stop == "max_depth" || stop == "max_slots")
                            out += "The stack goes on: ask again with a larger depth / max_slots.\n";
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "find_event")
                {
                    if (!args.isMember("find"))
                    {
                        done(ToolResult::Error("Action 'find_event' needs 'find': mem, screen, exec, port, border or key"));
                        return;
                    }
                    auto text = [](const Json::Value& v) {
                        if (v.isBool())
                            return std::string(v.asBool() ? "true" : "false");
                        return v.isString() ? v.asString() : std::to_string(v.asInt64());
                    };
                    std::string query = "/ttd/find-event?text=true&kind=" + UrlEncodeSegment(text(args["find"]));
                    for (const char* field : {"cond", "addr", "addr_to", "phys_page", "size", "value", "bit", "exact",
                                              "min_changed", "dir", "port", "port_mask", "value_mask", "key", "pressed",
                                              "from_frame", "to_frame", "limit", "max_frames"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + UrlEncodeSegment(text(args[field]));
                    if (args.isMember("order"))
                    {
                        const std::string order = args["order"].asString();
                        query += std::string("&order=") + (order == "last" || order == "newest" ? "last" : "first");
                    }
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // One line per hit and the summary: an agent may read only this
                        std::string out = body["text"].asString();
                        if (body["hits"].empty())
                            out += "No hit: widen the window (from_frame / to_frame), loosen the condition, or check "
                                   "the address and phys_page.\n";
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "diff")
                {
                    if (!args.isMember("from_frame"))
                    {
                        done(ToolResult::Error("Action 'diff' requires 'from_frame'"));
                        return;
                    }
                    std::string query = "/ttd/diff?text=true";
                    for (const char* field : {"from_frame", "from_tinframe", "to_frame", "to_tinframe", "limit"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + std::to_string(args[field].asUInt64());
                    if (args.isMember("sections"))
                        query += "&sections=" + UrlEncodeSegment(args["sections"].asString());
                    if (args.isMember("writers"))
                        query += std::string("&writers=") + (args["writers"].asBool() ? "true" : "false");
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // One block per section: an agent may read only this
                        std::string out = body["text"].asString();
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "replay_check")
                {
                    std::string query = "/ttd/replay-check?text=true";
                    for (const char* field : {"from_frame", "to_frame", "stride", "limit"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + std::to_string(args[field].asUInt64());
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // The summary and one block per diverged frame: an agent may read only this
                        std::string out = body["text"].asString();
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "explain_frame")
                {
                    std::string query = "/ttd/explain-frame?text=true";
                    if (args.isMember("frame"))
                        query += "&frame=" + std::to_string(args["frame"].asUInt64());
                    if (args.isMember("limit"))
                        query += "&limit=" + std::to_string(args["limit"].asUInt64());
                    if (args.isMember("sections"))
                        query += "&sections=" + UrlEncodeSegment(args["sections"].asString());
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // One block per section: an agent may read only this
                        std::string out = body["text"].asString();
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "inputs")
                {
                    std::string query = "/ttd/inputs?text=true";
                    for (const char* field : {"from_frame", "to_frame", "limit"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + std::to_string(args[field].asUInt64());
                    if (args.isMember("branch"))
                        query += "&branch=" + UrlEncodeSegment(args["branch"].asString());
                    if (args.isMember("input_kinds"))
                        query += "&kinds=" + UrlEncodeSegment(args["input_kinds"].asString());
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // The holds, then the events: an agent may read only this
                        std::string out = body["text"].asString();
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "watches")
                {
                    const std::string op = args.isMember("watch_op") ? args["watch_op"].asString() : "list";
                    const std::string name = args["name"].asString();
                    if ((op == "add" || op == "update" || op == "remove" || op == "move") && name.empty())
                    {
                        done(ToolResult::Error("watches " + op + " requires 'name'"));
                        return;
                    }
                    Json::Value body(Json::objectValue);
                    if (args.isMember("addr"))
                        body["address"] = args["addr"];
                    for (const auto& [from, to] : std::vector<std::pair<const char*, const char*>>{
                             {"space", "space"}, {"size", "size"}, {"watch_page", "page"}, {"watch_signed", "signed"},
                             {"watch_format", "format"}, {"watch_view", "view"}, {"position", "position"}})
                        if (args.isMember(from))
                            body[to] = args[from];
                    std::string method = "GET";
                    std::string path = "/ttd/watches";
                    const std::string named = "/ttd/watches/" + UrlEncodeSegment(name);
                    if (op == "add")
                    {
                        method = "POST";
                        body["name"] = name;
                    }
                    else if (op == "update")
                    {
                        method = "PATCH";
                        path = named;
                        if (args.isMember("rename"))
                            body["new_name"] = args["rename"];
                    }
                    else if (op == "remove")
                    {
                        method = "DELETE";
                        path = named;
                    }
                    else if (op == "move")
                    {
                        method = "POST";
                        path = named + "/move";
                    }
                    else if (op == "set" || op == "clear")
                    {
                        method = "PUT";
                        body = Json::Value(Json::objectValue);
                        body["watches"] = op == "set" && args["watches"].isArray() ? args["watches"]
                                                                                   : Json::Value(Json::arrayValue);
                    }
                    else if (op != "list")
                    {
                        done(ToolResult::Error("watch_op is list, add, update, remove, move, set or clear"));
                        return;
                    }
                    const bool sendsBody = method != "GET" && method != "DELETE";
                    caller.Call(method, Endpoint(id, path), sendsBody ? &body : nullptr,
                                [done](int status, Json::Value reply) {
                                    if (status != 200 && status != 201)
                                    {
                                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " +
                                                               DescribeErrorBody(reply)));
                                        return;
                                    }
                                    std::string out = reply["text"].asString();
                                    reply.removeMember("text");
                                    done(ToolResult::Ok(out, std::move(reply)));
                                });
                }
                else if (action == "activity")
                {
                    std::string query = "/ttd/activity?text=true";
                    for (const char* field : {"from_frame", "to_frame", "columns", "rows", "page_rows"})
                        if (args.isMember(field))
                            query += std::string("&") + field + "=" + std::to_string(args[field].asUInt64());
                    if (args.isMember("space"))
                        query += "&space=" + UrlEncodeSegment(args["space"].asString());
                    if (args.isMember("activity_kinds"))
                        query += "&kinds=" + UrlEncodeSegment(args["activity_kinds"].asString());
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // The busiest bands per kind: an agent may read only this
                        std::string out = body["text"].asString();
                        body.removeMember("text");
                        done(ToolResult::Ok(out, std::move(body)));
                    });
                }
                else if (action == "timeline")
                {
                    std::string query = "/ttd/timeline?";
                    for (const char* field : {"from_frame", "to_frame", "bucket_size", "limit", "min_phase_ms"})
                        if (args.isMember(field))
                            query += std::string(field) + "=" + std::to_string(args[field].asUInt64()) + "&";
                    for (const char* field : {"buckets", "ports"})
                        if (args.isMember(field))
                            query += std::string(field) + "=" + (args[field].asBool() ? "true" : "false") + "&";
                    if (args["file"].isString() && !args["file"].asString().empty())
                        query += "file=" + UrlEncodeSegment(args["file"].asString()) + "&";
                    if (args["branch"].isIntegral() && !args["branch"].isBool())
                        query += "branch=" + std::to_string(args["branch"].asUInt64()) + "&";
                    else if (args["branch"].isString() && !args["branch"].asString().empty())
                        query += "branch=" + UrlEncodeSegment(args["branch"].asString()) + "&";
                    query.pop_back();
                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200)
                        {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        // Every phase in the text: an agent may read only this
                        const Json::Value& devices = body["devices"];
                        std::ostringstream out;
                        if (body.isMember("file"))
                            out << "File " << body["file"].asString() << " (" << body["model"].asString() << ", branch "
                                << body["branch"].asUInt64() << "), not loaded. ";
                        out << "Timeline " << body["from_frame"].asUInt64() << ".." << body["to_frame"].asUInt64() << " ("
                            << body["to_frame"].asUInt64() - body["from_frame"].asUInt64() + 1 << " frames";
                        if (body["bucket_count"].asUInt64())
                            out << ", " << body["bucket_count"].asUInt64() << " buckets of "
                                << body["bucket_size"].asUInt64() << " frames";
                        out << (body["truncated"].asBool() ? ", window cut at the limit" : "") << "): "
                            << body["phases"].size() << " phases";
                        for (const Json::Value& p : body["phases"])
                        {
                            std::string tags;
                            for (const Json::Value& t : p["tags"])
                                tags += (tags.empty() ? "" : ",") + t.asString();
                            out << "\n" << p["frame_start"].asUInt64() << ".." << p["frame_end"].asUInt64() << " "
                                << (tags.empty() ? "-" : tags) << ": exec " << p["executed"].asUInt() << ", written "
                                << p["written"].asUInt() << ", screen " << p["screen_frames"].asUInt() << " fr, halted "
                                << p["halted_frames"].asUInt() << " fr, in " << p["in"].asUInt64() << ", out "
                                << p["out"].asUInt64();
                            if (p["ula_reads"].asUInt64())
                                out << ", #FE reads " << p["ula_reads"].asUInt64();
                            if (p["sectors"].asUInt64())
                                out << ", sectors " << p["sectors"].asUInt64();
                            if (p["keys"].size() > 0)
                            {
                                out << ", keys";
                                for (const Json::Value& k : p["keys"])
                                    out << " " << k.asString();
                            }
                            for (const Json::Value& d : p["devices"])
                                if (d.isMember("slot"))
                                    out << "; " << d["slot"].asString() << " " << d["sectors"].asUInt64() << " sectors";
                                else if (d.isMember("region"))
                                    out << "; " << d["region"].asString() << " changed " << d["frames"].asUInt64()
                                        << " fr";
                                else if (d.isMember("state"))
                                    out << "; " << d["state"].asString() << " state " << d["frames"].asUInt64()
                                        << " fr";
                                else if (d["device"].asUInt() < devices.size())
                                    out << "; " << devices[d["device"].asUInt()]["name"].asString() << " in "
                                        << d["in"].asUInt64() << " out " << d["out"].asUInt64();
                            out << "; busiest frame " << p["busiest_frame"].asUInt64();
                        }
                        for (const Json::Value& e : body["events"])
                            out << "\nevent " << e["frame"].asUInt64() << " " << e["kind"].asString() << " "
                                << e["text"].asString();
                        if (body["states_every_frame"].size() > 0)
                        {
                            out << "\nstate changed in every frame:";
                            for (const Json::Value& name : body["states_every_frame"])
                                out << " " << name.asString();
                        }
                        for (const Json::Value& m : body["missing"])
                            out << "\nmissing " << m["fact"].asString() << ": " << m["reason"].asString();
                        done(ToolResult::Ok(out.str(), std::move(body)));
                    });
                }
                else if (action == "coverage_summary")
                {
                    std::string query = "/ttd/coverage/summary?";
                    if (args.isMember("from_frame")) query += "from_frame=" + std::to_string(args["from_frame"].asUInt64()) + "&";
                    if (args.isMember("to_frame")) query += "to_frame=" + std::to_string(args["to_frame"].asUInt64()) + "&";
                    if (args.isMember("kind")) query += "kind=" + UrlEncodeSegment(args["kind"].asString()) + "&";
                    if (args.isMember("bucket_size")) query += "bucket_size=" + std::to_string(args["bucket_size"].asUInt64()) + "&";
                    if (args.isMember("limit")) query += "limit=" + std::to_string(args["limit"].asUInt()) + "&";
                    if (query.back() == '&' || query.back() == '?') query.pop_back();

                    caller.Call("GET", Endpoint(id, query), nullptr, [done](int status, Json::Value body) {
                        if (status != 200) {
                            done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                            return;
                        }
                        if (!body["index_available"].asBool()) {
                            done(ToolResult::Ok("Coverage index not available for this session", std::move(body)));
                            return;
                        }
                        const Json::Value& buckets = body["buckets"];
                        std::vector<uint32_t> execVals, writeVals, readVals;
                        for (const auto& b : buckets) {
                            execVals.push_back(b["executed_distinct"].asUInt());
                            writeVals.push_back(b["written_distinct"].asUInt());
                            readVals.push_back(b["read_distinct"].asUInt());
                        }
                        std::ostringstream out;
                        out << "Coverage summary (" << body["from_frame"].asUInt64() << ".." << body["to_frame"].asUInt64();
                        if (body.isMember("covered_from")) {
                            out << ", index covers " << body["covered_from"].asUInt64() << ".." << body["covered_to"].asUInt64();
                        }
                        out << ", bucket_size=" << body["bucket_size"].asUInt64() << ", buckets=" << buckets.size() << "):\n";
                        out << "  exec  " << MakeSparkline(execVals) << "\n";
                        out << "  write " << MakeSparkline(writeVals) << "\n";
                        out << "  read  " << MakeSparkline(readVals);
                        done(ToolResult::Ok(out.str(), std::move(body)));
                    });
                }
                else
                {
                    done(ToolResult::Error(UnknownValueText("action", action, TimeTravelActions())));
                }
                (void)args;
            };

            TargetResolver::ResolveFromArgs(args, caller, [forward, done](bool ok, const std::string& idOrError) {
                if (!ok)
                {
                    done(ToolResult::Error(idOrError));
                    return;
                }
                forward(idOrError);
            });
        });
}

} // namespace

/// endregion </time_travel>

/// region <rzx_playback>

namespace
{

namespace
{
/// "1234", "0x4D2", "#4D2", "$4D2"
bool ParseAddressText(const std::string& text, uint32_t& value)
{
    std::string t = text;
    int base = 10;
    if (!t.empty() && (t[0] == '#' || t[0] == '$'))
        t = t.substr(1), base = 16;
    else if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X'))
        t = t.substr(2), base = 16;
    if (t.empty() || t.size() > 8)
        return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(t.c_str(), &end, base);
    if (!end || *end)
        return false;
    value = static_cast<uint32_t>(v);
    return true;
}

/// "A8 00 FF" / "A800FF"
bool ParseHexText(const std::string& text, std::vector<uint8_t>& out)
{
    std::string digits;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c)) && c != ',')
            digits += c;
    if (digits.empty() || digits.size() % 2 || !std::all_of(digits.begin(), digits.end(), [](char c) {
            return std::isxdigit(static_cast<unsigned char>(c)) != 0;
        }))
        return false;
    for (size_t i = 0; i < digits.size(); i += 2)
        out.push_back(static_cast<uint8_t>(std::strtoul(digits.substr(i, 2).c_str(), nullptr, 16)));
    return true;
}
/// Lines of a memory read the text carries (16 bytes each): 4 KB, about 20 KB of text; a longer read says how to get the rest
constexpr size_t kMemoryTextLines = 256;

/// The bytes of a memory read for the text: clients that hand the model only content[] see them. Takes every body
/// shape the WebAPI answers - hexdump text, a hex string, a byte array, sparse segments
std::string MemoryReadText(const Json::Value& body)
{
    // Region offsets go past 64K (NeoGS RAM is 2 MB)
    auto at = [](uint64_t value) {
        char text[16];
        std::snprintf(text, sizeof(text), value > 0xFFFF ? "0x%06llX" : "0x%04llX", static_cast<unsigned long long>(value));
        return std::string(text);
    };
    std::string lines;
    size_t count = 0;
    size_t total = 0;
    auto line = [&](const std::string& text) {
        ++total;
        if (count < kMemoryTextLines)
        {
            lines += "\n" + text;
            ++count;
        }
    };
    if (body["hexdump"].isString())
    {
        std::istringstream dump(body["hexdump"].asString());
        for (std::string text; std::getline(dump, text);)
            if (!text.empty())
                line(text);
    }
    else if (body["segments"].isArray())
    {
        for (const Json::Value& segment : body["segments"])
        {
            std::ostringstream text;
            text << "+" << at(segment["offset"].asUInt64()) << " " << segment["length"].asUInt() << " byte(s): "
                 << (segment["is_fill"].asBool() ? "fill " + segment["fill"].asString() : segment["hex"].asString());
            line(text.str());
        }
    }
    else if (body["data"].isArray() || body["hex"].isString())
    {
        std::vector<unsigned> bytes;
        if (body["data"].isArray())
            for (const Json::Value& b : body["data"])
                bytes.push_back(b.asUInt() & 0xFFu);
        else
        {
            // "A8 00 FF" (Z80 view) or "A800FF" (regions): every two hex digits, spaces ignored
            std::string digits;
            for (char c : body["hex"].asString())
                if (std::isxdigit(static_cast<unsigned char>(c)))
                    digits += c;
            for (size_t i = 0; i + 1 < digits.size(); i += 2)
                bytes.push_back(static_cast<unsigned>(std::strtoul(digits.substr(i, 2).c_str(), nullptr, 16)));
        }
        uint32_t base = 0;
        const std::string start = body.isMember("offset") ? body["offset"].asString() : body["address"].asString();
        ParseAddressText(start, base);
        for (size_t i = 0; i < bytes.size(); i += 16)
        {
            std::string text = at(base + i) + ":";
            char hex[4];
            for (size_t j = i; j < std::min(bytes.size(), i + 16); ++j)
            {
                std::snprintf(hex, sizeof(hex), " %02X", bytes[j]);
                text += hex;
            }
            line(text);
        }
    }
    if (total > count)
        lines += "\n... " + std::to_string(total - count) + " more line(s): read a narrower range";
    return lines;
}

}  // namespace

/// The memory_access actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& MemoryAccessActions()
{
    static const std::vector<std::string> actions = {"regions", "read", "write", "save", "load"};
    return actions;
}

/// memory_access: every memory of the machine by name (memory-spaces design, step 1): the Z80 view ("cpu") and the
/// device memory regions - the ones machines declare (Sprinter video RAM, TS-Conf CRAM / SFILE, the CMOS) and every
/// memory time travel records (NeoGS RAM and flash, General Sound RAM, MoonSound wave memory, VDAC2, EEPROMs,
/// ZX-Evo flash). Regions by canonical name or alias, as GET /memory/regions lists them
void RegisterMemoryAccess(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], MemoryAccessActions());
    schema["properties"]["action"]["description"] =
        "regions: list the machine's memories (name, aliases, size, writable, ttd_region); read / write bytes; save "
        "to / load from a file on the emulator's machine (regions only)";
    schema["properties"]["space"]["type"] = "string";
    schema["properties"]["space"]["default"] = "cpu";
    schema["properties"]["space"]["description"] =
        "cpu (the Z80 address space through the current banking), gs / ms (the address space of the General Sound / "
        "NeoGS card's CPU, of the MultiSound's General Sound, as it pages now) or a region name / alias from "
        "'regions' (sprinter.vram / vram, neogs.ram, gs.ram, moonsound.wave, tsconf.cram, rtc.cmos, evo.flash, ...)";
    schema["properties"]["offset"]["type"] = "string";
    schema["properties"]["offset"]["description"] = "Z80 address (cpu) or offset in the region: number, '0x..' or '#..'";
    schema["properties"]["address"]["type"] = "string";
    schema["properties"]["address"]["description"] = "Alias of offset (the name debug_code and inspect_state use)";
    schema["properties"]["length"]["type"] = "integer";
    schema["properties"]["length"]["default"] = 128;
    schema["properties"]["length"]["description"] = "read: bytes (max 65536); save: bytes, 0 = to the end";
    schema["properties"]["hex"]["type"] = "string";
    schema["properties"]["hex"]["description"] = "write: the bytes as hex ('A8 00 FF' or 'A800FF')";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["description"] = "read: hex (default) or sparse (runs of one byte folded)";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] = "save / load: the file on the emulator's machine";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["required"].append("action");

    registry.Register(
        "memory_access",
        "Read and write every memory of the machine by name: the Z80 view (space 'cpu') and device memories outside "
        "the CPU's pages - the Sprinter's video RAM, TS-Conf CRAM / SFILE, the CMOS, and every memory time travel "
        "records (NeoGS RAM and flash, General Sound RAM, MoonSound wave memory, VDAC2, EEPROMs, ZX-Evo flash). "
        "'regions' lists them with their aliases and whether they are writable. Writes are debugger edits (recorded "
        "by time travel).",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            const std::string space = args.isMember("space") && args["space"].isString() ? args["space"].asString() : "cpu";
            // A CPU's view: the main Z80's, or a sound card CPU's (the routes' cpu)
            const bool card = space == "gs" || space == "ms";
            const bool cpu = space == "cpu" || card;
            const std::string view = card ? "the " + space + " CPU's view" : std::string("the Z80 view");
            // 'address' is what the other tools call it: an agent writing it must not read from 0 instead
            if (args.isMember("offset") && args.isMember("address"))
            {
                done(ToolResult::Error("memory_access: give offset or address, not both"));
                return;
            }
            const char* offsetArg = args.isMember("address") ? "address" : "offset";
            std::string offset = "0";
            if (args.isMember(offsetArg))
                offset = args[offsetArg].isString() ? args[offsetArg].asString() : std::to_string(args[offsetArg].asUInt());
            const unsigned length = args.isMember("length") && args["length"].isIntegral() ? args["length"].asUInt() : 128u;
            if (action != "regions" && action != "read" && action != "write" && action != "save" && action != "load")
            {
                done(ToolResult::Error(UnknownValueText("action", action, MemoryAccessActions(), "memory_access: ")));
                return;
            }
            if (cpu && (action == "save" || action == "load"))
            {
                done(ToolResult::Error("memory_access: save / load take a region (space); the Z80 view: invoke_api "
                                       "GET /memory/read/{address}"));
                return;
            }
            if (action == "write" && !(args.isMember("hex") && args["hex"].isString()))
            {
                done(ToolResult::Error("memory_access: write needs 'hex'"));
                return;
            }
            if ((action == "save" || action == "load") && !(args.isMember("path") && args["path"].isString()))
            {
                done(ToolResult::Error("memory_access: " + action + " needs 'path'"));
                return;
            }
            const std::string format = args.isMember("format") && args["format"].asString() == "sparse" ? "sparse" : "hex";
            // The Z80 view's write: the WebAPI takes data bytes and a numeric address
            std::vector<uint8_t> bytes;
            uint32_t address = 0;
            if (cpu && action == "write" &&
                (!ParseHexText(args["hex"].asString(), bytes) || !ParseAddressText(offset, address) || address > 0xFFFF))
            {
                done(ToolResult::Error("memory_access: bad 'hex' or 'offset' (a Z80 address 0..0xFFFF)"));
                return;
            }
            TargetResolver::ResolveFromArgs(args, caller, [=, &caller](bool ok, const std::string& id) {
                if (!ok)
                {
                    done(ToolResult::Error(id));
                    return;
                }
                if (action == "regions")
                {
                    CallAndSummarize("GET", Endpoint(id, "/memory/regions"), nullptr, caller, [](const Json::Value& b) {
                        std::string text;
                        for (const Json::Value& r : b["regions"])
                        {
                            text += (text.empty() ? "" : ", ") + r["name"].asString();
                            if (r["aliases"].isArray() && !r["aliases"].empty())
                                text += " (" + r["aliases"][0].asString() + ")";
                            text += " " + r["size_hex"].asString() + (r["writable"].asBool() ? "" : " read-only");
                        }
                        return text.empty() ? std::string("No device memories on this machine (space 'cpu' still works).")
                                            : "Memories: " + text + ".";
                    }, done);
                    return;
                }
                if (cpu)
                {
                    if (action == "read")
                    {
                        CallAndSummarize("GET",
                                         Endpoint(id, "/memory/read/" + offset + "?length=" + std::to_string(length) +
                                                          (format == "sparse" ? "&format=sparse" : "") +
                                                          (card ? "&cpu=" + space : std::string())),
                                         nullptr, caller,
                                         [length, view](const Json::Value& b) {
                                             return "Read " + std::to_string(length) + " bytes of " + view + " at " +
                                                    b["address"].asString() + "." + MemoryReadText(b);
                                         },
                                         done);
                        return;
                    }
                    auto body = std::make_shared<Json::Value>();
                    (*body)["address"] = address;
                    for (uint8_t b : bytes)
                        (*body)["data"].append(b);
                    if (card)
                        (*body)["cpu"] = space;
                    CallAndSummarize("POST", Endpoint(id, "/memory/write"), body.get(), caller,
                                     [n = bytes.size(), view](const Json::Value& b) {
                                         // A card's read-only window (ROM, flash, a protected RAM page) keeps its bytes
                                         const size_t written = b.isMember("bytes_written") ? b["bytes_written"].asUInt() : n;
                                         return "Wrote " + std::to_string(written) + " bytes into " + view +
                                                (written < n ? " (" + std::to_string(n - written) +
                                                                   " kept by a read-only window)."
                                                             : std::string("."));
                                     },
                                     done);
                    return;
                }
                const std::string path = Endpoint(id, "/memory/region/" + UrlEncodeSegment(space));
                if (action == "read")
                {
                    CallAndSummarize("GET", path + "?offset=" + offset + "&length=" + std::to_string(length) + "&format=" + format,
                                     nullptr, caller,
                                     [space, length](const Json::Value& b) {
                                         return "Read " + std::to_string(length) + " bytes of " + b["region"].asString() +
                                                " at " + b["offset"].asString() + "." + MemoryReadText(b);
                                     },
                                     done);
                    return;
                }
                auto body = std::make_shared<Json::Value>();
                (*body)["offset"] = offset;
                if (action == "write")
                    (*body)["hex"] = args["hex"].asString();
                else
                {
                    (*body)["action"] = action;
                    (*body)["path"] = args["path"].asString();
                    if (action == "save" && args.isMember("length"))
                        (*body)["length"] = length;
                }
                CallAndSummarize("POST", path, body.get(), caller,
                                 [action](const Json::Value& b) {
                                     if (action == "write")
                                         return "Wrote " + std::to_string(b["bytes_written"].asUInt64()) + " bytes to " +
                                                b["region"].asString() + ".";
                                     if (action == "save")
                                         return "Saved " + std::to_string(b["length"].asUInt64()) + " bytes of " +
                                                b["region"].asString() + " to " + b["path"].asString() + ".";
                                     return "Loaded " + std::to_string(b["bytes_written"].asUInt64()) + " bytes into " +
                                            b["region"].asString() + ".";
                                 },
                                 done);
            });
        });
}

/// The rzx_playback actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& RzxPlaybackActions()
{
    static const std::vector<std::string> actions = {"play", "record", "stop", "status", "seek"};
    return actions;
}

/// An RZX verb whose answer's message is the news (the frames written, the file): the text carries it, since an
/// agent may see only content[]
void ForwardRzxWithMessage(const Json::Value& args, const std::string& suffix, std::shared_ptr<Json::Value> body,
                           IApiCaller& caller, const std::string& failure, ToolCallback done)
{
    TargetResolver::ResolveFromArgs(args, caller, [&caller, suffix, body, failure, done](bool ok, const std::string& idOrError) {
        if (!ok)
        {
            done(ToolResult::Error(idOrError));
            return;
        }
        caller.Call("POST", Endpoint(idOrError, suffix), body.get(), [failure, done](int status, Json::Value answer) {
            if (status < 200 || status >= 300)
            {
                done(ToolResult::Error(failure + " (HTTP " + std::to_string(status) + "): " + DescribeErrorBody(answer)));
                return;
            }
            const std::string text = answer["message"].asString();
            done(ToolResult::Ok(text, std::move(answer)));
        });
    });
}

void RegisterRzxPlayback(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], RzxPlaybackActions());
    schema["properties"]["action"]["description"] =
        "play a recording, record one from now, stop (the recording: written; the playback), report, or seek to a "
        "frame";
    schema["properties"]["frame"]["type"] = "integer";
    schema["properties"]["frame"]["description"] =
        "seek: the frame boundary to move to (0 = start); back is fast (keyframes), forward plays on";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "play: the .rzx file (uploaded when it exists on the MCP host); record: the .rzx file to write, on the "
        "emulator's host (its folder must exist)";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["desync_mode"]["type"] = "string";
    schema["properties"]["desync_mode"]["enum"].append("strict");
    schema["properties"]["desync_mode"]["enum"].append("tolerant");
    schema["properties"]["desync_mode"]["description"] =
        "play: strict (default) stops at the first desync; tolerant counts desyncs and goes on";
    schema["properties"]["ei_short_frame_blocks_int"]["type"] = "boolean";
    schema["properties"]["ei_short_frame_blocks_int"]["description"] =
        "play: a 1-2 fetch frame after EI means the interrupt was blocked (for files that need it)";
    schema["properties"]["ld_air_parity_quirk"]["type"] = "boolean";
    schema["properties"]["ld_air_parity_quirk"]["description"] = "play: NMOS LD A,I / LD A,R parity quirk on the frame interrupt";
    schema["properties"]["ignore_later_snapshots"]["type"] = "boolean";
    schema["properties"]["ignore_later_snapshots"]["description"] = "play: skip snapshot blocks after the first";
    schema["properties"]["switch_model"]["type"] = "boolean";
    schema["properties"]["switch_model"]["default"] = true;
    schema["properties"]["switch_model"]["description"] =
        "play: switch to the recording's model (a new emulator id, reported as emulator_id) when this one differs";
    schema["required"].append("action");

    registry.Register(
        "rzx_playback",
        "Play RZX input recordings (RZX Archive game completions and the like): the start snapshot loads, then every "
        "IN and interrupt follows the recording to its end, and the machine runs live from there. Check progress and "
        "desyncs with 'status'; 'seek' moves to a frame of the recording (back through keyframes, forward by playing on), "
        "the way to a start frame instead of running there. A recording made on another model switches the model first: the answer's emulator_id "
        "is the new target. load_software with an .rzx path does the same as 'play'. 'record' makes one from the "
        "machine's state now (every IN and interrupt, so a run with a rare input-dependent bug replays exactly); "
        "'stop', a reset or a snapshot load writes it.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            if (action == "stop")
            {
                ForwardRzxWithMessage(args, "/rzx/stop", nullptr, caller, "RZX stop failed", done);
                return;
            }
            if (action == "record")
            {
                if (args["path"].asString().empty())
                {
                    done(ToolResult::Error("Action 'record' requires 'path' (the .rzx file to write)"));
                    return;
                }
                auto body = std::make_shared<Json::Value>(Json::objectValue);
                (*body)["path"] = args["path"].asString();
                ForwardRzxWithMessage(args, "/rzx/record", body, caller, "RZX record refused", done);
                return;
            }
            if (action == "status")
            {
                TargetResolver::ResolveFromArgs(args, caller, [&caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    caller.Call("GET", Endpoint(idOrError, "/rzx/status"), nullptr,
                                [done, idOrError](int status, Json::Value body) {
                                    if (status < 200 || status >= 300)
                                    {
                                        done(ToolResult::Error("RZX status failed (HTTP " + std::to_string(status) +
                                                               "): " + DescribeErrorBody(body)));
                                        return;
                                    }
                                    const std::string summary = body["summary"].asString();
                                    done(ToolResult::Ok("RZX on " + idOrError + ": " + summary, std::move(body)));
                                });
                });
                return;
            }
            if (action == "seek")
            {
                if (!args.isMember("frame") || !args["frame"].isIntegral() || args["frame"].asInt64() < 0)
                {
                    done(ToolResult::Error("Action 'seek' requires 'frame' (a frame number, 0 = start)"));
                    return;
                }
                Json::Value body;
                body["frame"] = args["frame"];
                ResolveAndForward(args, "POST", "/rzx/seek", &body, caller, "RZX playback moved", done);
                return;
            }
            if (action != "play")
            {
                done(ToolResult::Error(UnknownValueText("action", action, RzxPlaybackActions())));
                return;
            }

            const std::string path = args["path"].asString();
            if (path.empty())
            {
                done(ToolResult::Error("Action 'play' requires 'path'"));
                return;
            }
            if (args.isMember("desync_mode") && args["desync_mode"].asString() != "strict" &&
                args["desync_mode"].asString() != "tolerant")
            {
                done(ToolResult::Error("'desync_mode' must be 'strict' or 'tolerant'"));
                return;
            }

            auto body = std::make_shared<Json::Value>(Json::objectValue);
            for (const char* key : {"desync_mode", "ei_short_frame_blocks_int", "ld_air_parity_quirk",
                                    "ignore_later_snapshots", "switch_model"})
            {
                if (args.isMember(key))
                    (*body)[key] = args[key];
            }

            // A file on the MCP host is uploaded with the options as query parameters
            auto content = std::make_shared<std::vector<uint8_t>>();
            const bool isLocalFile = TryReadLocalFile(path, *content);
            const std::string filename = ExtractFilename(path);
            TargetResolver::ResolveFromArgs(args, caller, [&caller, done, body, content, isLocalFile, path,
                                                           filename](bool ok, const std::string& idOrError) {
                if (!ok)
                {
                    done(ToolResult::Error(idOrError));
                    return;
                }
                if (isLocalFile)
                {
                    std::string query;
                    for (const std::string& key : body->getMemberNames())
                    {
                        const Json::Value& value = (*body)[key];
                        query += (query.empty() ? "?" : "&") + key + "=" +
                                 (value.isBool() ? (value.asBool() ? "true" : "false") : value.asString());
                    }
                    std::map<std::string, std::string> headers;
                    headers["X-Filename"] = filename;
                    ForwardCallRaw("POST", Endpoint(idOrError, "/rzx/play" + query), *content, headers, caller,
                                   "Playing RZX " + filename + " (uploaded)", done);
                    return;
                }
                (*body)["path"] = path;
                ForwardCall("POST", Endpoint(idOrError, "/rzx/play"), body.get(), caller, "Playing RZX " + path, done);
            });
        });
}

} // namespace

/// endregion </rzx_playback>

/// region <companion_manage>

/// The companion_manage actions: the schema enum and the unknown-action answer read this one list
static const std::vector<std::string>& CompanionManageActions()
{
    static const std::vector<std::string> actions = {"list", "revoke", "revoke_all"};
    return actions;
}

/// companion_manage (docs/inprogress/2026-10-16-companion-client/surfaces.md §4): list and revoke companion clients -
/// paired devices acting as the user's hands. An agent never acts as one, pairs or approves; it revokes only when the
/// user asks
void RegisterCompanionManage(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], CompanionManageActions());
    schema["properties"]["action"]["description"] =
        "list the companions and pending pairings; revoke one (id or name); revoke every one";
    schema["properties"]["id"]["type"] = "string";
    schema["properties"]["id"]["description"] = "revoke: the companion's id (c-...) or name";
    schema["required"].append("action");

    registry.Register(
        "companion_manage",
        "Companion clients: devices the user paired at the GUI to act as the user's own hands (their changes open no "
        "session and lock nothing). List them and the pairings waiting for the user, or revoke one. An agent cannot "
        "pair, approve or act as a companion; revoke only when the user asks.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            if (action == "list")
            {
                caller.Call("GET", "/api/v1/companions", nullptr, [done](int status, Json::Value body) {
                    if (status != 200)
                    {
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                        return;
                    }
                    std::ostringstream out;
                    const Json::Value& companions = body["companions"];
                    out << companions.size() << " companion(s)";
                    for (const Json::Value& c : companions)
                    {
                        std::string scopes;
                        for (const Json::Value& scope : c["scopes"])
                            scopes += (scopes.empty() ? "" : ", ") + scope.asString();
                        out << "\n- " << c["id"].asString() << " '" << c["name"].asString() << "' [" << scopes << "] "
                            << c["source"].asString();
                    }
                    const Json::Value& pairings = body["pairings"];
                    if (!pairings.empty())
                    {
                        out << "\n" << pairings.size() << " pairing(s) waiting for the user at the GUI";
                        for (const Json::Value& p : pairings)
                            out << "\n- " << p["pairing_id"].asString() << " '" << p["name"].asString() << "' from "
                                << p["peer"].asString();
                    }
                    if (!body["approval_available"].asBool())
                        out << "\nNo GUI on this instance: companions come from UNREAL_COMPANION_TOKENS";
                    else if (!body["pairing_allowed"].asBool())
                        out << "\nThe user turned pairing requests off at the GUI";
                    done(ToolResult::Ok(out.str(), std::move(body)));
                });
                return;
            }
            if (action == "revoke" || action == "revoke_all")
            {
                const std::string id = args["id"].asString();
                if (action == "revoke" && id.empty())
                {
                    done(ToolResult::Error("revoke needs 'id': the companion's id or name (companion_manage list)"));
                    return;
                }
                const std::string path = action == "revoke_all" ? std::string("/api/v1/companions")
                                                                : "/api/v1/companions/" + UrlEncodeSegment(id);
                caller.Call("DELETE", path, nullptr, [done, action](int status, Json::Value body) {
                    if (status != 200)
                    {
                        done(ToolResult::Error("HTTP " + std::to_string(status) + ": " + DescribeErrorBody(body)));
                        return;
                    }
                    const std::string text = action == "revoke_all"
                                                 ? std::to_string(body["revoked"].asUInt()) + " companion(s) revoked"
                                                 : "Companion " + body["id"].asString() + " revoked";
                    done(ToolResult::Ok(text, std::move(body)));
                });
                return;
            }
            done(ToolResult::Error(UnknownValueText("action", action, CompanionManageActions())));
        });
}

/// endregion </companion_manage>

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
