#pragma once
#include "stdafx.h"

#include <cstdint>
#include <functional>
#include <string>
#include <map>
#include <vector>
#include <memory>
#include <optional>
#include <filesystem>
#include <unordered_map>
#include "emulator/platform.h"
#include "emulator/memory/memory.h"

// Forward declarations
class ModuleLogger;
class EmulatorContext;

namespace unrealasm::symbols
{
class ISymbolCodec;
class SymbolIndex;
class SymbolStore;
struct Origin;
struct Symbol;
struct SymbolSet;
}

// Symbol files with a report (symbolfiles.h: the surfaces' import / export, symbols/tdd.md section 8)
struct SymbolImportRequest;
struct SymbolImportResult;
struct SymbolExportRequest;
struct SymbolExportResult;

/// @brief Structure representing a single label with address and type information
struct Label
{
    // Member variables
    std::string name;              // Symbol name (e.g., "main", "data_buffer")
    uint16_t address = 0;          // Z80 address space (0x0000-0xFFFF)
    uint16_t bank = UINT16_MAX;    // Memory bank number (0-254, 0xFFFF = any bank)
    uint16_t bankOffset = UINT16_MAX;  // Address within memory bank (0x0000-0x4000)
    MemoryBankModeEnum bankType = BANK_RAM; // Type of bank (RAM or ROM)
    std::string type;              // Symbol type ("code", "data", "const")
    std::string module;            // Module/segment name this label belongs to
    std::string comment;           // Optional comment or description
    bool active = true;            // Whether the label is currently active (can be toggled)

    Label() = default;
    ~Label() = default;

    // Helper methods for bank type
    bool isROM() const { return bankType == BANK_ROM; }
    bool isRAM() const { return bankType == BANK_RAM; }
    void setBankTypeROM() { bankType = BANK_ROM; }
    void setBankTypeRAM() { bankType = BANK_RAM; }
};

class LabelManager
{
    /// region <ModuleLogger definitions for Module/Submodule>
protected:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DEBUGGER;
    const uint16_t _SUBMODULE = PlatformDebuggerSubmodulesEnum::SUBMODULE_DEBUG_LABELS;
    ModuleLogger* _logger = nullptr;
    /// endregion </ModuleLogger definitions for Module/Submodule>


    /// region <Fields>
protected:
    EmulatorContext* _context = nullptr;

    // The labels live in the main CPU's symbol store (symbols/architecture.md section 8): the set "user" holds what
    // AddLabel / UpdateLabel make and wins over every file; each loaded file is a set of its own, a later load above an
    // earlier one. The Label objects are a view of the resolved symbols, rebuilt after every change.
    struct View
    {
        std::map<std::string, std::shared_ptr<Label>> byName;
        std::unordered_map<uint16_t, std::shared_ptr<Label>> byAddress;   // the last one placed at the address
        // Addresses where labels of different pages meet (ROM 0 and ROM 1 at #0000): every label there in placement
        // order, with whether its page is a ROM page; the one of the page mapped now wins
        struct Paged
        {
            std::shared_ptr<Label> label;
            bool rom = false;
        };
        std::unordered_map<uint16_t, std::vector<Paged>> shared;
    };
    std::unique_ptr<unrealasm::symbols::SymbolStore> _store;
    std::shared_ptr<View> _view;
    int _nextFilePriority = 100;
    // AddLabel of a new name while the user set is on top only adds to the view; its records join the user set at the
    // next use of the store (Flush), so a script adding labels one by one does not rebuild the view each time
    mutable std::vector<unrealasm::symbols::Symbol> _pendingUser;
    bool _userOnTop = true;
    std::string _cpu = "main";

public:
    /// Which page a 16K window of the CPU shows now (rom: a ROM page); false when it shows none
    using PageMapper = std::function<bool(uint8_t window, bool& rom, uint16_t& page)>;

protected:
    PageMapper _mapper;  // another CPU's map (a card's); empty: the machine's memory

    // File format detection and parsing helpers
public:
    enum class FileFormat
    {
        UNKNOWN,
        MAP,        // Standard linker map file
        SYM,        // Simple symbol file
        VICE,       // VICE emulator symbol file
        SJASM,      // SJASM assembler symbol file
        Z88DK       // Z88DK symbol file
    };
    /// endregion </Fields>


