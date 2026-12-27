// MCP smart tools: debug_code + analyze_performance
//
// debug_code actions and their WebAPI mappings:
//   disassemble → GET  /disasm?address=&count=&before=&snap=
//   assemble    → POST /assemble {code, address?, write}
//   find_bytes  → POST /memory/find {pattern_hex, space?, mask_hex?, start?, end?, max?, alignment?}
//   trace       → POST /profiler/calltrace/start → run_frames → stop (finalizes hot→cold) → GET entries
//   markup         → GET    /markup?range=&from=&to=&layer=&limit=   (the memory markup, core markup::Execute)
//   markup_layers  → GET    /markup/layers
//   mark           → PUT    /markup {range | from, to?, kind, title?, cpu?}
//   unmark         → DELETE /markup?range=&from=&to=
//   markup_comment → PUT    /markup/comment {address, text?}
//   markup_clear   → DELETE /markup/layers?layer=
//   save_profile   → POST   /markup/save-profile {profile?, analysis?, confidence?, keep?}
//
// analyze_performance actions:
//   coverage_start/stop/read/gaps/clear → /coverage* endpoints
//   coverage_export                     → POST /coverage/export {format?, start?, end?, path?, merge?}
//   frame_cost                          → GET /frame_cost
//   vdac2_line_budget                   → GET /vdac2/metrics[?lines=1&in_flight=1] (FT812 line metrics)
//   vdac2_line_budget_set               → PUT /vdac2/metrics {margin?, measure_always?}
//   profile_start/stop/status           → unified profiler control
//   profile_report                      → fan-out: opcode counters + memory status
//                                        + calltrace entries + unified status
//   porttrace                           → start → run_frames → stop → events
//   gs_porttrace                        → General Sound coprocessor triage:
//                                        start → run_frames → stop → counters+events
//   profiler {profiler, op}             → POST /profiler/{opcode|memory|calltrace|porttrace}/{op}, /profiler/{op}
//   gs_trace {op}                       → POST /control/audio/gs/porttrace {action}, GET /state/audio/gs/porttrace
//   aylog {op}                          → POST /ay/log {action, capacity?}, GET /ay/log
//   pchist {op}                         → POST /debug/pchist {enabled}, GET /debug/pchist?depth=
//   analyzers {op, name}                → GET /analyzers, PUT /analyzer/{name}, GET|DELETE /analyzer/{name}/events
//   memory_counters {space, start, length|end, addresses, view, kinds, min, limit}
//                                       → GET /profiler/memory/counters?space=&format=top|sparse|dense&...
//   memory_watch {op, name, start, length, port, mask, callers, values}
//                                       → GET|POST|DELETE /profiler/memory/watches, DELETE /profiler/memory/watches/{name}
//   cpuprofile {op, ...}                → POST /cpuprofile/{op} (the CPU time per routine, profilecontrol.h; the
//                                        answer's text is the core's)
//   waits {op, max_gap, sources, ports, top}
//                                       → POST /waits/{start|stop|clear}, GET /waits/{status|report} (the time in
//                                        poll loops, waitscontrol.h; the answer's text is the core's)
//   displaylog {op, capacity, hazards, last, which, event, frame, max, vertices}
//                                       → POST /displaylog/{start|stop|clear}, GET /displaylog/{status|report|list}
//                                        (the FT812's display list swaps and the shown list walked,
//                                        displaylogcontrol.h; the text is the core's)
//   section_timer {op, sections, break_if, extra, recursive, frame_t, capacity, stack, opcodes, opcode_pairs, spans_file,
//                  kind, pair, name, offset, limit}
//                                       → POST /section-timer {action, ...} (start / stop / clear / add / update /
//                                        remove / opcodes), GET /section-timer?text=true&offset=&limit= (status),
//                                        GET /section-timer/markers (markers)
//
// analysis actions (the analysis layers, core analysis::Execute behind the routes):
//   start {level?, mode?, record?} → POST /analysis/start
//   stop                  → POST /analysis/stop
//   status                → GET  /analysis/status
//   build {frames?, from_frame?, from_tinframe?, to_frame?, path?, wait?, sessions?, ignore_readers?} → POST /analysis/build (wait default
//                         20000 ms: one call answers the result; the window: analysis-layers.md#stages-and-windows)
//   cancel                → POST /analysis/cancel
//   trace {path, from_frame?, from_tinframe?, to_frame?, to_tinframe?, max_cycles?, kinds?, pc?, addresses?} → POST /analysis/trace (the CPU
//                         access trace of a window, written to path)
//   explain {address, page?, what?} → GET /analysis/explain?address=&page=&what=
//   query {kind?, range?, limit?}   → GET /analysis/query?kind=&range=&limit=      (L2 claims, P3)
//   export {format, path?, ranges?, width?} → POST /analysis/export                (the L2 draft)
//   gallery {address?, kind?, scale?, path?, limit?} → POST /analysis/gallery     (P4: graphics, one as a PNG:
//                                                    an MCP image content block)
//   findings {op?, kind?, status?, range?, limit?, format?, path?, claim?, evidence?, by?, title?}
//                         → POST /analysis/findings  (P5: the L3 findings register; op add: a note)
//   review {op?, id?, verdict?, label?, title?, comment?, kind?, names?, by?, experiment?, ranges?, reason?, offset?,
//           limit?}
//                         → POST /analysis/review    (P5: the review queue; next, list, show, resolve)
//   experiment {spec | path, finding?, parallel?, keep_branches?, run?} → POST /analysis/experiment (P5: spec an object or an array)
//   cover {budget?, per_branch?, frames?, parallel?, limit?, ranges?} → POST /analysis/cover (P5: directed coverage)
// The answer's "text" (shared with the CLI) is the tool's text.
//
// Drogon-free; all calls go through the loopback IApiCaller.

#include "mcp-analysis.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>

#include "mcp-tool-utils.h"

#include <map>
#include <string>
#include <vector>

namespace mcp
{

namespace
{
/// coverage_read's answer as text (agents get the text alone): the counts, then the executed ranges compactly,
/// "$5F9B-$5FA0 $5FA2-$5FA8 ..." (the ranges the route returned: max_ranges)
std::string CoverageText(const Json::Value& body)
{
    auto hex = [](const Json::Value& v) {
        std::string t = v.asString();
        if (t.rfind("0x", 0) == 0 || t.rfind("0X", 0) == 0)
            t = t.substr(2);
        while (t.size() < 4)
            t = "0" + t;
        for (char& c : t)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return "$" + t;
    };
    char head[200];
    std::snprintf(head, sizeof(head), "%u address(es) executed (%.2f %%), %llu instruction(s), %u range(s)%s",
                  body.get("executed_count", 0).asUInt(), body.get("coverage_percent", 0.0).asDouble(),
                  static_cast<unsigned long long>(body.get("instructions", 0).asUInt64()),
                  body.get("range_count", 0).asUInt(),
                  body.get("recording", body.get("active", false)).asBool() ? ", recording" : ", stopped");
    std::string text = head;
    const Json::Value& ranges = body["ranges"];
    if (ranges.isArray() && !ranges.empty())
    {
        text += ":\n";
        size_t column = 0;
        for (const Json::Value& r : ranges)
        {
            const std::string item = r["start"] == r["end"] ? hex(r["start"]) : hex(r["start"]) + "-" + hex(r["end"]);
            if (column + item.size() + 1 > 118)
            {
                text += "\n";
                column = 0;
            }
            text += (column ? " " : "") + item;
            column += item.size() + (column ? 1 : 0);
        }
        if (ranges.size() < body.get("range_count", 0).asUInt())
            text += "\n(the first " + std::to_string(ranges.size()) + "; max_ranges=0 lists all)";
    }
    return text;
}
}  // namespace


/// region <debug_code>

namespace
{

void RegisterDebugCodeImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    schema["properties"]["action"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* action : {"disassemble", "assemble", "find_bytes", "trace", "markup", "markup_layers", "mark",
                               "unmark", "markup_comment", "markup_clear", "save_profile"})
    {
        schema["properties"]["action"]["enum"].append(action);
    }
    schema["properties"]["action"]["description"] =
        "Code operation: read disassembly, assemble Z80 source into memory, search for byte patterns, capture a call "
        "trace; the memory markup: markup (what a range holds: code / data / sprite ... spans by layer, instruction "
        "starts, comments), markup_layers, mark / unmark / markup_comment / markup_clear (the user layer), "
        "save_profile (the user layer and chosen analysis claims into the game's software profile).";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["address"]["type"] = "string";
    schema["properties"]["address"]["description"] =
        "Start address for disassemble/assemble and window start for find_bytes — integer or \"0x…\" hex string "
        "(disassemble defaults to the current PC); markup_comment: the comment's address ($8000, decimal or a label)";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["default"] = 16;
    schema["properties"]["count"]["description"] = "Instruction count for disassemble (1-256)";
    schema["properties"]["before"]["type"] = "integer";
    schema["properties"]["before"]["description"] =
        "disassemble: rows above the address first (0-256), synced back from the known instruction starts";
    schema["properties"]["snap"]["type"] = "boolean";
    schema["properties"]["snap"]["description"] =
        "disassemble: move the address to the start of the instruction (or db row) that holds it";
    schema["properties"]["code"]["type"] = "string";
    schema["properties"]["code"]["description"] = "Z80 assembly source for assemble (two-pass, labels, $ and 0x literals)";
    schema["properties"]["write"]["type"] = "boolean";
    schema["properties"]["write"]["default"] = true;
    schema["properties"]["write"]["description"] = "Write assembled bytes into emulator memory at 'address'";
    schema["properties"]["pattern_hex"]["type"] = "string";
    schema["properties"]["pattern_hex"]["description"] =
        "Hex byte pattern for find_bytes, e.g. \"CD 16 00\"; \"??\" = any byte, \"A?\" = any low nibble (alias: pattern)";
    schema["properties"]["pattern"]["type"] = "string";
    schema["properties"]["pattern"]["description"] = "find_bytes: the same as pattern_hex";
    schema["properties"]["space"]["type"] = "string";
    schema["properties"]["space"]["description"] =
        "find_bytes address space: \"cpu\" (default, what is paged in now), \"ram\" (every RAM page; matches as page + "
        "offset), one page (\"ram5\", \"rom2\", \"cache0\"; start / end are offsets in it) or a device memory region by "
        "name or alias (\"vram\", \"neogs.ram\", \"tsconf.cram\"; memory_access regions lists them)";
    schema["properties"]["mask_hex"]["type"] = "string";
    schema["properties"]["mask_hex"]["description"] =
        "find_bytes mask as hex bytes, as long as the pattern: 1 bits must match (replaces the ?? wildcards)";
    schema["properties"]["start"]["type"] = "string";
    schema["properties"]["start"]["description"] = "find_bytes window start (integer or hex string; default 0)";
    schema["properties"]["end"]["type"] = "string";
    schema["properties"]["end"]["description"] = "find_bytes window end (integer or hex string; default 0xFFFF)";
    schema["properties"]["max"]["type"] = "integer";
    schema["properties"]["max"]["description"] = "Maximum matches for find_bytes";
    schema["properties"]["alignment"]["type"] = "integer";
    schema["properties"]["alignment"]["description"] = "Match alignment for find_bytes (default 1)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["default"] = 10;
    schema["properties"]["frames"]["description"] = "Emulated frames to run while tracing (1-1000)";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["default"] = 64;
    schema["properties"]["limit"]["description"] = "Maximum trace entries to return; markup: rows of each list (200)";
    schema["properties"]["range"]["type"] = "string";
    schema["properties"]["range"]["description"] =
        "markup, mark, unmark: the CPU range, \"8000-80FF\" or \"$8000-$80FF\" (or from / to)";
    for (const char* name : {"from", "to"})
        schema["properties"][name]["type"] = "string";
    schema["properties"]["from"]["description"] = "markup, mark, unmark: the range's first address (or a label)";
    schema["properties"]["to"]["description"] = "markup, mark, unmark: the range's last address (default from)";
    schema["properties"]["layer"]["type"] = "string";
    schema["properties"]["layer"]["description"] =
        "markup: only the spans this layer wins; markup_clear: the layer to empty (user, the default; bundle, runtime, "
        "analysis, profile)";
    schema["properties"]["kind"]["type"] = "string";
    schema["properties"]["kind"]["description"] =
        "mark: the region kind (code, data, text, font, sprite, tile, screen, table, ...)";
    schema["properties"]["title"]["type"] = "string";
    schema["properties"]["title"]["description"] = "mark: the region's title";
    for (const char* type : {"string", "boolean"})
        schema["properties"]["cpu"]["type"].append(type);
    schema["properties"]["cpu"]["description"] =
        "disassemble, assemble, find_bytes: the CPU, main (default), gs (the General Sound / NeoGS card's CPU: its own "
        "view) or ms (the MultiSound card's GS); trace is the main CPU's only (a card CPU is refused, code "
        "not_supported). mark: true claims the CPU addresses instead of the pages they show now (default false)";
    schema["properties"]["text"]["type"] = "string";
    schema["properties"]["text"]["description"] = "markup_comment: the comment (empty removes it)";
    schema["properties"]["profile"]["type"] = "string";
    schema["properties"]["profile"]["description"] =
        "save_profile: the profile id to write into (default the matched one, else a new one for the loaded program)";
    for (const char* type : {"string", "array"})
        schema["properties"]["analysis"]["type"].append(type);
    schema["properties"]["analysis"]["description"] =
        "save_profile: the analysis claims to save too: \"all\" or kinds (\"code,sprite\" or an array)";
    schema["properties"]["confidence"]["type"] = "integer";
    schema["properties"]["confidence"]["description"] = "save_profile: the analysis claims' least confidence (700)";
    schema["properties"]["keep"]["type"] = "boolean";
    schema["properties"]["keep"]["description"] = "save_profile: keep the user layer after saving (default false)";
    schema["required"].append("action");

