#include "stdafx.h"

#include "listingparser.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/labels/symbolfiles.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "unrealasm/debuginfo/module.h"
#include "unrealasm/symbols/symbol.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace
{
using unrealasm::debuginfo::DebugModule;
using unrealasm::debuginfo::LineSpan;
using unrealasm::debuginfo::ReadResult;

bool ReadBytes(const std::string& path, std::vector<uint8_t>& bytes)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
        return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

/// The other debug file of the same build beside a path: "game.sld" / "game.sld.txt" (sjasmplus' default name) and
/// "game.lst"; "" when there is none
std::string PairOf(const std::string& path, bool isSld)
{
    namespace fs = std::filesystem;
    std::error_code error;
    fs::path base(path);
    std::vector<fs::path> candidates;
    if (isSld)
    {
        if (base.extension() == ".txt")
            base.replace_extension();   // game.sld.txt -> game.sld
        candidates.push_back(fs::path(base).replace_extension(".lst"));
    }
    else
    {
        candidates.push_back(fs::path(base).replace_extension(".sld"));
        candidates.push_back(fs::path(base).replace_extension(".sld.txt"));
        candidates.push_back(fs::path(path + ".sld.txt"));   // sjasmplus names it after the source: game.asm.sld.txt
    }
    for (const fs::path& candidate : candidates)
        if (candidate != fs::path(path) && fs::is_regular_file(candidate, error))
            return candidate.string();
    return {};
}

/// The lines of a source file the debug info names (relative to the debug file's folder), cached per file
class SourceFiles
{
public:
    explicit SourceFiles(std::string directory) : _directory(std::move(directory)) {}

    std::string Line(const std::string& file, uint32_t line)
    {
        if (file.empty() || line == 0)
            return {};
        auto it = _files.find(file);
        if (it == _files.end())
        {
            std::vector<std::string> lines;
            namespace fs = std::filesystem;
            const fs::path path = fs::path(file).is_absolute() || _directory.empty() ? fs::path(file) : fs::path(_directory) / file;
            std::ifstream in(path, std::ios::binary);
            std::string text;
            while (std::getline(in, text))
            {
                if (!text.empty() && text.back() == '\r')
                    text.pop_back();
                lines.push_back(text);
            }
            it = _files.emplace(file, std::move(lines)).first;
        }
        if (line > it->second.size())
            return {};
        std::string text = it->second[line - 1];
        const size_t first = text.find_first_not_of(" \t");
        return first == std::string::npos ? std::string() : text.substr(first);
    }

private:
    std::string _directory;
    std::unordered_map<std::string, std::vector<std::string>> _files;
};
}  // namespace

/// region <Constructors / Destructors>

ListingParser::ListingParser(EmulatorContext* context) : _module(std::make_unique<DebugModule>())
{
    _context = context;

    if (_context)
    {
        _logger = _context->pModuleLogger;
    }
}

ListingParser::~ListingParser()
{
    ResetState();   // the label manager may be gone already

    _context = nullptr;
    _logger = nullptr;
}

/// endregion </Constructors / Destructors>

/// region <File operations>

bool ListingParser::HasSld() const
{
    return _module->fromSld;
}

bool ListingParser::HasListingFile() const
{
    return _module->fromListing;
}

bool ListingParser::LoadListing(const std::string& path)
{
    std::unique_lock<std::shared_mutex> lock(_mutex);
    const bool loaded = LoadLocked(path);
    _generation.fetch_add(1, std::memory_order_acq_rel);
    return loaded;
}

