#include "stdafx.h"

#include "listingparser.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/labels/symbolfiles.h"
#include "emulator/emulatorcontext.h"
#include "unrealasm/symbols/symbol.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>

/// region <Constructors / Destructors>

ListingParser::ListingParser(EmulatorContext* context)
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

bool ListingParser::LoadListing(const std::string& path)
{
    Clear();

    std::ifstream file(path);
    if (!file.is_open())
    {
        if (_logger)
            _logger->Error(_MODULE, _SUBMODULE, "ListingParser::LoadListing - cannot open file: %s", path.c_str());
        return false;
    }

    _sourcePath = path;

    if (!ParseStream(file) || _lines.empty())
    {
        if (_logger)
            _logger->Error(_MODULE, _SUBMODULE, "ListingParser::LoadListing - no listing rows parsed from: %s", path.c_str());
        Clear();
        return false;
    }

    RecountStatistics();
    _loaded = true;
    PublishLabels();

    if (_logger)
        _logger->Info(_MODULE, _SUBMODULE, "ListingParser::LoadListing - %zu lines (%zu code lines, %zu bytes, range 0x%04X-0x%04X) from: %s",
                      _lines.size(), _codeLineCount, _totalBytes, _minAddress, _maxAddress, path.c_str());

    return true;
}

void ListingParser::Clear()
{
    DropPublishedLabels();
    ResetState();
}

void ListingParser::ResetState()
{
    _sourcePath.clear();
    _mainFile.clear();
    _labels.clear();
    _publishedSet.clear();
    _lines.clear();
    _indexByLineNumber.clear();
    _addressToLine.clear();
    _loaded = false;
    _minAddress = 0xFFFF;
    _maxAddress = 0;
    _codeLineCount = 0;
    _totalBytes = 0;
}

