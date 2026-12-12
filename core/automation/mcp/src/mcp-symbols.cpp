// MCP smart tool: manage_symbols
//
// Actions and their WebAPI mappings:
//   load_labels  → POST /symbols/load {path}
//   list         → GET  /labels
//   resolve      → GET  /labels/resolve?name= | address=
//   load_listing → POST /listing/load {path, clear?}   (.lst or .sld; the other file of the build beside it too)
//   listing_status → GET /listing/status
//   source_at    → GET  /listing/source_at?address=&context=
//   step_line    → POST /listing/step_line {max_tstates?}
//   run_to_line  → POST /listing/run_to_line {line, max_tstates?}
//   formats      → GET  /symbols/formats
//   detect       → GET  /symbols/detect?path=
//   sets         → GET  /symbols/sets
//   set_enable   → PUT  /symbols/sets {id, enabled?, priority?}
//   drop         → DELETE /symbols/sets?id=
//   import       → POST /symbols/import {path | data + name, format?, set?, space?, base?, policy?}
//   export       → POST /symbols/export {path, format?, sets?, pages?}
//   scan         → GET  /symbols/scan
//   import_live  → POST /symbols/import/live {scanner?, page?, offset?, set?, policy?}
//   import_source → POST /symbols/import/source {path, main?, set?, policy?, generated?}
//
// cpu (gs / ms): the sound card CPU's own labels and sets (?cpu= / body cpu) for the label and set actions; the
// listing actions, scan and import_live are the main CPU's.
//
// Drogon-free; all calls go through the loopback IApiCaller.

#include "mcp-symbols.h"

#include "mcp-tool-utils.h"

