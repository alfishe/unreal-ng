// MCP core smart tools: emulator_manage (lifecycle, models, slots) and load_software
//
// One source per tool of mcp-tools.cpp (compiled in parallel); the registry and its composition stay in
// mcp-tools.cpp, the shared declarations in mcp-tools-core.h.

#include "mcp-tools-core.h"

#include "mcp-compact.h"
#include "mcp-tool-utils.h"
#include "mcp-slots.h"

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

} // namespace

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
            "sprinteresp | modem | dual16552 | wildsound | ultrags[:picomem][:stock] | moonsound[:picogus] (default [ISA] Slot1 = none, Slot2 = ne2000; a kind not built yet is "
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

/// endregion </emulator_manage>

/// region <load_software>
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

namespace
{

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

} // namespace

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

/// endregion </load_software>

} // namespace mcp
