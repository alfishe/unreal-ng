#include "runneroptions.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>

#include "common/filehelper.h"
#include "debugger/checks/checks.h"

namespace runner
{

namespace
{

bool Integer(const std::string& option, const std::string& text, int64_t lo, int64_t hi, int64_t& out,
             std::string& error)
{
    if (!checks::ParseNumber(text, out) || out < lo || out > hi)
    {
        error = option + ": '" + text + "' is not a number in " + std::to_string(lo) + ".." + std::to_string(hi);
        return false;
    }
    return true;
}

/// "file", "file:B" or "file:1" (a drive suffix only when the rest is not a Windows drive letter path)
bool DiskArg(const std::string& text, MediaArg& media, std::string& error)
{
    media.kind = MediaKind::Disk;
    media.path = text;
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon + 2 != text.size() || colon < 2)
        return true;
    const char d = static_cast<char>(std::toupper(static_cast<unsigned char>(text.back())));
    if (d >= 'A' && d <= 'D')
        media.drive = static_cast<uint8_t>(d - 'A');
    else if (d >= '0' && d <= '3')
        media.drive = static_cast<uint8_t>(d - '0');
    else
    {
        error = "--disk: the drive after ':' is A..D";
        return false;
    }
    media.path = text.substr(0, colon);
    return true;
}

}  // namespace

bool ParseKeys(const std::string& text, std::vector<KeyEvent>& events, std::string& error)
{
    size_t start = 0;
    while (start <= text.size())
    {
        const size_t comma = text.find(',', start);
        const std::string item = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        start = comma == std::string::npos ? text.size() + 1 : comma + 1;
        if (item.empty())
            continue;
        const size_t colon = item.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 == item.size())
        {
            error = "--keys: '" + item + "' is not frame:KEY[*hold]";
            return false;
        }
        KeyEvent event;
        int64_t frame = 0;
        if (!Integer("--keys", item.substr(0, colon), 0, 200000, frame, error))
            return false;
        event.frame = static_cast<uint32_t>(frame);
        std::string key = item.substr(colon + 1);
        const size_t star = key.find('*');
        if (star != std::string::npos)
        {
            int64_t hold = 0;
            if (!Integer("--keys", key.substr(star + 1), 1, 200000, hold, error))
                return false;
            event.hold = static_cast<uint32_t>(hold);
            key.resize(star);
        }
        if (key.empty() || key.find_first_of(" \t:") != std::string::npos)
        {
            error = "--keys: '" + item + "' has no key name";
            return false;
        }
        event.key = key;
        events.push_back(std::move(event));
    }
    if (events.empty())
    {
        error = "--keys: no key events";
        return false;
    }
    return true;
}

std::string ResolveOutput(const std::string& outDir, const std::string& path)
{
    if (path.empty())
        return path;
    const std::filesystem::path p = FileHelper::ToFsPath(path);
    if (p.is_absolute() || outDir.empty())
        return path;
    return FileHelper::FromFsPath(FileHelper::ToFsPath(outDir) / p);
}

