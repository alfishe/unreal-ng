#include "debugger/invariants/invariantcontrol.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#include "common/utf8util.h"
#include "debugger/debugmanager.h"
#include "debugger/invariants/invariants.h"
#include "emulator/emulator.h"
#include "emulator/platform.h"

namespace invariants
{

int ErrorHttpStatus(Error error)
{
    switch (error)
    {
        case Error::None: return 200;
        case Error::NotAvailable: return 503;
        case Error::BadRequest: return 400;
        case Error::NotFound: return 404;
    }
    return 500;
}

const char* ErrorPhrase(Error error)
{
    switch (error)
    {
        case Error::None: return "OK";
        case Error::NotAvailable: return "Service Unavailable";
        case Error::BadRequest: return "Bad Request";
        case Error::NotFound: return "Not Found";
    }
    return "Internal Server Error";
}

StateNode Reply::ToValue() const
{
    if (!Ok())
    {
        StateNode value = StateNode::Object();
        value["error"] = ErrorPhrase(error);
        value["message"] = message;
        return value;
    }
    StateNode value = body;
    value["text"] = text;
    return value;
}

const std::vector<std::string>& Operations()
{
    static const std::vector<std::string> kOps = {"load", "list", "clear", "violations"};
    return kOps;
}

const std::vector<std::string>& OptionsFor(const std::string& op)
{
    static const std::map<std::string, std::vector<std::string>> kOptions = {
        {"load", {"file", "rules"}},
        {"list", {}},
        {"clear", {}},
        {"violations", {"since", "limit"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{
constexpr size_t kMaxRuleFileBytes = 1 << 20;
constexpr uint32_t kMaxLimit = 10000;

Reply Refuse(Error error, std::string message)
{
    Reply reply;
    reply.error = error;
    reply.message = std::move(message);
    return reply;
}

bool ParseUnsigned(const std::string& text, uint64_t max, uint64_t& out)
{
    if (text.empty() || text.size() > 19 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    out = std::stoull(text);
    return out <= max;
}

std::string Hex4(uint16_t value)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "$%04X", value);
    return buffer;
}

std::string PageName(uint16_t page)
{
    if (page == 0xFFFF)
        return "";
    if (page < MAX_RAM_PAGES)
        return "RAM " + std::to_string(page);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES)
        return "CACHE " + std::to_string(page - MAX_RAM_PAGES);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES + MAX_MISC_PAGES)
        return "MISC";
    return "ROM " + std::to_string(page - MAX_RAM_PAGES - MAX_CACHE_PAGES - MAX_MISC_PAGES);
}

std::string RangeText(const Range& r)
{
    char buffer[48];
    if (r.physical)
        std::snprintf(buffer, sizeof(buffer), "%s%u:$%04X-$%04X", r.type == BANK_RAM ? "ram" : r.type == BANK_ROM ? "rom" : "cache",
                      static_cast<unsigned>(r.page), r.start, r.end);
    else
        std::snprintf(buffer, sizeof(buffer), "$%04X-$%04X", r.start, r.end);
    return buffer;
}

StateNode CountsNode(const Counts& c)
{
    StateNode n = StateNode::Object();
    n["total"] = c.total;
    n["recorded"] = c.recorded;
    n["dropped"] = c.dropped;
    n["failures"] = c.failures;
    return n;
}

Reply List(Engine& engine)
{
    const RuleSet set = engine.Rules();
    const std::vector<uint64_t> perRule = engine.PerRule();
    const Counts counts = engine.GetCounts();
    Reply reply;
    reply.body["armed"] = engine.Armed();
    reply.body["source"] = set.source;
    reply.body["max_violations"] = static_cast<unsigned>(set.maxViolations);
    reply.body["violations"] = CountsNode(counts);
    StateNode rules = StateNode::Array();
    std::ostringstream text;
    if (!engine.Armed())
        text << "No invariants loaded\n";
    else
        text << "Invariants from " << set.source << ": " << set.rules.size() << " rule(s), " << counts.total
             << " violation(s)" << (counts.dropped ? " (" + std::to_string(counts.dropped) + " not kept)" : "") << "\n";
    for (size_t i = 0; i < set.rules.size(); ++i)
    {
        const Rule& r = set.rules[i];
        StateNode node = StateNode::Object();
        node["name"] = r.name;
        node["kind"] = KindName(r.kind);
        node["on_violation"] = ActionName(r.action);
        node["violations"] = i < perRule.size() ? perRule[i] : 0;
        std::string what;
        if (r.kind == Kind::SpWithin)
        {
            node["lo"] = Hex4(r.lo);
            node["hi"] = Hex4(r.hi);
            what = Hex4(r.lo) + ".." + Hex4(r.hi);
        }
        else
        {
            StateNode ranges = StateNode::Array();
            for (const Range& range : r.ranges)
            {
                ranges.push(RangeText(range));
                what += (what.empty() ? "" : ", ") + RangeText(range);
            }
            node["ranges"] = std::move(ranges);
            if (r.kind == Kind::WriteBeforeRead)
                node["initial"] = r.initialWritten ? "written" : "unwritten";
        }
        rules.push(std::move(node));
        text << "  " << r.name << " (" << KindName(r.kind) << ", " << ActionName(r.action) << "): " << what << " - "
             << (i < perRule.size() ? perRule[i] : 0) << " violation(s)\n";
    }
    reply.body["rules"] = std::move(rules);
    reply.text = text.str();
    return reply;
}

Reply Load(Emulator& emulator, Engine& engine, const Options& options)
{
    const auto fileIt = options.find("file");
    const auto rulesIt = options.find("rules");
    if ((fileIt == options.end()) == (rulesIt == options.end()))
        return Refuse(Error::BadRequest, "load takes file (a path) or rules (the text), one of them");
    std::string text;
    std::string source = "inline";
    if (fileIt != options.end())
    {
        source = fileIt->second;
        utf8::ifstream in(fileIt->second, std::ios::binary);
        if (!in)
            return Refuse(Error::NotFound, "no rule file '" + fileIt->second + "'");
        std::ostringstream data;
        data << in.rdbuf();
        text = data.str();
    }
    else
        text = rulesIt->second;
    if (text.size() > kMaxRuleFileBytes)
        return Refuse(Error::BadRequest, "a rule file is at most " + std::to_string(kMaxRuleFileBytes) + " bytes");
    RuleSet set;
    std::string error;
    if (!ParseRules(text, set, error))
        return Refuse(Error::BadRequest, source + ": " + error);
    set.source = source;
    (void)emulator;
    if (!engine.Load(std::move(set), error))
        return Refuse(Error::BadRequest, error);
    Reply reply = List(engine);
    reply.text = "Invariants loaded. " + reply.text;
    return reply;
}

Reply Violations(Engine& engine, const Options& options)
{
    uint64_t since = 0, limit = 100;
    if (auto it = options.find("since"); it != options.end() && !ParseUnsigned(it->second, UINT64_MAX >> 1, since))
        return Refuse(Error::BadRequest, "since must be a record index (0 or more)");
    if (auto it = options.find("limit"); it != options.end() && (!ParseUnsigned(it->second, kMaxLimit, limit) || limit == 0))
        return Refuse(Error::BadRequest, "limit must be 1.." + std::to_string(kMaxLimit));
    const RuleSet set = engine.Rules();
    const std::vector<Violation> records = engine.Violations(since, static_cast<uint32_t>(limit));
    const Counts counts = engine.GetCounts();
    Reply reply;
    reply.body["violations"] = CountsNode(counts);
    reply.body["since"] = since;
    reply.body["next"] = records.empty() ? since : records.back().index + 1;
    StateNode list = StateNode::Array();
    std::ostringstream text;
    text << counts.total << " violation(s)";
    if (counts.dropped)
        text << " (" << counts.dropped << " past max_violations, counted only)";
    text << (records.empty() ? "" : ":") << "\n";
    for (const Violation& v : records)
    {
        const Rule* rule = v.rule < set.rules.size() ? &set.rules[v.rule] : nullptr;
        StateNode n = StateNode::Object();
        n["index"] = v.index;
        n["rule"] = rule ? rule->name : std::string("?");
        n["kind"] = rule ? KindName(rule->kind) : "?";
        n["bug"] = rule ? BugName(rule->kind) : "?";
        n["address"] = Hex4(v.address);
        if (v.page != 0xFFFF)
        {
            n["page"] = static_cast<unsigned>(v.page);
            n["page_name"] = PageName(v.page);
        }
        if (v.value >= 0)
            n["value"] = v.value;
        n["pc"] = Hex4(v.pc);
        n["sp"] = Hex4(v.sp);
        n["frame"] = v.frame;
        n["t"] = static_cast<unsigned>(v.t);
        list.push(std::move(n));
        char line[200];
        std::snprintf(line, sizeof(line), "  #%llu %s (%s): %s %s%s at PC %s, SP %s, frame %llu T %u\n",
                      static_cast<unsigned long long>(v.index), rule ? rule->name.c_str() : "?",
                      rule ? BugName(rule->kind) : "?",
                      rule && rule->kind == Kind::SpWithin ? "SP" : "address", Hex4(v.address).c_str(),
                      v.page != 0xFFFF ? (" (" + PageName(v.page) + ")").c_str() : "", Hex4(v.pc).c_str(),
                      Hex4(v.sp).c_str(), static_cast<unsigned long long>(v.frame), static_cast<unsigned>(v.t));
        text << line;
    }
    reply.body["records"] = std::move(list);
    reply.text = text.str();
    return reply;
}
}  // namespace

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest, "unknown invariants operation '" + op + "' (load, list, clear, violations)");
    const auto& allowed = OptionsFor(op);
    for (const auto& [name, _] : options)
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            return Refuse(Error::BadRequest, "invariants " + op + " takes no option '" + name + "'");
    DebugManager* debug = emulator.GetDebugManager();
    Engine* engine = debug ? debug->GetInvariants() : nullptr;
    if (!engine)
        return Refuse(Error::NotAvailable, "no debugger on this instance");
    if (op == "load")
        return Load(emulator, *engine, options);
    if (op == "list")
        return List(*engine);
    if (op == "clear")
    {
        engine->Clear();
        Reply reply = List(*engine);
        reply.text = "Invariants cleared\n";
        return reply;
    }
    return Violations(*engine, options);
}

}  // namespace invariants
