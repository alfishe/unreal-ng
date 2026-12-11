#include "debugger/analyzers/peephole/peepholecontrol.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>

#include "debugger/analyzers/analyzermanager.h"
#include "debugger/analyzers/peephole/peepholeanalyzer.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"

namespace peephole
{

int ErrorHttpStatus(Error error)
{
    switch (error)
    {
        case Error::None:
            return 200;
        case Error::NotAvailable:
            return 503;
        case Error::BadRequest:
            return 400;
        case Error::Conflict:
            return 409;
    }
    return 500;
}

const char* ErrorPhrase(Error error)
{
    switch (error)
    {
        case Error::None:
            return "OK";
        case Error::NotAvailable:
            return "Service Unavailable";
        case Error::BadRequest:
            return "Bad Request";
        case Error::Conflict:
            return "Conflict";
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
    static const std::vector<std::string> kOps = {"start", "stop", "reset", "status", "report"};
    return kOps;
}

const std::vector<std::string>& OptionsFor(const std::string& op)
{
    static const std::map<std::string, std::vector<std::string>> kOptions = {
        {"start", {"max_sites", "replay", "reset", "profile", "min_ratio"}},
        {"stop", {}},
        {"reset", {}},
        {"status", {}},
        {"report", {"top", "profile", "min_ratio", "smc"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{

constexpr uint32_t kDefaultTop = 20;
constexpr uint32_t kMaxTop = 1000;

const char* const kRegs[8] = {"b", "c", "d", "e", "h", "l", "(hl)", "a"};
const char* const kRegsUpper[8] = {"B", "C", "D", "E", "H", "L", "(HL)", "A"};
const char* const kPairs[4] = {"bc", "de", "hl", "sp"};
const char* const kPairsUpper[4] = {"BC", "DE", "HL", "SP"};

Reply Refuse(Error error, std::string message)
{
    Reply reply;
    reply.error = error;
    reply.message = std::move(message);
    return reply;
}

bool ParseBool(const std::string& text, bool& out)
{
    if (text == "true" || text == "1" || text == "on" || text == "yes")
        out = true;
    else if (text == "false" || text == "0" || text == "off" || text == "no")
        out = false;
    else
        return false;
    return true;
}

bool ParseUnsigned(const std::string& text, uint64_t& out)
{
    if (text.empty() || text.size() > 9 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    out = std::stoull(text);
    return true;
}

bool ParseRatio(const std::string& text, double& out)
{
    char* end = nullptr;
    out = std::strtod(text.c_str(), &end);
    return !text.empty() && end && *end == '\0' && out > 0.0 && out <= 1.0;
}

std::string Hex2(uint8_t value)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "$%02X", value);
    return buffer;
}

std::string Hex4(uint16_t value)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "$%04X", value);
    return buffer;
}

std::string PageName(uint32_t page)
{
    if (page < MAX_RAM_PAGES)
        return "RAM " + std::to_string(page);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES)
        return "CACHE " + std::to_string(page - MAX_RAM_PAGES);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES + MAX_MISC_PAGES)
        return "MISC";
    return "ROM " + std::to_string(page - MAX_RAM_PAGES - MAX_CACHE_PAGES - MAX_MISC_PAGES);
}

PeepholeAnalyzer* Find(Emulator& emulator)
{
    DebugManager* debug = emulator.GetDebugManager();
    AnalyzerManager* manager = debug ? debug->GetAnalyzerManager() : nullptr;
    return manager ? manager->getAnalyzer<PeepholeAnalyzer>(PeepholeAnalyzer::kId) : nullptr;
}

std::string Mnemonic(const Site& s)
{
    const uint8_t op = s.bytes[0];
    switch (s.cls)
    {
        case Class::LdRN:
            return std::string("ld ") + kRegs[(op >> 3) & 7] + "," + Hex2(s.bytes[1]);
        case Class::LdRR:
            return std::string("ld ") + kRegs[(op >> 3) & 7] + "," + kRegs[op & 7];
        case Class::LdRRNN:
            return std::string("ld ") + kPairs[(op >> 4) & 3] + "," + Hex4(static_cast<uint16_t>(s.bytes[1] | (s.bytes[2] << 8)));
        case Class::LdIdxNN:
            return std::string("ld ") + (op == 0xDD ? "ix" : "iy") + "," +
                   Hex4(static_cast<uint16_t>(s.bytes[2] | (s.bytes[3] << 8)));
        case Class::IncRR:
            return std::string("inc ") + kPairs[(op >> 4) & 3];
        case Class::DecRR:
            return std::string("dec ") + kPairs[(op >> 4) & 3];
        case Class::OrA:
            return "or a";
        case Class::AndA:
            return "and a";
        case Class::Call:
            return "call " + Hex4(static_cast<uint16_t>(s.bytes[1] | (s.bytes[2] << 8)));
        case Class::Ret:
            return "ret";
        case Class::None:
            break;
    }
    return "?";
}

struct Finding
{
    std::string rule;
    const Site* site = nullptr;
    std::string suggestion;
    std::string why;
    uint64_t executions = 0;
    uint64_t held = 0;
    uint32_t savedEach = 0;  ///< T-states per execution the pattern held on
    uint32_t savedBytes = 0;
    std::string link;  ///< pairs: adj, path/N
    uint64_t SavedT() const { return held * savedEach; }
};

bool Holds(uint64_t held, uint64_t executions, double minRatio)
{
    return executions != 0 && static_cast<double>(held) + 1e-9 >= minRatio * static_cast<double>(executions);
}

/// A pair's second instruction: adj when only the first ran before it, else path/N (its distinct predecessors)
std::string Link(const Site& first, const Site& second)
{
    if (second.predCount == 1 && second.preds[0] == first.pc && !(second.flags & kSiteAfterInterrupt))
        return "adj";
    std::string n = second.predCount > kMaxPreds ? std::to_string(kMaxPreds) + "+" : std::to_string(second.predCount);
    if (second.flags & kSiteAfterInterrupt)
        n += "+int";
    return "path/" + n;
}

/// The findings one site gives (at most one single-instruction rule, the best, plus a pair rule)
void SiteFindings(const Site& s, const std::unordered_map<uint32_t, const Site*>& byKey, double minRatio,
                  std::vector<Finding>& out)
{
    const uint8_t op = s.bytes[0];
    const uint64_t e = s.executions;
    auto add = [&](const char* rule, std::string suggestion, std::string why, uint64_t held, uint32_t t, uint32_t b) {
        Finding f;
        f.rule = rule;
        f.site = &s;
        f.suggestion = std::move(suggestion);
        f.why = std::move(why);
        f.executions = e;
        f.held = held;
        f.savedEach = t;
        f.savedBytes = b;
        out.push_back(std::move(f));
    };
    auto second = [&](uint32_t offset) -> const Site* {
        auto it = byKey.find(s.key + offset);
        return it == byKey.end() ? nullptr : it->second;
    };
    switch (s.cls)
    {
        case Class::LdRN:
        {
            const int r = (op >> 3) & 7;
            const uint8_t n = s.bytes[1];
            if (Holds(s.counts[0], e, minRatio))
                add("redundant_load", "drop it", std::string(kRegsUpper[r]) + " already held " + Hex2(n), s.counts[0], 7, 2);
            else
            {
                int best = -1;
                uint32_t bestCount = 0;
                for (int k = 0, slot = 3; k < 8; ++k)
                {
                    if (k == 6)
                        continue;
                    if (k != r && s.counts[slot] > bestCount)
                    {
                        best = k;
                        bestCount = s.counts[slot];
                    }
                    ++slot;
                }
                if (best >= 0 && Holds(bestCount, e, minRatio))
                    add("load_from_register", std::string("ld ") + kRegs[r] + "," + kRegs[best],
                        std::string(kRegsUpper[best]) + " held " + Hex2(n), bestCount, 3, 1);
                else if (Holds(s.counts[1], e, minRatio))
                    add("inc_dec", std::string("inc ") + kRegs[r],
                        Hex2(n) + " was " + kRegsUpper[r] + " + 1 (INC changes S Z H P/V N)", s.counts[1], 3, 1);
                else if (Holds(s.counts[2], e, minRatio))
                    add("inc_dec", std::string("dec ") + kRegs[r],
                        Hex2(n) + " was " + kRegsUpper[r] + " - 1 (DEC changes S Z H P/V N)", s.counts[2], 3, 1);
            }
            // LD high,n : LD low,m (or the other order) into one LD rr,nn
            const int partner = (r & 1) ? r - 1 : r + 1;
            if (r < 6 && s.bytes[2] == static_cast<uint8_t>(0x06 | (partner << 3)))
                if (const Site* next = second(2); next && next->cls == Class::LdRN)
                {
                    const uint8_t high = (r & 1) ? s.bytes[3] : n;
                    const uint8_t low = (r & 1) ? n : s.bytes[3];
                    Finding f;
                    f.rule = "ld_pair";
                    f.site = &s;
                    f.suggestion = std::string("ld ") + kPairs[r >> 1] + "," + Hex4(static_cast<uint16_t>((high << 8) | low));
                    f.why = std::string("ld ") + kRegs[r] + "," + Hex2(n) + " : ld " + kRegs[partner] + "," + Hex2(s.bytes[3]);
                    f.executions = e;
                    f.held = e;
                    f.savedEach = 4;
                    f.savedBytes = 1;
                    f.link = Link(s, *next);
                    out.push_back(std::move(f));
                }
            break;
        }
        case Class::LdRR:
            if (Holds(s.counts[0], e, minRatio))
                add("redundant_load", "drop it",
                    std::string(kRegsUpper[(op >> 3) & 7]) + " already equal to " + kRegsUpper[op & 7], s.counts[0], 4, 1);
            break;
        case Class::LdRRNN:
        case Class::LdIdxNN:
        {
            const bool index = s.cls == Class::LdIdxNN;
            const int p = (op >> 4) & 3;
            const uint16_t nn = index ? static_cast<uint16_t>(s.bytes[2] | (s.bytes[3] << 8))
                                      : static_cast<uint16_t>(s.bytes[1] | (s.bytes[2] << 8));
            const std::string pair = index ? (op == 0xDD ? "IX" : "IY") : kPairsUpper[p];
            if (Holds(s.counts[0], e, minRatio))
                add("redundant_load", "drop it", pair + " already held " + Hex4(nn), s.counts[0], index ? 14 : 10, index ? 4 : 3);
            else if (!index && p != 3 && Holds(s.counts[1], e, minRatio))
                add("ld_half", std::string("ld ") + kRegs[p * 2 + 1] + "," + Hex2(nn & 0xFF),
                    std::string(kRegsUpper[p * 2]) + " already held " + Hex2(nn >> 8), s.counts[1], 3, 1);
            else if (!index && p != 3 && Holds(s.counts[2], e, minRatio))
                add("ld_half", std::string("ld ") + kRegs[p * 2] + "," + Hex2(nn >> 8),
                    std::string(kRegsUpper[p * 2 + 1]) + " already held " + Hex2(nn & 0xFF), s.counts[2], 3, 1);
            break;
        }
        case Class::IncRR:
        case Class::DecRR:
        {
            const int p = (op >> 4) & 3;
            const bool inc = s.cls == Class::IncRR;
            if (Holds(s.counts[0], e, minRatio))
                add("rr_no_carry", std::string(inc ? "inc " : "dec ") + kRegs[p * 2 + 1],
                    std::string(kRegsUpper[p * 2 + 1]) + (inc ? " never wrapped past $FF" : " never wrapped past $00") +
                        " (8-bit " + (inc ? "INC" : "DEC") + " changes S Z H P/V N)",
                    s.counts[0], 2, 0);
            break;
        }
        case Class::OrA:
        case Class::AndA:
            if (Holds(s.counts[0], e, minRatio))
                add("carry_already_clear", "drop it",
                    "the carry was already clear (it also sets S Z P/V and clears H / N: needed?)", s.counts[0], 4, 1);
            break;
        case Class::Call:
            if (s.bytes[3] == 0xC9)
                if (const Site* ret = second(3); ret && ret->cls == Class::Ret)
                {
                    Finding f;
                    f.rule = "call_ret";
                    f.site = &s;
                    f.suggestion = "jp " + Hex4(static_cast<uint16_t>(s.bytes[1] | (s.bytes[2] << 8)));
                    f.why = "a RET follows the CALL";
                    f.executions = e;
                    f.held = e;
                    f.savedEach = 17;
                    f.savedBytes = 1;
                    f.link = Link(s, *ret);
                    out.push_back(std::move(f));
                }
            break;
        default:
            break;
    }
}

std::string WhereText(LabelManager* labels, uint16_t address)
{
    if (!labels)
        return "";
    for (uint32_t back = 0; back <= 0xFF && back <= address; ++back)
        if (auto label = labels->GetLabelByZ80Address(static_cast<uint16_t>(address - back)))
            return back == 0 ? label->name : label->name + "+" + std::to_string(back);
    return "";
}

StateNode StatusNode(const Totals& t)
{
    StateNode node = StateNode::Object();
    node["active"] = t.active;
    node["max_sites"] = static_cast<uint64_t>(t.settings.maxSites);
    node["replay"] = t.settings.replay;
    node["profile"] = t.settings.profile;
    node["min_ratio"] = t.settings.minRatio;
    node["instructions"] = t.instructions;
    node["sites"] = t.sites;
    node["dropped_sites"] = t.droppedSites;
    return node;
}

std::string StatusText(const Totals& t)
{
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "Peephole analyzer %s: %" PRIu64 " instructions, %" PRIu64 " sites (of %u)%s%s",
                  t.active ? "running" : "off", t.instructions, t.sites, t.settings.maxSites,
                  t.droppedSites ? (", " + std::to_string(t.droppedSites) + " executions of new sites dropped (table full)").c_str() : "",
                  t.settings.replay ? ", TTD replays counted" : "");
    return buffer;
}

Reply Status(PeepholeAnalyzer& analyzer)
{
    const Totals t = analyzer.ReadTotals();
    Reply reply;
    reply.body = StatusNode(t);
    reply.text = StatusText(t);
    return reply;
}

Reply Start(Emulator& emulator, AnalyzerManager& manager, PeepholeAnalyzer& analyzer, const Options& options)
{
    Settings settings = analyzer.ReadTotals().settings;
    bool reset = false;
    for (const auto& [name, value] : options)
    {
        if (name == "replay" || name == "reset")
        {
            bool flag = false;
            if (!ParseBool(value, flag))
                return Refuse(Error::BadRequest, "'" + name + "' must be true or false");
            (name == "replay" ? settings.replay : reset) = flag;
        }
        else if (name == "max_sites")
        {
            uint64_t n = 0;
            if (!ParseUnsigned(value, n) || n < kMinMaxSites || n > kMaxMaxSites)
                return Refuse(Error::BadRequest,
                              "max_sites must be " + std::to_string(kMinMaxSites) + ".." + std::to_string(kMaxMaxSites));
            settings.maxSites = static_cast<uint32_t>(n);
        }
        else if (name == "profile")
            settings.profile = value;
        else if (name == "min_ratio" && !ParseRatio(value, settings.minRatio))
            return Refuse(Error::BadRequest, "min_ratio must be above 0 and at most 1");
    }
    if (settings.profile != "speed" && settings.profile != "size" && settings.profile != "both")
        return Refuse(Error::BadRequest, "profile must be speed, size or both");
    {
        Emulator::CpuHold hold(emulator, "peephole start");
        if (manager.isActive(PeepholeAnalyzer::kId))
            manager.deactivate(PeepholeAnalyzer::kId);
        std::string error;
        if (!analyzer.Configure(settings, error))
            return Refuse(Error::BadRequest, error);
        if (reset)
            analyzer.Reset();
        if (!manager.activate(PeepholeAnalyzer::kId))
            return Refuse(Error::Conflict, "the peephole analyzer could not be switched on");
    }
    Reply reply = Status(analyzer);
    reply.text = "Peephole analyzer started. Run the program, then read the report.\n" + reply.text;
    return reply;
}

Reply Report(Emulator& emulator, AnalyzerManager& manager, PeepholeAnalyzer& analyzer, const Options& options)
{
    const Totals totals = analyzer.ReadTotals();
    std::string profileName = totals.settings.profile;
    double minRatio = totals.settings.minRatio;
    uint64_t top = kDefaultTop;
    bool smc = false;
    if (auto it = options.find("profile"); it != options.end())
    {
        profileName = it->second;
        if (profileName != "speed" && profileName != "size" && profileName != "both")
            return Refuse(Error::BadRequest, "profile must be speed, size or both");
    }
    if (auto it = options.find("min_ratio"); it != options.end() && !ParseRatio(it->second, minRatio))
        return Refuse(Error::BadRequest, "min_ratio must be above 0 and at most 1");
    if (auto it = options.find("top"); it != options.end() && (!ParseUnsigned(it->second, top) || top == 0 || top > kMaxTop))
        return Refuse(Error::BadRequest, "top must be 1.." + std::to_string(kMaxTop));
    if (auto it = options.find("smc"); it != options.end() && !ParseBool(it->second, smc))
        return Refuse(Error::BadRequest, "smc must be true or false");

    std::vector<Site> sites;
    {
        // the step writes the table on the emulation thread: a copy with the CPU held
        std::unique_ptr<Emulator::CpuHold> hold;
        if (manager.isActive(PeepholeAnalyzer::kId))
            hold = std::make_unique<Emulator::CpuHold>(emulator, "peephole report");
        sites = analyzer.Sites();
    }
    std::unordered_map<uint32_t, const Site*> byKey;
    byKey.reserve(sites.size() * 2);
    uint64_t smcSites = 0;
    for (const Site& s : sites)
    {
        byKey[s.key] = &s;
        smcSites += (s.flags & kSiteSmc) != 0;
    }
    std::vector<Finding> findings;
    for (const Site& s : sites)
        if (smc || !(s.flags & kSiteSmc))
            SiteFindings(s, byKey, minRatio, findings);
    findings.erase(std::remove_if(findings.begin(), findings.end(),
                                  [&](const Finding& f) {
                                      if (!smc && f.site && (f.site->flags & kSiteSmc))
                                          return true;
                                      return profileName == "speed" ? f.savedEach == 0
                                             : profileName == "size" ? f.savedBytes == 0
                                                                     : false;
                                  }),
                   findings.end());
    const bool bySize = profileName == "size";
    std::sort(findings.begin(), findings.end(), [bySize](const Finding& a, const Finding& b) {
        if (bySize && a.savedBytes != b.savedBytes)
            return a.savedBytes > b.savedBytes;
        if (a.SavedT() != b.SavedT())
            return a.SavedT() > b.SavedT();
        if (a.savedBytes != b.savedBytes)
            return a.savedBytes > b.savedBytes;
        if (a.site->pc != b.site->pc)
            return a.site->pc < b.site->pc;
        return a.rule < b.rule;
    });

    DebugManager* debug = emulator.GetDebugManager();
    LabelManager* labels = debug ? debug->GetLabelManager() : nullptr;
    Reply reply;
    reply.body = StatusNode(totals);
    reply.body["profile"] = profileName;
    reply.body["min_ratio"] = minRatio;
    reply.body["smc_sites"] = smcSites;
    reply.body["total_findings"] = static_cast<uint64_t>(findings.size());
    uint64_t savedT = 0;
    for (const Finding& f : findings)
        savedT += f.SavedT();
    reply.body["saved_tstates"] = savedT;
    StateNode list = StateNode::Array();
    char header[256];
    std::snprintf(header, sizeof(header),
                  "Peephole hints: %zu finding(s) over %" PRIu64 " instruction sites (%" PRIu64
                  " instructions), min_ratio %.2f, profile %s; %" PRIu64 " T-states would be saved in this run",
                  findings.size(), totals.sites, totals.instructions, minRatio, profileName.c_str(), savedT);
    std::string text = header;
    if (smcSites && !smc)
        text += "\n" + std::to_string(smcSites) + " site(s) changed between executions (self-modifying code): left out (smc=true lists them)";
    const size_t shown = std::min<size_t>(findings.size(), top);
    for (size_t i = 0; i < shown; ++i)
    {
        const Finding& f = findings[i];
        const Site& s = *f.site;
        const uint32_t page = (s.key - 1) >> 14;
        const std::string where = WhereText(labels, s.pc);
        StateNode n = StateNode::Object();
        n["rule"] = f.rule;
        n["address"] = Hex4(s.pc);
        n["page"] = static_cast<uint64_t>(page);
        n["page_name"] = PageName(page);
        if (!where.empty())
            n["label"] = where;
        n["instruction"] = Mnemonic(s);
        n["suggestion"] = f.suggestion;
        n["why"] = f.why;
        n["executions"] = f.executions;
        n["held"] = f.held;
        n["saved_t_each"] = static_cast<uint64_t>(f.savedEach);
        n["saved_t"] = f.SavedT();
        n["saved_bytes"] = static_cast<uint64_t>(f.savedBytes);
        if (!f.link.empty())
            n["link"] = f.link;
        if (s.flags & kSiteSmc)
            n["smc"] = true;
        list.items.push_back(std::move(n));

        char line[512];
        std::snprintf(line, sizeof(line), "\n%3zu. %s %-7s %-14s %-16s -> %-14s %s: %s (%" PRIu64 "/%" PRIu64
                      "); -%" PRIu64 " T (%u x %" PRIu64 "), -%u B%s%s%s",
                      i + 1, Hex4(s.pc).c_str(), PageName(page).c_str(), where.c_str(), Mnemonic(s).c_str(),
                      f.suggestion.c_str(), f.rule.c_str(), f.why.c_str(), f.held, f.executions, f.SavedT(), f.savedEach,
                      f.held, f.savedBytes, f.link.empty() ? "" : " [", f.link.c_str(), f.link.empty() ? "" : "]");
        text += line;
    }
    if (findings.size() > shown)
        text += "\n... " + std::to_string(findings.size() - shown) + " more (top=N lists more, up to " + std::to_string(kMaxTop) + ")";
    reply.body["findings"] = std::move(list);
    StateNode notes = StateNode::Array();
    for (const char* note : {"T-states exclude contention",
                             "a finding holds for the executions seen: the instruction may matter on a path that did not run",
                             "its flags may matter", "it may be data for self-modifying code",
                             "its timing may matter (raster code, a delay loop)",
                             "pairs: adj = the second instruction is reached only from the first; path/N = from N places"})
        notes.items.push_back(StateNode(std::string(note)));
    reply.body["notes"] = std::move(notes);
    text += "\nNot proven: the instruction may matter on a path that did not run, its flags or timing may matter, it "
            "may be data. T-states exclude contention.";
    reply.text = std::move(text);
    return reply;
}

}  // namespace

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest, "unknown peephole operation '" + op + "' (start, stop, reset, status, report)");
    const auto& allowed = OptionsFor(op);
    for (const auto& [name, _] : options)
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            return Refuse(Error::BadRequest, "peephole " + op + " takes no option '" + name + "'");
    DebugManager* debug = emulator.GetDebugManager();
    AnalyzerManager* manager = debug ? debug->GetAnalyzerManager() : nullptr;
    PeepholeAnalyzer* analyzer = Find(emulator);
    if (!manager || !analyzer)
        return Refuse(Error::NotAvailable, "no peephole analyzer on this instance (no debug manager)");

    if (op == "start")
        return Start(emulator, *manager, *analyzer, options);
    if (op == "stop")
    {
        {
            Emulator::CpuHold hold(emulator, "peephole stop");
            if (manager->isActive(PeepholeAnalyzer::kId))
                manager->deactivate(PeepholeAnalyzer::kId);
        }
        Reply reply = Status(*analyzer);
        reply.text = "Peephole analyzer stopped; the sites stay readable.\n" + reply.text;
        return reply;
    }
    if (op == "reset")
    {
        {
            Emulator::CpuHold hold(emulator, "peephole reset");
            analyzer->Reset();
        }
        Reply reply = Status(*analyzer);
        reply.text = "Peephole sites forgotten.\n" + reply.text;
        return reply;
    }
    if (op == "status")
        return Status(*analyzer);
    return Report(emulator, *manager, *analyzer, options);
}

}  // namespace peephole
