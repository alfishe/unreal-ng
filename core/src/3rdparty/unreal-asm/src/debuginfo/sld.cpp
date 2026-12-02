// sjasmplus SLD version 1 (phase1-debuginfo-plan.md §3.1, sjasmplus documentation "SLD data file format"):
//   <source file>|<line[:col[:col]]>|<definition file>|<definition line>|<page>|<value>|<type>|<data>
// `Z` the device model, `T` an instruction, `K` a keyword comment, `L` a label (read by the sjasmplus-sld symbol
// codec); `F` / `D` repeat the labels and are skipped. Control lines start with '|'; "||K|KEYWORDS|a,b" lists the
// registered keywords.
#include "unrealasm/debuginfo/module.h"

#include <algorithm>
#include <map>
#include <string>

#include "unrealasm/symbols/codec.h"

namespace unrealasm::debuginfo
{
namespace
{
std::vector<std::string_view> Split(std::string_view s, char by, size_t maxFields)
{
    std::vector<std::string_view> fields;
    size_t start = 0;
    while (fields.size() + 1 < maxFields)
    {
        const size_t at = s.find(by, start);
        if (at == std::string_view::npos)
            break;
        fields.push_back(s.substr(start, at - start));
        start = at + 1;
    }
    fields.push_back(s.substr(start));
    return fields;
}

bool ToInt(std::string_view s, int64_t& out)
{
    if (s.empty())
        return false;
    bool negative = false;
    size_t i = 0;
    if (s[0] == '-')
    {
        negative = true;
        i = 1;
    }
    if (i >= s.size() || s.size() - i > 12)
        return false;
    int64_t value = 0;
    for (; i < s.size(); ++i)
    {
        if (s[i] < '0' || s[i] > '9')
            return false;
        value = value * 10 + (s[i] - '0');
    }
    out = negative ? -value : value;
    return true;
}

/// "<line>[:<begin>[:<end>]]" into a position; false when the line is not a positive number
bool ParsePosition(std::string_view text, uint32_t file, SourcePos& pos)
{
    const std::vector<std::string_view> parts = Split(text, ':', 3);
    int64_t number = 0;
    if (!ToInt(parts[0], number) || number <= 0 || number > 0xFFFFFFF)
        return false;
    pos.file = file;
    pos.line = static_cast<uint32_t>(number);
    if (parts.size() > 1 && ToInt(parts[1], number) && number > 0 && number <= 0xFFFF)
        pos.columnBegin = static_cast<uint16_t>(number);
    if (parts.size() > 2 && ToInt(parts[2], number) && number > 0 && number <= 0xFFFF)
        pos.columnEnd = static_cast<uint16_t>(number);
    return true;
}

void ParseModel(std::string_view data, CompileMemoryModel& model)
{
    // pages.size:16384,pages.count:8,slots.count:4,slots.adr:0,16384,32768,49152
    std::string_view key;
    for (const std::string_view item : Split(data, ',', 1024))
    {
        std::string_view value = item;
        const size_t colon = item.find(':');
        if (colon != std::string_view::npos)
        {
            key = item.substr(0, colon);
            value = item.substr(colon + 1);
        }
        int64_t number = 0;
        if (!ToInt(value, number) || number < 0 || number > 0xFFFFFFFF)
            continue;
        if (key == "pages.size" && number > 0 && (number & (number - 1)) == 0)
            model.pageSize = static_cast<uint32_t>(number);
        else if (key == "pages.count")
            model.pageCount = static_cast<uint32_t>(number);
        else if (key == "slots.adr")
            model.slots.push_back(static_cast<uint32_t>(number));
    }
}

std::vector<std::string_view> SplitLines(std::span<const uint8_t> bytes)
{
    std::vector<std::string_view> lines;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos)
            end = text.size();
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lines.push_back(line);
        start = end + 1;
    }
    return lines;
}
}  // namespace

bool IsSld(std::span<const uint8_t> bytes)
{
    constexpr std::string_view kHead = "|SLD.data.version|";
    return bytes.size() >= kHead.size() && std::string_view(reinterpret_cast<const char*>(bytes.data()), kHead.size()) == kHead;
}