    /// region <Constructors / destructors>
public:
    LabelManager(EmulatorContext* context);
    /// Another CPU's labels (gs-debugger design §6.2: a card CPU's own store): `cpu` names it ("gs", "ms") in the
    /// change notification, `mapper` gives its page map for labels of several pages at one address
    LabelManager(EmulatorContext* context, std::string cpu, PageMapper mapper);
    virtual ~LabelManager();
    /// endregion </Constructors / destructors>

    /// region <Methods>
public:
    // Label management
    bool AddLabel(const std::string& name, uint16_t z80Address, uint16_t bank, uint16_t bankAddress, 
                 const std::string& type = "", const std::string& module = "", 
                 const std::string& comment = "", bool active = true);
    bool UpdateLabel(const Label& updatedLabel);
    bool RemoveLabel(const std::string& name);
    void ClearAllLabels();
    
    // Label lookup
    std::shared_ptr<Label> GetLabelByZ80Address(uint16_t address) const;
    std::shared_ptr<Label> GetLabelByName(const std::string& name) const;
    std::vector<std::shared_ptr<Label>> GetAllLabelsAtAddress(uint16_t address) const;
    /// The name of a code address for reports (a PC, a routine entry): the nearest label at or below it within
    /// `maxBack` bytes, "+N" past it. A data label there says the map puts the address in data (a ROM's work area a
    /// program reused for its own code: 128K "STRIP2" at #5B84): no name. Constants and ports name no place: skipped.
    std::string CodeWhere(uint16_t address, uint16_t maxBack = 0xFF) const;
    /// CodeWhere for code that ran from a known page (a PC recorded with it): only a label of that page, or of any
    /// page of its kind (ROM below #4000, RAM above), names it; a ROM label is no name for RAM paged in at #0000
    std::string CodeWhereOnPage(uint16_t address, bool rom, uint16_t page, uint16_t maxBack = 0xFF) const;
    /// CodeWhereOnPage for a page as the debugger records a PC's (Memory::ExecPhysOffset >> 14: RAM pages, then
    /// cache, misc, ROM): no name on a cache or misc page (no label names them)
    std::string CodeWhereOnPhysPage(uint16_t address, uint32_t physPage, uint16_t maxBack = 0xFF) const;
    /// A label that names data rather than an instruction ("data"; constants and ports name no place at all)
    static bool NamesData(const Label& label);

    // Filtered queries
    std::vector<std::shared_ptr<Label>> GetLabelsByModule(const std::string& module) const;
    std::vector<std::shared_ptr<Label>> GetLabelsByBank(uint16_t bank,
        std::optional<MemoryBankModeEnum> bankType = std::nullopt) const;
    std::vector<std::shared_ptr<Label>> GetLabelsByType(const std::string& type) const;
    std::vector<std::shared_ptr<Label>> GetLabelsInRange(uint16_t fromAddr, uint16_t toAddr) const;

    // Combined filter
    struct LabelFilter {
        std::optional<std::string> module;
        std::optional<uint16_t> bank;
        std::optional<MemoryBankModeEnum> bankType;
        std::optional<std::string> type;
        std::optional<uint16_t> addressFrom;
        std::optional<uint16_t> addressTo;
        bool activeOnly = false;
    };
    std::vector<std::shared_ptr<Label>> GetLabels(const LabelFilter& filter) const;

    // File operations
    bool LoadLabels(const std::string& path);
    bool LoadMapFile(const std::string& path);
    bool LoadSymFile(const std::string& path);
    bool SaveLabels(const std::string& path, FileFormat format = FileFormat::SYM) const;
    
    // Utility methods
    std::vector<std::shared_ptr<Label>> GetAllLabels() const;
    size_t GetLabelCount() const;