bool Parse(const std::vector<std::string>& args, Options& o, std::string& error)
{
    // An option's value: the next argument, or the text after '=' (--frames=100)
    size_t i = 0;
    std::string inlineValue;
    bool hasInline = false;
    auto value = [&](const std::string& name, std::string& out) {
        if (hasInline)
        {
            out = inlineValue;
            hasInline = false;
            return true;
        }
        if (i + 1 >= args.size())
        {
            error = name + " needs a value";
            return false;
        }
        out = args[++i];
        return true;
    };
    auto integer = [&](const std::string& name, int64_t lo, int64_t hi, int64_t& out) {
        std::string text;
        return value(name, text) && Integer(name, text, lo, hi, out, error);
    };
    auto text = [&](const std::string& name, std::string& out) {
        if (!value(name, out))
            return false;
        if (out.empty())
        {
            error = name + " needs a non-empty value";
            return false;
        }
        return true;
    };

    using Handler = std::function<bool(const std::string&)>;
    const std::map<std::string, Handler> handlers = {
        {"--help",
         [&](const std::string&) {
             o.help = true;
             return true;
         }},
        {"-h",
         [&](const std::string&) {
             o.help = true;
             return true;
         }},
        {"--version",
         [&](const std::string&) {
             o.version = true;
             return true;
         }},
        {"--model", [&](const std::string& n) { return text(n, o.model); }},
        {"--ram",
         [&](const std::string& n) {
             int64_t v = 0;
             if (!integer(n, 16, 16384, v))
                 return false;
             o.ramKb = static_cast<uint32_t>(v);
             return true;
         }},
        {"--data-dir", [&](const std::string& n) { return text(n, o.dataDir); }},
        {"--snapshot",
         [&](const std::string& n) {
             MediaArg m{MediaKind::Snapshot, {}, 0};
             if (!text(n, m.path))
                 return false;
             o.media.push_back(m);
             return true;
         }},
        {"--tape",
         [&](const std::string& n) {
             MediaArg m{MediaKind::Tape, {}, 0};
             if (!text(n, m.path))
                 return false;
             o.media.push_back(m);
             return true;
         }},
        {"--disk",
         [&](const std::string& n) {
             std::string v;
             MediaArg m;
             if (!text(n, v) || !DiskArg(v, m, error))
                 return false;
             o.media.push_back(m);
             return true;
         }},
        {"--no-autostart",
         [&](const std::string&) {
             o.autostart = false;
             return true;
         }},
        {"--tstates",
         [&](const std::string& n) {
             int64_t v = 0;
             if (!integer(n, 1, INT64_MAX, v))
                 return false;
             o.tstates = static_cast<uint64_t>(v);
             return true;
         }},
        {"--frames",
         [&](const std::string& n) {
             int64_t v = 0;
             if (!integer(n, 1, 100000000, v))
                 return false;
             o.frames = static_cast<uint32_t>(v);
             return true;
         }},
        {"--seconds",
         [&](const std::string& n) {
             std::string v;
             if (!value(n, v))
                 return false;
             char* end = nullptr;
             const double s = std::strtod(v.c_str(), &end);
             if (v.empty() || end == nullptr || *end != '\0' || !std::isfinite(s) || s <= 0 || s > 2000000)
             {
                 error = n + ": '" + v + "' is not a number of seconds";
                 return false;
             }
             o.seconds = s;
             return true;
         }},
        {"--until-pc",
         [&](const std::string& n) {
             std::string v;
             if (!value(n, v))
                 return false;
             const size_t at = v.find('@');
             int64_t pc = 0;
             if (!Integer(n, v.substr(0, at), 0, 0xFFFF, pc, error))
                 return false;
             o.untilPc = static_cast<uint16_t>(pc);
             if (at != std::string::npos)
             {
                 int64_t page = 0;
                 if (!Integer(n, v.substr(at + 1), 0, 0xFFFF, page, error))
                     return false;
                 o.untilPage = static_cast<uint16_t>(page);
             }
             return true;
         }},
        {"--until-text", [&](const std::string& n) { return text(n, o.untilText); }},
        {"--until-screen",
         [&](const std::string& n) {
             std::string v;
             if (!value(n, v))
                 return false;
             int64_t frames = 50;
             if (v.rfind("stable", 0) != 0 ||
                 (v.size() > 6 && (v[6] != ':' || !Integer(n, v.substr(7), 1, 100000, frames, error))))
             {
                 if (error.empty())
                     error = n + ": stable or stable:N (frames)";
                 return false;
             }
             o.untilStable = static_cast<uint32_t>(frames);
             return true;
         }},
        {"--until-if", [&](const std::string& n) { return text(n, o.untilIf); }},
        {"--max-frames",
         [&](const std::string& n) {
             int64_t v = 0;
             if (!integer(n, 1, 200000, v))  // one plan step's limit (plan::kMaxRunFrames)
                 return false;
             o.maxFrames = static_cast<uint32_t>(v);
             return true;
         }},
        {"--keys",
         [&](const std::string& n) {
             std::string v;
             return text(n, v) && ParseKeys(v, o.keys, error);
         }},
        {"--labels",
         [&](const std::string& n) {
             std::string v;
             if (!text(n, v))
                 return false;
             o.labels.push_back(v);
             return true;
         }},
        {"--out-dir", [&](const std::string& n) { return text(n, o.outDir); }},
        {"--status", [&](const std::string& n) { return text(n, o.status); }},
        {"--sound",
         [&](const std::string&) {
             o.sound = true;
             return true;
         }},
        {"--no-status",
         [&](const std::string&) {
             o.noStatus = true;
             return true;
         }},
        {"--screenshot", [&](const std::string& n) { return text(n, o.screenshot); }},
        {"--checkpoint", [&](const std::string& n) { return text(n, o.checkpoint); }},
        {"--audio", [&](const std::string& n) { return text(n, o.audio); }},
        {"--plan", [&](const std::string& n) { return text(n, o.plan); }},
        {"--plan-out", [&](const std::string& n) { return text(n, o.planOut); }},
        {"--verbose",
         [&](const std::string&) {
             o.verbosity = std::min(o.verbosity + 1, 2);
             return true;
         }},
        {"-v",
         [&](const std::string&) {
             o.verbosity = std::min(o.verbosity + 1, 2);
             return true;
         }},
    };
    static const char* const kFlags[] = {"--help",      "-h",      "--version", "--no-autostart",
                                         "--no-status", "--sound", "--verbose", "-v"};

    for (i = 0; i < args.size(); ++i)
    {
        std::string arg = args[i];
        hasInline = false;
        if (arg.size() > 2 && arg.compare(0, 2, "--") == 0)
        {
            const size_t eq = arg.find('=');
            if (eq != std::string::npos)
            {
                inlineValue = arg.substr(eq + 1);
                hasInline = true;
                arg.resize(eq);
            }
        }
        if (arg.empty() || arg[0] != '-' || arg == "-")
        {
            o.media.push_back(MediaArg{MediaKind::Auto, args[i], 0});
            continue;
        }
        const auto handler = handlers.find(arg);
        if (handler == handlers.end())
        {
            error = "unknown option '" + arg + "' (--help lists them)";
            return false;
        }
        if (hasInline)
        {
            for (const char* flag : kFlags)
            {
                if (arg == flag)
                {
                    error = arg + " takes no value";
                    return false;
                }
            }
        }
        if (!handler->second(arg))
            return false;
    }
    if (o.help || o.version)
        return true;

    // Compatibility, before anything runs
    const int counted = (o.tstates ? 1 : 0) + (o.frames ? 1 : 0) + (o.seconds ? 1 : 0);
    if (counted > 1)
    {
        error = "give one of --tstates, --frames, --seconds";
        return false;
    }
    if (counted == 1 && o.HasUntil())
    {
        error = "--until-* runs are capped by --max-frames, not by --tstates / --frames / --seconds";
        return false;
    }
    if (o.untilPc && (!o.untilText.empty() || o.untilStable || !o.untilIf.empty()))
    {
        error = "--until-pc cannot be combined with --until-text / --until-screen / --until-if";
        return false;
    }
    if (o.untilPage && !o.untilPc)
    {
        error = "a page needs --until-pc ADDR@PAGE";
        return false;
    }
    if (!o.plan.empty() && o.HasBudget())
    {
        error = "--plan runs its own steps: no --tstates / --frames / --seconds / --until-*";
        return false;
    }
    if (o.plan.empty() && !o.HasBudget())
    {
        error =
            "a budget is required: --frames, --seconds, --tstates, --until-pc, --until-text, --until-screen, "
            "--until-if (or --plan)";
        return false;
    }
    if (!o.planOut.empty() && o.plan.empty())
    {
        error = "--plan-out needs --plan";
        return false;
    }
    if (!o.keys.empty() && !o.plan.empty())
    {
        error = "--keys goes with a budget; a plan has its own input steps";
        return false;
    }
    int snapshots = 0;
    for (const MediaArg& m : o.media)
        snapshots += m.kind == MediaKind::Snapshot ? 1 : 0;
    if (snapshots > 1)
    {
        error = "at most one --snapshot";
        return false;
    }
    return true;
}