bool ListingParser::LoadLocked(const std::string& path)
{
    DropPublishedLabels();
    ResetState();

    std::vector<uint8_t> bytes;
    if (!ReadBytes(path, bytes))
    {
        if (_logger)
            _logger->Error(_MODULE, _SUBMODULE, "ListingParser::LoadListing - cannot open file: %s", path.c_str());
        return false;
    }

    // Either file of a build, and the other one when it is beside it
    const bool isSld = unrealasm::debuginfo::IsSld(bytes);
    ReadResult result = isSld ? unrealasm::debuginfo::ReadSld(bytes) : unrealasm::debuginfo::ReadListing(bytes);
    if (!result.ok)
    {
        if (_logger)
            _logger->Error(_MODULE, _SUBMODULE, "ListingParser::LoadListing - no debug info read from: %s", path.c_str());
        return false;
    }
    _loadedFiles.push_back(path);
    const std::string pair = PairOf(path, isSld);
    std::vector<uint8_t> pairBytes;
    if (!pair.empty() && ReadBytes(pair, pairBytes) && unrealasm::debuginfo::IsSld(pairBytes) != isSld)
    {
        ReadResult other = isSld ? unrealasm::debuginfo::ReadListing(pairBytes) : unrealasm::debuginfo::ReadSld(pairBytes);
        if (other.ok)
        {
            result = isSld ? unrealasm::debuginfo::Merge(std::move(result), std::move(other))
                           : unrealasm::debuginfo::Merge(std::move(other), std::move(result));
            _loadedFiles.push_back(pair);
        }
    }
    for (const unrealasm::Diagnostic& diagnostic : result.diagnostics)
        if (_logger && diagnostic.severity != unrealasm::Severity::Info)
            _logger->Warning(_MODULE, _SUBMODULE, "ListingParser::LoadListing - %s: %s", path.c_str(), diagnostic.message.c_str());

    _sourcePath = path;
    *_module = std::move(result.module);
    BuildLines(std::filesystem::path(path).parent_path().string());
    if (_lines.empty())
    {
        if (_logger)
            _logger->Error(_MODULE, _SUBMODULE, "ListingParser::LoadListing - no source lines in: %s", path.c_str());
        DropPublishedLabels();
        ResetState();
        return false;
    }

    RecountStatistics();
    IndexMainFile();
    _loaded = true;
    PublishLabels();

    if (_logger)
        _logger->Info(_MODULE, _SUBMODULE, "ListingParser::LoadListing - %zu lines (%zu code lines, %zu bytes, range 0x%04X-0x%04X) from: %s%s%s",
                      _lines.size(), _codeLineCount, _totalBytes, _minAddress, _maxAddress, path.c_str(),
                      _loadedFiles.size() > 1 ? " + " : "", _loadedFiles.size() > 1 ? _loadedFiles[1].c_str() : "");

    return true;
}

void ListingParser::BuildLines(const std::string& directory)
{
    const DebugModule& m = *_module;
    SourceFiles sources(directory);
    _lineOfSpan.assign(m.spans.size(), -1);

    // The span into the line at `lineIndex` (pushed or about to be)
    auto addSpan = [this, &m](ListingLine& line, size_t lineIndex, uint32_t index) {
        const LineSpan& span = m.spans[index];
        if (!line.hasCode)
        {
            line.addressStart = static_cast<uint16_t>(span.address);
            line.page = span.page;
            line.hasCode = true;
        }
        line.addressStart = std::min<uint16_t>(line.addressStart, static_cast<uint16_t>(span.address));
        line.addressEnd = static_cast<uint16_t>(span.address + span.length - 1);
        line.bytes.insert(line.bytes.end(), span.bytes.begin(), span.bytes.end());
        _lineOfSpan[index] = static_cast<int32_t>(lineIndex);
    };

    // The listing's lines, with and without code
    for (const unrealasm::debuginfo::SourceLine& sourceLine : m.lines)
    {
        ListingLine line;
        line.lineNumber = static_cast<int>(sourceLine.line);
        line.file = m.File(sourceLine.file);
        line.source = sourceLine.text;
        if (sourceLine.hasAddress)
            line.addressStart = line.addressEnd = static_cast<uint16_t>(sourceLine.address);
        for (const uint32_t span : sourceLine.spans)
            addSpan(line, _lines.size(), span);
        _lines.push_back(std::move(line));
    }

    // Instructions no listing line holds (an SLD alone): one line per run of the same source line, its text from the
    // source file
    for (uint32_t i = 0; i < m.spans.size(); ++i)
    {
        if (_lineOfSpan[i] >= 0)
            continue;
        const LineSpan& span = m.spans[i];
        const bool sameAsLast = !_lines.empty() && i > 0 && _lineOfSpan[i - 1] == static_cast<int32_t>(_lines.size() - 1) &&
                                m.spans[i - 1].source.file == span.source.file && m.spans[i - 1].source.line == span.source.line;
        if (!sameAsLast)
        {
            ListingLine line;
            line.lineNumber = static_cast<int>(span.source.line);
            line.file = m.File(span.source.file);
            line.source = sources.Line(line.file, span.source.line);
            _lines.push_back(std::move(line));
        }
        addSpan(_lines.back(), _lines.size() - 1, i);
    }
}

