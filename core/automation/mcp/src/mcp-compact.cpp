// Compact tool listing (schema diet) and the per-call `help` argument: see mcp-compact.h

#include "mcp-compact.h"

#include "mcp-tools.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace mcp::compact
{

namespace
{

/// Properties whose enum values are the tool's sub-commands: their documentation is what `help` answers by name
const char* const kSwitchProperties[] = {"action", "aspects", "aspect"};

/// Arguments every tool takes: one fixed line each in the compact listing
const std::pair<const char*, const char*> kSharedArguments[] = {
    {kResponseFormatArg, "json adds the full result as JSON"},
    {"max_chars", "answer size limit (500 or more)"},
    {kHelpArg, "true or an action / argument: its documentation, the tool does not run"},
};

/// Tools too big for their budget with every argument listed: the actions a debugging session uses. An argument
/// that serves none of them stays out of the listing (help names it, the call takes it). POC 057 showed agents never
/// ask help for an argument they cannot see, so a tool not named here lists every argument
const std::pair<const char*, std::vector<std::string>> kCoreActions[] = {
    {"time_travel",
     {"status", "start", "stop", "position", "seek", "step_back_frame", "step_forward_frame", "step_back_instruction",
      "step_forward_instruction", "reverse_step", "reverse_step_over", "reverse_continue", "find_last", "find_event",
      "cause_chain", "backtrace", "explain_frame", "diff", "resume", "memory_at", "memory_diff"}},
};

const std::vector<std::string>* CoreActions(const std::string& tool)
{
    for (const auto& [name, actions] : kCoreActions)
    {
        if (tool == name)
            return &actions;
    }
    return nullptr;
}

bool IsWordChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

/// The values of the tool's switch properties (action / aspects), in schema order
std::vector<std::string> SwitchValues(const Json::Value& properties)
{
    std::vector<std::string> values;
    for (const char* name : kSwitchProperties)
    {
        if (!properties.isMember(name))
            continue;
        const Json::Value& property = properties[name];
        const Json::Value& list = property.isMember("enum") ? property["enum"] : property["items"]["enum"];
        if (!list.isArray())
            continue;
        for (const Json::Value& value : list)
        {
            if (value.isString() && std::find(values.begin(), values.end(), value.asString()) == values.end())
                values.push_back(value.asString());
        }
    }
    return values;
}

/// Positions where `text` names `word` as a sub-command: quoted ('word' / "word"), followed by ':' or, unless
/// `strict`, for a distinctive name (one with '_' or a digit, or 6+ letters) as a whole word
std::vector<size_t> Mentions(std::string_view text, const std::string& word, bool strict = false)
{
    std::vector<size_t> found;
    if (word.empty())
        return found;
    const bool distinctive = word.find_first_of("_0123456789") != std::string::npos || word.size() >= 6;
    for (size_t at = text.find(word); at != std::string_view::npos; at = text.find(word, at + 1))
    {
        const size_t end = at + word.size();
        const char before = at > 0 ? text[at - 1] : ' ';
        const char after = end < text.size() ? text[end] : ' ';
        if (IsWordChar(before) || IsWordChar(after))
            continue;
        // A dotted path ("board.screen", "screen.mode") names something else
        if (before == '.' || (after == '.' && end + 1 < text.size() && IsWordChar(text[end + 1])))
            continue;
        const bool quoted = (before == '\'' && after == '\'') || (before == '"' && after == '"');
        if (quoted || after == ':' || (distinctive && !strict))
            found.push_back(at);
    }
    return found;
}

bool Names(std::string_view text, const std::string& word)
{
    return !Mentions(text, word).empty();
}

/// `text` cut to at most `limit` characters at a sentence end ('. ' / '; '), else at a word with an ellipsis
std::string FirstSentences(const std::string& text, size_t limit)
{
    if (text.size() <= limit)
        return text;
    // A sentence end outside parentheses and quotes: "(PNG; or a file)" or "'a: b'" is not one
    size_t cut = std::string::npos;
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i + 1 < limit && i + 1 < text.size(); ++i)
    {
        const char c = text[i];
        if (c == '\'' && (i == 0 || !IsWordChar(text[i - 1]) || !IsWordChar(text[i + 1])))
            quoted = !quoted;
        else if (c == '(' || c == '[' || c == '{')
            ++depth;
        else if ((c == ')' || c == ']' || c == '}') && depth > 0)
            --depth;
        else if (depth == 0 && !quoted && (c == '.' || c == ';' || c == ':') && text[i + 1] == ' ' && i >= limit / 3)
            cut = i + 1;
    }
    if (cut != std::string::npos)
    {
        std::string head = text.substr(0, cut);
        if (head.back() == ';' || head.back() == ':')
            head.back() = '.';
        return head;
    }
    size_t space = text.rfind(' ', limit);
    if (space == std::string::npos || space < limit / 2)
        space = limit;
    return text.substr(0, space) + "...";
}

/// The part of `text` about `word`: from its mention to the next mention of another sub-command at the same
/// parenthesis depth (so "'start' (begin recording; ...), 'stop' (...)" gives the start clause); empty when not named
std::string Clause(const std::string& text, const std::string& word, const std::vector<std::string>& switches,
                   bool strict = false)
{
    // Where the text names it as a sub-command ('word', word:) when it does; a bare word only otherwise (prose that
    // merely mentions "memory" is not the memory aspect's documentation), and never when `strict`
    std::vector<size_t> mine = Mentions(text, word, true);
    if (mine.empty() && !strict)
        mine = Mentions(text, word);
    if (mine.empty())
        return {};
    std::vector<int> depth(text.size() + 1, 0);
    for (size_t i = 0, d = 0; i < text.size(); ++i)
    {
        depth[i] = static_cast<int>(d);
        if (text[i] == '(' || text[i] == '[' || text[i] == '{')
            ++d;
        else if ((text[i] == ')' || text[i] == ']' || text[i] == '}') && d > 0)
            --d;
    }
    std::string clauses;
    for (size_t start : mine)
    {
        // Back to the quote that opens the name
        if (start > 0 && (text[start - 1] == '\'' || text[start - 1] == '"'))
            --start;
        size_t end = text.size();
        for (const std::string& other : switches)
        {
            if (other == word)
                continue;
            for (size_t at : Mentions(text, other))
            {
                size_t begin = at > 0 && (text[at - 1] == '\'' || text[at - 1] == '"') ? at - 1 : at;
                if (begin > start + word.size() && begin < end && depth[begin] == depth[start])
                    end = begin;
            }
        }
        std::string piece = text.substr(start, end - start);
        while (!piece.empty() && (piece.back() == ' ' || piece.back() == ',' || piece.back() == ';' ||
                                  piece.back() == '/' || piece.back() == '('))
            piece.pop_back();
        // A clause cut at "'a' / 'b' (...)": the alternatives share the text that follows
        if (piece.size() <= word.size() + 2 && end < text.size())
            piece = FirstSentences(text.substr(start), 400);
        if (clauses.find(piece) == std::string::npos)
            clauses += (clauses.empty() ? "" : " ... ") + piece;
    }
    return clauses;
}

/// The compact form of a property schema: types, enums, items, bounds and short defaults; no prose
Json::Value CompactSchema(const Json::Value& schema)
{
    Json::Value out(Json::objectValue);
    for (const char* key : {"type", "enum", "minimum", "maximum", "const"})
    {
        if (schema.isMember(key))
            out[key] = schema[key];
    }
    if (schema.isMember("default"))
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        if (Json::writeString(writer, schema["default"]).size() <= 40)
            out["default"] = schema["default"];
    }
    if (schema.isMember("items") && schema["items"].isObject())
        out["items"] = CompactSchema(schema["items"]);
    for (const char* key : {"anyOf", "oneOf"})
    {
        if (schema.isMember(key) && schema[key].isArray())
        {
            for (const Json::Value& alternative : schema[key])
                out[key].append(CompactSchema(alternative));
        }
    }
    return out;
}