    registry.Register(
        "debug_code",
        "Low-level code tools: disassemble memory at an address, assemble Z80 source directly into memory (two-pass with "
        "labels), scan a memory window for a byte pattern, and capture an execution call trace over N frames.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn& progress) {
            std::string action = args["action"].asString();
            // disassemble / assemble / find_bytes / trace: the CPU named (a string; mark's boolean is its own)
            const std::string codeCpu = args["cpu"].isString() ? args["cpu"].asString() : std::string();

            if (action == "disassemble")
            {
                unsigned count = args.isMember("count") ? args["count"].asUInt() : 16u;
                if (count < 1) count = 1;
                if (count > 256) count = 256;
                std::string suffix = "/disasm?count=" + std::to_string(count);
                if (args.isMember("before"))
                    suffix += "&before=" + std::to_string(std::min(args["before"].asUInt(), 256u));
                if (args.isMember("snap") && args["snap"].asBool())
                    suffix += "&snap=1";
                if (args.isMember("address") && !AddressArg(args["address"]).empty())
                {
                    suffix += "&address=" + AddressArg(args["address"]);
                }
                if (!codeCpu.empty())
                    suffix += "&cpu=" + UrlEncodeSegment(codeCpu);
                // The listing goes in the text itself: clients that pass only content[] to the model get the code
                TargetResolver::ResolveFromArgs(args, caller, [suffix, &caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    const std::string id = idOrError;
                    ForwardCall("GET", Endpoint(id, suffix), nullptr, caller, "", [id, done](ToolResult result) {
                        if (result.isError)
                        {
                            done(std::move(result));
                            return;
                        }
                        const Json::Value& body = result.structured;
                        result.text = "Disassembly [target " + id + "]: " + std::to_string(body["instructions"].size()) +
                                      " instruction(s) at " + Hex16(body["address"].asUInt()) + "\n" +
                                      FormatDisasmListing(body);
                        done(std::move(result));
                    });
                });
                return;
            }

            if (action == "assemble")
            {
                if (!args.isMember("code") || args["code"].asString().empty())
                {
                    done(ToolResult::Error("assemble requires 'code'"));
                    return;
                }
                bool hasAddress = args.isMember("address") && !AddressArg(args["address"]).empty();

                TargetResolver::ResolveFromArgs(args, caller, [&args, hasAddress, codeCpu, &caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    auto body = std::make_shared<Json::Value>();
                    (*body)["code"] = args["code"].asString();
                    if (!codeCpu.empty())
                        (*body)["cpu"] = codeCpu;
                    if (hasAddress)
                    {
                        (*body)["address"] = args["address"];
                    }
                    (*body)["write"] = args.isMember("write") ? args["write"].asBool() : true;

                    caller.Call("POST", Endpoint(idOrError, "/assemble"), body.get(),
                                [body, idOrError, done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("Assembly request failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        if (response.get("status", "").asString() == "error")
                        {
                            done(ToolResult::Error("Assembly failed: " + response.get("message", Json::Value("")).asString() +
                                                   " (line " + std::to_string(response.get("line", Json::Value(0)).asUInt()) + ")"));
                            return;
                        }
                        unsigned size = response.get("size", 0).asUInt();
                        std::ostringstream out;
                        out << "Assembled " << size << " byte(s)";
                        if (response.isMember("address"))
                        {
                            out << " at " << (response["address"].isString() ? response["address"].asString()
                                                                              : Hex16(response["address"].asUInt()));
                        }
                        if (response.get("written", false).asBool())
                        {
                            out << " (written to memory)";
                        }
                        out << " [target " << idOrError << "]";
                        done(ToolResult::Ok(out.str(), std::move(response)));
                    });
                });
                return;
            }

            if (action == "find_bytes")
            {
                std::string pattern = args.isMember("pattern_hex") && args["pattern_hex"].isString()
                                          ? args["pattern_hex"].asString()
                                          : (args.isMember("pattern") && args["pattern"].isString() ? args["pattern"].asString() : "");
                if (pattern.empty())
                {
                    done(ToolResult::Error("find_bytes requires 'pattern_hex' (hex bytes, e.g. \"CD 16 00\")"));
                    return;
                }

                TargetResolver::ResolveFromArgs(args, caller, [&args, pattern, codeCpu, &caller, done](bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    auto body = std::make_shared<Json::Value>();
                    (*body)["pattern_hex"] = pattern;
                    if (!codeCpu.empty())
                        (*body)["cpu"] = codeCpu;
                    for (const char* field : {"space", "mask_hex"})
                    {
                        if (args.isMember(field) && args[field].isString())
                            (*body)[field] = args[field];
                    }
                    for (const char* field : {"start", "end", "max", "alignment"})
                    {
                        if (args.isMember(field))
                        {
                            Json::Value converted = NumericOrHex(args[field]);
                            if (converted.isNull())
                            {
                                done(ToolResult::Error(std::string("'") + field +
                                                        "' must be an integer or a \"0x…\" hex string"));
                                return;
                            }
                            (*body)[field] = converted;
                        }
                    }

                    caller.Call("POST", Endpoint(idOrError, "/memory/find"), body.get(), [body, done](int status, Json::Value response) {
                        if (status < 200 || status >= 300)
                        {
                            done(ToolResult::Error("Memory search failed (HTTP " + std::to_string(status) + "): " +
                                                   DescribeErrorBody(response)));
                            return;
                        }
                        std::ostringstream out;
                        out << "Found " << response.get("count", 0).asUInt() << " match(es)";
                        if (response.get("truncated", false).asBool())
                        {
                            out << " (truncated)";
                        }
                        const Json::Value& matches = response["matches"];
                        if (matches.isArray())
                        {
                            for (Json::ArrayIndex i = 0; i < matches.size() && i < 8; ++i)
                            {
                                const Json::Value& m = matches[i];
                                out << (i == 0 ? ": " : ", ");
                                if (m.isMember("page"))
                                    out << m["page"].get("kind", "").asString() << m["page"].get("page", 0).asUInt() << ":"
                                        << m.get("offset", "").asString();
                                else
                                    out << m.get("address", Json::Value("")).asString();
                            }
                            if (matches.size() > 8)
                            {
                                out << ", …";
                            }
                        }
                        done(ToolResult::Ok(out.str(), std::move(response)));
                    });
                });
                return;
            }

            if (action == "trace")
            {
                if (!codeCpu.empty() && codeCpu != "main")
                {
                    Json::Value refused;
                    refused["error"] = "Bad Request";
                    refused["message"] = "cpu " + codeCpu + ": the call trace is the main CPU's only";
                    refused["code"] = "not_supported";
                    ToolResult result = ToolResult::Error("debug_code trace: " + DescribeErrorBody(refused));
                    result.structured = refused;
                    done(std::move(result));
                    return;
                }
                unsigned frames = args.isMember("frames") ? args["frames"].asUInt() : 10u;
                if (frames < 1) frames = 1;
                if (frames > 1000) frames = 1000;
                unsigned limit = args.isMember("limit") ? args["limit"].asUInt() : 64u;
                if (limit < 1) limit = 1;
                if (limit > 1024) limit = 1024;

                TargetResolver::ResolveFromArgs(
                    args, caller, [frames, limit, &caller, done, progress](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string& id = idOrError;

                        // start → run frames → stop (finalizes hot→cold) → read entries.
                        // Stopping before the read matters: the stop endpoint flushes
                        // pinned hot (tight-loop) events into the cold buffer that
                        // the entries endpoint reads
                        std::vector<SeriesStep> steps;
                        steps.push_back([&caller, id](Json::Value&, std::function<void(bool)> next) {
                            caller.Call("POST", Endpoint(id, "/profiler/calltrace/start"), nullptr,
                                        [next](int, Json::Value) { next(true); });
                        });
                        steps.push_back([&caller, id, frames](Json::Value& acc, std::function<void(bool)> next) {
                            RunFrames(caller, id, frames, [frames, &acc, next](bool ok, Json::Value) mutable {
                                acc["frames_run"] = frames;
                                next(ok);
                            });
                        });
                        steps.push_back([&caller, id](Json::Value&, std::function<void(bool)> next) {
                            caller.Call("POST", Endpoint(id, "/profiler/calltrace/stop"), nullptr,
                                        [next](int, Json::Value) { next(true); });
                        });
                        steps.push_back([&caller, id, limit](Json::Value& acc, std::function<void(bool)> next) {
                            caller.Call("GET", Endpoint(id, "/profiler/calltrace/entries") + "?limit=" + std::to_string(limit),
                                        nullptr, [&acc, next](int status, Json::Value body) mutable {
                                            if (status == 200)
                                            {
                                                acc["entries"] = std::move(body);
                                            }
                                            next(true);
                                        });
                        });

                        RunSeries(ReportSeriesProgress(std::move(steps), progress,
                                                       {"start calltrace", "run frames", "stop calltrace", "read entries"}),
                                  [id, done](Json::Value acc) {
                            unsigned entryCount = 0;
                            if (acc.isMember("entries") && acc["entries"].isObject() && acc["entries"]["entries"].isArray())
                            {
                                entryCount = static_cast<unsigned>(acc["entries"]["entries"].size());
                            }
                            else if (acc.isMember("entries") && acc["entries"].isArray())
                            {
                                entryCount = static_cast<unsigned>(acc["entries"].size());
                            }
                            std::ostringstream out;
                            out << "Call trace: " << entryCount << " entries over " << acc.get("frames_run", 0).asUInt()
                                << " frames [target " << id << "]";
                            // One line per control-flow event (Z80CFType order): "0x02D6 jr -> 0x02C6 x7 sp 0x5BDF"
                            static const char* const kTypes[] = {"jp", "jr", "call", "rst", "ret", "reti", "djnz"};
                            if (acc["entries"].isObject() && acc["entries"]["entries"].isArray())
                                for (const Json::Value& e : acc["entries"]["entries"])
                                {
                                    const unsigned type = e["type"].asUInt();
                                    out << "\n" << Hex16(e["from_address"].asUInt()) << " "
                                        << (type < 7 ? kTypes[type] : "?") << " -> " << Hex16(e["to_address"].asUInt());
                                    if (e["loop_count"].asUInt() > 1)
                                        out << " x" << e["loop_count"].asUInt();
                                    out << " sp " << Hex16(e["sp"].asUInt());
                                }
                            done(ToolResult::Ok(out.str(), std::move(acc)));
                        });
                    });
                return;
            }

            // The memory markup: the core answer's text (shared with the CLI) is the readable answer
            auto withText = [done](ToolResult result) {
                if (!result.isError && result.structured.isObject() && result.structured.isMember("text"))
                    result.text = result.text + "\n" + result.structured["text"].asString();
                done(std::move(result));
            };
            auto query = [&args](std::initializer_list<const char*> names) {
                std::string suffix;
                for (const char* name : names)
                    if (args.isMember(name) && !AddressArg(args[name]).empty())
                        suffix += (suffix.empty() ? "?" : "&") + std::string(name) + "=" +
                                  UrlEncodeSegment(AddressArg(args[name]));
                return suffix;
            };
            auto bodyOf = [&args](std::initializer_list<const char*> names) {
                Json::Value body(Json::objectValue);
                for (const char* name : names)
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name];  // the core checks the values
                return body;
            };
            if (action == "markup")
            {
                ResolveAndForward(args, "GET", "/markup" + query({"range", "from", "to", "layer", "limit"}), nullptr,
                                  caller, "Memory markup", withText);
                return;
            }
            if (action == "markup_layers")
            {
                ResolveAndForward(args, "GET", "/markup/layers", nullptr, caller, "Memory markup layers", withText);
                return;
            }
            if (action == "mark")
            {
                const Json::Value body = bodyOf({"range", "from", "to", "kind", "title", "cpu"});
                ResolveAndForward(args, "PUT", "/markup", &body, caller, "Marked", withText);
                return;
            }
            if (action == "unmark")
            {
                ResolveAndForward(args, "DELETE", "/markup" + query({"range", "from", "to"}), nullptr, caller,
                                  "Unmarked", withText);
                return;
            }
            if (action == "markup_comment")
            {
                Json::Value body = bodyOf({"text"});
                if (args.isMember("address") && !AddressArg(args["address"]).empty())
                    body["address"] = AddressArg(args["address"]);
                ResolveAndForward(args, "PUT", "/markup/comment", &body, caller, "Comment", withText);
                return;
            }
            if (action == "markup_clear")
            {
                ResolveAndForward(args, "DELETE", "/markup/layers" + query({"layer"}), nullptr, caller,
                                  "Markup layer cleared", withText);
                return;
            }
            if (action == "save_profile")
            {
                const Json::Value body = bodyOf({"profile", "analysis", "confidence", "keep"});
                ResolveAndForward(args, "POST", "/markup/save-profile", &body, caller, "Saved to the profile", withText);
                return;
            }

            done(ToolResult::Error("Unknown action '" + action +
                                   "'. Valid: disassemble, assemble, find_bytes, trace, markup, markup_layers, mark, "
                                   "unmark, markup_comment, markup_clear, save_profile"));
        });
}

} // namespace

