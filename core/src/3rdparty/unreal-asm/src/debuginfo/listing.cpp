// Listing files (phase1-debuginfo-plan.md §3.1): the row grammar the emulator's ListingParser had, moved here so the
// listing and SLD readers fill one model.
//
// Two row forms:
//   sjasmplus:  lineNum[+...] ADDR BB BB BB BB[...] source-text
//     - lineNum: decimal line of the current file; one '+' per INCLUDE level
//     - ADDR:    4 hex digits, no colon; the bytes field after it is 13 columns wide (up to 4 bytes, "..." when cut),
//                the source text starts in the column after it (a word in its first column is a label)
//     - "# file opened: NAME" / "# file closed: NAME" rows give the file the lines are of
//   basic:      [lineNum] [ADDR:] [BB BB ...] source-text
//     - ADDR:    1-8 hex digits followed by ':' — start address of the row's bytes
//     - BB:      exactly-2-hex-digit machine-code byte tokens
// Adjacent rows of one line (long DEFW/byte wraps, macro expansions) belong to one SourceLine; each run of adjacent
// bytes is a span. Rows with an address above 0xFFFF keep their text and make no span.
#include "unrealasm/debuginfo/module.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

namespace unrealasm::debuginfo
{
namespace
{
std::string TrimRight(std::string_view s)
{
    size_t end = s.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(s[end - 1])))
        end--;
    return std::string(s.substr(0, end));
}

/// The next blank-separated word from pos; returns where it starts (the end when there is none)
size_t NextToken(std::string_view line, size_t pos, std::string& token)
{
    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos])))
        pos++;
    const size_t start = pos;
    while (pos < line.size() && !std::isspace(static_cast<unsigned char>(line[pos])))
        pos++;
    token = std::string(line.substr(start, pos - start));
    return start;
}

bool IsHexDigit(char c)
{
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

bool IsHexString(std::string_view s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), IsHexDigit);
}

bool IsHexPair(std::string_view s)
{
    return s.size() == 2 && IsHexString(s);
}

bool IsAllDigits(std::string_view s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

uint32_t ParseHex(std::string_view s)
{
    uint32_t value = 0;
    for (const char c : s)
    {
        const int digit = std::isdigit(static_cast<unsigned char>(c)) ? c - '0' : std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
        value = (value << 4) | static_cast<uint32_t>(digit);
    }
    return value;
}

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
    for (const char c : digits)
    {
        const int digit = std::isdigit(static_cast<unsigned char>(c))    ? c - '0'
                          : std::isxdigit(static_cast<unsigned char>(c)) ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                                                                         : 99;
        if (digit >= base)
            return std::nullopt;
        value = value * static_cast<uint32_t>(base) + static_cast<uint32_t>(digit);
    }
    return value;
}

class ListingReader
{
public:
    explicit ListingReader(ReadResult& result) : _result(result), _module(result.module) {}

    void Row(std::string_view raw);
    void Finish();

private:
    void FindLabel(const std::string& sourceField, bool columnZeroIsLabel, uint32_t address, const SourceLine& line);
    void AddBytes(size_t lineIndex, uint32_t address, const std::vector<uint8_t>& bytes);

    ReadResult& _result;
    DebugModule& _module;
    std::vector<uint32_t> _files;     ///< "# file opened:" stack, innermost last
    std::string _parent;              ///< the last global label (local labels belong to it)
    size_t _prev = std::string::npos; ///< the line the previous row went to (continuation rows join it)
};

