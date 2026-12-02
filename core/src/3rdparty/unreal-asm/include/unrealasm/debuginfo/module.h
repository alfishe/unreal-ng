#pragma once
// Source-level debug info of one build (docs/inprogress/2026-09-21-devtools-roadmap/phase1-debuginfo-plan.md §3.1):
// which bytes at which compile page and address came from which source line, read from sjasmplus SLD (`--sld`:
// pages, columns, macro origin, comment keywords) and listing (`--lst`: bytes, source text) files, alone or merged.
// Standard C++ only; the emulator binds compile pages to its memory and compares the bytes (staleness).
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "unrealasm/diagnostics.h"
#include "unrealasm/symbols/symbol.h"

namespace unrealasm::debuginfo
{
inline constexpr uint32_t kNoFile = std::numeric_limits<uint32_t>::max();

/// The assembler's device model (SLD `Z` record); pageSize 0 = no device (addresses are CPU addresses)
struct CompileMemoryModel
{
    uint32_t pageSize = 0;
    uint32_t pageCount = 0;
    std::vector<uint32_t> slots;   ///< slot start addresses
    bool HasDevice() const { return pageSize != 0; }
};

/// A place in a source file; file kNoFile = none
struct SourcePos
{
    uint32_t file = kNoFile;
    uint32_t line = 0;
    uint16_t columnBegin = 0;   ///< 1-based, 0 = unknown
    uint16_t columnEnd = 0;     ///< one past the part, 0 = to the end of the line
    bool Known() const { return file != kNoFile; }
};

/// A run of emitted bytes one source line made: an instruction (SLD `T` record) or a listing row run
struct LineSpan
{
    int32_t page = -1;            ///< compile page; -1 = no page known (a CPU address)
    uint32_t address = 0;         ///< CPU address at compile time
    uint16_t length = 0;          ///< bytes (at least 1)
    bool data = false;            ///< data the listing showed (no instruction record)
    SourcePos source;             ///< the line that emitted it (the macro call for an expansion)
    SourcePos definition;         ///< the macro line it was defined at, when it came from a macro
    std::vector<uint8_t> bytes;   ///< what the build emitted (size == length) when a listing gave it, else empty
};

/// A line of the listing, with or without code
struct SourceLine
{
    uint32_t file = kNoFile;
    uint32_t line = 0;
    std::string text;
    uint32_t address = 0;         ///< the address of its first row that has one (a label-only line too)
    bool hasAddress = false;
    std::vector<uint32_t> spans;  ///< indices into DebugModule::spans (emission order)
};

/// A source comment with a registered keyword (SLD `K` record, `SLDOPT COMMENT`)
struct Keyword
{
    SourcePos source;
    int32_t page = -1;
    uint32_t address = 0;
    std::string text;
};

struct DebugModule
{
    std::vector<std::string> files;     ///< as the debug files name them
    CompileMemoryModel model;
    std::vector<LineSpan> spans;        ///< in emission order
    std::vector<SourceLine> lines;      ///< the listing's lines in order (empty without a listing)
    std::vector<Keyword> keywords;
    std::vector<std::string> keywordNames;   ///< the registered keywords (`K` KEYWORDS record)
    symbols::SymbolSet symbols;         ///< the labels (SLD `L` records, else the listing's label column)
    bool fromSld = false;
    bool fromListing = false;

    /// The index of a file, added when new
    uint32_t AddFile(std::string_view path);
    /// The file of an index ("" for kNoFile)
    const std::string& File(uint32_t index) const;
    /// Sorts the lookup index; Read* and Merge call it
    void BuildIndex();
    /// The span covering a byte: page -1 matches spans without a page; the offset is taken modulo the page size when
    /// the model has a device (so the slot does not matter)
    const LineSpan* Find(int32_t page, uint32_t address) const;
    /// Every span covering a CPU address, whatever its page (several when pages share a window)
    std::vector<const LineSpan*> FindAll(uint32_t address) const;
    /// The listing line of a file line, null when the listing has none
    const SourceLine* FindLine(uint32_t file, uint32_t line) const;
    /// Bytes emitted in all spans
    size_t ByteCount() const;

private:
    std::vector<uint32_t> _index;       ///< spans by (page, offset)
    uint32_t Key(const LineSpan& span) const;
};

struct ReadResult
{
    DebugModule module;
    Diagnostics diagnostics;
    bool ok = false;
};

/// True when the bytes start like an SLD file ("|SLD.data.version|")
bool IsSld(std::span<const uint8_t> bytes);
/// sjasmplus SLD version 1: `Z`, `T`, `K` and `L` records
ReadResult ReadSld(std::span<const uint8_t> bytes);
/// A listing: sjasmplus rows ("12+ 8000 C9  ret", "# file opened:") or basic ones ("8000: C9  ret"); pages unknown
ReadResult ReadListing(std::span<const uint8_t> bytes);
/// One build's SLD and listing: the SLD spans get the listing's bytes and the listing's data rows a page; files are
/// matched by path, else by name
ReadResult Merge(ReadResult sld, ReadResult listing);
}  // namespace unrealasm::debuginfo
