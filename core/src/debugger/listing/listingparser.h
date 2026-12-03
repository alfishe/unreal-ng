#pragma once
#include "stdafx.h"

#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <istream>

#include "emulator/platform.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>

// Forward declarations
class ModuleLogger;
class EmulatorContext;
namespace unrealasm::debuginfo
{
struct DebugModule;
struct LineSpan;
}  // namespace unrealasm::debuginfo

/// @brief Structure representing one logical source line of the loaded debug info
struct ListingLine
{
    // Member variables
    int lineNumber = 0;              // Source line number
    uint16_t addressStart = 0;       // First emitted byte address (valid when hasCode; a label-only line: its address)
    uint16_t addressEnd = 0;         // Last emitted byte address (inclusive, rows merged)
    std::vector<uint8_t> bytes;      // All emitted bytes (continuation rows merged; empty from an SLD without a listing)
    std::string source;              // Source text (the listing's, else the source file's line)
    std::string file;                // Source file the line is of ("" when the listing names none)
    bool hasCode = false;            // Line emits at least one byte
    int32_t page = -1;               // Compile page of its code (SLD), -1 when unknown

    ListingLine() = default;
    ~ListingLine() = default;
};

/// @brief A label the listing defines: `name:` (or a name in column 0) at the row's address, or `name equ <number>`
struct ListingLabel
{
    enum class Kind : uint8_t { Code, Data, Const };

    std::string name;                // Local labels (.loop) carry their parent: "main.loop"
    uint16_t value = 0;              // The address (Code / Data) or the constant
    Kind kind = Kind::Code;
    std::string file;
    int lineNumber = 0;
};

/// @brief The source of a byte as the machine holds it now (ListingParser::SourceAt)
struct ListingSource
{
    /// The bytes at the bound place against the build's: Unchecked without listing bytes or without a machine
    enum class Check : uint8_t { Unchecked, Match, Differs };

    const ListingLine* line = nullptr;                         // null: no line covers the byte
    const unrealasm::debuginfo::LineSpan* span = nullptr;      // the instruction or data run
    Check check = Check::Unchecked;
    bool Stale() const { return check == Check::Differs; }
};

/// @brief The source of a byte, copied (ListingParser::SourceInfoAt): safe to keep and use on any thread
struct ListingSourceInfo
{
    bool found = false;
    bool busy = false;         // a load held the lock: nothing read, ask again later (the GUI keeps what it shows)
    std::string file;
    int line = 0;
    int column = 0;            // 0: unknown (a listing alone)
    int32_t page = -1;         // the compile page, -1 without one
    std::string text;          // the source line
    std::string macroFile;     // where a macro's instruction is defined ("" outside macros)
    int macroLine = 0;
    bool data = false;         // a byte of a DB / DW run
    ListingSource::Check check = ListingSource::Check::Unchecked;
    /// The lines of the same file around it, when asked for (a tooltip's context); `current` marks its own
    struct ContextLine
    {
        int line = 0;
        std::string text;
        bool current = false;
    };
    std::vector<ContextLine> context;
    bool Stale() const { return check == ListingSource::Check::Differs; }
};

/// @brief Bytes of the loaded build against memory (ListingParser::CheckBytes): runs of emitted bytes
struct ListingByteCheck
{
    size_t matching = 0;     // the build's bytes are in memory at their page
    size_t differing = 0;    // other bytes there: another build, not loaded yet, overwritten
    size_t unmapped = 0;     // a CPU-address run whose window shows ROM, or a page the machine does not have
    size_t unchecked = 0;    // no bytes known (an SLD without its listing)
};

/// @brief Source-level debug info of one build: an sjasmplus listing (.lst), SLD (--sld) or both
/// (docs/inprogress/2026-09-21-devtools-roadmap/phase1-debuginfo-plan.md §3.2). Reading is unreal-asm's
/// (unrealasm/debuginfo/module.h); this binds it to the machine:
/// - a line of an SLD is found by the page mapped at an address: code in page 3 shows its lines while page 3 is at
///   #C000, never another page's code at the same address. Compile page = RAM page (16K pages); 8K pages (Next) as
///   halves of the 16K ones
/// - a listing without pages is a 64K view: when two lines cover an address (pages sharing a window), the one whose
///   bytes are in memory wins
/// - every line with known bytes is compared with memory: Differs (stale) when another build or other data is there
/// LoadListing takes either file by its content and the other one beside it ("game.sld" with "game.lst"). Line
/// numbers are per file: lookups by number (FindLineByNumber, FindNext/PrevCodeLine) take the main file, the one with
/// the most code bytes (the program a wrapper .asm INCLUDEs).
///
/// Threads: LoadListing and Clear take the lock exclusively. A reader on another thread than the loader (the GUI,
/// WebAPI, a script) holds ReadLock() while it uses the pointers and references the getters return, or uses
/// SourceInfoAt, which copies under the lock. Generation() changes with every load and clear (a cache key).
class ListingParser
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DEBUGGER;
    const uint16_t _SUBMODULE = PlatformDebuggerSubmodulesEnum::SUBMODULE_DEBUG_GENERIC;
    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    EmulatorContext* _context = nullptr;

    std::string _sourcePath;
    std::vector<std::string> _loadedFiles;         // the debug files read (the one asked for first)
    std::unique_ptr<unrealasm::debuginfo::DebugModule> _module;   // never null
    std::vector<ListingLine> _lines;
    std::vector<int32_t> _lineOfSpan;              // module span -> index into _lines
    std::map<int, size_t> _indexByLineNumber;      // line number of the main file -> index into _lines
    std::string _mainFile;
    std::vector<ListingLabel> _labels;
    std::string _publishedSet;                     // the label manager's set of the labels ("" = none)
    std::atomic<bool> _loaded{false};             // read without the lock (IsLoaded)
    uint16_t _minAddress = 0xFFFF;
    uint16_t _maxAddress = 0;
    size_t _codeLineCount = 0;
    size_t _totalBytes = 0;
    mutable std::shared_mutex _mutex;
    std::atomic<uint64_t> _generation{0};
    /// endregion </Fields>

    /// region <Constructors / destructors>