void RegisterDebugCode(ToolRegistry& registry)
{
    RegisterDebugCodeImpl(registry);
}

/// endregion </debug_code>

/// region <analyze_performance>

namespace
{

/// One line a person reads: the FT812 line budget of the last finished frame
std::string SummarizeLineBudget(const Json::Value& m)
{
    std::ostringstream out;
    out << "VDAC2 line budget, FT812 frame " << m["frame"].asUInt64() << ": ";
    if (!m["valid"].asBool())
        out << "not measured (the frame was not drawn: the monitor showed the Evo or turbo skipped it; "
               "measure_always draws every frame)";
    else
        out << "worst line " << m["worst_line"].asUInt() << " = " << m["worst_clocks"].asUInt() << " of "
            << m["hard_budget"].asUInt() << " clocks (soft " << m["soft_budget"].asUInt() << ", margin "
            << m["margin"].asUInt() << " %), " << m["lines_over_soft"].asUInt() << " line(s) over soft, "
            << m["lines_over_hard"].asUInt() << " over hard (broken on a real card), " << m["lines"].asUInt()
            << " lines";
    out << "; measure_always " << (m["measure_always"].asBool() ? "on" : "off");
    if (m.isMember("in_flight"))
    {
        const Json::Value& f = m["in_flight"];
        if (f["known"].asBool())
            out << "; frame in flight: " << f["lines_passed"].asUInt() << " line(s) passed";
        else
            out << "; frame in flight: " << f["reason"].asString();
    }
    return out.str();
}

/// The counters of GET /profiler/memory/counters as lines an agent reads ("0x5C00 r=3 w=1 x=0", the page for phys)
std::string DescribeMemoryCounters(const Json::Value& body)
{
    std::ostringstream out;
    out << "space " << body.get("space", "").asString() << ", session " << body.get("session_state", "").asString();
    if (!body.get("allocated", true).asBool())
        out << " (no counters yet: start the memory profiler)";
    const Json::Value& totals = body["totals"];
    out << "; window totals r=" << totals.get("reads", 0).asUInt64() << " w=" << totals.get("writes", 0).asUInt64()
        << " x=" << totals.get("executes", 0).asUInt64();
    auto hex = [](uint32_t value) {
        char text[16];
        std::snprintf(text, sizeof(text), "0x%04X", value);
        return std::string(text);
    };
    if (body.isMember("counters"))
    {
        const Json::Value& counters = body["counters"];
        const uint32_t start = body.get("start", 0).asUInt();
        const Json::ArrayIndex n = counters["reads"].size();
        out << "\n" << n << " cells from " << hex(start);
        const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(n, 64);
        for (Json::ArrayIndex i = 0; i < shown; i++)
            out << "\n" << hex(start + i) << " r=" << counters["reads"][i].asUInt() << " w=" << counters["writes"][i].asUInt()
                << " x=" << counters["executes"][i].asUInt();
        if (shown < n)
            out << "\n... " << (n - shown) << " more (response_format \"json\" lists them all)";
        return out.str();
    }
    const Json::Value& cells = body["cells"];
    out << "\n" << cells.size() << " cell(s)";
    if (body.isMember("matched"))
        out << " of " << body["matched"].asUInt() << " at or above min " << body.get("min", 1).asUInt() << " ("
            << body.get("kinds", "rwx").asString() << ")" << (body.get("truncated", false).asBool() ? ", truncated" : "");
    for (const Json::Value& cell : cells)
    {
        out << "\n" << hex(cell[0].asUInt());
        if (cell.size() > 4)
            out << " (" << cell[4].asString() << " " << hex(cell[0].asUInt() % 0x4000) << ")";
        out << " r=" << cell[1].asUInt() << " w=" << cell[2].asUInt() << " x=" << cell[3].asUInt();
    }
    return out.str();
}

/// The watches of /profiler/memory/watches as lines: counts, the top callers and values
std::string DescribeMemoryWatches(const Json::Value& body)
{
    std::ostringstream out;
    const Json::Value& watches = body["watches"];
    if (watches.empty())
        return "no watches";
    auto hex = [](uint32_t value, int digits) {
        char text[16];
        std::snprintf(text, sizeof(text), "0x%0*X", digits, value);
        return std::string(text);
    };
    bool first = true;
    for (const Json::Value& watch : watches)
    {
        if (!first)
            out << "\n";
        first = false;
        out << watch["name"].asString() << ": ";
        if (watch["kind"].asString() == "port")
            out << "port " << hex(watch["port"].asUInt(), 4) << " mask " << hex(watch["mask"].asUInt(), 4);
        else
            out << "region " << hex(watch["start"].asUInt(), 4) << " +" << watch["length"].asUInt();
        out << " r=" << watch["reads"].asUInt() << " w=" << watch["writes"].asUInt();
        if (watch.isMember("executes"))
            out << " x=" << watch["executes"].asUInt();
        for (const char* key : {"callers", "values"})
        {
            const Json::Value& list = watch[key];
            if (list.empty())
                continue;
            out << "; " << key << ":";
            const Json::ArrayIndex shown = std::min<Json::ArrayIndex>(list.size(), 8);
            for (Json::ArrayIndex i = 0; i < shown; i++)
                out << " " << hex(list[i][0].asUInt(), std::string(key) == "callers" ? 4 : 2) << "x" << list[i][1].asUInt();
            if (shown < list.size())
                out << " ...";
        }
    }
    return out.str();
}

void RegisterAnalyzePerformanceImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    schema["properties"]["action"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* action : {"coverage_start", "coverage_stop", "coverage_read", "coverage_gaps", "coverage_clear", "coverage_export", "frame_cost",
                               "profile_start", "profile_stop", "profile_status", "profile_report", "porttrace", "gs_porttrace",
                               "vdac2_line_budget", "vdac2_line_budget_set", "profiler", "gs_trace", "aylog", "pchist",
                               "analyzers", "memory_counters", "memory_watch", "cpuprofile", "waits", "displaylog",
                               "section_timer"})
    {
        schema["properties"]["action"]["enum"].append(action);
    }
    schema["properties"]["action"]["description"] =
        "Analysis operation: executed-address coverage (coverage_export writes it as SkoolKit's code execution map for "
        "sna2ctl.py / sna2skool.py -m: one $HHHH line per executed instruction start), per-frame CPU cost, profiler sessions, a one-shot main-Z80 port I/O "
        "trace (on decoders with internal port codes - ZX-Evo decode arms - each event also carries code / code_name, "
        "and session.codes lists them), or gs_porttrace (General Sound coprocessor triage - CPU steps/interrupts/DAC "
        "fetches + event trace), or the TS-Conf VDAC2 card's FT812 line budget: vdac2_line_budget (the last finished "
        "frame's per-line cost against the line period; lines / in_flight add the per-line costs and the frame in "
        "flight, the latter on a paused machine) and vdac2_line_budget_set (margin = soft budget percent 0..50, "
        "measure_always = draw and measure every frame, also not shown). The metrics are part of the chip state: "
        "after a time_travel seek they are those of that moment. "
        "profiler drives one profiler or trace (profiler: opcode, memory, calltrace, porttrace, or all; op: start, stop, "
        "pause, resume, clear, status), gs_trace the General Sound port trace step by step (op: start, stop, pause, "
        "resume, clear, events), aylog the AY register log (op: start + capacity?, stop, clear, status, read + limit?), "
        "pchist the PC history (op: on, off, read + depth?), analyzers the analyzers (op: list, enable, disable, events, "
        "clear; name: trdos, editor-input, coverage, aylog, audiocapture). "
        "memory_counters reads the memory profiler's per-address read / write / execute counters (start it with "
        "profiler memory start): space cpu (the CPU's 64K view), phys (all physical pages; cells name their page), ram, "
        "or a page ram5 / rom2 / cache0; a window start + length (or end), or addresses \"0x5C00,0x8000-0x80FF\"; view top "
        "(heaviest first, default), sparse (touched cells in address order) or dense; kinds r / w / x mix the weight; "
        "min, limit. memory_watch counts a region of CPU addresses or a partially decoded port (mask 0x00FF = any port "
        "with that low byte, e.g. 0x1F Kempston, 0xFE keyboard), with callers (PCs) and values: op add (name + start + "
        "length, or name + port + mask?, callers?, values?), remove (name), clear, list (default). "
        "cpuprofile is the CPU time per routine, with no map or labels needed (routines found from CALL / RST / "
        "interrupt entries, named by labels, else sub_XXXX): op start (stack?, beam?, series? = the per-frame ring, "
        "paths? = self per call path, ring_kib?, stream? = a JSONL file, reset?), stop, reset, mark (name: a baseline; drop?), status, report "
        "(since? = a mark, top?, sort? self | inclusive | calls, callers?, beam?: self / inclusive T-states, permille, "
        "callers, JP entries / dispatches / abandoned frames said per routine), frames (last?, top?: the per-frame "
        "series), export (format kit | json | instructions (a table per instruction; on TS-Conf with the DRAM reads, writes and cache hits) | entries | sym | ann | folded | speedscope (flame graphs, paths=true), "
        "path?, since?). "
        "waits counts the CPU time spent polling a status until it changes, which frame_cost counts as work: FT812 "
        "registers over the VDAC2 SPI (REG_DLSWAP, REG_CMD_READ, ...), TS-Conf registers (DMA_STATUS #27AF), the "
        "VDAC4 ESP link's markers, ports you name: op start (max_gap? = CPU T-states between two reads of one loop, "
        "4096; sources? ft812,tsconf,vdac4_link,port,all; ports? \"0x27AF,0x00FE/0x00FF\"), stop, clear, status, report "
        "(top?: the statuses with most wait, their share of the time, the last frame, the longest wait, the PCs). "
        "While on, frame_cost adds last_frame.tstates_wait / tstates_work. "
        "displaylog logs the FT812's display list swaps on the TS-Conf VDAC2 / VDAC4 card: each REG_DLSWAP request "
        "(host or coprocessor CMD_SWAP, the Z80 PC of a host write) and each apply (FT812 frame and line, whether the "
        "words changed, how many FT812 frames the list before was shown, the request-to-apply clocks, a line swap "
        "inside the picture): op start (capacity? = events kept, 4096; hazards? = also RAM_G blocks the frame's drawing "
        "read and the host or the coprocessor wrote in the same frame, with the host writes' PC), stop, clear, status (totals, the hold "
        "histogram), report (last? = the newest events, 32), list (the shown list as the chip's drawing walks it, CALL / "
        "RETURN / JUMP and MACRO followed: each word's text and the state it leaves, a vertex's final position in "
        "1/16 px with its handle, cell and bitmap; which? shown | pending, max? steps (2048), vertices? = only the "
        "vertices; works with the log off; event? = the list a logged event left shown, frame? = the list shown in "
        "that FT812 frame (REG_FRAMES), from the lists the log keeps). "
        "section_timer times code sections between markers at full speed (exec taps, no stop per marker; "
        "interrupts accounted exactly, net = gross minus the interrupts inside). It needs the feature sectiontimer "
        "(emulator_control action feature, name sectiontimer, enabled true: starts the timer with the default "
        "opcode markers; off stops it and frees its memory). Opcode markers: the code itself marks a section with "
        "an LD r,r of one register, op1 = LD B,B (#40) start / LD C,C (#49) end, op2 = LD D,D (#52) / LD E,E "
        "(#5B) by default; not on Sprinter (its accelerator) or ZX Spectrum Next. op start (sections = NAME for the "
        "labels NAME and NAME.End, or name=ENTRY:EXIT[,EXIT]; name=ENTRY: = a period section (one loop turn); a trailing "
        "@T = the section's budget, default the frame; none = every label X with an X.End; spans_file = an "
        "Inspeccy span statistics file; opcodes false: "
        "no opcode markers; opcode_pairs [name=]START:END; break_if = [net:]NAME<op>T pauses at the exit of the "
        "pass that meets it in a run that honours breakpoints - resume, run_until with breakpoints true; "
        "run_frames skips them; extra?, recursive?, frame_t?, capacity? = passes kept, stack? = the top 8 stack "
        "words of each pass), then run the machine; op status (default: the table per section - count, min, "
        "median, p95, avg, max, net max, interrupted, max % of the budget, passes over it - the stop; offset / limit page the passes oldest first, limit at most 10000; "
        "a pass row is [name, frame, t, gross, net, interrupts, sp(, stack)]), stop (results stay), clear. Live "
        "edits of the marker pairs, also while it runs (the other sections' results stay): op markers (the pairs "
        "and the opcode markers' state), add (kind address | opcode, pair = name=ENTRY:EXIT[,EXIT] or "
        "[name=]START:END), update (name, pair), remove (name), opcodes (opcodes true | false).";
    schema["properties"]["profiler"]["type"] = "string";
    schema["properties"]["profiler"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* name : {"opcode", "memory", "calltrace", "porttrace", "all"})
        schema["properties"]["profiler"]["enum"].append(name);
    schema["properties"]["profiler"]["description"] = "profiler: which one (all: memory + calltrace + opcode together)";
    schema["properties"]["op"]["type"] = "string";
    schema["properties"]["op"]["description"] = "profiler / gs_trace / aylog / pchist / analyzers / cpuprofile: the operation";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] =
        "analyzers: the analyzer id (trdos, editor-input, coverage, aylog, audiocapture, profile); memory_watch: the "
        "watch's name; cpuprofile mark: the mark's name; section_timer update / remove: the pair's name";
    schema["properties"]["space"]["type"] = "string";
    schema["properties"]["space"]["description"] = "memory_counters: cpu (default), phys, ram, or a page ram5 / rom2 / cache0";
    schema["properties"]["length"]["type"] = "string";
    schema["properties"]["length"]["description"] = "memory_counters: window cells (default: to the space's end); memory_watch add: region bytes";
    schema["properties"]["addresses"]["type"] = "string";
    schema["properties"]["addresses"]["description"] = "memory_counters: exactly these cells, \"0x5C00,#5C08,0x8000-0x80FF\"";
    schema["properties"]["view"]["type"] = "string";
    schema["properties"]["view"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* view : {"top", "sparse", "dense"})
        schema["properties"]["view"]["enum"].append(view);
    schema["properties"]["view"]["description"] = "memory_counters: top (heaviest first, default), sparse or dense";
    schema["properties"]["kinds"]["type"] = "string";
    schema["properties"]["kinds"]["description"] = "memory_counters: the counters a cell's weight sums: r, w, x or a mix (default rwx)";
    schema["properties"]["min"]["type"] = "integer";
    schema["properties"]["min"]["description"] = "memory_counters top / sparse: cells whose weight is at least this (default 1)";
    schema["properties"]["port"]["type"] = "string";
    schema["properties"]["port"]["description"] = "memory_watch add: the port (0x1F, 0xFE, 0x7FFD)";
    schema["properties"]["mask"]["type"] = "string";
    schema["properties"]["mask"]["description"] = "memory_watch add: the port's address lines compared (default 0xFFFF; 0x00FF: the low byte)";
    schema["properties"]["callers"]["type"] = "boolean";
    schema["properties"]["callers"]["description"] =
        "memory_watch add: count the PC of every access; cpuprofile report: the callers of each routine (default true)";
    schema["properties"]["values"]["type"] = "boolean";
    schema["properties"]["values"]["description"] = "memory_watch add: count the values read and written";
    schema["properties"]["depth"]["type"] = "integer";
    schema["properties"]["depth"]["description"] = "pchist read: entries, newest first (default 64)";
    schema["properties"]["capacity"]["type"] = "integer";
    schema["properties"]["capacity"]["description"] =
        "aylog start: the ring's capacity in register writes; section_timer start: passes kept one by one (100000); "
        "displaylog start: events kept (4096)";
    for (const char* name : {"sections", "break_if", "extra"})
    {
        schema["properties"][name]["type"] = "array";
        schema["properties"][name]["items"]["type"] = "string";
    }
    schema["properties"]["sections"]["description"] =
        "section_timer start: NAME (labels NAME and NAME.End) or name=ENTRY:EXIT[,EXIT] (labels or #8000 / 0x8000 / "
        "32768); none = every label X that has an X.End";
    schema["properties"]["break_if"]["description"] =
        "section_timer start: [net:]NAME<op>T (op > < >= <= == !=): pause at the exit of the pass that meets it";
    schema["properties"]["extra"]["description"] = "section_timer start: taps with no action (addresses or labels)";
    schema["properties"]["recursive"]["type"] = "boolean";
    schema["properties"]["recursive"]["description"] =
        "section_timer start: an entry of an open section nests a pass (recursive code) instead of dropping the open one";
    schema["properties"]["frame_t"]["type"] = "integer";
    schema["properties"]["frame_t"]["description"] = "section_timer start: T-states a frame for the clock (0: the machine's)";
    schema["properties"]["offset"]["type"] = "integer";
    schema["properties"]["offset"]["description"] =
        "section_timer status: the first kept pass to list, oldest first (with limit, at most 10000 a call)";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["clear"]["type"] = "boolean";
    schema["properties"]["clear"]["default"] = true;
    schema["properties"]["clear"]["description"] = "Reset coverage data on coverage_start (default true)";
    schema["properties"]["max_ranges"]["type"] = "integer";
    schema["properties"]["max_ranges"]["description"] = "Maximum executed ranges for coverage_read (default 512, 0 = unlimited)";
    schema["properties"]["start"]["type"] = "string";
    schema["properties"]["start"]["description"] =
        "coverage_gaps / coverage_export window start — integer or \"0x…\" hex string (default 0x4000 for gaps, 0 for export)";
    schema["properties"]["end"]["type"] = "string";
    schema["properties"]["end"]["description"] = "coverage_gaps / coverage_export window end (default 0xFFFF)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* format : {"skoolkit-map", "kit", "json", "instructions", "entries", "sym", "ann", "folded", "speedscope"})
        schema["properties"]["format"]["enum"].append(format);
    schema["properties"]["format"]["description"] =
        "coverage_export: the file format (default skoolkit-map); cpuprofile export: kit (the L1 subset kit/fig_budget.py "
        "reads), json, instructions (a table per executed instruction, on TS-Conf with the DRAM reads / writes / cache "
        "hits), entries, sym, ann, or folded / speedscope (flame graphs of the call paths: start with paths=true)";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "coverage_export / cpuprofile export: the file to write (on the emulator's host); without it the content comes "
        "back in the answer";
    schema["properties"]["merge"]["type"] = "boolean";
    schema["properties"]["merge"]["description"] =
        "coverage_export: add the addresses of the map file already at path (several runs into one map)";
    schema["properties"]["max_gaps"]["type"] = "integer";
    schema["properties"]["max_gaps"]["description"] = "Maximum gap ranges for coverage_gaps (default 256)";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["default"] = 32;
    schema["properties"]["limit"]["description"] =
        "Entry cap for profile_report / porttrace reads; section_timer status: passes a page (1000, at most 10000)";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["default"] = 10;
    schema["properties"]["frames"]["description"] = "Emulated frames to run for porttrace (1-1000)";
    schema["properties"]["filter"]["description"] =
        "porttrace: which port accesses are recorded at all (set before the capture starts, so a long capture holds "
        "only what is studied). A preset name - all, ay-only, fdc-only, no-fdc, outs-only, ins-only, unmapped, no-fe, "
        "sound, paging - or {include: [rule...], exclude: [rule...]}; a rule is {port: '0xFFFD' (decoded), raw: "
        "'0x7FFD', code, device: 'AY_FFFD', direction: 'in'|'out', pc: ['8000', '9FFF'], unmapped: true}, every field "
        "given must match; an access is recorded when an include rule matches (or there is none) and no exclude rule "
        "does. Omitted: the filter in force stays";
    schema["properties"]["lines"]["type"] = "boolean";
    schema["properties"]["lines"]["description"] = "vdac2_line_budget: include the cost of every line (line_clocks)";
    schema["properties"]["in_flight"]["type"] = "boolean";
    schema["properties"]["in_flight"]["description"] =
        "vdac2_line_budget: include the frame in flight (lines passed so far; paused machine only)";
    schema["properties"]["margin"]["type"] = "integer";
    schema["properties"]["margin"]["minimum"] = 0;
    schema["properties"]["margin"]["maximum"] = 50;
    schema["properties"]["margin"]["description"] = "vdac2_line_budget_set: soft budget, percent below the line period";
    schema["properties"]["measure_always"]["type"] = "boolean";
    schema["properties"]["measure_always"]["description"] =
        "vdac2_line_budget_set: draw and measure every FT812 frame, also while the monitor shows the Evo or turbo skips";
    for (const char* name : {"stack", "beam", "series", "paths", "reset", "drop"})
        schema["properties"][name]["type"] = "boolean";
    schema["properties"]["paths"]["description"] =
        "cpuprofile start: self T-states per call path, for export format folded / speedscope (default false)";
    schema["properties"]["stack"]["description"] =
        "cpuprofile start: routines with self / inclusive time (default true); section_timer start: keep the top 8 "
        "stack words of each pass (default false)";
    schema["properties"]["opcodes"]["type"] = "boolean";
    schema["properties"]["opcodes"]["description"] =
        "section_timer start: false = no opcode markers (default on where the machine allows them); op opcodes: "
        "switch them on or off";
    schema["properties"]["spans_file"]["type"] = "string";
    schema["properties"]["spans_file"]["description"] =
        "section_timer start: an Inspeccy span statistics file ({version: 1, spans: [{name, start, end?, "
        "budget_cycles?}]}); its spans join sections";
    schema["properties"]["opcode_pairs"]["type"] = "array";
    schema["properties"]["opcode_pairs"]["items"]["type"] = "string";
    schema["properties"]["opcode_pairs"]["description"] =
        "section_timer start: opcode marker pairs [name=]START:END, START / END one of #40 #49 #52 #5B #64 #6D #7F "
        "(or b c d e h l a), each opcode once (default op1=#40:#49, op2=#52:#5B)";
    schema["properties"]["kind"]["type"] = "string";
    schema["properties"]["kind"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* kind : {"address", "opcode"})
        schema["properties"]["kind"]["enum"].append(kind);
    schema["properties"]["kind"]["description"] = "section_timer add: the pair's kind (default address)";
    schema["properties"]["pair"]["type"] = "string";
    schema["properties"]["pair"]["description"] =
        "section_timer add / update: name=ENTRY:EXIT[,EXIT] (kind address) or [name=]START:END (kind opcode)";
    schema["properties"]["beam"]["description"] = "cpuprofile start: self time per 1/64 of the frame; report: show it";
    schema["properties"]["series"]["description"] = "cpuprofile start: the per-frame series ring (default true)";
    schema["properties"]["reset"]["description"] = "cpuprofile start: a fresh window (default: go on with the last one)";
    schema["properties"]["drop"]["description"] = "cpuprofile mark: remove the mark name";
    for (const char* name : {"ring_kib", "top", "last"})
        schema["properties"][name]["type"] = "integer";
    schema["properties"]["ring_kib"]["description"] = "cpuprofile start: the series ring's size in KiB (default 4096)";
    schema["properties"]["top"]["description"] =
        "cpuprofile report: rows (default 24); frames: routines per frame (8); waits report: statuses (20)";
    schema["properties"]["last"]["description"] =
        "cpuprofile frames: the last N frames (default 50); displaylog report: the newest N events (32)";
    for (const char* name : {"since", "sort", "stream"})
        schema["properties"][name]["type"] = "string";
    schema["properties"]["since"]["description"] = "cpuprofile report / export: the time after this mark";
    schema["properties"]["sort"]["description"] = "cpuprofile report: self (default), inclusive or calls";
    schema["properties"]["stream"]["description"] = "cpuprofile start: a JSONL file the per-frame series is appended to";
    schema["properties"]["max_gap"]["type"] = "integer";
    schema["properties"]["max_gap"]["description"] =
        "waits start: CPU T-states between two reads of one poll loop (default 4096)";
    schema["properties"]["sources"]["type"] = "string";
    schema["properties"]["sources"]["description"] =
        "waits start: ft812, tsconf, vdac4_link, port, all, comma-separated (default ft812,tsconf,vdac4_link)";
    schema["properties"]["ports"]["type"] = "string";
    schema["properties"]["ports"]["description"] = "waits start: ports to count, port[/mask], e.g. \"0x00FE/0x00FF\"";
    schema["properties"]["which"]["type"] = "string";
    schema["properties"]["which"]["description"] = "displaylog list: shown (default) or pending";
    schema["properties"]["hazards"]["type"] = "boolean";
    schema["properties"]["hazards"]["description"] =
        "displaylog start: also the RAM_G hazards (each frame's drawing reads against the same frame's host / "
        "coprocessor writes, with the PC of the host writes; every frame drawn while on)";
    schema["properties"]["event"]["type"] = "integer";
    schema["properties"]["event"]["description"] = "displaylog list: the list this logged event left shown";
    schema["properties"]["frame"]["type"] = "integer";
    schema["properties"]["frame"]["description"] = "displaylog list: the list shown in this FT812 frame (REG_FRAMES)";
    schema["properties"]["max"]["type"] = "integer";
    schema["properties"]["max"]["description"] = "displaylog list: steps kept (2048)";
    schema["properties"]["vertices"]["type"] = "boolean";
    schema["properties"]["vertices"]["description"] = "displaylog list: only the vertices";
    schema["required"].append("action");

    registry.Register(
        "analyze_performance",
        "Performance and coverage analysis: executed-address coverage (start/stop/read/gaps/clear, export as a SkoolKit "
        "code execution map), frame cost (active vs "
        "halted t-states per frame), unified profiler control (opcode/memory/call-trace) with a combined report, and a "
        "one-shot port I/O trace over N frames.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn& progress) {
            std::string action = args["action"].asString();

            if (action == "coverage_start")
            {
                Json::Value body;
                if (args.isMember("clear"))
                {
                    body["clear"] = args["clear"].asBool();
                }
                ResolveAndForward(args, "POST", "/coverage/start", body.isNull() ? nullptr : &body, caller,
                                  "Coverage recording started", done);
                return;
            }
            if (action == "coverage_stop")
            {
                ResolveAndForward(args, "POST", "/coverage/stop", nullptr, caller, "Coverage recording stopped (data kept)", done);
                return;
            }
            if (action == "coverage_clear")
            {
                ResolveAndForward(args, "POST", "/coverage/clear", nullptr, caller, "Coverage data cleared", done);
                return;
            }
            if (action == "coverage_read")
            {
                std::string suffix = "/coverage";
                if (args.isMember("max_ranges"))
                {
                    suffix += "?max_ranges=" + std::to_string(args["max_ranges"].asUInt());
                }
                ResolveAndForward(args, "GET", suffix, nullptr, caller, "Coverage report", [done](ToolResult result) {
                    if (!result.isError && result.structured.isObject())
                        result.text += "\n" + CoverageText(result.structured);
                    done(std::move(result));
                });
                return;
            }
            if (action == "coverage_gaps")
            {
                std::string suffix = "/coverage/gaps";
                std::string query;
                if (args.isMember("start") && !AddressArg(args["start"]).empty())
                {
                    query += "start=" + AddressArg(args["start"]) + "&";
                }
                if (args.isMember("end") && !AddressArg(args["end"]).empty())
                {
                    query += "end=" + AddressArg(args["end"]) + "&";
                }
                if (args.isMember("max_gaps"))
                {
                    Json::Value maxGaps = NumericOrHex(args["max_gaps"]);
                    query += "max_gaps=" + std::to_string(maxGaps.isNull() ? 0u : maxGaps.asUInt()) + "&";
                }
                if (!query.empty())
                {
                    query.pop_back();  // trailing '&'
                    suffix += "?" + query;
                }
                ResolveAndForward(args, "GET", suffix, nullptr, caller, "Coverage gaps", AppendFields(done));
                return;
            }
            if (action == "coverage_export")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"format", "path"})
                    if (args.isMember(name))
                        body[name] = args[name].asString();
                for (const char* name : {"start", "end"})
                    if (args.isMember(name) && !AddressArg(args[name]).empty())
                        body[name] = AddressArg(args[name]);
                if (args.isMember("merge"))
                    body["merge"] = args["merge"].asBool();
                // An agent may see only the text: the message, then the map itself (or where it was written)
                ResolveAndForward(args, "POST", "/coverage/export", &body, caller, "Coverage map", [done](ToolResult result) {
                    if (!result.isError && result.structured.isObject())
                    {
                        const Json::Value& r = result.structured;
                        result.text = r.get("message", "Coverage map").asString() + " [" + r.get("start", "").asString() +
                                      "-" + r.get("end", "").asString() + ", format " + r.get("format", "").asString() + "]";
                        if (r.isMember("map"))
                            result.text += "\n" + r["map"].asString();
                    }
                    done(std::move(result));
                });
                return;
            }
            if (action == "frame_cost")
            {
                ResolveAndForward(args, "GET", "/frame_cost", nullptr, caller, "Frame cost", AppendFields(done));
                return;
            }
            if (action == "vdac2_line_budget" || action == "vdac2_line_budget_set")
            {
                std::string suffix = "/vdac2/metrics";
                auto body = std::make_shared<Json::Value>(Json::objectValue);
                const bool set = action == "vdac2_line_budget_set";
                if (set)
                {
                    if (!args.isMember("margin") && !args.isMember("measure_always"))
                    {
                        done(ToolResult::Error("vdac2_line_budget_set needs margin (0..50) and/or measure_always"));
                        return;
                    }
                    if (args.isMember("margin"))
                    {
                        if (!args["margin"].isUInt() || args["margin"].asUInt() > 50)
                        {
                            done(ToolResult::Error("margin is a percent from 0 to 50"));
                            return;
                        }
                        (*body)["margin"] = args["margin"].asUInt();
                    }
                    if (args.isMember("measure_always"))
                        (*body)["measure_always"] = args["measure_always"].asBool();
                }
                else
                {
                    std::string query;
                    if (args["lines"].asBool())
                        query += "lines=1&";
                    if (args["in_flight"].asBool())
                        query += "in_flight=1&";
                    if (!query.empty())
                    {
                        query.pop_back();
                        suffix += "?" + query;
                    }
                }
                TargetResolver::ResolveFromArgs(args, caller, [set, suffix, body, &caller, done](bool ok, const std::string& id) {
                    if (!ok)
                    {
                        done(ToolResult::Error(id));
                        return;
                    }
                    caller.Call(set ? "PUT" : "GET", Endpoint(id, suffix), set ? body.get() : nullptr,
                                [body, done](int status, Json::Value response) {
                                    if (status >= 200 && status < 300)
                                    {
                                        const std::string text = SummarizeLineBudget(response);
                                        done(ToolResult::Ok(text, std::move(response)));
                                        return;
                                    }
                                    const std::string details = DescribeErrorBody(response);
                                    done(ToolResult::Error("WebAPI returned HTTP " + std::to_string(status) +
                                                           (details.empty() ? "" : ": " + details)));
                                });
                });
                return;
            }
            if (action == "profile_start")
            {
                ResolveAndForward(args, "POST", "/profiler/start", nullptr, caller, "Profilers started", done);
                return;
            }
            if (action == "profile_stop")
            {
                ResolveAndForward(args, "POST", "/profiler/stop", nullptr, caller, "Profilers stopped", done);
                return;
            }
            if (action == "profile_status")
            {
                ResolveAndForward(args, "GET", "/profiler/status", nullptr, caller, "Profiler status", AppendFields(done));
                return;
            }

            if (action == "profile_report")
            {
                unsigned limit = args.isMember("limit") ? args["limit"].asUInt() : 32u;
                if (limit < 1) limit = 1;
                if (limit > 1024) limit = 1024;

                TargetResolver::ResolveFromArgs(
                    args, caller, [limit, &caller, done, progress](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string& id = idOrError;
                        std::string limitQuery = "?limit=" + std::to_string(limit);

                        std::vector<SeriesStep> steps;
                        auto fetch = [&caller, id](const std::string& suffix, const std::string& key) {
                            return [&caller, id, suffix, key](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, suffix), nullptr, [key, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200)
                                    {
                                        acc[key] = std::move(body);
                                    }
                                    next(true);
                                });
                            };
                        };
                        steps.push_back(fetch("/profiler/opcode/counters" + limitQuery, "opcode_counters"));
                        steps.push_back(fetch("/profiler/memory/status", "memory_status"));
                        steps.push_back(fetch("/profiler/calltrace/entries" + limitQuery, "calltrace"));
                        steps.push_back(fetch("/profiler/status", "status"));

                        RunSeries(ReportSeriesProgress(std::move(steps), progress,
                                                       {"opcode counters", "memory status", "calltrace entries", "profiler status"}),
                                  [id, done](Json::Value acc) {
                            std::ostringstream out;
                            out << "Performance report for " << id << ":";
                            out << "\n[opcode_counters] " << (acc.isMember("opcode_counters") ? "in the JSON (response_format \"json\")" : "unavailable");
                            out << "\n[memory_status] " << (acc.isMember("memory_status") ? "in the JSON (response_format \"json\")" : "unavailable");
                            out << "\n[calltrace] "
                                << (acc.isMember("calltrace") && acc["calltrace"].isObject() &&
                                            acc["calltrace"]["entries"].isArray()
                                        ? std::to_string(acc["calltrace"]["entries"].size()) + " entries"
                                        : std::string("unavailable"));
                            out << "\n[status] " << (acc.isMember("status") ? "in the JSON (response_format \"json\")" : "unavailable");
                            done(ToolResult::Ok(out.str(), std::move(acc)));
                        });
                    });
                return;
            }

            if (action == "porttrace")
            {
                unsigned frames = args.isMember("frames") ? args["frames"].asUInt() : 10u;
                if (frames < 1) frames = 1;
                if (frames > 1000) frames = 1000;
                unsigned limit = args.isMember("limit") ? args["limit"].asUInt() : 32u;
                if (limit < 1) limit = 1;
                if (limit > 1024) limit = 1024;

                // filter: a preset name, or the include / exclude rules of POST /profiler/porttrace/filter
                Json::Value filter;
                if (args.isMember("filter") && args["filter"].isString())
                    filter["preset"] = args["filter"];
                else if (args.isMember("filter") && args["filter"].isObject())
                    filter = args["filter"];
                else if (args.isMember("filter") && !args["filter"].isNull())
                {
                    done(ToolResult::Error("filter: a preset name or {include: [...], exclude: [...]}"));
                    return;
                }

                TargetResolver::ResolveFromArgs(
                    args, caller, [frames, limit, filter, &caller, done, progress](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string& id = idOrError;

                        // enable feature → start → run frames → stop → read events
                        std::vector<SeriesStep> steps;
                        steps.push_back([&caller, id](Json::Value&, std::function<void(bool)> next) {
                            // The porttrace endpoints 409 unless the feature is on — enable it
                            // (idempotent; the start step surfaces any real failure)
                            auto body = std::make_shared<Json::Value>();
                            (*body)["enabled"] = true;
                            caller.Call("PUT", Endpoint(id, "/feature/porttrace"), body.get(),
                                        [body, next](int, Json::Value) { next(true); });
                        });
                        steps.push_back([&caller, id, filter](Json::Value& acc, std::function<void(bool)> next) {
                            if (filter.isNull())
                            {
                                next(true);
                                return;
                            }
                            // Record-time: set before the start, a refused rule stops the action
                            auto body = std::make_shared<Json::Value>(filter);
                            caller.Call("POST", Endpoint(id, "/profiler/porttrace/filter"), body.get(),
                                        [body, &acc, next](int status, Json::Value answer) mutable {
                                            if (status < 200 || status >= 300)
                                            {
                                                acc["error"] = "Port trace filter refused (HTTP " +
                                                               std::to_string(status) + "): " + DescribeErrorBody(answer);
                                                next(false);
                                                return;
                                            }
                                            acc["filter"] = answer["filter"];
                                            next(true);
                                        });
                        });
                        steps.push_back([&caller, id](Json::Value& acc, std::function<void(bool)> next) {
                            caller.Call("POST", Endpoint(id, "/profiler/porttrace/start"), nullptr,
                                        [&acc, next](int status, Json::Value body) mutable {
                                            if (status < 200 || status >= 300)
                                            {
                                                acc["error"] = "Port trace start failed (HTTP " + std::to_string(status) +
                                                               "): " + DescribeErrorBody(body);
                                                next(false);
                                                return;
                                            }
                                            next(true);
                                        });
                        });
                        steps.push_back([&caller, id, frames](Json::Value& acc, std::function<void(bool)> next) {
                            RunFrames(caller, id, frames, [frames, &acc, next](bool ok, Json::Value) mutable {
                                acc["frames_run"] = frames;
                                if (!ok)
                                {
                                    acc["error"] = "Emulator did not run the requested frames";
                                }
                                next(ok);
                            });
                        });
                        steps.push_back([&caller, id](Json::Value&, std::function<void(bool)> next) {
                            caller.Call("POST", Endpoint(id, "/profiler/porttrace/stop"), nullptr,
                                        [next](int, Json::Value) { next(true); });
                        });
                        steps.push_back([&caller, id, limit](Json::Value& acc, std::function<void(bool)> next) {
                            caller.Call("GET", Endpoint(id, "/profiler/porttrace/events") + "?limit=" + std::to_string(limit),
                                        nullptr, [&acc, next](int status, Json::Value body) mutable {
                                            if (status == 200)
                                            {
                                                acc["events"] = std::move(body);
                                            }
                                            next(true);
                                        });
                        });

                        RunSeries(ReportSeriesProgress(std::move(steps), progress,
                                                       {"enable porttrace", "set filter", "start capture", "run frames",
                                                        "stop capture", "read events"}),
                                  [id, done](Json::Value acc) {
                            if (acc.isMember("error") && acc["error"].isString())
                            {
                                done(ToolResult::Error(acc["error"].asString()));
                                return;
                            }
                            unsigned eventCount = 0;
                            if (acc.isMember("events") && acc["events"].isObject() && acc["events"]["events"].isArray())
                            {
                                eventCount = static_cast<unsigned>(acc["events"]["events"].size());
                            }
                            std::ostringstream out;
                            out << "Port trace: " << eventCount << " event(s) over " << acc.get("frames_run", 0).asUInt()
                                << " frames [target " << id << "]";
                            if (acc.isMember("filter"))
                                out << "\nFilter: " << acc["filter"].asString();
                            // The events in the text too: an agent may see nothing else
                            if (eventCount != 0)
                            {
                                for (const Json::Value& e : acc["events"]["events"])
                                    out << "\n  frame " << e["frame"].asUInt() << " pc " << e["pc"].asString() << " "
                                        << e["direction"].asString() << " " << e["raw_port"].asString() << " = "
                                        << e["value"].asString() << " " << e["device"].asString();
                            }
                            done(ToolResult::Ok(out.str(), std::move(acc)));
                        });
                    });
                return;
            }

            if (action == "gs_porttrace")
            {
                // General Sound coprocessor triage: is the GS Z80 alive and
                // doing DAC pushes? Start capture -> run frames -> stop ->
                // read counters+events in one call (no feature flag needed,
                // the GS tracer is always instantiated when the card is fitted).
                unsigned frames = args.isMember("frames") ? args["frames"].asUInt() : 10u;
                if (frames < 1) frames = 1;
                if (frames > 1000) frames = 1000;
                unsigned limit = args.isMember("limit") ? args["limit"].asUInt() : 32u;
                if (limit < 1) limit = 1;
                if (limit > 1024) limit = 1024;

                TargetResolver::ResolveFromArgs(
                    args, caller, [frames, limit, &caller, done, progress](bool ok, const std::string& idOrError) {
                        if (!ok)
                        {
                            done(ToolResult::Error(idOrError));
                            return;
                        }
                        const std::string& id = idOrError;

                        std::vector<SeriesStep> steps;
                        steps.push_back([&caller, id](Json::Value& acc, std::function<void(bool)> next) {
                            auto body = std::make_shared<Json::Value>();
                            (*body)["action"] = "start";
                            caller.Call("POST", Endpoint(id, "/control/audio/gs/porttrace"), body.get(),
                                        [body, &acc, next](int status, Json::Value respBody) mutable {
                                            if (status < 200 || status >= 300)
                                            {
                                                acc["error"] = "GS port trace start failed (HTTP " + std::to_string(status) +
                                                               "): " + DescribeErrorBody(respBody);
                                                next(false);
                                                return;
                                            }
                                            next(true);
                                        });
                        });
                        steps.push_back([&caller, id, frames](Json::Value& acc, std::function<void(bool)> next) {
                            RunFrames(caller, id, frames, [frames, &acc, next](bool ok, Json::Value) mutable {
                                acc["frames_run"] = frames;
                                if (!ok)
                                {
                                    acc["error"] = "Emulator did not run the requested frames";
                                }
                                next(ok);
                            });
                        });
                        steps.push_back([&caller, id](Json::Value&, std::function<void(bool)> next) {
                            auto body = std::make_shared<Json::Value>();
                            (*body)["action"] = "stop";
                            caller.Call("POST", Endpoint(id, "/control/audio/gs/porttrace"), body.get(),
                                        [body, next](int, Json::Value) { next(true); });
                        });
                        steps.push_back([&caller, id, limit](Json::Value& acc, std::function<void(bool)> next) {
                            caller.Call("GET", Endpoint(id, "/state/audio/gs/porttrace") + "?events=" + std::to_string(limit),
                                        nullptr, [&acc, next](int status, Json::Value body) mutable {
                                            if (status == 200)
                                            {
                                                acc["gs"] = std::move(body);
                                            }
                                            else
                                            {
                                                acc["error"] = "GS state not available (HTTP " + std::to_string(status) +
                                                               "): " + DescribeErrorBody(body);
                                            }
                                            next(true);
                                        });
                        });

                        RunSeries(ReportSeriesProgress(std::move(steps), progress,
                                                       {"start capture", "run frames", "stop capture", "read counters+events"}),
                                  [id, done](Json::Value acc) {
                            if (acc.isMember("error") && acc["error"].isString())
                            {
                                done(ToolResult::Error(acc["error"].asString()));
                                return;
                            }
                            std::ostringstream out;
                            out << "GS port trace [target " << id << "]: ran " << acc.get("frames_run", 0).asUInt() << " frames";
                            if (acc.isMember("gs") && acc["gs"].isObject() && acc["gs"]["counters"].isObject())
                            {
                                const Json::Value& c = acc["gs"]["counters"];
                                out << " - cpuSteps=" << c.get("cpu_steps", 0).asUInt64()
                                    << " interrupts=" << c.get("interrupts_accepted", 0).asUInt64()
                                    << " intPeriods=" << c.get("interrupt_periods", 0).asUInt64()
                                    << " intCoalesced=" << c.get("interrupts_coalesced", 0).asUInt64()
                                    << " dacFetches=" << c.get("dac_fetches", 0).asUInt64();
                            }
                            done(ToolResult::Ok(out.str(), std::move(acc)));
                        });
                    });
                return;
            }

            if (action == "memory_counters")
            {
                auto text = [](const Json::Value& value) {
                    return value.isString() ? value.asString() : (value.isNull() ? std::string() : value.asString());
                };
                std::string view = args.get("view", "top").asString();
                if (view != "top" && view != "sparse" && view != "dense")
                {
                    done(ToolResult::Error("view: top, sparse or dense"));
                    return;
                }
                std::string query = "/profiler/memory/counters?space=" + UrlEncodeSegment(args.get("space", "cpu").asString()) +
                                    "&format=" + view;
                for (const char* key : {"start", "end", "length", "addresses", "kinds"})
                    if (args.isMember(key) && !text(args[key]).empty())
                        query += std::string("&") + key + "=" + UrlEncodeSegment(text(args[key]));
                if (args.isMember("min"))
                    query += "&min=" + std::to_string(args["min"].asUInt());
                const unsigned limit = args.isMember("limit") ? args["limit"].asUInt() : 32u;
                if (view != "dense")
                    query += "&limit=" + std::to_string(limit == 0 ? 1u : limit);
                ResolveAndForward(args, "GET", query, nullptr, caller, "Memory counters",
                                  [done](ToolResult result) {
                                      if (!result.isError)
                                          result.text += "\n" + DescribeMemoryCounters(result.structured);
                                      done(std::move(result));
                                  });
                return;
            }

            if (action == "memory_watch")
            {
                const std::string op = args.get("op", "list").asString();
                const std::string name = args.get("name", "").asString();
                auto describe = [done](ToolResult result) {
                    if (!result.isError)
                        result.text += "\n" + DescribeMemoryWatches(result.structured);
                    done(std::move(result));
                };
                if (op == "list")
                {
                    ResolveAndForward(args, "GET", "/profiler/memory/watches", nullptr, caller, "Memory watches", describe);
                    return;
                }
                if (op == "clear")
                {
                    ResolveAndForward(args, "DELETE", "/profiler/memory/watches", nullptr, caller, "Memory watches cleared", done);
                    return;
                }
                if (name.empty())
                {
                    done(ToolResult::Error("memory_watch " + op + " requires 'name'"));
                    return;
                }
                if (op == "remove")
                {
                    ResolveAndForward(args, "DELETE", "/profiler/memory/watches/" + UrlEncodeSegment(name), nullptr, caller,
                                      "Memory watch '" + name + "' removed", done);
                    return;
                }
                if (op != "add")
                {
                    done(ToolResult::Error("op: add, remove, clear or list"));
                    return;
                }
                Json::Value body(Json::objectValue);
                body["name"] = name;
                for (const char* key : {"start", "length", "port", "mask"})
                    if (args.isMember(key))
                        body[key] = args[key].isString() ? args[key] : Json::Value(std::to_string(args[key].asUInt()));
                for (const char* key : {"callers", "values"})
                    if (args.isMember(key))
                        body[key] = args[key].asBool();
                if (!body.isMember("start") && !body.isMember("port"))
                {
                    done(ToolResult::Error("memory_watch add needs start (+ length) for a region or port (+ mask)"));
                    return;
                }
                ResolveAndForward(args, "POST", "/profiler/memory/watches", &body, caller, "Memory watch '" + name + "' added",
                                  describe);
                return;
            }

            if (action == "cpuprofile")
            {
                // Every option goes through as given; the core checks them. series is the core's frames (frames is
                // the porttrace frame count here)
                const std::string op = args.get("op", "status").asString();
                Json::Value body(Json::objectValue);
                for (const char* name : {"stack", "beam", "paths", "ring_kib", "stream", "reset", "name", "drop", "since", "top",
                                         "sort", "callers", "last", "format", "path"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name];
                if (args.isMember("series") && !args["series"].isNull())
                    body["frames"] = args["series"];
                if (op.empty() || op.find_first_of("/?#") != std::string::npos)
                {
                    done(ToolResult::Error("cpuprofile op: start, stop, reset, mark, status, report, frames or export"));
                    return;
                }
                ResolveAndForward(args, "POST", "/cpuprofile/" + op, &body, caller, "CPU profile: " + op,
                                  [done](ToolResult result) {
                                      if (!result.isError && result.structured.isObject() &&
                                          result.structured.isMember("text"))
                                          result.text += "\n" + result.structured["text"].asString();
                                      done(std::move(result));
                                  });
                return;
            }

            if (action == "displaylog")
            {
                const std::string op = args.get("op", "status").asString();
                if (op != "start" && op != "stop" && op != "clear" && op != "status" && op != "report" && op != "list")
                {
                    done(ToolResult::Error("displaylog op: start, stop, clear, status, report or list"));
                    return;
                }
                Json::Value body(Json::objectValue);
                if (op == "start" && args.isMember("capacity") && !args["capacity"].isNull())
                    body["capacity"] = args["capacity"];
                if (op == "start" && args.isMember("hazards") && !args["hazards"].isNull())
                    body["hazards"] = args["hazards"];
                const bool get = op == "status" || op == "report" || op == "list";
                std::string path = "/displaylog/" + op;
                std::string query;
                auto add = [&](const char* name) {
                    if (!args.isMember(name) || args[name].isNull())
                        return;
                    const Json::Value& v = args[name];
                    query += (query.empty() ? "?" : "&") + std::string(name) + "=" +
                             (v.isBool() ? std::string(v.asBool() ? "true" : "false") : v.asString());
                };
                if (op == "report")
                    add("last");
                if (op == "list")
                {
                    add("which");
                    add("event");
                    add("frame");
                    add("max");
                    add("vertices");
                }
                path += query;
                ResolveAndForward(args, get ? "GET" : "POST", path, get ? nullptr : &body, caller,
                                  "Display log: " + op, [done](ToolResult result) {
                                      if (!result.isError && result.structured.isObject() &&
                                          result.structured.isMember("text"))
                                          result.text += "\n" + result.structured["text"].asString();
                                      done(std::move(result));
                                  });
                return;
            }

            if (action == "waits")
            {
                const std::string op = args.get("op", "status").asString();
                if (op != "start" && op != "stop" && op != "clear" && op != "status" && op != "report")
                {
                    done(ToolResult::Error("waits op: start, stop, clear, status or report"));
                    return;
                }
                Json::Value body(Json::objectValue);
                for (const char* name : {"max_gap", "sources", "ports", "top"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name];
                const bool get = op == "status" || op == "report";
                std::string path = "/waits/" + op;
                if (get && body.isMember("top"))
                    path += "?top=" + body["top"].asString();
                ResolveAndForward(args, get ? "GET" : "POST", path, get ? nullptr : &body, caller, "Waits: " + op,
                                  [done](ToolResult result) {
                                      if (!result.isError && result.structured.isObject() &&
                                          result.structured.isMember("text"))
                                          result.text += "\n" + result.structured["text"].asString();
                                      done(std::move(result));
                                  });
                return;
            }

            if (action == "section_timer")
            {
                const std::string op = args.get("op", "status").asString();
                auto withText = [done](ToolResult result) {
                    if (!result.isError && result.structured.isObject() && result.structured.isMember("text"))
                        result.text += "\n" + result.structured["text"].asString();
                    done(std::move(result));
                };
                if (op == "status")
                {
                    // The passes only when asked for (a limit or an offset): the table is what an agent reads
                    const bool passes = args.isMember("limit") || args.isMember("offset");
                    const std::string query = "?text=true&offset=" + std::to_string(args.get("offset", 0).asUInt()) +
                                              "&limit=" + std::to_string(passes ? args.get("limit", 1000).asUInt() : 0u);
                    ResolveAndForward(args, "GET", "/section-timer" + query, nullptr, caller, "Section timer", withText);
                    return;
                }
                if (op == "markers")
                {
                    ResolveAndForward(args, "GET", "/section-timer/markers", nullptr, caller, "Section timer markers",
                                      withText);
                    return;
                }
                if (op != "start" && op != "stop" && op != "clear" && op != "add" && op != "update" &&
                    op != "remove" && op != "opcodes")
                {
                    done(ToolResult::Error(
                        "section_timer op: start, stop, clear, status, markers, add, update, remove or opcodes"));
                    return;
                }
                Json::Value body(Json::objectValue);
                body["action"] = op;
                if (op == "start")
                {
                    for (const char* name : {"sections", "break_if", "extra", "recursive", "frame_t", "capacity",
                                             "stack", "opcodes", "opcode_pairs", "spans_file"})
                        if (args.isMember(name) && !args[name].isNull())
                            body[name] = args[name];
                }
                else if (op == "opcodes")
                {
                    if (!args["opcodes"].isBool())
                    {
                        done(ToolResult::Error("section_timer op opcodes needs opcodes: true | false"));
                        return;
                    }
                    body["enabled"] = args["opcodes"];
                }
                else
                {
                    for (const char* name : {"kind", "pair", "name"})
                        if (args.isMember(name) && !args[name].isNull())
                            body[name] = args[name];
                }
                ResolveAndForward(args, "POST", "/section-timer", &body, caller, "Section timer: " + op, withText);
                return;
            }

            if (action == "profiler" || action == "gs_trace" || action == "aylog" || action == "pchist" || action == "analyzers")
            {
                const std::string op = args.get("op", action == "analyzers" ? "list" : "status").asString();
                std::string method = "POST";
                std::string path;
                Json::Value body(Json::objectValue);
                bool hasBody = false;
                std::string text;
                if (action == "profiler")
                {
                    const std::string which = args.get("profiler", "all").asString();
                    if (which != "opcode" && which != "memory" && which != "calltrace" && which != "porttrace" && which != "all")
                    {
                        done(ToolResult::Error("profiler: opcode, memory, calltrace, porttrace or all"));
                        return;
                    }
                    if (op != "start" && op != "stop" && op != "pause" && op != "resume" && op != "clear" && op != "status")
                    {
                        done(ToolResult::Error("op: start, stop, pause, resume, clear or status"));
                        return;
                    }
                    path = (which == "all" ? std::string("/profiler/") : "/profiler/" + which + "/") + op;
                    if (op == "status")
                        method = "GET";
                    text = "Profiler " + which + ": " + op;
                }
                else if (action == "gs_trace")
                {
                    if (op == "events" || op == "status")
                    {
                        method = "GET";
                        path = "/state/audio/gs/porttrace?events=" + std::to_string(args.get("limit", 32).asUInt());
                    }
                    else if (op == "start" || op == "stop" || op == "pause" || op == "resume" || op == "clear")
                    {
                        path = "/control/audio/gs/porttrace";
                        body["action"] = op;
                        hasBody = true;
                    }
                    else
                    {
                        done(ToolResult::Error("op: start, stop, pause, resume, clear or events"));
                        return;
                    }
                    text = "GS port trace: " + op;
                }
                else if (action == "aylog")
                {
                    if (op == "status" || op == "read")
                    {
                        method = "GET";
                        path = "/ay/log?limit=" + std::to_string(op == "status" ? 0u : args.get("limit", 32).asUInt()) +
                               "&tail=true";
                    }
                    else if (op == "start" || op == "stop" || op == "clear")
                    {
                        path = "/ay/log";
                        body["action"] = op;
                        if (args.isMember("capacity"))
                            body["capacity"] = args["capacity"];
                        hasBody = true;
                    }
                    else
                    {
                        done(ToolResult::Error("op: start, stop, clear, status or read"));
                        return;
                    }
                    text = "AY log: " + op;
                }
                else if (action == "pchist")
                {
                    if (op == "read" || op == "status")
                    {
                        method = "GET";
                        path = "/debug/pchist?depth=" + std::to_string(args.get("depth", 64).asUInt());
                    }
                    else if (op == "on" || op == "off")
                    {
                        path = "/debug/pchist";
                        body["enabled"] = op == "on";
                        hasBody = true;
                    }
                    else
                    {
                        done(ToolResult::Error("op: on, off or read"));
                        return;
                    }
                    text = "PC history: " + op;
                }
                else
                {
                    const std::string name = args.get("name", "").asString();
                    if (op == "list")
                    {
                        method = "GET";
                        path = "/analyzers";
                    }
                    else if (name.empty())
                    {
                        done(ToolResult::Error("analyzers " + op + " requires 'name' (list shows them)"));
                        return;
                    }
                    else if (op == "enable" || op == "disable")
                    {
                        method = "PUT";
                        path = "/analyzer/" + name;
                        body["enabled"] = op == "enable";
                        hasBody = true;
                    }
                    else if (op == "events" || op == "clear")
                    {
                        method = op == "events" ? "GET" : "DELETE";
                        path = "/analyzer/" + name + "/events";
                    }
                    else
                    {
                        done(ToolResult::Error("op: list, enable, disable, events or clear"));
                        return;
                    }
                    text = "Analyzers: " + op + (name.empty() ? std::string() : " " + name);
                }
                ResolveAndForward(args, method, path, hasBody ? &body : nullptr, caller, text, done);
                return;
            }

            done(ToolResult::Error("Unknown action '" + action +
                                            "'. Valid: coverage_start, coverage_stop, coverage_read, coverage_gaps, coverage_clear, "
                                            "frame_cost, profile_start, profile_stop, profile_status, profile_report, porttrace, "
                                            "gs_porttrace, vdac2_line_budget, vdac2_line_budget_set, profiler, gs_trace, aylog, "
                                            "pchist, analyzers, memory_counters, memory_watch, cpuprofile, waits, displaylog, "
                                            "section_timer"));
        });
}

} // namespace