/// The sub-commands a property's description names
std::vector<std::string> UsedBy(const std::string& description, const std::vector<std::string>& switches)
{
    std::vector<std::string> used;
    for (const std::string& value : switches)
    {
        if (Names(description, value))
            used.push_back(value);
    }
    return used;
}

/// The short description of a property in the compact listing
std::string ShortDescription(const std::string& name, const std::string& description,
                             const std::vector<std::string>& switches, const std::vector<std::string>* core = nullptr)
{
    for (const auto& [shared, line] : kSharedArguments)
    {
        if (name == shared)
            return line;
    }
    std::vector<std::string> used = UsedBy(description, switches);
    if (core)
        std::stable_partition(used.begin(), used.end(), [core](const std::string& u) {
            return std::find(core->begin(), core->end(), u) != core->end();
        });
    if (!used.empty() && used.size() < switches.size())
    {
        std::string text = "for ";
        const size_t shown = std::min<size_t>(used.size(), 3);
        for (size_t i = 0; i < shown; ++i)
            text += (i ? ", " : "") + used[i];
        if (used.size() > shown)
            text += " and " + std::to_string(used.size() - shown) + " more";
        return text;
    }
    return FirstSentences(description, kMaxPropertyDescription);
}

size_t EditDistance(const std::string& a, const std::string& b)
{
    std::vector<size_t> row(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j)
        row[j] = j;
    for (size_t i = 1; i <= a.size(); ++i)
    {
        size_t diagonal = row[0];
        row[0] = i;
        for (size_t j = 1; j <= b.size(); ++j)
        {
            const size_t up = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = up;
        }
    }
    return row[b.size()];
}