void ListingParser::Clear()
{
    std::unique_lock<std::shared_mutex> lock(_mutex);
    DropPublishedLabels();
    ResetState();
    _generation.fetch_add(1, std::memory_order_acq_rel);
}

ListingSourceInfo ListingParser::SourceInfoAt(uint16_t address, int context) const
{
    ListingSourceInfo info;
    std::shared_lock<std::shared_mutex> lock(_mutex, std::try_to_lock);
    if (!lock.owns_lock())
    {
        info.busy = true;
        return info;
    }
    const ListingSource at = SourceAt(address);
    if (at.line == nullptr)
        return info;
    info.found = true;
    info.file = at.line->file;
    info.line = at.line->lineNumber;
    info.text = at.line->source;
    info.page = at.line->page;
    info.check = at.check;
    if (at.span != nullptr)
    {
        info.column = at.span->source.columnBegin;
        info.page = at.span->page;
        info.data = at.span->data;
        if (at.span->definition.Known())
        {
            info.macroFile = _module->File(at.span->definition.file);
            info.macroLine = static_cast<int>(at.span->definition.line);
        }
    }
    if (context > 0)
    {
        const int from = at.line->lineNumber - context;
        const int to = at.line->lineNumber + context;
        // One row per line number (a macro's expansion rows repeat the call's number), in order
        for (const ListingLine& line : _lines)
        {
            if (line.file != at.line->file || line.lineNumber < from || line.lineNumber > to)
                continue;
            const bool current = line.lineNumber == at.line->lineNumber;
            auto same = std::find_if(info.context.begin(), info.context.end(),
                                     [&line](const ListingSourceInfo::ContextLine& c) { return c.line == line.lineNumber; });
            if (same == info.context.end())
                info.context.push_back({line.lineNumber, line.source, current});
        }
        std::sort(info.context.begin(), info.context.end(),
                  [](const ListingSourceInfo::ContextLine& a, const ListingSourceInfo::ContextLine& b) { return a.line < b.line; });
    }
    return info;
}

void ListingParser::ResetState()
{
    _sourcePath.clear();
    _loadedFiles.clear();
    *_module = DebugModule{};
    _mainFile.clear();
    _labels.clear();
    _publishedSet.clear();
    _lines.clear();
    _lineOfSpan.clear();
    _indexByLineNumber.clear();
    _loaded = false;
    _minAddress = 0xFFFF;
    _maxAddress = 0;
    _codeLineCount = 0;
    _totalBytes = 0;
}

void ListingParser::PublishLabels()
{
    using namespace unrealasm::symbols;
    // GetLabels: CPU addresses (a page symbol at the window the source showed it in)
    for (const Symbol& symbol : _module->symbols.symbols)
    {
        ListingLabel label;
        label.name = symbol.name;
        label.value = symbol.window >= 0 ? static_cast<uint16_t>((symbol.window << 14) | (symbol.location.offset & 0x3FFF))
                                         : static_cast<uint16_t>(symbol.location.offset);
        label.kind = symbol.kind == SymbolKind::Const ? ListingLabel::Kind::Const
                     : symbol.kind == SymbolKind::Data ? ListingLabel::Kind::Data
                                                       : ListingLabel::Kind::Code;
        label.file = symbol.source.file;
        label.lineNumber = static_cast<int>(symbol.source.line);
        _labels.push_back(std::move(label));
    }

    LabelManager* manager = _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
    if (!manager || _module->symbols.symbols.empty())
        return;

    _publishedSet = std::string(LABEL_SET_PREFIX) + _sourcePath;
    Origin origin;
    origin.kind = "file";
    origin.where = _sourcePath;
    manager->DropSymbolSet(_publishedSet);
    manager->ImportRecords(std::vector<Symbol>(_module->symbols.symbols), SymbolImportRequest{}, _publishedSet,
                           "listing " + _sourcePath, origin);
}