ReadResult ReadSld(std::span<const uint8_t> bytes)
{
    ReadResult result;
    DebugModule& module = result.module;
    const std::vector<std::string_view> lines = SplitLines(bytes);
    if (!IsSld(bytes))
    {
        result.diagnostics.push_back({Severity::Error, 1, 0, "no |SLD.data.version| line"});
        return result;
    }
    if (lines[0].substr(18) != "1")
        result.diagnostics.push_back({Severity::Warning, 1, 0, "SLD version " + std::string(lines[0].substr(18)) + " (read as version 1)"});

    // Label addresses bound the guessed lengths of instructions the listing does not give
    std::map<std::pair<int32_t, uint32_t>, bool> boundaries;
    for (size_t i = 1; i < lines.size(); ++i)
    {
        const std::string_view line = lines[i];
        constexpr std::string_view kKeywords = "||K|KEYWORDS|";
        if (line.substr(0, kKeywords.size()) == kKeywords)
        {
            for (const std::string_view name : Split(line.substr(kKeywords.size()), ',', 1024))
                if (!name.empty())
                    module.keywordNames.emplace_back(name);
            continue;
        }
        if (line.empty() || line[0] == '|')
            continue;   // a control or comment line
        const std::vector<std::string_view> f = Split(line, '|', 8);
        int64_t page = 0;
        int64_t value = 0;
        if (f.size() < 8 || f[6].size() != 1 || !ToInt(f[4], page) || !ToInt(f[5], value) || page < -1 || page > 0xFFFF)
        {
            result.diagnostics.push_back({Severity::Warning, static_cast<uint32_t>(i + 1), 0, "not an SLD line of eight fields"});
            continue;
        }
        const char type = f[6][0];
        if (type == 'Z')
        {
            ParseModel(f[7], module.model);
            continue;
        }
        if (type != 'T' && type != 'K' && type != 'L')
            continue;   // F / D repeat the L lines (deprecated)
        if (value < 0 || value > 0xFFFF)
            continue;   // an EQU beyond the address space, a label without an address
        if (type == 'L')
        {
            if (page >= 0)
                boundaries[{static_cast<int32_t>(page), static_cast<uint32_t>(value)}] = true;
            continue;
        }
        const uint32_t file = module.AddFile(f[0]);
        SourcePos source;
        if (!ParsePosition(f[1], file, source))
        {
            result.diagnostics.push_back({Severity::Warning, static_cast<uint32_t>(i + 1), 0, "no source line"});
            continue;
        }
        if (type == 'K')
        {
            Keyword keyword;
            keyword.source = source;
            keyword.page = static_cast<int32_t>(page);
            keyword.address = static_cast<uint32_t>(value);
            keyword.text = std::string(f[7]);
            module.keywords.push_back(std::move(keyword));
            continue;
        }
        LineSpan span;
        span.page = static_cast<int32_t>(page);
        span.address = static_cast<uint32_t>(value);
        span.source = source;
        if (f[3] != "0")
            ParsePosition(f[3], f[2].empty() ? file : module.AddFile(f[2]), span.definition);
        module.spans.push_back(std::move(span));
    }

    // Lengths: up to the next instruction or label of the page, at most 4 (the longest Z80 instruction). A listing
    // merged in gives the real ones
    std::vector<size_t> order(module.spans.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&module](size_t a, size_t b) {
        const LineSpan& x = module.spans[a];
        const LineSpan& y = module.spans[b];
        return x.page != y.page ? x.page < y.page : x.address < y.address;
    });
    for (size_t k = 0; k < order.size(); ++k)
    {
        LineSpan& span = module.spans[order[k]];
        uint32_t limit = span.address + 4;
        if (k + 1 < order.size() && module.spans[order[k + 1]].page == span.page)
            limit = std::min(limit, module.spans[order[k + 1]].address);
        const auto next = boundaries.upper_bound({span.page, span.address});
        if (next != boundaries.end() && next->first.first == span.page)
            limit = std::min(limit, next->first.second);
        span.length = static_cast<uint16_t>(std::max<uint32_t>(1, limit - span.address));
    }

    if (const symbols::ISymbolCodec* codec = symbols::SymbolCodecRegistry::Builtin().Find("sjasmplus-sld"))
    {
        symbols::SymbolDecodeResult labels = codec->Decode(bytes);
        if (labels.ok && !labels.file.sets.empty())
            module.symbols = std::move(labels.file.sets.front());
    }

    module.fromSld = true;
    module.BuildIndex();
    result.ok = true;
    return result;
}
}  // namespace unrealasm::debuginfo