namespace mcp
{

/// region <manage_symbols>

namespace
{
/// "game.asm:102 0x8092 ld a,(paddle_x)": a listing line as the text answers show it
std::string ListingLineText(const Json::Value& line)
{
    std::string text = line["file"].isString() ? line["file"].asString() + ":" : "line ";
    text += std::to_string(line["line"].asInt());
    if (line["column"].isInt())
        text += ":" + std::to_string(line["column"].asInt());
    if (line["has_code"].asBool())
        text += " " + Hex16(line["address"].asUInt());
    if (line["page"].isInt())
        text += " page " + std::to_string(line["page"].asInt());
    text += "  " + line["source"].asString();
    if (line["macro_file"].isString())
        text += "  (macro " + line["macro_file"].asString() + ":" + std::to_string(line["macro_line"].asUInt()) + ")";
    if (line["stale"].asBool())
        text += "  [STALE: memory differs from the build; reassemble or reload]";
    return text;
}

/// "bytes vs memory: 120 match, 2 differ (stale code), 0 unmapped" from a listing load / status body
std::string ByteCheckText(const Json::Value& r)
{
    const Json::Value& check = r["check"];
    if (!check.isObject())
        return "";
    std::string text = "bytes vs memory: " + std::to_string(check["matching"].asUInt()) + " match";
    if (check["differing"].asUInt() > 0)
        text += ", " + std::to_string(check["differing"].asUInt()) + " differ (stale: the code in memory is not this build)";
    if (check["unmapped"].asUInt() > 0)
        text += ", " + std::to_string(check["unmapped"].asUInt()) + " in pages the machine lacks";
    if (check["unchecked"].asUInt() > 0)
        text += ", " + std::to_string(check["unchecked"].asUInt()) + " unchecked (no bytes: an SLD without its listing)";
    return text;
}


/// The manage_symbols actions: the schema enum and the unknown-action answer read this one list
const std::vector<std::string>& ManageSymbolsActions()
{
    static const std::vector<std::string> actions = {"load_labels", "list", "resolve", "load_listing", "listing_status", "source_at", "step_line", "run_to_line", "formats",
                               "detect", "sets", "set_enable", "drop", "import", "export", "scan", "import_live",
                               "import_source"};
    return actions;
}

void RegisterManageSymbolsImpl(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["action"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["action"], ManageSymbolsActions());
    schema["properties"]["action"]["description"] =
        "Symbol/source operation. Labels come from symbol files in any format (formats lists them), or from an assembler "
        "source assembled on the host (import_source); source-level debug info from sjasmplus: load_listing a .lst or "
        ".sld (the other file of the build beside it is read too: SLD gives pages, columns and macro origin, the listing "
        "the bytes), then source_at / step_line / run_to_line by the page mapped at the address; lines whose bytes in "
        "memory are not the build's are marked STALE, listing_status counts them. import / export / sets / set_enable / drop work on the symbol sets: user (labels set by "
        "hand, wins), one per loaded file (a later load wins), named sets.";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["path"]["type"] = "string";
    schema["properties"]["path"]["description"] = "File path for load_labels / load_listing / detect / import / export";
    schema["properties"]["data"]["type"] = "string";
    schema["properties"]["data"]["description"] = "import: the symbol file itself as base64 instead of a path (a client on another host)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["description"] = "import / export: a symbol format id (formats); default: by the extension, else detected";
    schema["properties"]["set"]["type"] = "string";
    schema["properties"]["set"]["description"] = "import: merge into this set (made when missing) instead of the file's own set";
    schema["properties"]["space"]["type"] = "string";
    schema["properties"]["space"]["description"] = "import: records without a page go here; export: only symbols of this space (cpu:main, rom0, ram3, cache0, const, port)";
    schema["properties"]["base"]["type"] = "string";
    schema["properties"]["base"]["description"] = "import: added to every offset (decimal, 0x, #, $)";
    schema["properties"]["policy"]["type"] = "string";
    schema["properties"]["policy"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* policy : {"both", "keep", "replace", "fail"})
        schema["properties"]["policy"]["enum"].append(policy);
    schema["properties"]["policy"]["description"] = "import into a set: both (second name = alias, default), keep, replace, fail";
    schema["properties"]["sets"]["type"] = "array";
    schema["properties"]["sets"]["items"]["type"] = "string";
    schema["properties"]["sets"]["description"] = "export: only these set ids (default: every enabled set)";
    schema["properties"]["from"]["type"] = "string";
    schema["properties"]["from"]["description"] = "list / export: only CPU addresses from this one (decimal, 0x, #, $)";
    schema["properties"]["to"]["type"] = "string";
    schema["properties"]["to"]["description"] = "list / export: only CPU addresses up to this one";
    schema["properties"]["limit"]["type"] = "integer";
    schema["properties"]["limit"]["default"] = 100;
    schema["properties"]["limit"]["description"] = "list: labels written in the text (1..2000; response_format json gives every match)";
    schema["properties"]["kinds"]["type"] = "string";
    schema["properties"]["kinds"]["description"] = "export: only these kinds, a comma list (code, data, const, entry ... or a file's own type word)";
    schema["properties"]["pages"]["type"] = "string";
    schema["properties"]["pages"]["description"] = "export: page symbols in a format without pages: fold (default), comment, drop";
    schema["properties"]["scanner"]["type"] = "string";
    schema["properties"]["scanner"]["description"] = "import_live: alasm-table or xas-table (default: the best candidate of scan)";
    schema["properties"]["page"]["type"] = "integer";
    schema["properties"]["page"]["description"] = "import_live: the RAM page of the table (scan lists them)";
    schema["properties"]["offset"]["type"] = "integer";
    schema["properties"]["offset"]["description"] = "import_live: the table's first byte in the page";
    schema["properties"]["main"]["type"] = "string";
    schema["properties"]["main"]["description"] = "import_source: the main source of an image (default: the only one, or NAME of disk:A/NAME.T)";
    schema["properties"]["generated"]["type"] = "boolean";
    schema["properties"]["generated"]["description"] = "import_source: also the labels the conversion adds";
    schema["properties"]["id"]["type"] = "string";
    schema["properties"]["id"]["description"] = "set_enable / drop: the set id (sets lists them)";
    schema["properties"]["enabled"]["type"] = "boolean";
    schema["properties"]["enabled"]["description"] = "set_enable: show the set's labels";
    schema["properties"]["priority"]["type"] = "integer";
    schema["properties"]["priority"]["description"] = "set_enable: higher wins (user 1000000, files 100 and up)";
    schema["properties"]["name"]["type"] = "string";
    schema["properties"]["name"]["description"] =
        "resolve: the label name (exactly one of name/address); export: a name pattern (* any run, ? one character); import with "
        "data: the file's name";
    schema["properties"]["address"]["type"] = "string";
    schema["properties"]["address"]["description"] = "Address for resolve / source_at — integer or \"0x…\" hex string";
    schema["properties"]["cpu"]["type"] = "string";
    schema["properties"]["cpu"]["enum"] = Json::Value(Json::arrayValue);
    for (const char* cpu : {"main", "gs", "ms"})
        schema["properties"]["cpu"]["enum"].append(cpu);
    schema["properties"]["cpu"]["description"] =
        "gs / ms: the sound card CPU's own labels (its firmware's symbols load by themselves) for load_labels, list, resolve, "
        "sets, set_enable, drop, import, export, import_source; default main";
    schema["properties"]["clear"]["type"] = "boolean";
    schema["properties"]["clear"]["default"] = false;
    schema["properties"]["clear"]["description"] = "Replace a previously loaded listing instead of merging";
    schema["properties"]["context"]["type"] = "integer";
    schema["properties"]["context"]["description"] = "Surrounding source lines for source_at (default 3)";
    schema["properties"]["line"]["type"] = "integer";
    schema["properties"]["line"]["description"] = "Listing line number for run_to_line";
    schema["properties"]["max_tstates"]["type"] = "integer";
    schema["properties"]["max_tstates"]["description"] = "T-state budget for step_line (~2 s default) / run_to_line (~10 s default)";
    schema["required"].append("action");

    registry.Register(
        "manage_symbols",
        "Symbols and source-level debugging: load symbol files (.sld/.lbl) or sjasmplus .lst listings, list and resolve "
        "labels (name↔address), map an address to its source line, step to the next source line, or run until a source line.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn&) {
            std::string action = args["action"].asString();
            // cpu: a card CPU's labels and sets; the actions that read the main CPU's listing or RAM refuse it
            const std::string cpu = args.isMember("cpu") && args["cpu"].isString() ? args["cpu"].asString() : "";
            const bool cardCpu = !cpu.empty() && cpu != "main";
            for (const char* mainOnly : {"load_listing", "listing_status", "source_at", "step_line", "run_to_line", "scan", "import_live"})
                if (cardCpu && action == mainOnly)
                {
                    done(ToolResult::Error(action + " is the main CPU's; cpu '" + cpu + "' takes the label and set actions"));
                    return;
                }
            const auto withCpu = [&](std::string query) {
                return cardCpu ? query + (query.find('?') == std::string::npos ? "?" : "&") + "cpu=" + UrlEncodeSegment(cpu) : query;
            };
            const auto bodyCpu = [&](Json::Value& body) {
                if (cardCpu)
                    body["cpu"] = cpu;
            };

            if (action == "load_labels")
            {
                if (!args.isMember("path") || args["path"].asString().empty())
                {
                    done(ToolResult::Error("load_labels requires 'path'"));
                    return;
                }
                Json::Value body;
                body["path"] = args["path"].asString();
                bodyCpu(body);
                ResolveAndForward(args, "POST", "/symbols/load", &body, caller, "Symbols loaded", done);
                return;
            }

            if (action == "list")
            {
                // Filters: from / to by the WebAPI, name (a case-insensitive substring) here. The text lists the first
                // `limit` labels one per line; the full ROM set is ~2400 labels, 330 KB of JSON
                std::string query;
                for (const char* bound : {"from", "to"})
                {
                    if (!args.isMember(bound))
                        continue;
                    const Json::Value number = NumericOrHex(args[bound]);
                    if (!number.isIntegral() || number.asLargestInt() < 0 || number.asLargestInt() > 0xFFFF)
                    {
                        done(ToolResult::Error(std::string("list: '") + bound + "' is a CPU address 0..0xFFFF (decimal, 0x, $)"));
                        return;
                    }
                    query += std::string(query.empty() ? "?" : "&") + bound + "=" + std::to_string(number.asUInt());
                }
                std::string name = args.isMember("name") && args["name"].isString() ? args["name"].asString() : "";
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
                const unsigned limit = args.isMember("limit") && args["limit"].isIntegral()
                                           ? std::clamp(args["limit"].asUInt(), 1u, 2000u) : 100u;
                ResolveAndForward(args, "GET", withCpu("/labels" + query), nullptr, caller, "Labels", [name, limit, done](ToolResult result) {
                    if (result.isError)
                    {
                        done(std::move(result));
                        return;
                    }
                    Json::Value& labels = result.structured["labels"];
                    if (!name.empty() && labels.isArray())
                    {
                        Json::Value kept(Json::arrayValue);
                        for (const Json::Value& label : labels)
                        {
                            std::string lower = label["name"].asString();
                            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
                            if (lower.find(name) != std::string::npos)
                                kept.append(label);
                        }
                        labels = std::move(kept);
                        result.structured["count"] = labels.size();
                    }
                    std::ostringstream out;
                    out << result.text << ": " << labels.size() << " of " << result.structured["total"].asUInt();
                    Json::ArrayIndex shown = 0;
                    for (const Json::Value& label : labels)
                    {
                        if (shown++ == limit)
                            break;
                        out << "\n" << Hex16(label["address"].asUInt()) << " " << label["name"].asString();
                        if (label.isMember("bank"))
                            out << " " << label["bankType"].asString() << label["bank"].asUInt();
                        if (label["type"].isString())
                            out << " " << label["type"].asString();
                        if (label["comment"].isString())
                            out << " ; " << label["comment"].asString();
                    }
                    if (labels.size() > limit)
                        out << "\n... " << labels.size() - limit << " more: narrow with name / from / to, or raise limit";
                    result.text = out.str();
                    done(std::move(result));
                });
                return;
            }

            if (action == "resolve")
            {
                bool hasName = args.isMember("name") && args["name"].isString() && !args["name"].asString().empty();
                bool hasAddress = args.isMember("address") && !AddressArg(args["address"]).empty();
                if (hasName == hasAddress)
                {
                    done(ToolResult::Error("resolve requires exactly one of 'name' or 'address'"));
                    return;
                }
                std::string query = hasName ? "?name=" + args["name"].asString() : "?address=" + AddressArg(args["address"]);
                // The answer in the text: "CLS = 0x0D6B rom3 code ; CLS command: Clear screen"
                ResolveAndForward(args, "GET", withCpu("/labels/resolve" + query), nullptr, caller, "Label resolved", [done](ToolResult result) {
                    const Json::Value& label = result.structured["label"];
                    if (!result.isError && label.isObject())
                    {
                        std::ostringstream out;
                        out << result.text << ": " << label["name"].asString() << " = " << Hex16(label["address"].asUInt());
                        if (label.isMember("bank"))
                            out << " " << label["bankType"].asString() << label["bank"].asUInt();
                        if (label["type"].isString())
                            out << " " << label["type"].asString();
                        if (label["comment"].isString())
                            out << " ; " << label["comment"].asString();
                        result.text = out.str();
                    }
                    else if (!result.isError)
                        result.text += "\n" + FlatFields(result.structured);
                    done(std::move(result));
                });
                return;
            }

            if (action == "load_listing")
            {
                if (!args.isMember("path") || args["path"].asString().empty())
                {
                    done(ToolResult::Error("load_listing requires 'path'"));
                    return;
                }
                Json::Value body;
                body["path"] = args["path"].asString();
                if (args.isMember("clear"))
                {
                    body["clear"] = args["clear"].asBool();
                }
                // The text names the program's labels: agents grepped the .lst for them (agent efficiency R5)
                ResolveAndForward(args, "POST", "/listing/load", &body, caller, "Listing loaded", [done](ToolResult result) {
                    if (result.isError)
                    {
                        done(std::move(result));
                        return;
                    }
                    const Json::Value& r = result.structured;
                    const Json::Value& labels = r["labels"];
                    std::ostringstream out;
                    out << result.text << ": ";
                    if (r["main_file"].isString() && !r["main_file"].asString().empty())
                        out << r["main_file"].asString() << ", ";
                    out << r["lines"].asUInt() << " lines";
                    if (r["code_lines"].asUInt() > 0)
                        out << ", code " << Hex16(r["min_address"].asUInt()) << "-" << Hex16(r["max_address"].asUInt()) << " ("
                            << r["total_bytes"].asUInt() << " bytes)";
                    out << "; " << labels.size() << " labels"
                        << (labels.empty() ? "" : " (they also name addresses in disassembly, breakpoints and resolve)");
                    constexpr Json::ArrayIndex kShown = 150;
                    Json::ArrayIndex shown = 0;
                    for (const char* kind : {"code", "data", "const"})
                    {
                        std::string row;
                        for (const Json::Value& label : labels)
                        {
                            if (label["kind"].asString() != kind || shown == kShown)
                                continue;
                            row += (row.empty() ? "" : ", ") + label["name"].asString() + " " + Hex16(label["value"].asUInt());
                            ++shown;
                        }
                        if (!row.empty())
                            out << "\n" << kind << ": " << row;
                    }
                    if (labels.size() > shown)
                        out << "\n... " << labels.size() - shown << " more: manage_symbols list name:<part>";
                    if (r["files"].size() > 1)
                        out << "\nfiles: " << r["files"][0].asString() << " + " << r["files"][1].asString()
                            << " (SLD pages + listing bytes)";
                    else if (r["sld"].asBool())
                        out << "\nSLD alone: pages known, bytes not (put the --lst beside it to check memory)";
                    if (const std::string check = ByteCheckText(r); !check.empty())
                        out << "\n" << check;
                    if (r["code_lines"].asUInt() == 0)
                        out << "\nNo line emits code: is it an assembler listing (sjasmplus --lst or --sld)?";
                    result.text = out.str();
                    done(std::move(result));
                });
                return;
            }

            if (action == "listing_status")
            {
                ResolveAndForward(args, "GET", "/listing/status", nullptr, caller, "Listing", [done](ToolResult result) {
                    if (!result.isError)
                    {
                        const Json::Value& r = result.structured;
                        if (!r["loaded"].asBool())
                            result.text = "No listing loaded: manage_symbols load_listing path:<game.sld or game.lst>";
                        else
                        {
                            std::string text = "Listing: ";
                            for (const Json::Value& file : r["files"])
                                text += file.asString() + " ";
                            text += "- " + std::to_string(r["lines"].asUInt()) + " lines, code " + Hex16(r["min_address"].asUInt()) + "-" +
                                    Hex16(r["max_address"].asUInt());
                            if (const std::string check = ByteCheckText(r); !check.empty())
                                text += "\n" + check;
                            result.text = text;
                        }
                    }
                    done(std::move(result));
                });
                return;
            }

            if (action == "source_at")
            {
                if (!args.isMember("address") || AddressArg(args["address"]).empty())
                {
                    done(ToolResult::Error("source_at requires 'address'"));
                    return;
                }
                std::string query = "?address=" + AddressArg(args["address"]);
                if (args.isMember("context"))
                {
                    query += "&context=" + std::to_string(args["context"].asUInt());
                }
                ResolveAndForward(args, "GET", "/listing/source_at" + query, nullptr, caller, "Source line", [done](ToolResult result) {
                    if (!result.isError)
                    {
                        const Json::Value& r = result.structured;
                        const int hit = r["line"]["line"].asInt();
                        std::string text = result.text + " of " + Hex16(r["address"].asUInt()) + ": " + ListingLineText(r["line"]);
                        for (const Json::Value& line : r["context"])
                            text += std::string("\n") + (line.isMember("check") || (!r["line"].isMember("check") && line["line"].asInt() == hit) ? "> " : "  ") + ListingLineText(line);
                        result.text = text;
                    }
                    done(std::move(result));
                });
                return;
            }

            if (action == "step_line")
            {
                Json::Value body;
                if (args.isMember("max_tstates"))
                {
                    body["max_tstates"] = args["max_tstates"].asUInt64();
                }
                ResolveAndForward(args, "POST", "/listing/step_line", body.isNull() ? nullptr : &body, caller,
                                  "Stepped to next source line", [done](ToolResult result) {
                                      const Json::Value& r = result.structured;
                                      if (!result.isError && r["message"].isString())
                                      {
                                          result.text = r["message"].asString();
                                          if (r.isMember("to_line"))
                                              result.text += ": " + ListingLineText(r["to_line"]);
                                      }
                                      done(std::move(result));
                                  });
                return;
            }

            if (action == "run_to_line")
            {
                if (!args.isMember("line"))
                {
                    done(ToolResult::Error("run_to_line requires 'line'"));
                    return;
                }
                Json::Value body;
                body["line"] = args["line"].asUInt();
                if (args.isMember("max_tstates"))
                {
                    body["max_tstates"] = args["max_tstates"].asUInt64();
                }
                ResolveAndForward(args, "POST", "/listing/run_to_line", &body, caller, "Ran to source line", [done](ToolResult result) {
                    const Json::Value& r = result.structured;
                    if (!result.isError && r["message"].isString())
                    {
                        result.text = r["message"].asString();
                        if (r.isMember("target_line"))
                            result.text += ": " + ListingLineText(r["target_line"]);
                    }
                    done(std::move(result));
                });
                return;
            }

            if (action == "scan")
            {
                ResolveAndForward(args, "GET", "/symbols/scan", nullptr, caller, "Label tables in RAM", AppendFields(done));
                return;
            }

            if (action == "import_live")
            {
                Json::Value body(Json::objectValue);
                for (const char* name : {"scanner", "set", "policy"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name].asString();
                for (const char* name : {"page", "offset"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name].asString();
                ResolveAndForward(args, "POST", "/symbols/import/live", &body, caller, "Label table imported", done);
                return;
            }

            if (action == "import_source")
            {
                if (!args.isMember("path") || args["path"].asString().empty())
                {
                    done(ToolResult::Error("import_source requires 'path' (a source, an image, or disk:A/NAME.T)"));
                    return;
                }
                Json::Value body(Json::objectValue);
                for (const char* name : {"path", "main", "set", "policy", "generated"})
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name].asString();
                bodyCpu(body);
                ResolveAndForward(args, "POST", "/symbols/import/source", &body, caller, "Labels of the source imported", done);
                return;
            }

            if (action == "formats")
            {
                // The formats in the text too (an agent may see only content[]): one line each, id first
                ResolveAndForward(args, "GET", "/symbols/formats", nullptr, caller, "Symbol formats", [done](ToolResult result) {
                    if (result.isError)
                    {
                        done(std::move(result));
                        return;
                    }
                    const Json::Value& formats = result.structured["formats"];
                    std::ostringstream out;
                    out << result.text << ": " << (formats.isArray() ? formats.size() : 0);
                    if (formats.isArray())
                    {
                        for (const Json::Value& format : formats)
                        {
                            out << "\n" << format["id"].asString() << " · " << format["title"].asString();
                            std::string extensions;
                            for (const Json::Value& extension : format["extensions"])
                                extensions += (extensions.empty() ? "" : " ") + extension.asString();
                            if (!extensions.empty())
                                out << " · " << extensions;
                            if (format["pages"].asBool())
                                out << " · pages";
                        }
                    }
                    result.text = out.str();
                    done(std::move(result));
                });
                return;
            }

            if (action == "sets")
            {
                // The sets in the text too (an agent may see only content[]): one line each, id first
                ResolveAndForward(args, "GET", withCpu("/symbols/sets"), nullptr, caller, "Symbol sets", [done](ToolResult result) {
                    if (result.isError)
                    {
                        done(std::move(result));
                        return;
                    }
                    const Json::Value& sets = result.structured["sets"];
                    std::ostringstream out;
                    out << result.text << " of cpu " << result.structured.get("cpu", "main").asString() << ": "
                        << (sets.isArray() ? sets.size() : 0) << ", " << result.structured["labels"].asUInt() << " labels";
                    if (sets.isArray())
                        for (const Json::Value& set : sets)
                            out << "\n" << set["id"].asString() << " · " << set["title"].asString() << " · "
                                << set["symbols"].asUInt() << " symbols · priority " << set["priority"].asInt()
                                << (set["enabled"].asBool() ? "" : " · disabled");
                    result.text = out.str();
                    done(std::move(result));
                });
                return;
            }

            if (action == "detect")
            {
                if (!args.isMember("path") || args["path"].asString().empty())
                {
                    done(ToolResult::Error("detect requires 'path'"));
                    return;
                }
                ResolveAndForward(args, "GET", "/symbols/detect?path=" + UrlEncodeSegment(args["path"].asString()), nullptr, caller,
                                  "Symbol format", AppendFields(done));
                return;
            }

            if (action == "set_enable" || action == "drop")
            {
                if (!args.isMember("id") || args["id"].asString().empty())
                {
                    done(ToolResult::Error(action + " requires 'id' (the set id from sets)"));
                    return;
                }
                if (action == "drop")
                {
                    ResolveAndForward(args, "DELETE", withCpu("/symbols/sets?id=" + UrlEncodeSegment(args["id"].asString())), nullptr, caller,
                                      "Symbol set dropped", done);
                    return;
                }
                Json::Value body;
                body["id"] = args["id"].asString();
                if (args.isMember("enabled"))
                    body["enabled"] = args["enabled"].asBool();
                if (args.isMember("priority"))
                    body["priority"] = args["priority"].asInt();
                bodyCpu(body);
                ResolveAndForward(args, "PUT", "/symbols/sets", &body, caller, "Symbol set changed", done);
                return;
            }

            if (action == "import" || action == "export")
            {
                const bool upload = action == "import" && args.isMember("data") && !args["data"].asString().empty();
                if (!upload && (!args.isMember("path") || args["path"].asString().empty()))
                {
                    done(ToolResult::Error(action + (action == "import" ? " requires 'path' or 'data'" : " requires 'path'")));
                    return;
                }
                Json::Value body;
                if (!upload)
                    body["path"] = args["path"].asString();
                const std::vector<const char*> names = action == "import" ? std::vector<const char*>{"data", "name", "format", "set", "space", "base", "policy"}
                                                                         : std::vector<const char*>{"format", "pages", "space", "from", "to", "kinds", "name"};
                for (const char* name : names)
                    if (args.isMember(name) && !args[name].isNull())
                        body[name] = args[name].asString();
                if (action == "export" && args.isMember("sets"))
                    body["sets"] = args["sets"];
                bodyCpu(body);
                ResolveAndForward(args, "POST", "/symbols/" + action, &body, caller,
                                  action == "import" ? "Symbols imported" : "Symbols exported", done);
                return;
            }

            done(ToolResult::Error(UnknownValueText("action", action, ManageSymbolsActions())));
        });
}

} // namespace

void RegisterManageSymbols(ToolRegistry& registry)
{
    RegisterManageSymbolsImpl(registry);
}

/// endregion </manage_symbols>

} // namespace mcp