std::string Nearest(const std::string& name, const std::vector<std::string>& candidates, size_t count)
{
    std::vector<std::pair<size_t, std::string>> ranked;
    for (const std::string& candidate : candidates)
    {
        // A name that contains the other ("addr" in "address") is as near as it gets
        const bool contains = candidate.find(name) != std::string::npos || name.find(candidate) != std::string::npos;
        ranked.emplace_back(contains ? 0 : EditDistance(name, candidate), candidate);
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& left, const auto& right) { return left.first < right.first; });
    std::string text;
    for (size_t i = 0; i < ranked.size() && i < count; ++i)
        text += (i ? ", " : "") + ranked[i].second;
    return text;
}

std::string TypeOf(const Json::Value& schema)
{
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    std::string type = schema["type"].isString() ? schema["type"].asString()
                                                 : schema.isMember("type") ? Json::writeString(writer, schema["type"])
                                                                           : std::string("any");
    if (schema.isMember("enum"))
        type += " " + Json::writeString(writer, schema["enum"]);
    if (schema.isMember("default"))
        type += ", default " + Json::writeString(writer, schema["default"]);
    return type;
}

} // namespace

bool Enabled()
{
    const char* value = std::getenv("UNREAL_MCP_SCHEMAS");
    return value == nullptr || std::string_view(value) != "full";
}

Json::Value Tool(const ToolDefinition& tool)
{
    const Json::Value& full = tool.inputSchema;
    const Json::Value& properties = full["properties"];
    const std::vector<std::string> switches = SwitchValues(properties);
    const std::vector<std::string>* core = CoreActions(tool.name);
    std::set<std::string> required;
    for (const Json::Value& name : full["required"])
        required.insert(name.asString());

    Json::Value schema(Json::objectValue);
    schema["type"] = "object";
    size_t hidden = 0;
    for (const std::string& name : properties.getMemberNames())
    {
        const Json::Value& property = properties[name];
        const std::string description = property.get("description", "").asString();
        const bool isSwitch = std::find(std::begin(kSwitchProperties), std::end(kSwitchProperties), name) !=
                              std::end(kSwitchProperties);
        if (core && !isSwitch && !required.count(name))
        {
            const std::vector<std::string> users = UsedBy(description, switches);
            const bool serves = users.empty() || std::any_of(users.begin(), users.end(), [core](const std::string& u) {
                                    return std::find(core->begin(), core->end(), u) != core->end();
                                });
            if (!serves)
            {
                ++hidden;
                continue;
            }
        }
        Json::Value small = CompactSchema(property);
        if (!isSwitch)
        {
            const std::string text = ShortDescription(name, description, switches, core);
            if (!text.empty())
                small["description"] = text;
        }
        schema["properties"][name] = std::move(small);
    }
    if (full.isMember("required"))
        schema["required"] = full["required"];

    std::string description = FirstSentences(tool.description, kMaxToolDescription);
    if (switches.empty())
        description += " Details: help=true, or help='<argument>'.";
    else if (hidden == 0)
        description += " Details: help=true, or help='<action>' (what it does, its arguments).";
    else
        description += " Details: help='<action>' (" + std::to_string(hidden) +
                       " arguments of rarer actions unlisted; the call takes them).";
    Json::Value entry;
    entry["name"] = tool.name;
    entry["description"] = description;
    entry["inputSchema"] = std::move(schema);
    return entry;
}

