// MCP core smart tools: memory_access, rzx_playback, companion_manage
//
// One source per tool of mcp-tools.cpp (compiled in parallel); the registry and its composition stay in
// mcp-tools.cpp, the shared declarations in mcp-tools-core.h.

#include "mcp-tools-core.h"

#include "mcp-compact.h"
#include "mcp-tool-utils.h"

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

} // namespace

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

namespace
{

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

} // namespace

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

} // namespace mcp
