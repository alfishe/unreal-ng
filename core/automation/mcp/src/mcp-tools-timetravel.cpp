// MCP core smart tools: time_travel (the TTD surface)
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

/// region <TTD text shared with inspect_state>

/// " on PENTAGON, General Sound z80, TurboSound turbosound" - the recorded machine of
/// a ttd/status or ttd/file-info answer ("" without one)
static std::string FormatTtdMachine(const Json::Value& machine)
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

/// One-line summary of a GET /ttd/status body (shared by inspect_state's
/// 'ttd' aspect and time_travel's 'status' action). When a GET /ttd/position
/// body was merged in as "position", the current frame is named too.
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

/// endregion </TTD text shared with inspect_state>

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

} // namespace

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

namespace
{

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

} // namespace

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

/// endregion </time_travel>

} // namespace mcp