void ListingParser::DropPublishedLabels()
{
    LabelManager* manager = _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
    if (manager && !_publishedSet.empty())
        manager->DropSymbolSet(_publishedSet);
    _publishedSet.clear();
}

/// endregion </File operations>

/// region <Line lookup>

bool ListingParser::ReadCompileByte(int32_t page, uint32_t address, uint8_t& value) const
{
    Memory* memory = _context != nullptr ? _context->pMemory : nullptr;
    const uint32_t pageSize = _module->model.pageSize;
    if (memory == nullptr || page < 0 || pageSize == 0)
        return false;
    const uint64_t physical = static_cast<uint64_t>(page) * pageSize + (address & (pageSize - 1));
    uint32_t ramPages = _context->config.ramsize >> 4;   // KB -> 16K pages
    if (ramPages == 0 || ramPages > MAX_RAM_PAGES)
        ramPages = MAX_RAM_PAGES;
    if ((physical >> 14) >= ramPages)
        return false;
    value = memory->RAMPageAddress(static_cast<uint16_t>(physical >> 14))[physical & 0x3FFF];
    return true;
}

ListingSource::Check ListingParser::CheckSpan(const LineSpan& span, bool& unmapped) const
{
    unmapped = false;
    Memory* memory = _context != nullptr ? _context->pMemory : nullptr;
    if (span.bytes.empty() || memory == nullptr)
        return ListingSource::Check::Unchecked;
    for (size_t i = 0; i < span.bytes.size(); ++i)
    {
        const uint32_t address = span.address + static_cast<uint32_t>(i);
        uint8_t value = 0;
        if (span.page >= 0 && _module->model.HasDevice())
        {
            if (!ReadCompileByte(span.page, address, value))
            {
                unmapped = true;
                return ListingSource::Check::Unchecked;
            }
        }
        else
        {
            // No page: the CPU view; a window with ROM in it holds no build
            if (address > 0xFFFF || memory->IsWindowRom(static_cast<uint8_t>(address >> 14)))
            {
                unmapped = true;
                return ListingSource::Check::Unchecked;
            }
            value = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(address));
        }
        if (value != span.bytes[i])
            return ListingSource::Check::Differs;
    }
    return ListingSource::Check::Match;
}

ListingSource ListingParser::SourceAt(uint16_t address) const
{
    ListingSource result;
    if (!_loaded)
        return result;
    Memory* memory = _context != nullptr ? _context->pMemory : nullptr;
    const DebugModule& m = *_module;
    bool unmapped = false;

    if (m.model.HasDevice() && memory != nullptr)
    {
        // The page the CPU sees at the address, in the build's page size
        uint8_t flip = 0;
        const ttd::PhysPage ram = memory->TtdKeyOf(address, flip);
        if (ram == ttd::kPhysPageNone)
            return result;   // ROM or the cache: no build's code
        const uint64_t physical = static_cast<uint64_t>(ram) * 0x4000 + ((address & 0x3FFFu) ^ (static_cast<uint32_t>(flip) << 13));
        const uint32_t pageSize = m.model.pageSize;
        result.span = m.Find(static_cast<int32_t>(physical / pageSize), static_cast<uint32_t>(physical % pageSize));
        if (result.span != nullptr)
            result.check = CheckSpan(*result.span, unmapped);
    }
    else
    {
        // A CPU view (a listing alone, or no machine): of the lines covering the address, the one whose bytes are there
        const std::vector<const LineSpan*> candidates = m.FindAll(address);
        for (const LineSpan* candidate : candidates)
        {
            const ListingSource::Check check = CheckSpan(*candidate, unmapped);
            if (result.span == nullptr || (check == ListingSource::Check::Match && result.check != ListingSource::Check::Match))
            {
                result.span = candidate;
                result.check = check;
            }
        }
    }
    result.line = LineOfSpan(result.span);
    return result;
}