    // Symbol files with a report (symbolfiles.h)
    SymbolImportResult ImportSymbols(const std::string& path, const SymbolImportRequest& request);
    /// A symbol file's bytes (an upload): `name` gives the extension, the set id (<originKind>:<name>) and the title
    SymbolImportResult ImportSymbolBytes(const std::vector<uint8_t>& bytes, const std::string& name, const SymbolImportRequest& request,
                                         const std::string& originKind = "file");
    SymbolExportResult ExportSymbols(const std::string& path, const SymbolExportRequest& request) const;
    /// Records from elsewhere (a label table in RAM) normalized and merged into `request.set` (else `defaultSet`, made
    /// when missing at the next file priority) by the policy (default "both")
    SymbolImportResult ImportRecords(std::vector<unrealasm::symbols::Symbol> records, const SymbolImportRequest& request,
                                     const std::string& defaultSet, const std::string& title, const unrealasm::symbols::Origin& origin);
    /// The codec a file would be read with: by `format`, else by the extension, else detected (null with the reason)
    static const unrealasm::symbols::ISymbolCodec* CodecForFile(const std::string& path, const std::vector<uint8_t>& bytes,
                                                                const std::string& format, int& score, std::string& reason);

    /// The emulator the labels belong to (the live scan copies its RAM)
    EmulatorContext* GetContext() const { return _context; }
    /// The CPU the labels are of: "main", or a card's ("gs", "ms")
    const std::string& Cpu() const { return _cpu; }

    // Symbol sets (the store behind the labels)
    static constexpr const char* USER_SET = "user";
    static constexpr int USER_SET_PRIORITY = 1000000;
    std::vector<unrealasm::symbols::SymbolSet> GetSymbolSets() const;
    std::shared_ptr<const unrealasm::symbols::SymbolIndex> GetSymbolIndex() const;
    bool SetSymbolSetEnabled(const std::string& id, bool enabled);
    /// A set's enabled flag (a control surface's key shows it), without copying the set; nullopt: no such set
    std::optional<bool> IsSymbolSetEnabled(const std::string& id) const;
    bool SetSymbolSetPriority(const std::string& id, int priority);
    bool DropSymbolSet(const std::string& id);

    // Symbol bundles (symbols/tdd.md section 7): label files shipped for known ROMs, data/symbols/manifest.json
    static constexpr int BUNDLE_PRIORITY = 50;
    /// The bundles of `folder`'s manifest.json that match the machine's ROM pages (`pageSha256`: the hex SHA-256 of
    /// each 16 KB page, by page number): each one a set "bundle:<id>" of origin "bundle" below every loaded file.
    /// Bundle sets that no longer match are dropped; one already there stays as it is (switched off stays off).
    /// Returns the bundle sets now in the store
    std::vector<std::string> ApplyBundles(const std::string& folder, const std::vector<std::string>& pageSha256);

    /// A symbol as the label it shows (the CPU address, the page as bank + bank offset, the kind or the file's own type
    /// word, "code" when none; the "label.*" traits keep what a label set by hand has beyond that); nullopt when the
    /// symbol has no main CPU address
    static std::optional<Label> ToLabel(const unrealasm::symbols::Symbol& symbol);
    /// A label as a symbol the store keeps (`base` gives the fields a label does not have); ToLabel gives it back as is
    static unrealasm::symbols::Symbol FromLabel(const Label& label, const unrealasm::symbols::Symbol& base);

protected:
    // Label files through the symbol module's codecs (unreal-asm, docs/inprogress/2026-10-05-unreal-asm/symbols/)
    static std::string CodecForExtension(const std::string& extension);
    bool ReadLabelFile(const std::string& path, std::vector<uint8_t>& bytes) const;
    /// The symbols the labels show, in the order they are placed (a name's last record; aliases before their name),
    /// of the enabled sets or of `only`
    static std::vector<std::pair<const unrealasm::symbols::Symbol*, std::string>> Resolve(
        const std::vector<unrealasm::symbols::SymbolSet>& sets, const std::vector<std::string>* only = nullptr);
    static unrealasm::symbols::Symbol ToSymbol(const Label& label);
    void Rebuild();
    void Flush() const;
    /// Of the labels at a shared address the last placed one of the page mapped at its window now (or of no page)
    std::shared_ptr<Label> MappedAt(const std::vector<View::Paged>& labels, uint16_t address) const;
    void Notify() const;
    /// endregion </Methods>
};