void ListingParser::PublishLabels()
{
    LabelManager* manager = _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
    if (!manager || _labels.empty())
        return;

    using namespace unrealasm::symbols;
    std::vector<Symbol> records;
    records.reserve(_labels.size());
    for (const ListingLabel& label : _labels)
    {
        Symbol symbol;
        symbol.name = label.name;
        symbol.location.offset = label.value;
        switch (label.kind)
        {
            case ListingLabel::Kind::Code: symbol.kind = SymbolKind::Code; break;
            case ListingLabel::Kind::Data: symbol.kind = SymbolKind::Data; break;
            case ListingLabel::Kind::Const:
                symbol.kind = SymbolKind::Const;
                symbol.location.space.kind = SpaceKind::Constant;
                break;
        }
        symbol.source.file = label.file;
        symbol.source.line = static_cast<uint32_t>(label.lineNumber);
        symbol.provenance.importer = "sjasmplus-lst";
        records.push_back(std::move(symbol));
    }

    _publishedSet = std::string(LABEL_SET_PREFIX) + _sourcePath;
    Origin origin;
    origin.kind = "file";
    origin.where = _sourcePath;
    manager->DropSymbolSet(_publishedSet);
    manager->ImportRecords(std::move(records), SymbolImportRequest{}, _publishedSet, "listing " + _sourcePath, origin);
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

const ListingLine* ListingParser::FindLineByAddress(uint16_t address) const
{
    if (!_loaded || _addressToLine.empty())
        return nullptr;

    int32_t index = _addressToLine[address];
    if (index < 0 || static_cast<size_t>(index) >= _lines.size())
        return nullptr;

    return &_lines[static_cast<size_t>(index)];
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

/// region <Parsing>

bool ListingParser::ParseStream(std::istream& input)
{
    // Byte-level address map: 64 KiB, -1 = not covered by any code line
    _addressToLine.assign(65536, -1);

    constexpr size_t kSjasmBytesWidth = 13;   // "XX XX XX XX  ": the source text starts after it
    std::vector<std::string> files;           // "# file opened:" stack, innermost last
    std::string parent;                       // the last global label (local labels belong to it)
    size_t prevIndex = std::string::npos;     // the line the previous row went to (continuation rows merge into it)

    std::string raw;
    while (std::getline(input, raw))
    {
        if (!raw.empty() && raw.back() == '\r')
            raw.pop_back();

        // sjasmplus names the file of the rows that follow
        static const std::string kOpened = "# file opened: ";
        static const std::string kClosed = "# file closed: ";
        if (raw.compare(0, kOpened.size(), kOpened) == 0)
        {
            files.push_back(TrimRight(raw.substr(kOpened.size())));
            prevIndex = std::string::npos;
            continue;
        }
        if (raw.compare(0, kClosed.size(), kClosed) == 0)
        {
            if (!files.empty())
                files.pop_back();
            prevIndex = std::string::npos;
            continue;
        }
        const std::string file = files.empty() ? std::string() : files.back();

        // Token 1: optional decimal source line number ("12", or "12+" / "12++" inside INCLUDEs)
        std::string token;
        size_t pos = 0;
        size_t t1Start = NextToken(raw, pos, token);
        if (token.empty())
            continue;

        int lineNumber = -1;
        size_t addrTokenStart = t1Start;
        std::string addrToken = token;

        std::string number = token;
        while (!number.empty() && number.back() == '+')
            number.pop_back();
        if (IsAllDigits(number) && number.size() <= 9)
        {
            lineNumber = std::stoi(number);
            pos = t1Start + token.size();

            // Token 2: the address ("XXXX:" basic, "XXXX" sjasmplus)
            addrTokenStart = NextToken(raw, pos, addrToken);
            pos = addrTokenStart + addrToken.size();
        }
        else
        {
            // No line number — row starts at the address token (if any)
            pos = t1Start + token.size();
        }

        bool hasAddress = false;
        bool sjasmRow = false;
        uint32_t address = 0;
        std::vector<uint8_t> rowBytes;
        std::string source;
        std::string sourceField;   // sjasmplus: the source column as printed (its first column tells a label)

        if (lineNumber >= 0 && addrToken.size() == 4 && IsHexString(addrToken))
        {
            // sjasmplus: a fixed-width bytes field after the address, then the source text
            sjasmRow = true;
            hasAddress = true;
            address = ParseHex32(addrToken);
            const size_t fieldStart = addrTokenStart + addrToken.size() + 1;
            const std::string field = fieldStart < raw.size() ? raw.substr(fieldStart, kSjasmBytesWidth) : std::string();
            size_t fpos = 0;
            while (true)
            {
                const size_t bStart = NextToken(field, fpos, token);
                if (token.empty())
                    break;
                if (token.size() > 3 && token.compare(token.size() - 3, 3, "...") == 0)
                    token.resize(token.size() - 3);   // the rest of a long DS / DB is not printed
                if (!IsHexPair(token))
                    break;
                rowBytes.push_back(static_cast<uint8_t>(ParseHex32(token)));
                fpos = bStart + 2;
            }
            sourceField = fieldStart + kSjasmBytesWidth < raw.size() ? TrimRight(raw.substr(fieldStart + kSjasmBytesWidth)) : "";
            size_t first = 0;
            while (first < sourceField.size() && std::isspace(static_cast<unsigned char>(sourceField[first])))
                first++;
            source = sourceField.substr(first);
        }
        else
        {
            // Optional address: 1-8 hex digits followed by ':'
            if (!addrToken.empty() && addrToken.back() == ':')
            {
                std::string prefix = addrToken.substr(0, addrToken.size() - 1);
                if (!prefix.empty() && prefix.size() <= 8 && IsHexString(prefix))
                {
                    address = ParseHex32(prefix);
                    hasAddress = true;
                }
                else
                {
                    // Looked like an address but is not — rewind so it stays part of the source text
                    pos = addrTokenStart;
                }
            }
            else if (!addrToken.empty())
            {
                // Not an address token — rewind so it stays part of the source text
                pos = addrTokenStart;
            }

            // Byte tokens: exactly 2 hex digits each
            while (true)
            {
                size_t bStart = NextToken(raw, pos, token);
                if (token.empty())
                {
                    pos = raw.size();
                    break;
                }
                if (!IsHexPair(token))
                {
                    pos = bStart;
                    break;
                }
                rowBytes.push_back(static_cast<uint8_t>(ParseHex32(token)));
                pos = bStart + token.size();
            }

            source = TrimRight(raw.substr(pos < raw.size() ? pos : raw.size()));
        }

        // Resolve the target ListingLine for this row: the rows of one line follow each other
        size_t lineIndex = _lines.size();
        if (lineNumber >= 0)
        {
            if (prevIndex != std::string::npos && _lines[prevIndex].lineNumber == lineNumber && _lines[prevIndex].file == file)
            {
                lineIndex = prevIndex;       // Continuation row — merge
            }
            else
            {
                ListingLine line;
                line.lineNumber = lineNumber;
                line.file = file;
                _lines.push_back(line);
                lineIndex = _lines.size() - 1;
            }
        }
        else if (hasAddress && !_lines.empty())
        {
            lineIndex = _lines.size() - 1;   // Anonymous continuation row — append to previous line
        }
        else
        {
            continue;                        // Nothing useful to record
        }
        const bool firstRow = lineIndex == _lines.size() - 1 && lineIndex != prevIndex;
        prevIndex = lineIndex;

        ListingLine& line = _lines[lineIndex];

        if (line.source.empty() && !source.empty())
            line.source = source;

        if (hasAddress && firstRow && !source.empty())
            FindLabel(sjasmRow ? sourceField : source, sjasmRow, static_cast<uint16_t>(address & 0xFFFF), line, parent);

        if (hasAddress)
        {
            if (!rowBytes.empty())
            {
                if (!line.hasCode)
                {
                    line.addressStart = static_cast<uint16_t>(address & 0xFFFF);
                    line.hasCode = true;
                }
                else if ((address & 0xFFFF) < line.addressStart)
                {
                    line.addressStart = static_cast<uint16_t>(address & 0xFFFF);
                }

                line.bytes.insert(line.bytes.end(), rowBytes.begin(), rowBytes.end());

                uint32_t last = address + static_cast<uint32_t>(rowBytes.size()) - 1;
                line.addressEnd = static_cast<uint16_t>(last & 0xFFFF);

                MapAddressRange(lineIndex, address, rowBytes.size());

                uint16_t start16 = static_cast<uint16_t>(address & 0xFFFF);
                if (start16 < _minAddress) _minAddress = start16;
                if ((last & 0xFFFF) > _maxAddress && last <= 0xFFFF) _maxAddress = static_cast<uint16_t>(last);
            }
            else if (!line.hasCode)
            {
                // Address without bytes (label-only row) — anchor only, no byte mapping
                line.addressStart = static_cast<uint16_t>(address & 0xFFFF);
                line.addressEnd = static_cast<uint16_t>(address & 0xFFFF);
            }
        }
    }

    IndexMainFile();
    return true;
}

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

namespace
{
bool IsLabelStart(char c)
{
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '@';
}

bool IsLabelChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '@' || c == '?' || c == '!' || c == '#';
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

/// A plain number as assemblers write it ($5800, #5800, 0x5800, 5800h, %101, 23); nullopt for an expression
std::optional<uint32_t> PlainNumber(std::string text)
{
    const size_t comment = text.find(';');
    if (comment != std::string::npos)
        text.resize(comment);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.pop_back();
    size_t first = 0;
    while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first])))
        first++;
    text = text.substr(first);
    if (text.empty())
        return std::nullopt;
    int base = 10;
    std::string digits = text;
    if (text[0] == '$' || text[0] == '#')
    {
        base = 16;
        digits = text.substr(1);
    }
    else if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        base = 16;
        digits = text.substr(2);
    }
    else if (text[0] == '%')
    {
        base = 2;
        digits = text.substr(1);
    }
    else if (text.size() > 1 && (text.back() == 'h' || text.back() == 'H') && std::isdigit(static_cast<unsigned char>(text[0])))
    {
        base = 16;
        digits = text.substr(0, text.size() - 1);
    }
    if (digits.empty() || digits.size() > 8)
        return std::nullopt;
    uint32_t value = 0;
    for (char c : digits)
    {
        const int digit = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                          : std::isxdigit(static_cast<unsigned char>(c)) ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                                                                        : 99;
        if (digit >= base)
            return std::nullopt;
        value = value * static_cast<uint32_t>(base) + static_cast<uint32_t>(digit);
    }
    return value;
}
}  // namespace