const ListingLine* ListingParser::LineOfSpan(const LineSpan* span) const
{
    if (span == nullptr || _module->spans.empty() || span < _module->spans.data() || span >= _module->spans.data() + _module->spans.size())
        return nullptr;
    const int32_t index = _lineOfSpan[static_cast<size_t>(span - _module->spans.data())];
    return index >= 0 ? &_lines[static_cast<size_t>(index)] : nullptr;
}

const ListingLine* ListingParser::FindLineByAddress(uint16_t address) const
{
    return SourceAt(address).line;
}

ListingByteCheck ListingParser::CheckBytes() const
{
    ListingByteCheck check;
    for (const LineSpan& span : _module->spans)
    {
        bool unmapped = false;
        switch (CheckSpan(span, unmapped))
        {
            case ListingSource::Check::Match: check.matching++; break;
            case ListingSource::Check::Differs: check.differing++; break;
            case ListingSource::Check::Unchecked:
                if (unmapped)
                    check.unmapped++;
                else
                    check.unchecked++;
                break;
        }
    }
    return check;
}

const ListingLine* ListingParser::FindLineByNumber(int lineNumber) const
{
    auto it = _indexByLineNumber.find(lineNumber);
    if (it == _indexByLineNumber.end() || it->second >= _lines.size())
        return nullptr;

    return &_lines[it->second];
}

const ListingLine* ListingParser::FindNextCodeLine(int fromLineNumber) const
{
    for (auto it = _indexByLineNumber.lower_bound(fromLineNumber); it != _indexByLineNumber.end(); ++it)
    {
        if (it->second < _lines.size() && _lines[it->second].hasCode)
            return &_lines[it->second];
    }

    return nullptr;
}

const ListingLine* ListingParser::FindPrevCodeLine(int fromLineNumber) const
{
    auto it = _indexByLineNumber.upper_bound(fromLineNumber);
    while (it != _indexByLineNumber.begin())
    {
        --it;
        if (it->second < _lines.size() && _lines[it->second].hasCode)
            return &_lines[it->second];
    }

    return nullptr;
}

/// endregion </Line lookup>

/// region <Statistics>

void ListingParser::IndexMainFile()
{
    // The main file: the most code bytes (a wrapper that INCLUDEs the program has next to none)
    std::map<std::string, size_t> bytesByFile;
    for (const ListingLine& line : _lines)
        bytesByFile[line.file] += line.bytes.size() + 1;
    _mainFile.clear();
    size_t best = 0;
    for (const auto& [file, bytes] : bytesByFile)
        if (bytes > best)
        {
            best = bytes;
            _mainFile = file;
        }

    _indexByLineNumber.clear();
    for (size_t i = 0; i < _lines.size(); i++)
        if (_lines[i].file == _mainFile)
            _indexByLineNumber.emplace(_lines[i].lineNumber, i);
}

void ListingParser::RecountStatistics()
{
    _codeLineCount = 0;
    _totalBytes = 0;
    _minAddress = 0xFFFF;
    _maxAddress = 0;

    for (const auto& line : _lines)
    {
        if (line.hasCode)
            _codeLineCount++;
    }
    for (const LineSpan& span : _module->spans)
    {
        _totalBytes += span.length;
        const uint32_t last = span.address + span.length - 1;
        _minAddress = std::min<uint16_t>(_minAddress, static_cast<uint16_t>(span.address));
        if (last <= 0xFFFF)
            _maxAddress = std::max<uint16_t>(_maxAddress, static_cast<uint16_t>(last));
    }
}

/// endregion </Statistics>