void ListingReader::Row(std::string_view rawView)
{
    std::string raw(rawView);
    if (!raw.empty() && raw.back() == '\r')
        raw.pop_back();

    static constexpr std::string_view kOpened = "# file opened: ";
    static constexpr std::string_view kClosed = "# file closed: ";
    if (raw.compare(0, kOpened.size(), kOpened) == 0)
    {
        _files.push_back(_module.AddFile(TrimRight(std::string_view(raw).substr(kOpened.size()))));
        _prev = std::string::npos;
        return;
    }
    if (raw.compare(0, kClosed.size(), kClosed) == 0)
    {
        if (!_files.empty())
            _files.pop_back();
        _prev = std::string::npos;
        return;
    }
    const uint32_t file = _files.empty() ? kNoFile : _files.back();

    // Token 1: optional decimal source line number ("12", or "12+" / "12++" inside INCLUDEs)
    std::string token;
    size_t pos = 0;
    const size_t t1Start = NextToken(raw, pos, token);
    if (token.empty())
        return;

    int64_t lineNumber = -1;
    size_t addrTokenStart = t1Start;
    std::string addrToken = token;
    std::string number = token;
    while (!number.empty() && number.back() == '+')
        number.pop_back();
    if (IsAllDigits(number) && number.size() <= 9)
    {
        lineNumber = std::stoll(number);
        pos = t1Start + token.size();
        addrTokenStart = NextToken(raw, pos, addrToken);   // the address ("XXXX:" basic, "XXXX" sjasmplus)
        pos = addrTokenStart + addrToken.size();
    }
    else
        pos = t1Start + token.size();

    bool hasAddress = false;
    bool sjasmRow = false;
    uint32_t address = 0;
    std::vector<uint8_t> rowBytes;
    std::string source;
    std::string sourceField;   // sjasmplus: the source column as printed (its first column tells a label)

    if (lineNumber >= 0 && addrToken.size() == 4 && IsHexString(addrToken))
    {
        // sjasmplus: a fixed-width bytes field after the address, then the source text
        constexpr size_t kBytesWidth = 13;   // "XX XX XX XX  "
        sjasmRow = true;
        hasAddress = true;
        address = ParseHex(addrToken);
        const size_t fieldStart = addrTokenStart + addrToken.size() + 1;
        const std::string field = fieldStart < raw.size() ? raw.substr(fieldStart, kBytesWidth) : std::string();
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
            rowBytes.push_back(static_cast<uint8_t>(ParseHex(token)));
            fpos = bStart + 2;
        }
        sourceField = fieldStart + kBytesWidth < raw.size() ? TrimRight(std::string_view(raw).substr(fieldStart + kBytesWidth)) : "";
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
            const std::string prefix = addrToken.substr(0, addrToken.size() - 1);
            if (!prefix.empty() && prefix.size() <= 8 && IsHexString(prefix))
            {
                address = ParseHex(prefix);
                hasAddress = true;
            }
            else
                pos = addrTokenStart;   // not an address: part of the source text
        }
        else if (!addrToken.empty())
            pos = addrTokenStart;

        // Byte tokens: exactly 2 hex digits each
        while (true)
        {
            const size_t bStart = NextToken(raw, pos, token);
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
            rowBytes.push_back(static_cast<uint8_t>(ParseHex(token)));
            pos = bStart + token.size();
        }
        source = TrimRight(std::string_view(raw).substr(std::min(pos, raw.size())));
    }

    // The line this row belongs to: the rows of one line follow each other
    std::vector<SourceLine>& lines = _module.lines;
    size_t lineIndex = lines.size();
    if (lineNumber >= 0)
    {
        if (_prev != std::string::npos && lines[_prev].line == static_cast<uint32_t>(lineNumber) && lines[_prev].file == file)
            lineIndex = _prev;
        else
        {
            SourceLine line;
            line.line = static_cast<uint32_t>(lineNumber);
            line.file = file;
            lines.push_back(std::move(line));
            lineIndex = lines.size() - 1;
        }
    }
    else if (hasAddress && !lines.empty())
        lineIndex = lines.size() - 1;   // an anonymous continuation row
    else
        return;
    const bool firstRow = lineIndex == lines.size() - 1 && lineIndex != _prev;
    _prev = lineIndex;

    if (hasAddress && !lines[lineIndex].hasAddress && address <= 0xFFFF)
    {
        lines[lineIndex].address = address;
        lines[lineIndex].hasAddress = true;
    }
    if (lines[lineIndex].text.empty() && !source.empty())
        lines[lineIndex].text = source;
    if (hasAddress && firstRow && !source.empty())
        FindLabel(sjasmRow ? sourceField : source, sjasmRow, address, lines[lineIndex]);
    if (hasAddress && !rowBytes.empty())
        AddBytes(lineIndex, address, rowBytes);
}