void ListingParser::FindLabel(const std::string& sourceField, bool columnZeroIsLabel, uint16_t address, const ListingLine& line,
                              std::string& parent)
{
    // sjasmplus: a word in the first source column is a label (with or without ':'); basic rows: "name:" first
    if (sourceField.empty() || !IsLabelStart(sourceField[0]))
        return;
    size_t end = 0;
    while (end < sourceField.size() && IsLabelChar(sourceField[end]))
        end++;
    std::string name = sourceField.substr(0, end);
    const bool colon = end < sourceField.size() && sourceField[end] == ':';
    if (!colon && !columnZeroIsLabel)
        return;

    // What follows the label decides its kind
    size_t pos = colon ? end + 1 : end;
    std::string word;
    const size_t wordStart = NextToken(sourceField, pos, word);
    word = Lower(word);

    ListingLabel label;
    label.kind = ListingLabel::Kind::Code;
    label.value = address;
    if (word == "equ" || word == "=" || word == "defl")
    {
        const std::optional<uint32_t> value = PlainNumber(sourceField.substr(wordStart + word.size()));
        if (!value || *value > 0xFFFF)
            return;   // an expression: the listing does not print its value
        label.kind = ListingLabel::Kind::Const;
        label.value = static_cast<uint16_t>(*value);
    }
    else
    {
        static const char* const kData[] = {"db", "dw", "dd", "ds", "dz", "dm", "dc", "dg", "dh", "defb", "defw", "defd",
                                            "defs", "defm", "defg", "defh", "byte", "word", "block", "abyte", "abytec", "abytez"};
        for (const char* data : kData)
            if (word == data)
                label.kind = ListingLabel::Kind::Data;
    }

    if (name[0] == '@')
        name = name.substr(1);   // sjasmplus: '@' makes a global label of a name
    else if (name[0] == '.')
    {
        if (parent.empty())
            return;
        name = parent + name;   // a local label belongs to the last global one
    }
    if (name.empty())
        return;
    if (label.kind != ListingLabel::Kind::Const && name.find('.') == std::string::npos)
        parent = name;

    for (const ListingLabel& known : _labels)
        if (known.name == name)
            return;   // the first definition wins (a file INCLUDEd twice)
    label.name = std::move(name);
    label.file = line.file;
    label.lineNumber = line.lineNumber;
    _labels.push_back(std::move(label));
}

