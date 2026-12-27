// MCP core smart tools: control_execution (stepping, running, breakpoints, callbacks)
//
// One source per tool of mcp-tools.cpp (compiled in parallel); the registry and its composition stay in
// mcp-tools.cpp, the shared declarations in mcp-tools-core.h.

#include "mcp-tools-core.h"

#include "mcp-compact.h"
#include "mcp-tool-utils.h"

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

} // namespace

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
        "events cpu_int, cpu_reti, cpu_nmi, cpu_retn, machine_reset, divmmc_map, divmmc_unmap, esxdos_call, zxndma_start, zxndma_done, tsdma_start, tsdma_done, pld_read, pld_write, pld_event, fdc_command, fdc_done, fdc_step, fdc_crc_error, fdc_rnf (every WD1793, the +3's uPD765), tape_block_start, tape_block_end, tape_end (the tape), border_change, video_mode (the screen), bus_finding (a bus analyzer check: value the rule, 6 dma_collision, 10 dma_register_while_busy), int_accept, int_return (every model: the CPU accepted an INT or NMI / returned from it; cpu main); value / value_mask filter the byte (the DAC byte, GSCFG0, the DMA module "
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
        "For run_until / watch_add: a frame-end condition (M(x), W(x), PM(page, offset), registers, FRAME, x@prev, "
        "labels: 'M(#5C3A) < M(#5C3A)@prev').Optional for bp_add of execution / read / write / port_in / port_out, and for "
        "bp_condition ('' clears): stop "
        "only when this holds. Unreal language: registers (A, HL, IX, SP, A', I, R, IFF1), flags (Z, NZ, CY), M(addr) "
        "byte, W(addr) word, PM(page, offset) / PW(page, offset) physical RAM (16K pages), the access (RD, WR, VAL, "
        "PORT, ADDR), FRAME, T, PG0-PG3, labels; == != < > <= >= && || "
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

/// endregion </control_execution>

} // namespace mcp