void RegisterAnalyzePerformance(ToolRegistry& registry)
{
    RegisterAnalyzePerformanceImpl(registry);
}

/// endregion </analyze_performance>

/// region <analysis>

void RegisterAnalysis(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    schema["properties"]["action"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* action : {"start", "stop", "status", "build", "cancel", "explain", "query", "export",
                               "gallery", "findings", "review", "experiment", "cover", "trace"})
        schema["properties"]["action"]["enum"].append(action);
    schema["properties"]["action"]["description"] =
        "start: switch on memory tracking with per-byte access facts and start a fresh session (level, mode; "
        "record=true also starts the recording build needs); stop: end it, the facts stay readable; status: what the "
        "session holds and the L1 build; build: replay the recording on a muted analysis instance into L1 (routines, "
        "call graph, loops, fields, data flow; waits up to 'wait' ms, default 20000, then answers the job state); "
        "cancel: stop a running build; explain: a routine's fact sheet (profile, loops, fields, callers, registers, a "
        "disassembly excerpt) when L1 has a routine at the address, otherwise what is known of one byte - how it was "
        "accessed (opcode or operand fetch, data or stack read / write, block instruction, written while code), the "
        "last instruction that read and wrote it, the frames, the values written, the counters and the labels; "
        "query: L2 regions (what the bytes are: code, text, records with fields, tables, variables, unused source, "
        "each with geometry, users, evidence and a confidence 0..1000) as a compact table; export: the L2 draft as a "
        "SkoolKit ctl (sna2skool.py -c) or a relocatable skool, the record fields / geometry JSON, the relocation "
        "layout, a symbol file or the region map; gallery: the graphics L2 found (fonts, sprites, tiles, screens and "
        "back buffers, level maps) with their geometry, or with an address the one there drawn as a PNG (an image "
        "block: check the width, height, frames and mask by eye); findings: the L3 register, every L2 claim, conflict, "
        "candidate bug, unnamed hot routine, unknown area, note and experiment with evidence and a status (observed, "
        "inferred, refuted, confirmed), ids F1.. in a fixed order (op add: a note of yours); review: the queue of "
        "findings that need a decision (op next, the default: the next item with a fact sheet under 1 KB; list; show "
        "id; resolve id with verdict ok / wrong / skip and a label, title or comment that go into the draft export, "
        "optionally with an experiment); experiment: poke bytes / set registers / press keys on a muted clone from "
        "the recording, run N frames, check memory, the screen, watched addresses or new code (the source machine is "
        "never touched; the result marks the finding observed or refuted); cover: flip branches the session took one "
        "way only by holding the byte they test or pressing the keys they read, and report the new code; trace: the "
        "CPU access trace of a window of the recording (from_frame / from_tinframe .. to_frame / to_tinframe, default "
        "one frame, at most 3000): every instruction with its registers and every fetch, read, write and port access "
        "with its T-state, and the start memory, written to path for scripts (routine animations, who drew a pixel)";
    schema["properties"]["level"]["type"] = "string";
    schema["properties"]["level"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["level"]["enum"].append("facts");
    schema["properties"]["level"]["enum"].append("counters");
    schema["properties"]["level"]["description"] = "start: facts (default) or counters only";
    schema["properties"]["mode"]["type"] = "string";
    schema["properties"]["mode"]["enum"] = Json::Value(Json::arrayValue);
    schema["properties"]["mode"]["enum"].append("z80");
    schema["properties"]["mode"]["enum"].append("physical");
    schema["properties"]["mode"]["description"] =
        "start: z80 (default, the 64K address space) or physical (per RAM / ROM page: banked code apart)";
    schema["properties"]["record"]["type"] = "boolean";
    schema["properties"]["record"]["description"] = "start: also start the TTD recording that build replays";
    schema["properties"]["frames"]["type"] = "integer";
    schema["properties"]["frames"]["description"] =
        "build: replay at most this many frames (default: the whole recording); cover: frames per attempt (default 50)";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] =
        "build: write the L1 JSON to this file; export: write the draft there; gallery: the PNG (none: the answer "
        "carries it)";
    schema["properties"]["kind"]["type"] = "string";
    schema["properties"]["kind"]["description"] =
        "query: all (default), conflicts, or a region kind (code, data, text, font, sprite, tile, screen, level_map, "
        "buffer, init_table, records, variable, pointer_table, handler_table, rng_state, music_data, packed, unused, "
        "untouched, ...); gallery: all, font, sprite, tile, screen or level_map; review resolve: what the draft makes "
        "of the finding's range (code, data, text, font, sprite, tile, screen, variable, pointer_table, "
        "handler_table, rng, music, packed, level_map, unused)";
    schema["properties"]["range"]["type"] = "string";
    schema["properties"]["range"]["description"] = "query: hex start-end, e.g. 8000-83FF (default the whole 64K)";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["description"] =
        "query, gallery, findings: the most rows (default 200); review: the queue's cap (default 40); cover: branches";
    schema["properties"]["offset"]["type"] = "integer";
    schema["properties"]["offset"]["description"] = "review list / next: items of the queue to skip (paging, default 0)";
    schema["properties"]["reason"]["type"] = "string";
    schema["properties"]["reason"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* reason : {"all", "bug", "conflict", "unnamed-hot", "low-confidence", "unknown", "entry", "name"})
        schema["properties"]["reason"]["enum"].append(reason);
    schema["properties"]["reason"]["description"] =
        "review list / next: only the items of this reason (default all; entry: entry candidates, name: naming "
        "batches)";
    schema["properties"]["scale"]["type"] = "integer";
    schema["properties"]["scale"]["description"] = "gallery: integer zoom of the PNG, 1..8 (default 2)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* format : {"ctl", "skool", "fields", "geometry", "layout", "symbols", "map", "table", "markdown",
                               "jsonl"})
        schema["properties"]["format"]["enum"].append(format);
    schema["properties"]["format"]["description"] =
        "export: the file to write (ctl ... map); findings: table (default), markdown (zx-reaper re/findings.md) or "
        "jsonl";
    schema["properties"]["ranges"]["type"] = "string";
    schema["properties"]["ranges"]["description"] =
        "export, review, cover: hex Z80 ranges, comma separated (default 4000-FFFF), e.g. 5900-59FF,8000-FFFF";
    schema["properties"]["width"]["type"] = "integer";
    schema["properties"]["width"]["description"] = "export: bytes per DEFB line (default 8)";
    schema["properties"]["async"]["type"] = "boolean";
    schema["properties"]["async"]["description"] =
        "build, trace, experiment, cover: run it as a job (default false): the answer is the job id at once, the jobs "
        "tool (action 'wait', job=<id>) waits for the result";
    schema["properties"]["wait"]["type"] = "integer";
    schema["properties"]["wait"]["description"] = "build: milliseconds to wait for the result (0..30000, default 20000)";
    schema["properties"]["from_frame"]["type"] = "integer";
    schema["properties"]["from_frame"]["description"] =
        "build: replay a window of the recording from this frame (a stage: an arrival's frame; the draft decodes from "
        "the memory at the window's start)";
    schema["properties"]["sessions"]["type"] = "array";
    schema["properties"]["sessions"]["items"]["type"] = "string";
    schema["properties"]["sessions"]["description"] =
        "build: one L1 over several recordings of the same program on this machine (levels, loads, scripts played "
        "in separate sessions), in order: 'current' (this instance's recording) and session files (time_travel "
        "dump). Counts add up, routines and byte uses are those of all; replay.sessions[] lists each session with "
        "its frame_base on the build's one frame axis, and every instruction row ends with [session, frames, "
        "first_frame, last_frame] per session it ran in. No window (frames, from_frame, to_frame); experiment and "
        "cover need a build of one session";
    schema["properties"]["ignore_readers"]["type"] = "string";
    schema["properties"]["ignore_readers"]["description"] =
        "build: Z80 ranges (hex, comma separated: 5B00-5BFF,FE00-FE7F) of code whose data reads are left out of the "
        "byte uses: a depacker reads the packed stream where the program later lies. Its writes and its own code "
        "are analyzed as ever";
    schema["properties"]["from_tinframe"]["type"] = "integer";
    schema["properties"]["from_tinframe"]["description"] = "build: the point inside from_frame in TTD time units, as time_travel's tinframe (an arrival's tinframe)";
    schema["properties"]["to_frame"]["type"] = "integer";
    schema["properties"]["to_frame"]["description"] =
        "build: the window ends before this frame (default: the end); trace: the frame the window ends in (default "
        "from_frame + 1)";
    schema["properties"]["to_tinframe"]["type"] = "integer";
    schema["properties"]["to_tinframe"]["description"] = "trace: the point inside to_frame the window ends before (TTD units)";
    schema["properties"]["max_cycles"]["type"] = "integer";
    schema["properties"]["max_cycles"]["description"] = "trace: the most bus cycles written (default 8000000)";
    schema["properties"]["kinds"]["type"] = "string";
    schema["properties"]["kinds"]["description"] =
        "trace: a filter - only these bus cycles are written, comma-separated: fetch, read, write, in, out, edit "
        "(\"in,out\" is a port trace with each access's frame, T and PC and no instruction stream); an instruction "
        "is then in the file only with a cycle of its own";
    schema["properties"]["pc"]["type"] = "string";
    schema["properties"]["pc"]["description"] =
        "trace: a filter - only instructions whose PC is in these ranges, \"8000-9FFF,C000-C0FF\" (hex, inclusive)";
    schema["properties"]["addresses"]["type"] = "string";
    schema["properties"]["addresses"]["description"] =
        "trace: a filter - only cycles whose address (a port for in / out) is in these ranges, \"4000-5AFF\"";
    schema["properties"]["what"]["type"] = "string";
    schema["properties"]["what"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* what : {"auto", "routine", "byte"})
        schema["properties"]["what"]["enum"].append(what);
    schema["properties"]["what"]["description"] =
        "explain: auto (default; the routine when L1 has one at the address), routine (L1 fact sheet) or byte (L0)";
    schema["properties"]["address"]["type"] = "string";  // an integer works too (AddressArg)
    schema["properties"]["address"]["description"] =
        "explain, gallery: $80BC, #80BC, 0x80BC, 80BCh, decimal or a label name (gallery: the region to draw)";
    schema["properties"]["page"]["type"] = "string";
    schema["properties"]["page"]["description"] =
        "explain: the page (absolute index, ram:N or rom:N); L0 in physical mode (default the page mapped at the "
        "address now), L1 picks the routine of that page";
    schema["properties"]["op"]["type"] = "string";
    schema["properties"]["op"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* op : {"list", "add", "next", "show", "resolve"})
        schema["properties"]["op"]["enum"].append(op);
    schema["properties"]["op"]["description"] =
        "findings: list (default) or add (a note: claim, range, status, evidence, by); review: next (default), list, "
        "show (id) or resolve (id + verdict / label / title / comment / kind / experiment; a naming batch: names)";
    schema["properties"]["id"]["type"] = "string";
    schema["properties"]["id"]["description"] = "review show / resolve: the finding (F12) or the naming batch (N3)";
    schema["properties"]["verdict"]["type"] = "string";
    schema["properties"]["verdict"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* verdict : {"ok", "wrong", "skip"})
        schema["properties"]["verdict"]["enum"].append(verdict);
    schema["properties"]["verdict"]["description"] =
        "review resolve: ok (the finding is confirmed), wrong (refuted) or skip (out of the queue, undecided)";
    schema["properties"]["label"]["type"] = "string";
    schema["properties"]["label"]["description"] = "review resolve: the routine's / entry's label in the draft (an identifier)";
    schema["properties"]["title"]["type"] = "string";
    schema["properties"]["title"]["description"] = "review resolve: the entry title in the draft; findings add: the note's title";
    schema["properties"]["comment"]["type"] = "string";
    schema["properties"]["comment"]["description"] = "review resolve: a comment the draft puts in the entry";
    schema["properties"]["by"]["type"] = "string";
    schema["properties"]["by"]["description"] = "findings add, review resolve: who decided (default agent)";
    schema["properties"]["status"]["type"] = "string";
    schema["properties"]["status"]["description"] =
        "findings: list only this status, or the status of a note added (observed, inferred, refuted, confirmed)";
    schema["properties"]["claim"]["type"] = "string";
    schema["properties"]["claim"]["description"] = "findings add: the note's sentence";
    schema["properties"]["evidence"]["type"] = "string";
    schema["properties"]["evidence"]["description"] = "findings add: evidence, ';' separated";
    for (const char* name : {"spec", "experiment", "names"})
        for (const char* type : {"object", "array", "string"})
            schema["properties"][name]["type"].append(type);
    schema["properties"]["spec"]["description"] =
        "experiment: one spec or an array of them (or their JSON text): {\"poke\": {\"$8100\": 5}, \"regs\": "
        "{\"a\": 1}, \"input\": [{\"frame\": 0, \"key\": \"q\"}], \"from\": \"start\" | \"end\" | "
        "\"frame:N\", \"frames\": 50, \"watch\": [{\"pc\": \"$8130\", \"as\": \"rare\"}, {\"write\": "
        "\"$8101\"}], \"expect\": {\"rare\": \"reached\", \"mem:$8101\": \"$AA\", \"screen\": "
        "\"changed\", \"new_code\": \">0\"}, \"finding\": \"F12\", \"keep_branch\": true | \"name\"}; "
        "keep_branch replays that experiment in this instance's TTD session as a branch (created by analyzer)";
    schema["properties"]["experiment"]["description"] =
        "review resolve: an experiment spec (as for spec) whose result marks the finding";
    schema["properties"]["names"]["description"] =
        "review resolve of a naming batch (N3): {\"$9000\": \"PlayerY\", \"$9A10\": {\"label\": \"MovePlayer\", "
        "\"title\": \"Move the player\"}} or [{\"at\": \"$9000\", \"label\": ..., \"title\": ...}] (or its JSON "
        "text); the batch's subjects left out are skipped";
    schema["properties"]["finding"]["type"] = "string";
    schema["properties"]["finding"]["description"] = "experiment: the finding the result marks (none: a new experiment finding)";
    schema["properties"]["parallel"]["type"] = "integer";
    schema["properties"]["parallel"]["description"] = "experiment, cover: clones run at once (1..8, default by the cores)";
    schema["properties"]["keep_branches"]["type"] = "string";
    schema["properties"]["keep_branches"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* mode : {"asked", "observed", "all"})
        schema["properties"]["keep_branches"]["enum"].append(mode);
    schema["properties"]["keep_branches"]["description"] =
        "experiment: which experiments replay as TTD branches of this instance's session (asked: only specs with "
        "keep_branch, the default; observed: and every observed one; all); the source stays paused where it stood";
    schema["properties"]["run"]["type"] = "string";
    schema["properties"]["run"]["description"] =
        "experiment: the run id the kept branches share (default experiment-<n>); time_travel branch_prune by it "
        "removes them";
    schema["properties"]["budget"]["type"] = "integer";
    schema["properties"]["budget"]["description"] = "cover: experiments in all (default 64)";
    schema["properties"]["per_branch"]["type"] = "integer";
    schema["properties"]["per_branch"]["description"] = "cover: attempts per branch (default 8)";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["required"].append("action");

    registry.Register(
        "analysis",
        "Program analysis from what the emulated CPU does: per-byte access facts (code vs operand vs data vs stack, "
        "who reads and writes a byte, which values, when, self-modified code) and L1 code behaviour built from a "
        "recording (routines with their data ranges, ports, time share and registers; call graph; loops; record "
        "fields); L2 structure from L1 (regions with kinds, fields and confidence) to query and export as a SkoolKit "
        "draft, see the graphics it found (gallery); start (record=true for L1), run the program, build, then explain "
        "addresses, query regions, export the draft; status shows what was recorded. L3 review: findings (the "
        "register), review (the queue of decisions; resolve writes into the draft), experiment (poke / keys / regs "
        "on a muted clone, then checks), cover (flip one-sided branches).",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            const std::string action = args["action"].asString();
            // The core answer's text is the readable answer; the target goes in front
            auto withText = [done](ToolResult result) {
                if (!result.isError && result.structured.isObject() && result.structured.isMember("text") &&
                    result.text.find(result.structured["text"].asString()) == std::string::npos)
                    result.text = result.text + "\n" + result.structured["text"].asString();
                done(std::move(result));
            };
            if (args.isMember("async") && !args["async"].isBool())
            {
                done(ToolResult::Error("'async' must be true or false"));
                return;
            }
            if (args["async"].asBool() && action != "build" && action != "trace" && action != "experiment" &&
                action != "cover")
            {
                done(ToolResult::Error("'async' is for build, trace, experiment and cover"));
                return;
            }
            if (action == "start")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"level", "mode"})
                    if (args.isMember(name))
                        body[name] = args[name].asString();
                if (args.isMember("record"))
                    body["record"] = args["record"];
                ResolveAndForward(args, "POST", "/analysis/start", &body, caller, "Analysis started", withText);
                return;
            }
            if (action == "build")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"frames", "wait", "from_frame", "from_tinframe", "to_frame", "async"})
                    if (args.isMember(name))
                        body[name] = args[name];  // a number or its text: the core checks it
                if (!args.isMember("wait") && !args["async"].asBool())
                    body["wait"] = 20000;
                if (args.isMember("path"))
                    body["path"] = args["path"].asString();
                for (const char* name : {"sessions", "ignore_readers"})
                    if (args.isMember(name))
                        body[name] = args[name];  // sessions: an array of names or their comma-separated text
                ResolveAndForward(args, "POST", "/analysis/build", &body, caller, "Analysis build", withText);
                return;
            }
            if (action == "cancel")
            {
                ResolveAndForward(args, "POST", "/analysis/cancel", nullptr, caller, "Analysis build cancelled", withText);
                return;
            }
            if (action == "stop")
            {
                ResolveAndForward(args, "POST", "/analysis/stop", nullptr, caller, "Analysis stopped", withText);
                return;
            }
            if (action == "status")
            {
                ResolveAndForward(args, "GET", "/analysis/status", nullptr, caller, "Analysis status", withText);
                return;
            }
            if (action == "explain")
            {
                if (!args.isMember("address") || AddressArg(args["address"]).empty())
                {
                    done(ToolResult::Error("explain needs address ($80BC, 0x80BC, decimal or a label)"));
                    return;
                }
                std::string suffix = "/analysis/explain?address=" + UrlEncodeSegment(AddressArg(args["address"]));
                if (args.isMember("page") && !AddressArg(args["page"]).empty())
                    suffix += "&page=" + UrlEncodeSegment(AddressArg(args["page"]));
                if (args.isMember("what") && !args["what"].asString().empty())
                    suffix += "&what=" + UrlEncodeSegment(args["what"].asString());
                ResolveAndForward(args, "GET", suffix, nullptr, caller, "Analysis explain", withText);
                return;
            }
            if (action == "query")
            {
                std::string suffix = "/analysis/query";
                char sep = '?';
                for (const char* name : {"kind", "range", "limit"})
                    if (args.isMember(name) && !AddressArg(args[name]).empty())
                    {
                        suffix += sep + std::string(name) + "=" + UrlEncodeSegment(AddressArg(args[name]));
                        sep = '&';
                    }
                ResolveAndForward(args, "GET", suffix, nullptr, caller, "Analysis query", withText);
                return;
            }
            if (action == "export")
            {
                if (!args.isMember("format") || args["format"].asString().empty())
                {
                    done(ToolResult::Error("export needs format (ctl, skool, fields, geometry, layout, symbols, map)"));
                    return;
                }
                Json::Value body(Json::objectValue);
                for (const char* name : {"format", "path", "ranges"})
                    if (args.isMember(name))
                        body[name] = args[name].asString();
                if (args.isMember("width"))
                    body["width"] = args["width"];
                ResolveAndForward(args, "POST", "/analysis/export", &body, caller, "Analysis export", withText);
                return;
            }
            if (action == "gallery")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"kind", "path"})
                    if (args.isMember(name))
                        body[name] = args[name].asString();
                if (args.isMember("address") && !AddressArg(args["address"]).empty())
                    body["address"] = AddressArg(args["address"]);
                for (const char* name : {"scale", "limit"})
                    if (args.isMember(name))
                        body[name] = args[name];
                // The PNG goes out as an image content block (the model sees it); structuredContent keeps the rest
                auto withImage = [withText](ToolResult result) {
                    if (!result.isError && result.structured.isObject() && !result.structured["png"].asString().empty())
                    {
                        result.imageData = result.structured["png"].asString();
                        result.imageMimeType = "image/png";
                        result.structured["png"] = "[base64 picture: see the image content block]";
                    }
                    withText(std::move(result));
                };
                ResolveAndForward(args, "POST", "/analysis/gallery", &body, caller, "Analysis gallery", withImage);
                return;
            }
            if (action == "trace")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"path", "from_frame", "from_tinframe", "to_frame", "to_tinframe", "max_cycles",
                                         "kinds", "pc", "addresses", "async"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name];
                ResolveAndForward(args, "POST", "/analysis/trace", &body, caller, "Analysis access trace", withText);
                return;
            }
            if (action == "findings" || action == "review" || action == "experiment" || action == "cover")
            {
                // Every option goes through as given (numbers, strings, booleans; spec / experiment / names objects or
                // arrays):
                // the core checks them
                static const std::map<std::string, std::vector<const char*>> kOptions = {
                    {"findings", {"op", "kind", "status", "range", "limit", "format", "path", "claim", "evidence", "by",
                                  "title"}},
                    {"review", {"op", "id", "verdict", "label", "title", "comment", "kind", "names", "by", "experiment",
                                "ranges", "reason", "offset", "limit"}},
                    {"experiment", {"spec", "path", "parallel", "finding", "keep_branches", "run", "async"}},
                    {"cover", {"budget", "per_branch", "frames", "parallel", "limit", "ranges", "async"}},
                };
                Json::Value body(Json::objectValue);
                for (const char* name : kOptions.at(action))
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name];
                if (action == "experiment" && !body.isMember("spec") && !body.isMember("path"))
                {
                    done(ToolResult::Error("experiment needs spec (an object, an array or their JSON text) or path"));
                    return;
                }
                static const std::map<std::string, std::string> kTitles = {
                    {"findings", "Analysis findings"}, {"review", "Analysis review"},
                    {"experiment", "Analysis experiment"}, {"cover", "Analysis coverage"}};
                ResolveAndForward(args, "POST", "/analysis/" + action, &body, caller, kTitles.at(action), withText);
                return;
            }
            done(ToolResult::Error("unknown action '" + action +
                                   "': start, stop, status, build, cancel, explain, query, export, gallery, findings, "
                                   "review, experiment, cover or trace"));
        });
}

/// endregion </analysis>

} // namespace mcp