std::string Help(const ToolDefinition& tool, const std::string& topic)
{
    const Json::Value& properties = tool.inputSchema["properties"];
    const std::vector<std::string> switches = SwitchValues(properties);
    std::vector<std::string> names = properties.getMemberNames();

    if (topic.empty())
    {
        std::string text = tool.name + ": " + tool.description + "\n";
        if (!switches.empty())
        {
            text += "\nActions:";
            for (const std::string& value : switches)
                text += " " + value;
            text += "\n";
        }
        text += "\nArguments:\n";
        for (const std::string& name : names)
        {
            // The switch itself: its values are the Actions line above
            if (std::find(std::begin(kSwitchProperties), std::end(kSwitchProperties), name) !=
                std::end(kSwitchProperties))
            {
                text += "- " + name + ": one of the values listed above\n";
                continue;
            }
            text += "- " + name + " (" + TypeOf(properties[name]) + "): " +
                    ShortDescription(name, properties[name].get("description", "").asString(), switches) + "\n";
        }
        text += "\nhelp='<action or argument>' gives one in full.";
        return text;
    }

    if (std::find(switches.begin(), switches.end(), topic) != switches.end())
    {
        std::string text = tool.name + " '" + topic + "'";
        // Where a text names it as a sub-command ('x', x:) first, in the switch's description or the tool's; a bare
        // mention only when none does
        std::string about;
        for (const bool strict : {true, false})
        {
            for (const char* name : kSwitchProperties)
            {
                if (properties.isMember(name))
                    about += Clause(properties[name].get("description", "").asString(), topic, switches, strict);
            }
            const std::string fromTool = Clause(tool.description, topic, switches, strict);
            if (!fromTool.empty() && about.find(fromTool) == std::string::npos)
                about += (about.empty() ? "" : "\n") + fromTool;
            if (!about.empty())
                break;
        }
        text += about.empty() ? ".\n" : ": " + about + "\n";

        std::string own, shared;
        for (const std::string& name : names)
        {
            if (std::find(std::begin(kSwitchProperties), std::end(kSwitchProperties), name) !=
                std::end(kSwitchProperties))
                continue;
            const std::string description = properties[name].get("description", "").asString();
            bool namesAny = false;
            for (const std::string& value : switches)
                namesAny = namesAny || Names(description, value);
            if (!namesAny)
            {
                shared += (shared.empty() ? "" : ", ") + name;
                continue;
            }
            const std::string clause = Clause(description, topic, switches);
            if (!clause.empty())
                own += "- " + name + " (" + TypeOf(properties[name]) + "): " + clause + "\n";
        }
        if (!own.empty())
            text += "\nArguments of '" + topic + "':\n" + own;
        if (!shared.empty())
            text += "\nArguments of every action: " + shared + " (help='<name>' for one).\n";
        return text;
    }

    if (properties.isMember(topic))
    {
        const Json::Value& property = properties[topic];
        std::string text = tool.name + " argument '" + topic + "' (" + TypeOf(property) + "): " +
                           property.get("description", "").asString();
        if (property.isMember("items") && property["items"].isMember("enum"))
        {
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            text += "\nValues: " + Json::writeString(writer, property["items"]["enum"]);
        }
        return text;
    }

    std::vector<std::string> all = switches;
    all.insert(all.end(), names.begin(), names.end());
    return tool.name + ": no action or argument '" + topic + "'. Nearest: " + Nearest(topic, all, 5) +
           ". help=true lists them all.";
}

std::string NearestNames(const std::string& name, const Json::Value& properties, size_t count)
{
    return Nearest(name, properties.getMemberNames(), count);
}

} // namespace mcp::compact