void ListingReader::AddBytes(size_t lineIndex, uint32_t address, const std::vector<uint8_t>& bytes)
{
    if (address > 0xFFFF)
        return;
    const size_t count = std::min<size_t>(bytes.size(), 0x10000 - address);
    SourceLine& line = _module.lines[lineIndex];
    if (!line.spans.empty())
    {
        LineSpan& last = _module.spans[line.spans.back()];
        if (last.address + last.length == address && last.length + count <= 0xFFFF)
        {
            last.bytes.insert(last.bytes.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(count));
            last.length = static_cast<uint16_t>(last.bytes.size());
            return;
        }
    }
    LineSpan span;
    span.address = address;
    span.bytes.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(count));
    span.length = static_cast<uint16_t>(count);
    span.source.file = line.file;
    span.source.line = line.line;
    line.spans.push_back(static_cast<uint32_t>(_module.spans.size()));
    _module.spans.push_back(std::move(span));
}

void ListingReader::FindLabel(const std::string& sourceField, bool columnZeroIsLabel, uint32_t address, const SourceLine& line)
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

    symbols::Symbol symbol;
    symbol.kind = symbols::SymbolKind::Code;
    uint32_t value = address & 0xFFFF;
    if (word == "equ" || word == "=" || word == "defl")
    {
        const std::optional<uint32_t> constant = PlainNumber(sourceField.substr(wordStart + word.size()));
        if (!constant || *constant > 0xFFFF)
            return;   // an expression: the listing does not print its value
        symbol.kind = symbols::SymbolKind::Const;
        symbol.location.space.kind = symbols::SpaceKind::Constant;
        value = *constant;
    }
    else
    {
        static const char* const kData[] = {"db",   "dw",   "dd",   "ds",   "dz",   "dm",   "dc",   "dg",    "dh",     "defb",  "defw",
                                            "defd", "defs", "defm", "defg", "defh", "byte", "word", "block", "abyte", "abytec", "abytez"};
        for (const char* data : kData)
            if (word == data)
                symbol.kind = symbols::SymbolKind::Data;
    }

    if (name[0] == '@')
        name = name.substr(1);   // sjasmplus: '@' makes a global label of a name
    else if (name[0] == '.')
    {
        if (_parent.empty())
            return;
        name = _parent + name;   // a local label belongs to the last global one
    }
    if (name.empty())
        return;
    if (symbol.kind != symbols::SymbolKind::Const && name.find('.') == std::string::npos)
        _parent = name;

    for (const symbols::Symbol& known : _module.symbols.symbols)
        if (known.name == name)
            return;   // the first definition wins (a file INCLUDEd twice)
    symbol.name = std::move(name);
    symbol.location.offset = value;
    symbol.source.file = _module.File(line.file);
    symbol.source.line = line.line;
    symbol.provenance.importer = "sjasmplus-lst";
    _module.symbols.symbols.push_back(std::move(symbol));
}

void ListingReader::Finish()
{
    _module.fromListing = true;
    _module.BuildIndex();
    _result.ok = !_module.lines.empty();
    if (!_result.ok)
        _result.diagnostics.push_back({Severity::Error, 0, 0, "no listing rows"});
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
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}
}  // namespace

ReadResult ReadListing(std::span<const uint8_t> bytes)
{
    ReadResult result;
    ListingReader reader(result);
    for (const std::string_view row : SplitLines(bytes))
        reader.Row(row);
    reader.Finish();
    return result;
}
}  // namespace unrealasm::debuginfo
