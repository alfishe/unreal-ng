// The debug-info model's lookups and the SLD + listing merge (phase1-debuginfo-plan.md §3.1)
#include "unrealasm/debuginfo/module.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <map>
#include <utility>

namespace unrealasm::debuginfo
{
namespace
{
/// Spans looked at below a lookup's position: overlapping spans of one page (two builds of a CPU window in a
/// listing without pages) are this close in the index
constexpr size_t kOverlapReach = 64;

std::string_view BaseName(std::string_view path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}
}  // namespace

uint32_t DebugModule::AddFile(std::string_view path)
{
    for (size_t i = 0; i < files.size(); ++i)
        if (files[i] == path)
            return static_cast<uint32_t>(i);
    files.emplace_back(path);
    return static_cast<uint32_t>(files.size() - 1);
}

const std::string& DebugModule::File(uint32_t index) const
{
    static const std::string kNone;
    return index < files.size() ? files[index] : kNone;
}

uint32_t DebugModule::Key(const LineSpan& span) const
{
    const uint32_t offset = model.HasDevice() && span.page >= 0 ? span.address & (model.pageSize - 1) : span.address & 0xFFFF;
    return (static_cast<uint32_t>(span.page + 1) << 16) | offset;
}

void DebugModule::BuildIndex()
{
    _index.resize(spans.size());
    for (size_t i = 0; i < spans.size(); ++i)
        _index[i] = static_cast<uint32_t>(i);
    std::stable_sort(_index.begin(), _index.end(), [this](uint32_t a, uint32_t b) { return Key(spans[a]) < Key(spans[b]); });
}

const LineSpan* DebugModule::Find(int32_t page, uint32_t address) const
{
    LineSpan probe;
    probe.page = page;
    probe.address = address;
    const uint32_t key = Key(probe);
    auto it = std::upper_bound(_index.begin(), _index.end(), key, [this](uint32_t k, uint32_t i) { return k < Key(spans[i]); });
    for (size_t reach = 0; it != _index.begin() && reach < kOverlapReach; ++reach)
    {
        --it;
        const LineSpan& span = spans[*it];
        const uint32_t start = Key(span);
        if (start >> 16 != key >> 16)
            break;   // another page
        if (key < start + span.length)
            return &span;
    }
    return nullptr;
}

std::vector<const LineSpan*> DebugModule::FindAll(uint32_t address) const
{
    std::vector<const LineSpan*> found;
    LineSpan probe;
    probe.address = address;
    int32_t lastPage = -2;
    for (const uint32_t i : _index)
    {
        // One lookup per page the module has (the index is sorted by page)
        const int32_t page = spans[i].page;
        if (page == lastPage)
            continue;
        lastPage = page;
        probe.page = page;
        const uint32_t key = Key(probe);
        auto it = std::upper_bound(_index.begin(), _index.end(), key, [this](uint32_t k, uint32_t j) { return k < Key(spans[j]); });
        for (size_t reach = 0; it != _index.begin() && reach < kOverlapReach; ++reach)
        {
            --it;
            const LineSpan& span = spans[*it];
            const uint32_t start = Key(span);
            if (start >> 16 != key >> 16)
                break;
            if (key < start + span.length && span.address <= address && address < span.address + span.length)
                found.push_back(&span);
        }
    }
    return found;
}

const SourceLine* DebugModule::FindLine(uint32_t file, uint32_t line) const
{
    for (const SourceLine& l : lines)
        if (l.file == file && l.line == line)
            return &l;
    return nullptr;
}

size_t DebugModule::ByteCount() const
{
    size_t count = 0;
    for (const LineSpan& span : spans)
        count += span.length;
    return count;
}

ReadResult Merge(ReadResult sld, ReadResult listing)
{
    if (!sld.ok)
        return listing;
    if (!listing.ok)
        return sld;
    ReadResult result;
    result.ok = true;
    result.diagnostics = std::move(sld.diagnostics);
    result.diagnostics.insert(result.diagnostics.end(), listing.diagnostics.begin(), listing.diagnostics.end());
    DebugModule& out = result.module;
    DebugModule& s = sld.module;
    DebugModule& l = listing.module;
    out.files = s.files;
    out.model = s.model;
    out.keywords = std::move(s.keywords);
    out.keywordNames = std::move(s.keywordNames);
    out.symbols = std::move(s.symbols);
    out.fromSld = true;
    out.fromListing = true;

    // The listing's files as the SLD names them: the same path, else the same name when only one SLD file has it
    std::vector<uint32_t> fileMap(l.files.size(), kNoFile);
    for (size_t i = 0; i < l.files.size(); ++i)
    {
        for (size_t j = 0; j < s.files.size() && fileMap[i] == kNoFile; ++j)
            if (s.files[j] == l.files[i])
                fileMap[i] = static_cast<uint32_t>(j);
        if (fileMap[i] != kNoFile)
            continue;
        uint32_t byName = kNoFile;
        size_t matches = 0;
        for (size_t j = 0; j < s.files.size(); ++j)
            if (BaseName(s.files[j]) == BaseName(l.files[i]))
            {
                byName = static_cast<uint32_t>(j);
                matches++;
            }
        fileMap[i] = matches == 1 ? byName : out.AddFile(l.files[i]);
    }
    auto mapFile = [&fileMap](uint32_t file) { return file < fileMap.size() ? fileMap[file] : kNoFile; };

    // The SLD instructions of each source line, in emission order
    std::map<std::pair<uint32_t, uint32_t>, std::vector<size_t>> byLine;
    for (size_t i = 0; i < s.spans.size(); ++i)
        byLine[{s.spans[i].source.file, s.spans[i].source.line}].push_back(i);
    std::vector<bool> used(s.spans.size(), false);

    // Walk the listing in order: each run of bytes takes the SLD instructions inside it (bytes from the listing), the
    // bytes no instruction covers become data spans on the page of the instructions around them
    int32_t currentPage = -1;
    bool pageKnown = false;
    std::vector<size_t> pendingData;   // data spans waiting for a page
    for (const SourceLine& sourceLine : l.lines)
    {
        SourceLine line;
        line.file = mapFile(sourceLine.file);
        line.line = sourceLine.line;
        line.text = sourceLine.text;
        line.address = sourceLine.address;
        line.hasAddress = sourceLine.hasAddress;
        for (const uint32_t listingSpan : sourceLine.spans)
        {
            const LineSpan& run = l.spans[listingSpan];
            const uint32_t runEnd = run.address + run.length;
            std::vector<size_t> inside;
            const auto it = byLine.find({line.file, line.line});
            if (it != byLine.end())
                for (const size_t i : it->second)
                    if (!used[i] && s.spans[i].address >= run.address && s.spans[i].address < runEnd)
                        inside.push_back(i);
            std::sort(inside.begin(), inside.end(), [&s](size_t a, size_t b) { return s.spans[a].address < s.spans[b].address; });
            uint32_t at = run.address;
            auto addData = [&](uint32_t from, uint32_t to) {
                if (from >= to)
                    return;
                LineSpan data;
                data.page = currentPage;
                data.address = from;
                data.length = static_cast<uint16_t>(to - from);
                data.data = true;
                data.source.file = line.file;
                data.source.line = line.line;
                data.bytes.assign(run.bytes.begin() + static_cast<std::ptrdiff_t>(from - run.address),
                                  run.bytes.begin() + static_cast<std::ptrdiff_t>(to - run.address));
                line.spans.push_back(static_cast<uint32_t>(out.spans.size()));
                if (!pageKnown)
                    pendingData.push_back(out.spans.size());
                out.spans.push_back(std::move(data));
            };
            for (size_t k = 0; k < inside.size(); ++k)
            {
                LineSpan span = s.spans[inside[k]];
                used[inside[k]] = true;
                addData(at, span.address);
                const uint32_t end = k + 1 < inside.size() ? s.spans[inside[k + 1]].address : runEnd;
                span.length = static_cast<uint16_t>(end - span.address);
                span.bytes.assign(run.bytes.begin() + static_cast<std::ptrdiff_t>(span.address - run.address),
                                  run.bytes.begin() + static_cast<std::ptrdiff_t>(end - run.address));
                at = end;
                if (!pageKnown || currentPage != span.page)
                {
                    currentPage = span.page;
                    if (!pageKnown)
                        for (const size_t pending : pendingData)
                            out.spans[pending].page = currentPage;   // data before the first instruction
                    pendingData.clear();
                    pageKnown = true;
                }
                line.spans.push_back(static_cast<uint32_t>(out.spans.size()));
                out.spans.push_back(std::move(span));
            }
            addData(at, runEnd);
        }
        out.lines.push_back(std::move(line));
    }

    // Instructions the listing does not show keep their guessed lengths
    size_t unmatched = 0;
    for (size_t i = 0; i < s.spans.size(); ++i)
        if (!used[i])
        {
            out.spans.push_back(s.spans[i]);
            unmatched++;
        }
    if (unmatched > 0)
        result.diagnostics.push_back({Severity::Warning, 0, 0,
                                      std::to_string(unmatched) + " SLD instructions are not in the listing (another build?)"});

    out.BuildIndex();
    return result;
}
}  // namespace unrealasm::debuginfo