public:
    ListingParser(EmulatorContext* context);
    virtual ~ListingParser();
    /// endregion </Constructors / destructors>

    /// region <Methods>
public:
    // File operations
    bool LoadListing(const std::string& path);
    void Clear();
    /// Hold while using what the getters return from a thread other than the loader's
    std::shared_lock<std::shared_mutex> ReadLock() const { return std::shared_lock<std::shared_mutex>(_mutex); }
    /// Changes with every load and clear
    uint64_t Generation() const { return _generation.load(std::memory_order_acquire); }
    /// SourceAt copied under the lock: for any thread (the debuggers' source column). Never waits: while a load holds
    /// the lock it answers busy (a GUI thread must not wait for a load that waits for a source step)
    ListingSourceInfo SourceInfoAt(uint16_t address, int context = 0) const;
    bool IsLoaded() const { return _loaded; }
    const std::string& GetSourcePath() const { return _sourcePath; }
    /// The debug files read: the one asked for, then its pair when one was beside it
    const std::vector<std::string>& GetLoadedFiles() const { return _loadedFiles; }
    /// The model read (unrealasm/debuginfo/module.h)
    const unrealasm::debuginfo::DebugModule& GetModule() const { return *_module; }
    bool HasSld() const;
    bool HasListingFile() const;

    // Line lookup
    /// The source of the byte the CPU sees at an address now, with the byte check
    ListingSource SourceAt(uint16_t address) const;
    /// SourceAt's line
    const ListingLine* FindLineByAddress(uint16_t address) const;
    const ListingLine* FindLineByNumber(int lineNumber) const;
    /// The line of a module span (null when none)
    const ListingLine* LineOfSpan(const unrealasm::debuginfo::LineSpan* span) const;

    // Navigation — first line with emitted code at/after (or at/before) a line number
    const ListingLine* FindNextCodeLine(int fromLineNumber) const;
    const ListingLine* FindPrevCodeLine(int fromLineNumber) const;

    /// Every run of emitted bytes against memory now
    ListingByteCheck CheckBytes() const;

    // Statistics
    size_t GetLineCount() const { return _lines.size(); }
    size_t GetCodeLineCount() const { return _codeLineCount; }
    size_t GetTotalBytes() const { return _totalBytes; }
    uint16_t GetMinAddress() const { return _minAddress; }
    uint16_t GetMaxAddress() const { return _maxAddress; }
    const std::vector<ListingLine>& GetLines() const { return _lines; }
    /// The file line numbers refer to ("" when the listing names no file)
    const std::string& GetMainFile() const { return _mainFile; }
    /// The labels the debug info defines, in its order; LoadListing also puts them in the label manager as the
    /// symbol set "listing:<path>" (dropped with the listing)
    const std::vector<ListingLabel>& GetLabels() const { return _labels; }
    static constexpr const char* LABEL_SET_PREFIX = "listing:";

protected:
    bool LoadLocked(const std::string& path);
    void BuildLines(const std::string& directory);
    void RecountStatistics();
    void IndexMainFile();
    void PublishLabels();
    void DropPublishedLabels();
    void ResetState();
    /// The bytes of a span against memory: Match / Differs, Unchecked without bytes; unmapped when its page is not RAM
    /// the machine has, or (no page) its window shows no RAM
    ListingSource::Check CheckSpan(const unrealasm::debuginfo::LineSpan& span, bool& unmapped) const;
    /// The RAM byte at a compile page and address; false when the machine has no such page
    bool ReadCompileByte(int32_t page, uint32_t address, uint8_t& value) const;
    /// endregion </Methods>
};