void ListingParser::MapAddressRange(size_t lineIndex, uint32_t start, size_t count)
{
    for (size_t i = 0; i < count; i++)
    {
        uint32_t address = start + static_cast<uint32_t>(i);
        if (address > 0xFFFF)
            break;

        _addressToLine[address] = static_cast<int32_t>(lineIndex);
    }
}

void ListingParser::RecountStatistics()
{
    _codeLineCount = 0;
    _totalBytes = 0;

    for (const auto& line : _lines)
    {
        if (line.hasCode)
        {
            _codeLineCount++;
            _totalBytes += line.bytes.size();
        }
    }
}

/// endregion </Parsing>

/// region <Token helpers>

size_t ListingParser::NextToken(const std::string& line, size_t pos, std::string& token)
{
    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
        pos++;

    size_t start = pos;
    while (pos < line.size() && !std::isspace(static_cast<unsigned char>(line[pos])))
        pos++;

    token = line.substr(start, pos - start);

    // Return the token start so callers can reconstruct the source tail
    return start;
}

std::string ListingParser::TrimRight(const std::string& str)
{
    size_t end = str.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(str[end - 1])))
        end--;

    return str.substr(0, end);
}

bool ListingParser::IsAllDigits(const std::string& str)
{
    if (str.empty())
        return false;

    return std::all_of(str.begin(), str.end(), [](unsigned char c) { return std::isdigit(c); });
}

bool ListingParser::IsHexDigit(char c)
{
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isdigit(uc) || (uc >= 'a' && uc <= 'f') || (uc >= 'A' && uc <= 'F');
}

bool ListingParser::IsHexPair(const std::string& str)
{
    return str.size() == 2 && IsHexDigit(str[0]) && IsHexDigit(str[1]);
}

bool ListingParser::IsHexString(const std::string& str)
{
    if (str.empty())
        return false;

    return std::all_of(str.begin(), str.end(), [](char c) { return IsHexDigit(c); });
}

uint32_t ListingParser::ParseHex32(const std::string& str)
{
    uint32_t value = 0;

    for (char c : str)
    {
        value <<= 4;

        unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= '0' && uc <= '9')
            value |= static_cast<uint32_t>(uc - '0');
        else if (uc >= 'a' && uc <= 'f')
            value |= static_cast<uint32_t>(uc - 'a' + 10);
        else if (uc >= 'A' && uc <= 'F')
            value |= static_cast<uint32_t>(uc - 'A' + 10);
    }

    return value;
}

/// endregion </Token helpers>