std::string Usage()
{
    return R"(unreal-runner - run a ZX Spectrum program with no window, server or script: files and an exit code

Usage: unreal-runner [options] [file ...]
  A file is a snapshot, a tape or a disk by its extension (as --snapshot / --tape / --disk).

Machine:
  --model NAME           a model: 48K, 128K, PLUS2, PLUS2A, PLUS3, PENTAGON, P2666, SCORPION, PROFSCORP, GMX,
                         PROFI, PROFI3, ATM450, ATM710, ATM3 (ZX-Evo), TSL (TSCONF), NEXT, SPRINTER,
                         or a machine variant; default: the snapshot's, PENTAGON for a disk, else the config default
  --ram KB               the RAM size where the model has several
  --data-dir DIR         where configs/ and rom/ are when they are not beside the binary (also UNREAL_DATA_DIR)
Media:
  --snapshot F           sna, z80, szx, sp, nex, spg, ...
  --tape F               tap, tzx, pzx, wav, ...
  --disk F[:A-D]         trd, scl, fdi, udi, dsk, ...
  --no-autostart         only insert: no TR-DOS boot for a disk in A, no LOAD "" for a tape
Budget (one is required, except with --plan):
  --frames N | --seconds S | --tstates N
  --until-pc ADDR[@PAGE] stop before the instruction at ADDR (exit 1 if not reached within --max-frames)
  --until-text TEXT      the screen shows TEXT (ROM-font OCR)
  --until-screen stable[:N]  the screen held N frames (default 50)
  --until-if EXPR        a frame-end condition: M(#5C3A)=0, A=#FF, ...
  --max-frames N         the cap of the --until-* runs (default 3000)
Input:
  --keys LIST            frame:KEY[+KEY][*hold],...  e.g. 10:P*20,40:ENTER
Symbols:
  --labels F             a label file (repeatable)
Outputs (relative paths are under --out-dir):
  --out-dir DIR          default unreal-runner-out
  --status F             default status.json; --no-status for none
  --screenshot F         PNG of the last frame
  --checkpoint F         snapshot of the end state (format by extension; none: the best the machine has)
  --audio F              WAV of the whole run (sound is synthesized only with it, or with --sound)
  --sound                synthesize sound without --audio (the default skips it: nobody listens)
Plans:
  --plan F               run a test plan (JSON) instead of a budget
  --plan-out F           the plan's report as JSON
Other:
  -v, --verbose          more log (twice: info)
  --version, --help

Exit: 0 done / condition met / plan passed, 1 condition not met, 2 HALT with interrupts off, 3 input or output
error, 4 bad command line, 9 a plan step failed.
)";
}

}  // namespace runner
