#pragma once

#include <unordered_map>
#include "stdafx.h"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <vector>
#include "emulator/platform.h"
#include "emulator/io/serial/uart16550.h"
#include "emulator/io/fdc/fdc.h"
#include "emulator/io/ide/ideadapter.h"
#include "emulator/ports/deviceaccesswatch.h"
#include "emulator/ports/portclaimindex.h"
#include "emulator/ports/porthistory.h"
#include "emulator/ports/portdiagrecorder.h"
#include "emulator/slots/portclaimtable.h"   // guards the Qt `slots` macro itself
#include "debugger/ttd/ttdserializable.h"  // ttd::PeripheralId / TTDSerializable (leaf header)

namespace ttd
{
class ITTDRegionSource;
struct TTDConfigFingerprint;
}

// Opaque declaration (defined in emulator/memory/memory.h): the base decoder
// interface only passes ROMModeEnum by value
enum ROMModeEnum : uint8_t;


class ModuleLogger;
class EmulatorContext;
class EvoAvrWait;
class EvoFlash;
namespace snapshot
{
class ISnapshotCommitPolicy;
class ISnapshotCapturePolicy;
}
class IStateTransferHost;
class Memory;
class Screen;
class Beeper;
class Tape;
class SoundManager;
class Keyboard;
class Mouse;
class PortDevice;
class Ds12887;
class IDeviceMemoryRegion;
class MachineEventJournal;

/// region <Constants>

constexpr uint16_t PORT_FFFD = 0xFFFD;
constexpr uint16_t PORT_BFFD = 0xBFFD;

// Port 0x7FFD bits
constexpr uint8_t PORT_7FFD_RAM_BANK_BITMASK    = 0b0000'0111;
constexpr uint8_t PORT_7FFD_SCREEN              = (1u << 3);
constexpr uint8_t PORT_7FFD_ROM_BANK            = (1u << 4);
constexpr uint8_t PORT_7FFD_LOCK                = (1u << 5);

constexpr uint8_t PORT_7FFD_SCREEN_NORMAL       = 0;
constexpr uint8_t PORT_7FFD_SCREEN_SHADOW       = (1u << 3);

constexpr uint8_t PORT_7FFD_ROM_BANK_0          = 0;
constexpr uint8_t PORT_7FFD_ROM_BANK_1          = (1u << 4);

constexpr uint8_t PORT_7FFD_RAM_BANK_0          = 0b0000'0000;
constexpr uint8_t PORT_7FFD_RAM_BANK_1          = 0b0000'0001;
constexpr uint8_t PORT_7FFD_RAM_BANK_2          = 0b0000'0010;
constexpr uint8_t PORT_7FFD_RAM_BANK_3          = 0b0000'0011;
constexpr uint8_t PORT_7FFD_RAM_BANK_4          = 0b0000'0100;
constexpr uint8_t PORT_7FFD_RAM_BANK_5          = 0b0000'0101;
constexpr uint8_t PORT_7FFD_RAM_BANK_6          = 0b0000'0110;
constexpr uint8_t PORT_7FFD_RAM_BANK_7          = 0b0000'0111;

/// endregion <Constants>

/// region <Types>

/// A switch on the machine's front panel that the user (or automation) operates while it runs. The machine's port
/// decoder owns it; the change is an outside input, so it travels through the TTD input journal
/// (TTDInputKind::FrontPanelSwitch) and replays at the same T-state
enum class FrontPanelSwitch : uint8_t
{
    Turbo = 0,   ///< the CPU clock's TURBO switch (Profi v3 / v5)
    Cpm = 1,     ///< the Profi v5 CP/M switch: holds #DFFD at #00 while pressed
};

/// The switch's name on every automation surface ("turbo"); nullptr for an unknown id
const char* FrontPanelSwitchName(FrontPanelSwitch sw);
/// The switch for a name; false for an unknown one
bool ParseFrontPanelSwitch(const std::string& name, FrontPanelSwitch& out);

struct PortMatch
{
    uint16_t mask;
    uint16_t match;
    uint16_t resolvedPort;
};

/// One overlap between a model decode rule and a full-decode low-byte claim:
/// some raw Z80 address satisfies BOTH the motherboard partial decode and the
/// card's A0..A7 decode, so without arbitration the cycle would double-deliver
/// (ZXM-MoonSound `out (#C4),a` paging RAM through #7FFD and writing AY #BFFD
/// on a loose-decode machine - the exact corruption seen in MFM Music sample 2)
struct PortDecodeClash
{
    uint8_t ruleIndex = 0;         // Index into the model decode table
    uint16_t ruleMask = 0;         // Rule mask
    uint16_t ruleMatch = 0;        // Rule match value
    uint16_t rulePort = 0;         // Rule canonical decoded port
    uint8_t claimLowByte = 0;      // Claimed low address byte (A0..A7)
    PortDevice* device = nullptr;  // Claiming full-decode observer
    uint16_t sampleAddress = 0;    // One concrete raw address hitting both decode and claim
    bool fdcProtected = false;     // Rule resolves into the Beta-128 set - the FDC session gate keeps precedence (R6)
};

/// Per-rule resolution summary: which claims hit the rule and the minimal
/// mask tightening that would separate ALL of them from the rule while still
/// matching the rule's canonical port (the +2A/+3-style decode refinement real
/// host machines adopted). separable=false means no up-to-3-bit tightening
/// exists - precedence override is the only resolution.
struct PortDecodeRuleOverride
{
    uint8_t ruleIndex = 0;
    uint16_t rulePort = 0;
    std::vector<uint8_t> clashingClaims;
    uint16_t separatingMask = 0;      // Extra mask bits beyond the rule's own mask
    uint16_t separatingMatch = 0;     // Canonical-port bit values for those bits
    uint8_t separatingBitCount = 0;   // Number of extra bits (0 = inseparable / not needed)
    bool precedenceRequired = false;  // No minimal tightening exists (or FDC-protected)
};

/// Semantic categories for decoder-registered ports (port-tags-paging design
/// §3.1, P1-2). Metadata only - decode behavior never branches on these; one
/// port may carry several (7FFD is Memory|Rom|Screen at once).
enum class PortTag : uint32_t
{
    None     = 0,

    // ---- Categories ----
    Keyboard = (1u << 0),   // #FE matrix half
    Memory   = (1u << 1),   // latch steers RAM window mapping
    Rom      = (1u << 2),   // latch steers ROM selection (shadow monitor, ROM page)
    Screen   = (1u << 3),   // latch steers video mode / shadow surface
    Storage  = (1u << 4),   // mass-storage register sets (Beta128 FDC, IDE, SD)
    Mouse    = (1u << 5),   // pointer input registers
    Joystick = (1u << 6),   // Kempston joystick
    System   = (1u << 7),   // service windows, config latches (SMUC, ProfROM...)

    // ---- Sound family: category bit + member bit ----
    // Member tags embed the Sound bit, so family membership is a single
    // AND test: (tags & PortTag::Sound) != 0.
    Sound           = (1u << 8),
    SoundAy         = Sound | (1u << 16),  // #FFFD/#BFFD (TurboSound pairs)
    SoundCovox      = Sound | (1u << 17),  // #FB-class DAC
    SoundSoundDrive = Sound | (1u << 18),  // #F1/#F3/#F9/#FB quad DAC
    SoundGs         = Sound | (1u << 19),  // reserved (GS not on master)
    SoundMoonsound  = Sound | (1u << 20),  // reserved (P2-2/P2-4 design)
    SoundTsFm       = Sound | (1u << 21),  // TurboSound FM (YM2203)

    // ---- Storage family: category bit + member bit ----
    // Member tags embed the Storage bit for family membership tests.
    StorageFdc      = Storage | (1u << 22), // Beta128 / TR-DOS floppy controller
    StorageIde      = Storage | (1u << 23), // IDE / ATA adapters (Nemo, Wild, ATM IDE)
    StorageSd       = Storage | (1u << 24), // SD card interfaces (divMMC, ZXUno, ZXMMC)
    StorageCf       = Storage | (1u << 25), // CompactFlash adapters

    // ---- Network family: reserved for future ----
    Network         = (1u << 9),            // network interface category
    NetworkZifi     = Network | (1u << 26), // ZiFi WiFi module (#C7xx / #57xx)
    NetworkEth      = Network | (1u << 27), // Ethernet adapters (reserved)

    // ---- Expansion / misc: reserved for future ----
    Rtc             = (1u << 10),           // real-time clock (SMUC, GLUK, MC146818)
    Printer         = (1u << 11),           // printer port / ZX Printer
    Serial          = (1u << 12),           // serial / RS-232 interfaces
    Dma             = (1u << 13),           // DMA controllers (reserved)
    Video           = (1u << 14),           // extra video hardware (GS, ATM, TSConf)
};

typedef uint32_t PortTagSet;

constexpr PortTagSet PORT_TAG_CATEGORY_MASK = 0x0000FFFFu;  // category bits
constexpr PortTagSet PORT_TAG_SOUND_MEMBERS = 0xFFFF0000u;  // member bits

/// enum class carries no implicit conversions, so set arithmetic needs
/// explicit operators (design review refinement 1). All constexpr - zero
/// runtime cost, and no implicit-conversion warnings on gcc/clang/msvc.
constexpr PortTagSet operator|(PortTag a, PortTag b)
{
    return static_cast<PortTagSet>(a) | static_cast<PortTagSet>(b);
}
constexpr PortTagSet operator|(PortTagSet a, PortTag b)
{
    return a | static_cast<PortTagSet>(b);
}
constexpr PortTagSet operator&(PortTagSet a, PortTag b)
{
    return a & static_cast<PortTagSet>(b);
}
constexpr PortTagSet operator&(PortTag a, PortTag b)
{
    return static_cast<PortTagSet>(a) & static_cast<PortTagSet>(b);
}

/// Single-tag conversion for row tables - bare `PortTag::Keyboard` would not
/// convert to the set type implicitly in a brace initializer
constexpr PortTagSet Tags(PortTag tag)
{
    return static_cast<PortTagSet>(tag);
}

/// Live-value binding for tagged latch rows: how a row finds its current
/// value in EmulatorState (port-tags-paging design §4.1, P1-2). Kept as an
/// enum (not a pointer/member offset) so PortMapEntry stays an aggregate
/// usable in brace-initialized row tables.
enum class PagingLatch : uint8_t
{
    None,
    P7FFD, P1FFD, PDFFD, PFDFD, P7EFD, PEFF7, PFF77,
    AFE, AFB,                       // ATM 4.50 system ports (atm branch)
    PFFF7Window0, PFFF7Window1,     // ATM 7.10/ATM3 per-window latches
    PFFF7Window2, PFFF7Window3,     // (reserved until the decoders land)
    PFE,                            // the ULA port #FE as last written: border, MIC, EAR
    PGmx00, P78FD, P7AFD, P7CFD     // Scorpion GMX: #xx00 configuration, #8000 page, scroll start low / high
    // TSConf's latches live in its own state (TsConfState, PLAN #41 phase 1):
    // its decoder reports them itself, they are not EmulatorState fields
};

/// region <Tag / latch serialization - single source for every automation surface>
/// WebAPI /ports + /state/paging, MCP aspects, the CLI ports/paging commands and
/// the Lua/Python ports_map()/paging_state() bindings all render tag and latch
/// names through these functions, so a name exists exactly once (parity rule).

/// @brief Lowercase wire names for every tag carried by a port-map row
/// @param tags Tag-set bitmask as stored in PortMapEntry::tags
/// @return Names in taxonomy order (category bits, then sound members); a row
///         may carry several sound members (Pentagon #FB is covox AND sounddrive),
///         so every member bit is reported - never only the first match
std::vector<std::string> PortTagSetToStrings(PortTagSet tags);

/// @brief Wire name of a live-value latch binding
/// @param latch Latch binding as stored in PortMapEntry::latch
/// @return Static string ("p7FFD", "p1FFD", "pFFF7_w2", ...), or nullptr for
///         PagingLatch::None (callers serialize that as null/absent)
const char* PagingLatchToString(PagingLatch latch);

/// @brief One decoded field of a paging latch value (design §5.1 dictionary)
struct DecodedLatchField
{
    std::string key;
    bool isBool = false;      // false = the field has int semantics
    int intValue = 0;         // valid when !isBool
    bool boolValue = false;   // valid when isBool
};

/// @brief Decode a paging latch value into the §5.1 dictionary keys (ram_bank,
///        shadow_screen, special_paging, ...). Which keys apply to #1FFD depends
///        on the machine model (Scorpion window latch vs +3 special paging).
/// @param latch Which latch the value belongs to
/// @param value Raw latch value as returned by PortDecoder::ReadPagingLatch()
/// @param model Machine model (MEM_MODEL)
/// @param ramSizeKB Optional RAM size for extended bank decode (Pentagon 512:
///        the only master decoder folding #7FFD bits [6:7] into the bank index)
/// @return Decoded fields; empty for latches without a dictionary entry
std::vector<DecodedLatchField> DecodePagingLatch(PagingLatch latch, uint32_t value, MEM_MODEL model, uint32_t ramSizeKB = 0);

/// endregion </Tag / latch serialization>

/// One row of the static port map reported by GET /api/v1/emulator/{id}/ports
/// (P1-5 static port-map introspection). `mask`/`match` mirror the decoder's
/// address qualification ((port & mask) == match), `port` is the canonical
/// representative port, `device` a human-readable name and `gate` the runtime
/// condition that can take the device off the bus (nullptr = always answers).
/// `tags`/`latch` extend the row into the tagged port registry (P1-2 design
/// §4.1); the default member initializers keep legacy 5-element brace rows
/// compiling unchanged.
struct PortMapEntry
{
    uint16_t port;
    uint16_t mask;
    uint16_t match;
    const char* device;                 // human-readable
    const char* gate;                   // nullptr = ungated
    PortTagSet tags = 0;                // semantic categories; 0 = legacy
                                        // registered-peripheral row (untagged)
    PagingLatch latch = PagingLatch::None;  // live-value binding; None for
                                            // non-latch registers
    bool trdosGated = false;            // a Beta-128 register: decoded by the low byte, only while the
                                        // TR-DOS ROM is paged in (CF_TRDOS: code running in the ROM area)
};


/// A raw-port mask / match pair: the device claims port p when (p & mask) == match
struct PortMaskMatch
{
    uint16_t mask = 0x0000;
    uint16_t match = 0x0000;
};

/// Base class to mark all devices connected to port decoder
class PortDevice
{
public:
    virtual uint8_t portDeviceInMethod(uint16_t port) = 0;
    virtual void portDeviceOutMethod(uint16_t port, uint8_t) = 0;

    /// Full-decode observer read claim. Returning true makes this device's
    /// read value win over a model-decoded legacy device on the same raw
    /// port in the same cycle - the armed-card behaviour on the shared bus
    /// (ZXM-MoonSound drives #7F over the Beta-128 FDC mirror once the guest
    /// sets OPL4 NEW; verified against the card author's MoonService v0.3a,
    /// which reads the device ID and the wave RAM window at #7F right after
    /// arming FM2 reg 05). The default keeps the legacy-priority rule (R6).
    virtual bool portDeviceClaimsRead(uint16_t) { return false; }

    /// A read cycle as the slot claim table resolves it (slots::PortClaimTable::Read): the value and whether the
    /// device drove the data bus at all. A card may answer IORQGE on a port and still leave the data bus floating
    /// (the ZX-MultiSound on #BFFD). The default drives whatever portDeviceInMethod returns
    virtual uint8_t portDeviceReadCycle(uint16_t port, bool& drives)
    {
        drives = true;
        return portDeviceInMethod(port);
    }

    /// Self-decoding hook for devices whose address pattern can't be
    /// expressed as a single exact key in PortDecoder's dispatch map -
    /// e.g. Covox/SoundDrive, which recognize several bus addresses via a
    /// mask/match rule that also aliases other peripherals (Beta128 FDC) on
    /// some models. PortDecoder::DispatchSelfDecodingOut/In() tries every
    /// registered self-decoding device, in registration order, for any raw
    /// port no exact match (or higher-priority model-specific decode)
    /// claimed. Returns true when this device recognized and handled the
    /// raw port; the default declines, so exact-match-only devices (WD1793,
    /// AY, memory latches, ...) never need to implement these.
    virtual bool tryClaimOut(uint16_t /*rawPort*/, uint8_t /*value*/) { return false; }
    virtual bool tryClaimIn(uint16_t /*rawPort*/, uint8_t& /*outValue*/) { return false; }

    /// The raw ports tryClaimOut/In can accept, as the claims a self-decoding
    /// device registers in the decoder's claim table (RegisterSelfDecodingDevice,
    /// control path): a port none of them covers is never offered to the
    /// device and costs the decoder one bit test. The default covers every
    /// port, so tryClaimOut/In alone decide
    virtual std::vector<PortMaskMatch> selfDecodingClaims() const { return { PortMaskMatch{} }; }
};

typedef uint8_t (PortDevice::* PortDeviceInMethod)(uint16_t port);              // Class method callback
typedef void (PortDevice::* PortDeviceOutMethod)(uint16_t port, uint8_t value); // Class method callback

/// endregion </Types>

/// ============================================================================
/// PORT DECODER ARCHITECTURE
/// ============================================================================
///
/// OVERVIEW:
/// The PortDecoder class hierarchy provides model-specific port decoding for
/// different ZX Spectrum variants. Each model has different port address decoding
/// and may have different peripherals attached.
///
/// IMPORTANT: HARDWARE I/O MUST HAPPEN EXACTLY ONCE
/// -------------------------------------------------
/// Many hardware devices (FDC, AY chip, etc.) have stateful registers where
/// reading clears flags or advances internal state. Double-reading causes data loss.
///
/// CORRECT PATTERN (for subclasses):
/// ```cpp
/// uint8_t PortDecoder_ModelX::DecodePortIn(uint16_t port, uint16_t pc)
/// {
///     uint8_t result = 0xFF;
///     uint16_t decodedPort = decodePort(port);  // Model-specific decoding
///
///     // 1. Perform hardware I/O (ONCE)
///     result = PeripheralPortIn(decodedPort);
///
///     // 2. Call common handler for breakpoints, tracking, analyzers
///     OnPortInComplete(decodedPort, result, pc);
///
///     return result;
/// }
/// ```
///
/// ANTI-PATTERN (DO NOT DO THIS):
/// ```cpp
/// uint8_t PortDecoder_ModelX::DecodePortIn(uint16_t port, uint16_t pc)
/// {
///     PortDecoder::DecodePortIn(port, pc);  // <-- WRONG! May cause double read
///     result = PeripheralPortIn(decodedPort);
///     return result;
/// }
/// ```
///
/// See: docs/emulator/design/ports/port-decoder-architecture.md
/// ============================================================================

/// Base class for all model port decoders
class ISerialPeer;
class IIoBusDevice;
class PortDecoder
{

    /// region <ModuleLogger definitions for Module/Submodule>
public:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_IO;
    const uint16_t _SUBMODULE = PlatformIOSubmodulesEnum::SUBMODULE_IO_GENERIC;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Static methods>
public:
    static PortDecoder* GetPortDecoderForModel(MEM_MODEL model, EmulatorContext* context);

    /// @brief Check whether this build has a port decoder for the model
    /// @param model MEM_MODEL value to check
    /// @return True when GetPortDecoderForModel can construct a decoder (no throw),
    ///         false for models whose decode logic is not implemented yet (ATM/TS-Config/
    ///         GMX/KAY/... on master - see the atm branch)
    /// @note MUST stay in sync with the switch in GetPortDecoderForModel - a model listed
    ///       here but missing there makes creation throw; listed there but missing here
    ///       hides a creatable model from GET /emulator/status models_creatable.
    static bool IsModelSupported(MEM_MODEL model);
    /// endregion </Static methods>

    /// region <Fields>
protected:
    EmulatorContext* _context = nullptr;
    PortClaimIndex _claimIndex;
    PortHistories _portHistories;
    DeviceAccessWatch _accessWatch;

    EmulatorState* _state = nullptr;
    snapshot::ISnapshotCommitPolicy* _snapshotPolicy = nullptr;   ///< not owned (SetSnapshotPolicy)
    snapshot::ISnapshotCapturePolicy* _snapshotCapturePolicy = nullptr;   ///< not owned (SetSnapshotCapturePolicy)
    Keyboard* _keyboard = nullptr;
    Mouse* _mouse = nullptr;
    Tape* _tape = nullptr;
    Memory* _memory = nullptr;
    Screen* _screen = nullptr;
    SoundManager* _soundManager = nullptr;
    ModuleLogger* _logger = nullptr;

    // Set by DecodePortIn/PeripheralPortIn to indicate whether a real hardware device
    // actually responded to the port read. When false, the port is unmapped and the
    // Z80 floating bus logic may apply (prevents floating bus from clobbering
    // legitimate 0xFF values from devices like WD1793).
    bool _lastPortDecoded = false;
    /// A slot card answers the Kempston joystick (SetSlotKempstonJoystick)
    bool _slotKempstonJoystick = false;

    // Registered port handlers from external peripheral devices
    // (RegisterPortHandler), keyed by the DECODED port the model decoders hand
    // to PeripheralPortIn/Out. They live in a claim table of their own (ZX-bus
    // slots SL-3): exact claims (mask #FFFF) on the decoded-port space, which
    // is not the raw bus address the observers' table is keyed by. A decoded
    // port no device claims costs one bit test, a claimed one a scan of its
    // low byte's bucket (a few entries)
#pragma push_macro("slots")
#undef slots
    slots::PortClaimTable _peripheralClaims;
#pragma pop_macro("slots")
    static constexpr uint16_t kPeripheralMask = 0xFFFF;

    /// The device registered for this decoded port; nullptr when none
    PortDevice* PeripheralDevice(uint16_t decodedPort) const
    {
        if (!_peripheralClaims.IsClaimed(decodedPort)) [[unlikely]]
            return nullptr;
        const auto* entry = _peripheralClaims.FirstMatch(decodedPort);   // auto: Qt units define `slots`
        return entry ? entry->owner : nullptr;
    }

    // The machine's IDE board ([HDD] Scheme): its latches; the channel is IdeController's
    IdeAdapter _ide;

    // Full-decode observer devices (raw Z80 port address). Real bus cards
    // (e.g. ZXM-MoonSound) decode the whole 16-bit address and observe every
    // cycle on their ports, but the model decode rules map those raw addresses
    // onto other devices (ULA #FE family, AY #FFFD, Beta-128 FDC registers).
    // Registering such a card in the exclusive peripheral port map would steal
    // the port from the original device (observed: MoonSound taking #7F killed
    // TR-DOS reads). Observers are therefore tapped at the Z80 I/O funnel with
    // the RAW port before the model decode runs - both devices see the cycle,
    // like on the shared hardware bus.
    //
    // They live in the ZX-bus slots port claim table (emulator/slots/portclaimtable.h,
    // docs/inprogress/2026-10-03-zx-bus-slots/architecture.md §4): a port no
    // observer claims costs one bit test on every IN / OUT. Exact 16-bit
    // observers (RegisterFullDecodePort) sit in slot kExactObserverSlot and
    // low-byte observers (RegisterFullDecodeLowBytePort) in
    // kLowByteObserverSlot, so the first claim in slot order is the exact one
    // first, then the low-byte one - the lookup order of the two tables this
    // replaces. Low-byte observers stand for cards like the ZXM-MoonSound that
    // wire only A0..A7 into the CPLD, so every high-byte alias of the card
    // ports reaches the card. Guest software relies on this: the Z80 immediate
    // forms `out (n),a` / `in a,(n)` execute with A in the HIGH address byte
    // (op_noprefix), and the card author's own driver (MoonService v0.3a)
    // writes registers with `ld a,d / out (n),a` - the register number dirties
    // the high byte and the card must still decode the write.
#pragma push_macro("slots")
#undef slots
    slots::PortClaimTable _fullDecodeClaims;
#pragma pop_macro("slots")
    static constexpr uint8_t kExactObserverSlot = 0;
    static constexpr uint8_t kLowByteObserverSlot = 1;
    static constexpr uint16_t kExactObserverMask = 0xFFFF;
    static constexpr uint16_t kLowByteObserverMask = 0x00FF;

    /// The low-byte observer covering this raw port (nullptr when none); claimed ports only
    PortDevice* LowByteObserver(uint16_t rawPort) const;

    /// The claimed-port cycles of slot-built cards: the claim table's resolution (architecture.md §4.3) with the
    /// board's decode as its board side; a board the cards hide gets no cycle (the trace still records the access)
    uint8_t ReadSlotCardCycle(uint16_t port, uint16_t pc, bool& cardDrove);
    void WriteSlotCardCycle(uint16_t port, uint8_t value, uint16_t pc);

    /// The claim resolution of the claimed cycle ReadCycle / WriteCycle is running: its port and whether a low-byte
    /// card stands the board's decode down (a write: always; a read: when the card claims it, portDeviceClaimsRead).
    /// Decided once per cycle, before the board decodes; the board's claim override (OverrideDecodeForFullDecodeClaim)
    /// applies it instead of looking the port up again. Active only while that board decode runs
    struct ClaimCycle
    {
        uint16_t port = 0x0000;
        bool active = false;
        bool standDown = false;
    };
    ClaimCycle _claimCycle;

    /// Rebuilds the claim table after a registration change
    void RebuildFullDecodeClaims();
    /// Whether a low-byte card stands the board down for this cycle: the override's own decision outside a
    /// ReadCycle / WriteCycle (direct DecodePortIn / Out calls: tests, tools)
    bool LowByteCardStandsDown(uint16_t rawPort, bool isRead) const;

    /// The claimed-port halves of the split-phase taps NotifyFullDecodeIn / Out (tests, tools)
    void NotifyClaimedOut(uint16_t port, uint8_t value);
    uint8_t NotifyClaimedIn(uint16_t port, bool& handled, bool& claimsBus);
    /// The claimed-port halves of ReadCycle / WriteCycle (out of line: the unclaimed path stays one bit test)
    uint8_t ReadClaimedCycle(uint16_t port, uint16_t pc, bool& cardDrove);
    void WriteClaimedCycle(uint16_t port, uint8_t value, uint16_t pc);
    bool OverrideDecodeForClaimedPort(uint16_t rawPort, uint16_t& decodedPort, PortDecodeDisposition& disp,
                                      bool isRead);

    // Cached observer read for the current IN cycle: NotifyFullDecodeIn (Z80
    // funnel tap) stores the card's bus value before the model decode runs,
    // so a claim override inside DecodePortIn can return it directly - the
    // trace and direct callers see the value the guest read, and the card is
    // never read twice (a second read would corrupt stateful status
    // registers). Valid only for the port stored in _lastFullDecodeInPort.
    uint16_t _lastFullDecodeInPort = 0x0000;
    uint8_t _lastFullDecodeInValue = 0xFF;

    // Self-decoding devices (see PortDevice::tryClaimOut/In) - tried, in
    // registration order, for any raw port no exact-match device or
    // higher-priority model-specific decode claimed first. Kept apart from
    // the exact port map because these devices recognize a MASK/MATCH
    // pattern across several raw addresses, not one exact key (see
    // Covox: mode-1/mode-2 SoundDrive ports). Their claims
    // (PortDevice::selfDecodingClaims) live in a claim table of their own
    // (ZX-bus slots SL-3): the board offers them a port only after its own
    // decode declined it, so they must not mark the bus-side observers' ports
    // claimed; one slot, registration order = the table's sequence order. A
    // port none of them covers costs one bit test
#pragma push_macro("slots")
#undef slots
    slots::PortClaimTable _selfDecodingClaims;
#pragma pop_macro("slots")

    /// The claimed-port halves of DispatchSelfDecodingOut / In (out of line: the unclaimed path stays one bit test)
    bool DispatchClaimedSelfDecodingOut(uint16_t rawPort, uint8_t value);
    bool DispatchClaimedSelfDecodingIn(uint16_t rawPort, uint8_t& outValue);

    // Semantic tags passed via the RegisterPortHandler overload, so dynamic
    // devices land in the tag collections instead of the anonymous fallback
    // row (port-tags-paging design §4.2)
    std::map<uint16_t, PortTagSet> _portDeviceTags;

    // Set of ports to mute logging to
    std::set<uint16_t> _loggingMutePorts;

    /// region <Port trace (runtime feature "porttrace")>

    // Cached FeatureManager state (kPortTrace). Written from the control path
    // (UpdateFeatureCache, any thread) with release, read on the emulator thread
    // in the I/O hooks - a relaxed load there (a plain load on x86 and ARM64),
    // acquire before the recorder is touched. When false the hooks cost one
    // test + a never-taken branch.
    std::atomic<bool> _portTraceFeatureCache{false};

    // Recorder instance: created once, when the porttrace feature first turns on,
    // and kept until the decoder goes. Turning the feature off stops capture and
    // frees the buffer memory (PortDiagnosticRecorder::releaseBuffer) but never
    // deletes the object: the emulator thread and automation handlers hold
    // pointers to it, and feature changes arrive on any thread (deleting and
    // re-creating it here was a use-after-free found by ASan)
    std::unique_ptr<PortDiagnosticRecorder> _portTrace;
    std::mutex _portTraceLifecycleMutex;  // UpdateFeatureCache runs on several threads

    // Frame-scoped rolling counters (debugger status panel); updated only while
    // the porttrace feature is on
    PortActivitySummary _activitySummary;
    // Set by a switch-on (any thread), consumed by the emulator thread: only it writes the counters
    std::atomic<bool> _activitySummaryResetPending{false};

    /// endregion </Port trace>

    /// endregion </Fields>

    /// region <Constructors / destructors>
public:
    PortDecoder() = delete;     // Disable default constructor; C++ 11 feature
    PortDecoder(EmulatorContext* context);
    virtual ~PortDecoder();
    /// endregion </Constructors / destructors>

    /// region <Interface methods>
public:
    virtual void reset() = 0;

    /// Power cycle (the ZX-Evo AVR's Ctrl+Alt hard reset): the FPGA loads its
    /// configuration again. The default is the plain reset state - decoders
    /// with a distinct power-on state override this
    virtual void PowerCycle() {}
    virtual uint8_t DecodePortIn(uint16_t addr, uint16_t pc);
    virtual void DecodePortOut(uint16_t addr, uint8_t value, uint16_t pc);

    virtual void SetRAMPage(uint8_t page) { (void)page; /* Intentionally unused */ };
    virtual void SetROMPage(uint8_t page) { (void)page; /* Intentionally unused */ };

    /// The IDE board's latches (TTD, the state report, tests)
    IdeAdapter& GetIdeAdapter() { return _ide; }

    /// Apply model-specific register defaults for the RESET= boot mode (port of the
    /// original reset(mode) model blocks: e.g. ATM installs the FF77/pFFF7
    /// memory-manager defaults when the requested mode is RM_DOS). Base: none.
    virtual void ApplyBootROMDefaults(ROMModeEnum mode) { (void)mode; }

    /// The ROM mode a reset asked for @p mode really starts in (Core::Reset, before reset()). Base: @p mode. A model
    /// whose CPU always starts in its own firmware answers that (GMX: the loader), or defers a disk autostart's
    /// RM_DOS until the firmware has booted (IsAutostartDeferred)
    virtual ROMModeEnum ResolveResetROMMode(ROMModeEnum mode) { return mode; }

    /// A disk autostart waits for the model's firmware boot: the TR-DOS start comes later, so the autostart's
    /// command loop hook leaves earlier TR-DOS runs alone. Base: never
    virtual bool IsAutostartDeferred() const { return false; }

    /// Re-run the model-specific set_banks() RAM mapping from the model's latches.
    /// Called by Memory::UpdateZ80Banks() for every model: ATM710/ATM3/+2A/+3 own
    /// the whole memory manager; Profi, Spectrum 128 and the Pentagons derive the
    /// RAM windows (the ROM slot is chosen by Memory). 48K has nothing to derive.
    virtual void UpdateModelMemoryBanks() {}

    /// region <Board NMI hooks>
    /// Machine NMI ("magic") button. Returns true when the board generates the
    /// NMI itself (ZX-Evo: synchronized to the next frame INT); false means a
    /// plain /NMI pulse, which the caller requests right away
    virtual bool RequestBoardNmi() { return false; }
    /// A board NMI queued for the frame INT is due (Z80::ProcessInterrupts).
    /// Return false to drop it (ZX-Evo: its NMI page is still mapped in)
    virtual bool OnFrameIntStartNmi() { return true; }

    /// The frame ended (main loop, after the network pump): board devices that
    /// run on their own clock catch up (ATM Turbo 2+ keyboard controller)
    virtual void OnFrameEnd() {}
    /// The ROM loader put a new image into the ROM pages (@p imageBanks 16 KB pages of it from the file): a board
    /// whose ROM is a flash lays its saved flash over it (ZX-Evo: EvoFlash)
    virtual void OnRomLoaded(uint16_t imageBanks) { (void)imageBanks; }
    /// The board's ROM as a writable flash (ZX-Evo TS-Conf, ATM3), or null
    virtual EvoFlash* GetEvoFlash() { return nullptr; }
    /// Core::Release starts: memory, the CPU and every device still exist. Save what outlives the machine
    virtual void BeforeRelease() {}
    /// The Z80 accepted an NMI (PC = #0066). Return true when the board forces
    /// a NOP onto the bus for the #0066 fetch; the Z80 then continues at #0067
    virtual bool OnNmiAccepted() { return false; }
    /// Whether executing from Z80 bank `bank` closes a TR-DOS session
    /// (CF_LEAVEDOSRAM). Default: the bank currently maps RAM
    virtual bool IsDosLeavingBank(uint8_t bank) const;
    /// An opcode fetch from #3Dxx while a TR-DOS session is being entered (CF_SETDOSROM) or is on (the DOS ROM
    /// answers): a board whose chipset holds the clock there adds the wait (ZX-Evo). Called from the instruction
    /// start only in those states, so a machine that ignores it pays one call per #3Dxx fetch
    virtual void OnDosRomFetch([[maybe_unused]] uint16_t pc) {}
    /// endregion </Board NMI hooks>

    /// The machine answers a Kempston joystick with Joystick::Read(): its board decodes one, or a fitted slot card
    /// provides the function (the `kempston` interface on a 48K). False: the host joystick keys are not bound, the
    /// TTD blob is not carried, the input calls warn and name the card that fits
    bool HasKempstonJoystick() const { return _slotKempstonJoystick || BoardHasKempstonJoystick(); }
    /// The model's own decode (#1F; Scorpion #FF1F). Machines without the arm stay false
    virtual bool BoardHasKempstonJoystick() const { return false; }
    /// Why this board takes no section-timer opcode markers (an LD r,r of one register, a no-op on the Z80): the
    /// board gives those opcodes a meaning or is excluded. Null: the markers are free here
    virtual const char* OpcodeMarkersRefusal() const { return nullptr; }
    /// The register a device of this machine has selected now, by the input role of its select claims (the device
    /// access watch's seed when it starts): AyIo = the AY data read's register (ITurboSoundDevice::getBusReadRegister),
    /// the Next adds NextReg; -1 when not known or not a register (the TSFM status byte)
#pragma push_macro("slots")
#undef slots
    virtual int SelectedIndex(slots::InputRole role) const;
#pragma pop_macro("slots")
    /// A slot-built card with the kempston-joystick function is fitted (SlotManager::BuildCards / ReleaseCards)
    void SetSlotKempstonJoystick(bool fitted) { _slotKempstonJoystick = fitted; }

    virtual bool IsFEPort(uint16_t port);

    /// Returns true if the last DecodePortIn call was handled by a real hardware device.
    /// Z80::in() uses this to decide whether to apply the floating bus override:
    /// only unmapped ports (no device responded) get the floating bus byte.
    bool WasLastPortDecoded() const { return _lastPortDecoded; }
    /// A read of a port nothing decoded sees the ULA's floating bus on the Spectrums; a board whose bus decode says otherwise
    /// (the Next: only #xxFF and the +3 port) overrides this to keep the idle #FF
    virtual bool FloatingBusDrives(uint16_t port) const { return (port & 0x0001) != 0; }

    uint8_t Default_Port_FE_In(uint16_t port, uint16_t pc);
    void Default_Port_FE_Out(uint16_t port, uint8_t value, uint16_t pc);
    /// Border colour bits above the FE colour Default_Port_FE_Out hands the screen: the bright bit (8) of a machine
    /// with a 16 colour border, set by its FE handler before the call (Pentagon 2.666 LE: NOT A3)
    uint8_t _borderHighBits = 0;
    /// The border color a port write sets (#FE, a model's alias of it): the screen takes it, and while the machine's
    /// events are watched a change of the color is border_change (gsdebughooks.h). One load and test otherwise
    void SetBorderFromPort(uint8_t color);
    /// The model tells border_change from its own border register (TS-Conf: BORDER, the palette index #FE and #nnAF
    /// write), so SetBorderFromPort only sets the screen's color. Read only while the machine's events are watched
    bool _borderEventsByModel = false;

    /// Standard Kempston Mouse address decode (A5-A0 = 011111, A9 = 1; A8/A10 select the register)
    static bool Standard_IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister);
    /// Standard decode gated by presence, TR-DOS ports and explicitly registered peripherals.
    /// Virtual: a model with a documented deviation overrides it (design §3.1)
    virtual bool Default_IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const;
    /// Mouse-port predicate as the model's DecodePortIn actually applies it: the default
    /// is the gated standard decode, models with a documented deviation (Scorpion TR-DOS
    /// trigger / Shadow Monitor beta mirrors) override it. Introspection must probe this
    /// one, not Default_ directly, or model deviations go unreported
    virtual bool IsPort_KempstonMouse(uint16_t port, uint8_t& outRegister) const;
    uint8_t Default_Port_KempstonMouse_In(uint16_t port, uint16_t pc);

    /// Kempston joystick, the part every decoder with a #1F arm shares. The arm decides WHETHER #1F is the stick on
    /// this machine right now (shadow, TR-DOS, CP/M, ahead of the mouse); these answer it. It cannot be a
    /// registered handler like the other devices: the exact key #1F belongs to the WD1793, and the two are told
    /// apart by that very gating
    bool IsKempstonJoystickFitted() const;
    /// The stick's port value; 0x00 (nothing pressed) with no device or one that is not fitted
    uint8_t Default_Port_KempstonJoystick_In() const;

    /// Whether a decoded port value belongs to the Beta-128 FDC register set
    /// (#1F status/cmd, #3F track, #5F sector, #7F data, #FF system). The port
    /// set is identical on every Beta-128 machine, so the predicate lives on
    /// the base class and is shared by the model decoders for session gating
    bool IsBeta128Port(uint16_t decodedPort) const;

    /// A Beta 128 on a Sinclair (48K-BETA128, the 128K and +3 decoders): the interface decodes the low byte only
    /// (FUSE beta.c; MAME beta128.cpp decodes even fewer lines) and drives the bus only while the TR-DOS ROM is
    /// paged in (CF_TRDOS). Returns false when the low byte is not a Beta port; otherwise the cycle is the Beta's:
    /// with TR-DOS on it reaches the WD1793 / system register, with it off a read stays undecoded (Z80::in()
    /// serves the floating bus) and a write is dropped, both marked wasBeta128Gated
    bool TryBeta128LowBytePortIn(uint16_t port, uint8_t& result, PortDecodeDisposition& disp);
    bool TryBeta128LowBytePortOut(uint16_t port, uint8_t value, PortDecodeDisposition& disp);

    /// Whether a decoded port value belongs to the General Sound host mailbox
    /// (#33 reset/NMI, #B3 data, #BB command/status). Shared the same way as
    /// IsBeta128Port, for model decoders to gate these rows on whether a GS
    /// card is actually fitted ([SOUND] GSType=Z80|LW) - without the gate, a
    /// card-less machine still resolves these ports to their canonical form
    /// and PeripheralPortIn/Out then finds no registered device and logs a
    /// warning on every access, which GS presence-probing software (the #B3/
    /// #BB/#33 read/write pattern is the documented detection method) hits on
    /// every probe.
    bool IsGsPort(uint16_t decodedPort);

    /// region <Port trace (runtime feature "porttrace")>

    /// Re-read the porttrace feature flag from FeatureManager and instantiate or
    /// release the recorder accordingly. Called from FeatureManager::onFeatureChanged.
    void UpdateFeatureCache();
    /// The model's own features (the Next's esxDOS mode), asked at the end of UpdateFeatureCache
    virtual void UpdateModelFeatureCache() {}

    /// Recorder access for transports/tests. nullptr while the feature is off.
    /// Once returned the pointer stays valid for the decoder's lifetime
    /// The port accesses of each registry device (porthistory.h)
    PortHistories& GetPortHistories()
    {
        return _portHistories;
    }
    /// What the program uses, attributed by the registry's claims (deviceaccesswatch.h)
    DeviceAccessWatch& GetAccessWatch()
    {
        return _accessWatch;
    }
    /// The registry's claims of the machine's slots now, for the histories and the watch: after the cards are built
    void BuildAccessObservers();

    PortDiagnosticRecorder* getPortTraceRecorder()
    {
        return _portTraceFeatureCache.load(std::memory_order_acquire) ? _portTrace.get() : nullptr;
    }

    /// Frame-scoped I/O counters (valid while the porttrace feature is on)
    const PortActivitySummary& getActivitySummary() const { return _activitySummary; }

    /// Model decode table for self-describing trace exports. If-chain decoders
    /// have no mask/match table and return an empty vector (the default).
    virtual std::vector<PortTraceDecodeRule> getPortTraceDecodeRules() const { return {}; }

    /// Internal port codes this decoder resolves addresses to, with their names
    /// (PLAN #60(g)): a table-driven decoder maps the address to a code first
    /// (ZX-Evo: the BaseConf decode arm; Sprinter / TSConf: the port-table code),
    /// and the trace records the code so an access stays readable when the map
    /// changes. Empty for decoders without codes
    virtual std::vector<PortTraceCodeName> GetPortTraceCodeTable() const { return {}; }

    /// Static port map for introspection ("which devices respond to which ports
    /// on this machine"). Single per-model switch over config.mem_model, mirroring
    /// the decode conditions of the IsPort_* helpers / decode tables in the model
    /// decoders - keep both sides in sync when a decode changes. Rows are
    /// fitment-conditional: mouse rows only when the mouse device is present,
    /// Beta128 rows only when the TR-DOS interface is configured. Every static
    /// row carries its semantic tags and, for latch registers, the live-value
    /// binding (port-tags-paging design §3.2 - the assignment table is
    /// normative for PortDecoder_PortTag_Test).
    std::vector<PortMapEntry> getPortMapEntries() const;

    /// Entries carrying ALL of the given tag bits (exact-subset match over
    /// the full tag set - a member bit in the query demands that member, so
    /// HasAnyTaggedPort(SoundCovox) is a true per-soundcard fitment answer;
    /// use GetSoundEntries to enumerate a whole family). Thin filter over
    /// getPortMapEntries() - the row count is a few dozen and fitment-
    /// conditional rows would invalidate any cached index, so a linear scan
    /// is simpler to keep correct. Rows are returned BY VALUE:
    /// getPortMapEntries() builds a fresh vector per call, so pointer views
    /// into it would dangle.
    std::vector<PortMapEntry> GetEntriesByTags(PortTagSet categories) const;

    /// Entries of one Sound family member (SoundAy, SoundCovox, ...).
    std::vector<PortMapEntry> GetSoundEntries(PortTag member) const;

    /// Whether at least one entry carries ALL of the given category bits -
    /// the fitment/capability answer for future consumers (P2-3).
    bool HasAnyTaggedPort(PortTagSet categories) const;

    /// All latch rows (latch != None) that can steer the given categories -
    /// the direct input to /state/paging's static half (P1-2 Phase 2).
    std::vector<PortMapEntry> GetPagingLatches(PortTagSet categories = Tags(PortTag::Memory)) const;

    /// Single switch PagingLatch -> EmulatorState field (the fields already
    /// exist and are TTD-checkpointed - no new state). Static: the mapping
    /// needs no decoder state. Reserved atm/TSConf members read 0 until their
    /// decoders land on the atm branch.
    static uint32_t ReadPagingLatch(PagingLatch latch, const EmulatorState& state);

    /// Mouse routing answer (design Q4, feeds /mouse/status and /ports live):
    /// would a mouse port read actually be decoded right now, and if not, why.
    /// Probes the canonical buttons port #FADF through the virtual
    /// IsPort_KempstonMouse gate, so model-specific deviations
    /// (Scorpion TR-DOS / Shadow Monitor gating) are honored.
    void GetMouseRoutingState(bool& decoded, std::string& note) const;

    /// What a read of the mouse register `reg` (0 buttons, 1 X, 2 Y) returns on a
    /// machine whose mouse ports are not the Kempston interface (the ZX-Evo AVR's
    /// PS/2 mouse, the Sprinter board mouse); no side effects. False: the
    /// Kempston device answers (Mouse::ReadRegister)
    virtual bool PeekMouseRegister([[maybe_unused]] uint8_t reg, [[maybe_unused]] uint8_t& value) const { return false; }
    /// The machine's mouse ports read a mouse built into the machine (the ZX-Evo AVR's PS/2 mouse, the
    /// Sprinter board mouse), never the Kempston interface (Mouse): that one is then not wired, and
    /// automation does not offer it as a device (docs/inprogress/2026-10-03-mouse-api-routing/design.md)
    virtual bool HasMachineMouse() const { return false; }

    /// A byte of the app a coprocessor of the machine runs, at an address of the app's ELF image (the TS-Conf
    /// VDAC4 board's ESP32: DOOM-VDAC4, R-Type VDAC4). No side effects; emulation thread (the haptic probes'
    /// `cpu: esp`, read at the frame end). False: no such coprocessor, no app running, or the address outside its image
    virtual bool PeekEspAppByte(uint32_t address, uint8_t& value) const
    {
        (void)address;
        (void)value;
        return false;
    }

    /// Pads beyond the Kempston byte: the ZX Next's two joystick connectors, 12 buttons each. A connector's state: bit 0 right, 1 left, 2 down,
    /// 3 up, 4 B (fire), 5 C, 6 A, 7 START, 8 Y, 9 Z, 10 X, 11 MODE (zxnext.vhd i_JOY_LEFT / i_JOY_RIGHT). Connector 0 is the left one (the
    /// host's pad: its low byte is the Kempston device), 1 the right one. Default: no pads
    static constexpr unsigned kPadConnectors = 2;
    static constexpr uint16_t kPadMask = 0x0FFF;
    virtual bool HasPads() const { return false; }
    virtual uint16_t PadState(unsigned connector) const { (void)connector; return 0; }
    /// Set the whole state of a connector (the journaled input event TTDInputKind::NextPad lands here); false when there is no such pad
    virtual bool ApplyPadState(unsigned connector, uint16_t state) { (void)connector; (void)state; return false; }


    /// region <TTD model-specific state (parent TDD 6.4)>
    ///
    /// TTDChipsetState carries only the standard Spectrum 128K ports, so the
    /// TTD framework cannot know that a machine has extra latches - and a
    /// latch nobody captures is lost silently on restore, which is the worst
    /// possible failure for a time-travel debugger.
    ///
    /// The decoder owns those latches, so the decoder declares them. The
    /// declaration is deliberately split from the implementation:
    ///
    ///   GetTTDModelStateTypes()   - "I have state beyond the standard ports"
    ///   CreateTTDSerializers()  - "...and here is how to capture it"
    ///
    /// Declaring without implementing is a HARD ERROR at StartRecording: a
    /// model can state the contract before anyone writes the serializer, and
    /// TTD then refuses to record rather than producing a recording that looks
    /// fine and restores wrong. Both default to empty, which is the correct
    /// answer for any machine fully described by the standard 128K ports.

    /// Model-specific state this machine carries beyond TTDChipsetState.
    virtual std::vector<ttd::TTDDeviceType> GetTTDModelStateTypes() const { return {}; }

    /// A TTD session's baseline device states (raw, by device) against this machine's fixed population
    /// (expansion slots): false with `why` refuses the session at load, as a General Sound personality mismatch
    /// does. Default: no slots, nothing to compare
    virtual bool TtdSessionMatches(const ttd::TTDDeviceStates& states, std::string& why) const
    {
        (void)states;
        (void)why;
        return true;
    }

    /// TTD time units per base T-state: the least common multiple of every
    /// hardware CPU clock ratio the model can select (EmulatorState::
    /// ttd_clock_units). 1 for models without a hardware turbo
    virtual uint8_t TtdClockUnits() const { return 1; }

    /// How the board clocks its WD1793 (docs/WD1793/WD1793_Timeouts.md, "Controller clock and data rate").
    /// Every standard Beta 128 style interface runs the chip at a fixed 1 MHz; boards with automatic
    /// "turbo VG" hardware override this. The [Beta128] TurboVG= option can override it again (Core::Init)
    virtual FdcClockPolicy DefaultFdcClockPolicy() const { return FdcClockPolicy::Fixed1MHz; }

    /// The board ties the READY pin of its WD1793 to HLD (WD1793::SetReadyFromHeadLoad): a read or write command that
    /// finds the head unloaded ends at once with NOT READY. So does every Beta 128 board whose schematic was read: the
    /// original interface, Pentagon, Scorpion, KAY, Profi, ATM Turbo 1 and 2+, ZX Evolution, Sprinter
    /// (docs/WD1793/WD1793_Timeouts.md)
    virtual bool FdcReadyFromHeadLoad() const { return true; }

    /// The machine's clock chip as the automation interfaces reach it
    /// (RtcAccess, DeviceState::Rtc). `chip` is null when the machine has no
    /// clock the guest can reach; `absentReason` then says why
    struct RtcBinding
    {
        Ds12887* chip = nullptr;
        std::string ports;          ///< how the Z80 reaches it
        std::string nvramFile;      ///< battery-backed image, empty = session only
        std::string absentReason;
    };
    virtual RtcBinding GetRtcBinding() { return {nullptr, "", "", "This machine has no CMOS clock"}; }

    /// Front-panel switches (FrontPanelSwitch). A machine without the switch answers false to all three; Set changes
    /// the machine at once and is called on the emulation thread (Emulator::SetFrontPanelSwitch routes it there)
    virtual bool HasFrontPanelSwitch(FrontPanelSwitch sw) const { (void)sw; return false; }
    virtual bool GetFrontPanelSwitch(FrontPanelSwitch sw) const { (void)sw; return false; }
    virtual bool SetFrontPanelSwitch(FrontPanelSwitch sw, bool on) { (void)sw; (void)on; return false; }

    /// The PC of the instruction doing the I/O in progress (the video change log notes it): the
    /// main CPU's M1 address; a machine whose CPU is a library (the Sprinter's Z84C15) overrides it
    virtual uint16_t IoPc() const;

    /// Memory the machine's devices own outside the CPU's RAM / ROM pages (devicememory.h:
    /// the Sprinter's video RAM), reached by name from every automation interface
    virtual void CollectMemoryRegions(std::vector<IDeviceMemoryRegion*>& out) { (void)out; }

    /// Emulated machine time in microseconds: the base T-states run since
    /// power-on (every closed frame, whatever its length) plus the position in
    /// the current frame (TTD time units, so a hardware turbo switch mid-frame
    /// does not move it), at the CPU's rate. Restored with the chipset by a
    /// TTD seek, which makes it the time base of clocks that must replay
    /// deterministically (Ds12887 in emulated mode)
    uint64_t EmulatedMicroseconds() const;

    /// The TTD session's wall time at the current emulated moment (host civil
    /// microseconds; Ds12887::kNoSessionWall outside a session): the one time
    /// base of every real-time clock of the machine (Phase 3, Step 5)
    int64_t SessionWallMicros() const;

    /// The machine's clock chip whether or not the guest can reach it now (RtcBinding may say absent); null = none.
    /// Core::Reset rebases it: a reset zeroes the emulated time, not the battery clock
    Ds12887* RtcChip() const { return _rtcChip; }

    /// Serializers for the ids above. Ownership transfers to the caller.
    /// Every type from GetTTDModelStateTypes() must be covered.
    virtual std::vector<std::unique_ptr<ttd::TTDSerializable>> CreateTTDSerializers() const
    {
        return {};
    }

    /// The board options of this model that change timing or decoding (TTD
    /// configuration fingerprint, Phase 3, Step 4): "<model>.<option>" fields
    /// added to @p fp. A replay on other options is reported, not refused
    virtual void AddTTDBoardSettings(ttd::TTDConfigFingerprint& fp) const { (void)fp; }

    /// Model devices whose memory the time-travel engine records as regions
    /// but that are no serializer of their own (the ZX-Evo AVR EEPROM, the
    /// SMUC EEPROM). They stay owned by the decoder
    virtual void CollectTTDRegionSources(std::vector<ttd::ITTDRegionSource*>& out)
    {
        (void)out;
    }
    /// endregion </TTD model-specific state>

    /// Assemble the session metadata (model name, timing base, decode rules)
    /// written into every exported trace
    PortTraceSessionInfo getPortTraceSessionInfo() const;

    /// endregion </Port trace>

protected:
    /// A model's clock chip: the machine's emulated time and the TTD session wall are its emulated time base (a TTD
    /// recording, the tests' fixed start). Called once, from the constructor
    void BindRtc(Ds12887& chip);
    Ds12887* _rtcChip = nullptr;

    /// The IDE board decodes before the model's own ports (UnrealSpeccy io.cpp
    /// order). A model calls these first in DecodePortIn / DecodePortOut: when
    /// they return true the I/O is done, trace and breakpoints included
    bool TryIdePortIn(uint16_t port, uint16_t pc, uint8_t& result);
    bool TryIdePortOut(uint16_t port, uint8_t value, uint16_t pc);
    /// The bus state the board's gate looks at: TR-DOS ports on (CF_TRDOS) by
    /// default; Profi adds its EXT mode, ATM its DOS-ports rule
    virtual IdeAdapter::Gate IdeGate();

    /// Called by subclasses AFTER hardware I/O completes.
    /// Handles: breakpoints, port access tracking, port trace capture, analyzer notifications.
    /// @param port The RAW port address as seen by the Z80 (breakpoints match on raw)
    /// @param result The value read from the port
    /// @param pc Program counter of the IN instruction
    /// @param disp Decode attribution filled by the subclass dispatch (decoded port,
    ///             rule index, gate/inline flags). Defaults to "unmapped/unknown" for
    ///             legacy callers that have no decode information.
    void OnPortInComplete(uint16_t port, uint8_t result, uint16_t pc,
                          const PortDecodeDisposition& disp = {});

    /// Called by subclasses AFTER hardware I/O completes.
    /// Handles: breakpoints, port access tracking, port trace capture, analyzer notifications.
    /// @param port The RAW port address as seen by the Z80 (breakpoints match on raw)
    /// @param value The value written to the port
    /// @param pc Program counter of the OUT instruction
    /// @param disp Decode attribution filled by the subclass dispatch
    void OnPortOutComplete(uint16_t port, uint8_t value, uint16_t pc,
                           const PortDecodeDisposition& disp = {});

public:
    /// A port write the CPU makes without a port cycle: the Z80N NEXTREG instruction writes a register the way OUT #243B,reg then
    /// OUT #253B,value would, and is reported as that pair (one call per port). Port breakpoints, the port access tracker and the port trace
    /// (rule PortTraceRule::kNoBusCycle) see it; no hardware is written here (the caller writes the register) and nothing goes to the TTD
    /// journals (Z80NEngine::NextReg journals the pair itself)
    void OnPortWriteWithoutBusCycle(uint16_t port, uint8_t value, uint16_t pc);

protected:
    /// Build and push one PortTraceEvent. Only called when _portTraceFeatureCache is true.
    /// Exactly ONE event is recorded per Z80 I/O operation (single-event invariant) —
    /// inline handlers must never call this directly.
    void RecordPortTrace(bool isOut, uint16_t rawPort, uint8_t value, uint16_t pc,
                         const PortDecodeDisposition& disp);

    virtual std::string GetPCAddressLocator(uint16_t pc);
    /// endregion </Interface methods>


    /// region <Interaction with peripherals>
public:
    bool RegisterPortHandler(uint16_t port, PortDevice* device,
                             PortTagSet tags = 0);
    void UnregisterPortHandler(uint16_t port);

    uint8_t PeripheralPortIn(uint16_t port);
    void PeripheralPortOut(uint16_t port, uint8_t value);

    /// Full-decode observer registration (see _fullDecodeClaims): the device
    /// sees every Z80 IN/OUT on the exact raw port address IN ADDITION to the
    /// regular model decode - the shared-bus semantics of a real bus card.
    /// Duplicate registration of the same port is rejected, like RegisterPortHandler.
    bool RegisterFullDecodePort(uint16_t port, PortDevice* device);

    /// Remove a full-decode observer. The device pointer must match the
    /// registration - a stale observer would keep firing into a dead object.
    void UnregisterFullDecodePort(uint16_t port, PortDevice* device);

    /// Low-byte full-decode observer registration (see
    /// _fullDecodeClaims): the device sees every Z80 IN/OUT whose raw
    /// port low byte matches, in addition to the regular model decode - the
    /// decode behaviour of a card that wires only A0..A7. Duplicate
    /// registration of the same low byte is rejected, like the exact variant.
    bool RegisterFullDecodeLowBytePort(uint8_t port, PortDevice* device);

    /// A mainboard device of this model owns every port with this low byte,
    /// so no card or COM port may be fitted there (TS-Conf: #EF is ZiFi)
    virtual bool ReservesLowByte(uint8_t lowByte) const
    {
        (void)lowByte;
        return false;
    }

    /// What this machine offers network and serial devices (network TDD §8):
    /// the edge connector for ZX-Bus cards and its own serial port, if any.
    /// The network manager and every interface build their choices from it,
    /// shared code never names a model (a first step towards machine ->
    /// buses / extension slots -> devices)
    struct NetworkCapabilities
    {
        bool zxBus = true;   ///< ZX-Bus cards fit (ZXNETUSB, ZX-WiFi)

        enum class SerialPort : uint8_t
        {
            None,     ///< no serial port of its own (a ZX-WiFi card adds one)
            EvoAvr,   ///< ZX-Evo: the AVR firmware's 16550 on #xxEF
            ZiFi,     ///< TS-Conf: the TS AVR firmware's 16550 and ZiFi on #xxEF
            Atm2Kbc,  ///< ATM Turbo 2+: the keyboard controller's RS-232 (its MCU's UART, not on #xxEF)
            Profi8251,   ///< ZX Profi v5: the board's 8251 USART at #D3 / #F3 (extended port map), clocked by its 8253
            NextUart,    ///< ZX Next: the two UARTs at #133B-#163B (ESP = UART 0 = attachSerialPeer, Pi = UART 1 = attachSecondSerialPeer)
            P2666Uart,   ///< Pentagon 2.666 LE: the FPGA's own 16550-like UART on #F8EF..#FFEF (attachSerialPeer)
        } serialPort = SerialPort::None;

        /// The serial port's firmware by config name (EvoAvr: [EVO] Avr=, Atm2Kbc: [ATM] Kbc=)
        std::string firmware;

        /// The rate an ESP module on the machine's own port ships at when
        /// ComPort= names none (ESPNET / AT without ,<baud>)
        uint32_t espBaud = 115200;

        /// A port that is no 16550 on #xxEF (Atm2Kbc, Profi8251) takes its peer here; nullptr detaches
        std::function<void(ISerialPeer* peer)> attachSerialPeer;
        /// A machine's second serial port (the Next's UART 1); empty = none
        std::function<void(ISerialPeer* peer)> attachSecondSerialPeer;
        /// The Next's joystick connector (NR #0B UART mode): a device plugged into it takes the UART the register selects
        std::function<void(ISerialPeer* peer)> attachJoystickSerialPeer;

        /// The ATM Turbo 2+ INTERNAL I/O connector (cards on the #FB / #FA bus):
        /// plug a device in (true) or pull it (false); empty = no such connector
        std::function<void(IIoBusDevice* device, bool attach)> internalIo;

        /// Atm2Kbc / Profi8251: the RS-232 line as the firmware / program set it (baud); Atm2Kbc: a refit
        /// of the firmware from the config ([ATM] Kbc=); false + reason
        std::function<uint32_t()> serialBaud;
        std::function<bool(std::string& error)> reloadFirmware;

        /// The serial port's behavior (EvoAvr: by the configured AVR firmware)
        Uart16550::Params uart;
        /// EvoAvr / ZiFi: the board AVR's wait (its main loop), shared by #xxEF and the Gluk clock port
        EvoAvrWait* avrWait = nullptr;

        /// Which register an #xxEF access reaches (ComPort::RegisterOf);
        /// nullptr = A10..A8
        std::function<int(uint16_t port)> serialRegister;

        /// The TS-Labs AVR firmware's ZiFi block (TS-Conf; a ZX-Evo with a TS firmware from 2016-02)
        bool zifi = false;
        /// The TS-Conf wait-port interrupt (vector #F9, INTMASK bit 3); empty: none (BaseConf FPGA)
        std::function<void()> waitPortInterrupt;

        /// Expansion slots a network card can take (network tdd §5.2; the Sprinter's two ISA slots). The machine
        /// config names what each holds; NetworkManager builds a network card configured there and plugs it with
        /// `fit`. Empty on every machine without such slots
        struct Slot
        {
            std::string id;                   ///< "isa1", "isa2"
            std::string bus;                  ///< "isa"
            std::string label;                ///< "ISA slot 2 (J7), page #D6"
            std::string configured;           ///< the card kind the config puts there ("ne2000"; "" = none)
            bool networkCard = false;         ///< `configured` is a network card NetworkManager builds
            // The configured card's settings (network cards)
            std::string chip;                 ///< NE2000: "RTL8019AS" | "UM9003" | "NE1000"
            uint16_t base = 0;
            uint8_t irq = 0;
            std::array<uint8_t, 6> mac{};
            std::string portKey;              ///< "isa2.eth" (a UART card: "isa1.uart0")
            bool macAuto = true;              ///< the MAC is the automatic one (a card picks its own family's form)
            uint8_t instance = 0;             ///< the emulator instance number in automatic MACs
            std::string peer;                 ///< UART cards: ComPortSpec text of the (first) UART's line ("" = the card's default)
            std::string peerB;                ///< two-UART cards (SprinterSerial): the second UART's line ("" = NONE)
            uint8_t irqB = 0;                 ///< two-UART cards: the second UART's IRQ jumper (0 = open)
            bool partialDecode = false;       ///< SprinterSerial: D3 not fitted (A15-A10 not decoded)
            /// Plug the device in (nullptr pulls it); false with the reason when the slot refuses it
            std::function<bool(IIoBusDevice* device, std::string& why)> fit;
            /// Why a configured card is not there (shown in the machine's own slot report)
            std::function<void(const std::string& why)> notFitted;
            /// A runtime change of a UART card's line (automation's isaN_peer / isaN_peer_b): the machine keeps it as
            /// the slot's configured peer of that UART (0 = the first)
            std::function<void(int channel, const std::string& peer)> setPeer;
        };
        std::vector<Slot> expansionSlots;   ///< not "slots": a Qt macro, and the GUI includes this header
    };
    virtual NetworkCapabilities DescribeNetwork() { return NetworkCapabilities(); }

    /// Whether the machine has a ZX-bus that Spectrum peripheral cards (General Sound / NeoGS) plug into
    /// through the exact-match port map (RegisterPortHandler / PeripheralPortIn/Out). Every Spectrum-like
    /// machine has; the Sprinter has one only while an ISA ZX-bus adapter is fitted (Sprinter ISA design
    /// 2026-10-02-sprinter-isa/tdd.md §2 / §6, phase I2). Without it a card would run for nothing, unreachable
    /// by the software, and SoundManager does not fit it
    virtual bool ZxBusPresent() const { return true; }
    /// Whether that ZX-bus carries the host's memory cycles (/MREQ, /CSROM), so a card that serves host memory
    /// reads (the NeoGS ZX-DMA, neogs-zxdma-design.md) can reach the host. True on a machine's own ZX-bus; false
    /// on the Sprinter, whose ISA ZX-bus adapter passes I/O cycles only (ISA open question Q7)
    virtual bool ZxBusMemoryCycles() const { return ZxBusPresent(); }

    /// What the machine's expansion connector passes of one I/O cycle to its slot-built cards (ReadSlotCardCycle /
    /// WriteSlotCardCycle). The default: the cards see every cycle and a read combines by the bus's read rule
    struct SlotCycleGate
    {
        bool connected = true;        ///< the connector carries the cycle at all (false: the cards see nothing)
        bool iorq = true;             ///< its /IORQ reaches the cards (false: only the cards that detect RD / WR see it)
        bool byReadRule = true;       ///< a read combines the board and the cards by the bus's read rule; else the three below
        bool boardData = true;        ///< (a board that drives) its data counts; false: #FF in its place
        bool cardsWithBoard = false;  ///< (a board that drives) the cards' data is ANDed into it
        bool cardsAlone = true;       ///< (a board that does not drive) the cards' data is the value; false: #FF
    };
    virtual SlotCycleGate SlotCardGate(uint16_t port, bool isRead) const
    {
        (void)port;
        (void)isRead;
        return {};
    }

    /// The machine's own configuration events (machineeventjournal.h: the Sprinter's PLD changes), null for
    /// machines that keep none. The video change log lists the events of its frames (/video/changes)
    virtual MachineEventJournal* GetMachineEventJournal() { return nullptr; }

    /// Remove a low-byte full-decode observer. The device pointer must match
    /// the registration - a stale observer would keep firing into a dead object.
    void UnregisterFullDecodeLowBytePort(uint8_t port, PortDevice* device);

    /// region <Slot-built cards (ZX-bus slots, emulator/slots/card.h)>

    /// Slot-built cards share the observers' claim table: their claims sit in slots kSlotCardSlotBase and up, after
    /// the two legacy observer slots, so a port no card claims still costs the one bit test, and a claimed port's
    /// first match tells which resolution runs. A port covered by a legacy observer first stays on the legacy path
    /// (no slot-built card shares a port with one today)
    static constexpr uint8_t kSlotCardSlotBase = 2;
#pragma push_macro("slots")
#undef slots

    /// The bus the slot-built cards sit on: its arbitration, read rule and (BoardWins) the board ports hidden from
    /// Iorq cards, and the machine's built-ins for the shadow report. SlotManager sets it before attaching the cards
    void ConfigureSlotBus(slots::Arbitration arbitration, slots::ReadRule readRule,
                          std::span<const slots::PortClaim> boardPorts, std::span<const slots::BuiltInDef> builtIns);
    /// A card's claims in its slot order (>= kSlotCardSlotBase), cycle detection Iorq or RdWr
    void AttachSlotCard(PortDevice* card, std::span<const slots::PortClaim> claims, uint8_t slotOrder,
                        slots::CycleDetection detection);
    void DetachSlotCard(PortDevice* card);
    /// Whether a slot-built card's IORQGE claim hides this built-in's documented port from the board (CardWins)
    bool IsBuiltInShadowed(const char* builtInId) const;
    /// A socketed chip a card took out of its socket (Q7): the board's decode of its ports still runs, but nothing
    /// on the board drives their reads any more
    void SetBuiltInRemoved(const char* builtInId);
    /// Where the claim table reads the ROM-fetch lock's M1 address and the DOS state (nullptr: never locked, never
    /// DOS). The owner (SlotManager) keeps it alive while cards are attached
    void BindSlotSignals(const slots::IClaimSignals* claimSignals);
#pragma pop_macro("slots")

    /// endregion </Slot-built cards>

    /// Whether a full-decode low-byte card currently claims this raw port's
    /// low address byte (A0..A7 decode of a card like the ZXM-MoonSound)
    bool IsLowByteClaimedByFullDecodeDevice(uint16_t rawPort) const
    {
        return _fullDecodeClaims.IsClaimed(rawPort) && LowByteObserver(rawPort) != nullptr;
    }

    /// Observer bus value cached by the claimed read cycle (ReadCycle, or the
    /// split-phase NotifyFullDecodeIn) for the given port - the value the
    /// claiming card drove onto the bus. 0xFF when no claimed cycle serviced
    /// this port (direct DecodePortIn calls outside a bus cycle, e.g. tests)
    uint8_t GetCachedFullDecodeInValue(uint16_t rawPort) const
    {
        return (rawPort == _lastFullDecodeInPort) ? _lastFullDecodeInValue : 0xFF;
    }

    /// Model-decode claim override: a full-decode low-byte card exclusively
    /// owns its claimed port space, so the motherboard partial decoders
    /// (#7FFD paging / AY #BFFD..#FFFD / ULA #FE) must stand down for that
    /// cycle instead of double-delivering the write into paging or AY state.
    /// This models the strict-decode hosts the card was designed for (the
    /// +2A/+3 A14 refinement, Scorpion GAL decoding) while the card is
    /// attached; with no card registered the base decode is untouched.
    /// Beta-128 register decodes keep their own TR-DOS session arbitration
    /// (R6) and are never overridden. Returns true when the model decode
    /// stood down (decodedPort zeroed, disposition flagged).
    ///
    /// @param isRead Pass true from DecodePortIn, false from DecodePortOut.
    ///        A write always stands the model decode down for a registered
    ///        low byte - there is no "drives the bus" ambiguity for an OUT.
    ///        A read is different: only a device whose portDeviceClaimsRead()
    ///        is true for this exact raw port actually asserts its output
    ///        buffer this cycle (e.g. ZXM-MoonSound answers #C4/#C5/#C7
    ///        unconditionally, #7F only once OPL4 NEW2 is armed, but never
    ///        #C6/#7E - those are write-only address latches). For a
    ///        registered-but-non-claiming read the model's own device (ULA/
    ///        AY/FDC) must answer exactly as if the card were not attached -
    ///        returning false here leaves decodedPort untouched so the
    ///        caller's normal decode chain runs.
    ///
    /// The decision is the claim table resolution's (ReadCycle / WriteCycle decide it once per cycle, before the
    /// board decodes); the decoders only apply it at the point of their decode where the card's port space begins.
    /// A direct DecodePortIn / Out call outside a bus cycle (tests, tools) decides it here.
    bool OverrideDecodeForFullDecodeClaim(uint16_t rawPort, uint16_t& decodedPort,
                                          PortDecodeDisposition& disp, bool isRead)
    {
        // A port no observer claims never stands the model decode down: one bit test
        if (!_fullDecodeClaims.IsClaimed(rawPort)) [[likely]]
            return false;
        return OverrideDecodeForClaimedPort(rawPort, decodedPort, disp, isRead);
    }

    /// region <Full-decode clash analysis>

    /// All overlaps between the model decode rules and the registered
    /// full-decode low-byte claims (see PortDecodeClash). Uses the same
    /// self-describing rule table the port trace exports; if-chain decoders
    /// without a table return an empty vector.
    std::vector<PortDecodeClash> FindFullDecodeClashes() const;

    /// Per-rule resolution summary (see PortDecodeRuleOverride): clashing
    /// claim set plus the minimal extra mask bits separating every claim from
    /// the rule while preserving the rule's canonical port. precedences are
    /// marked where no minimal tightening exists.
    std::vector<PortDecodeRuleOverride> FindFullDecodeRuleResolutions() const;

    /// endregion </Full-decode clash analysis>

    /// Split-phase OUT tap (tests, tools; the Z80 runs WriteCycle): forward a raw-port write to the registered
    /// observer (if any). A port no observer claims costs one bit test
    void NotifyFullDecodeOut(uint16_t port, uint8_t value)
    {
        if (_fullDecodeClaims.IsClaimed(port)) [[unlikely]]
            NotifyClaimedOut(port, value);
    }

    /// Split-phase IN tap (tests, tools; the Z80 runs ReadCycle, which applies R6 itself): query the observer for a
    /// raw-port read. Returns the
    /// observer's bus value (0xFF when none) and sets handled=true when an
    /// observer is registered; claimsBus=true when the observer claims the
    /// read (portDeviceClaimsRead). Z80::in() applies it with
    /// legacy-device priority unless the observer claims the bus: a port
    /// already handled by the model decode keeps that device's value (R6 -
    /// an observer card must not alter an existing device's reads); a
    /// claimed port is driven by the observer (armed card on the shared
    /// bus); an otherwise-undecoded port is driven by the observer too
    /// (floating bus suppressed for it).
    uint8_t NotifyFullDecodeIn(uint16_t port, bool& handled, bool& claimsBus)
    {
        // The cached observer value (_lastFullDecodeInValue) follows every IN, claimed or not
        _lastFullDecodeInPort = port;
        if (_fullDecodeClaims.IsClaimed(port)) [[unlikely]]
            return NotifyClaimedIn(port, handled, claimsBus);
        handled = false;
        claimsBus = false;
        _lastFullDecodeInValue = 0xFF;
        return 0xFF;
    }

    /// region <Bus cycles (the Z80 I/O funnel)>

    /// One I/O read cycle as the Z80 runs it (Z80::inFromBus): the claim table resolution and the board's decode in
    /// one pass. A port no card claims is the board's alone (one bit test, then DecodePortIn). On a claimed port the
    /// card sees the cycle first (its value is cached for the board's claim override), then the board decodes, and
    /// the bus value follows the shared-bus rule R6: a port the board decoded keeps the board device's value unless
    /// the card claims the read (portDeviceClaimsRead: an armed card); an otherwise-undecoded port is driven by the
    /// card. cardDrove is true when a card drove the bus (the floating bus must not apply)
    uint8_t ReadCycle(uint16_t port, uint16_t pc, bool& cardDrove)
    {
        if (!_fullDecodeClaims.IsClaimed(port)) [[likely]]
        {
            cardDrove = false;
            return DecodePortIn(port, pc);
        }
        return ReadClaimedCycle(port, pc, cardDrove);
    }

    /// One I/O write cycle as the Z80 runs it (Z80::out): a claimed port's card sees the write first, then the board
    /// decodes it (its claim override may stand down). A port no card claims costs one bit test
    void WriteCycle(uint16_t port, uint8_t value, uint16_t pc)
    {
        if (_fullDecodeClaims.IsClaimed(port)) [[unlikely]]
        {
            WriteClaimedCycle(port, value, pc);
            return;
        }
        DecodePortOut(port, value, pc);
    }

    /// endregion </Bus cycles (the Z80 I/O funnel)>

    /// Test hook: see slots::PortClaimTable::SetScanTrapForTests (rebuilds the table)
    void SetFullDecodeScanTrapForTests(PortDevice* trap);

    /// The full-decode observers' claim table (read-only: reports and tests)
#pragma push_macro("slots")
#undef slots
    const slots::PortClaimTable& GetFullDecodeClaims() const { return _fullDecodeClaims; }
#pragma pop_macro("slots")

    /// Self-decoding device registration (see PortDevice::tryClaimOut/In).
    /// A device may only be registered once; unregister is a no-op if absent
    bool RegisterSelfDecodingDevice(PortDevice* device);
    void UnregisterSelfDecodingDevice(PortDevice* device);

    /// Tries every registered self-decoding device, in registration order,
    /// against the raw port. Model DecodePortIn/Out() implementations call
    /// this as their final fallback - after exact-match dispatch and any
    /// higher-priority model-specific decode (e.g. Beta128 FDC precedence)
    /// have already declined the address - and use the return value to
    /// distinguish "a self-decoding peripheral claimed this" from "truly
    /// unmapped" for port-trace disposition. Stops at the first claim.
    bool DispatchSelfDecodingOut(uint16_t rawPort, uint8_t value)
    {
        if (!_selfDecodingClaims.IsClaimed(rawPort)) [[likely]]
            return false;
        return DispatchClaimedSelfDecodingOut(rawPort, value);
    }
    bool DispatchSelfDecodingIn(uint16_t rawPort, uint8_t& outValue)
    {
        if (!_selfDecodingClaims.IsClaimed(rawPort)) [[likely]]
            return false;
        return DispatchClaimedSelfDecodingIn(rawPort, outValue);
    }
    
    /// Unlock port 7FFD paging for snapshot loading or debug sessions: clears the
    /// p7FFD lock bit, so subsequent port writes via DecodePortOut() are accepted
    void UnlockPaging();
    
    /// Lock port 7FFD paging (for debug sessions only, not used in normal operation)
    void LockPaging();

    /// A 48K / 128K Spectrum snapshot is about to be committed (after the reset, before its #7FFD): bring the model's
    /// paging into the plain Spectrum 128K form its program expects. The reset of an extended model leaves it in its
    /// own form (the Pentagon 1024's #EFF7 enables 1 MB paging, where #7FFD bit 5 is a page bit, not the lock). Default:
    /// nothing, the machine already behaves like a 128K
    virtual void EnterSpectrum128Paging(uint16_t pc) { (void)pc; }

    /// A 48K / 128K Spectrum state was committed (snapshot load, state transfer): its RAM is in pages 0..7 and its
    /// #7FFD written. A model whose window shows another page than #7FFD bits 2..0 name (the Pentagon 2.666 maps a
    /// locked machine's #C000 to page 32 + bank, its D-3) puts the bank there. Default: nothing
    virtual void FinishSpectrum128State() {}

    /// A disk autostart's TR-DOS cold start (Reset(RM_DOS)) reached the TR-DOS command loop, right before it runs the
    /// disk's program: leave the paging the way the user's own boot of a disk would. True when it changed the machine.
    /// Default: nothing, the cold start already is that boot
    virtual bool FinishAutostartColdStart(uint16_t pc) { (void)pc; return false; }

    /// The guest's CPU clock select (the model's hardware turbo latch bits), read before a reset that stands in for
    /// loading a program (Core::ResetKeepingClock: disk autostart, snapshot load) and put back after it with
    /// RestoreClockSelect. A real reset clears the latch and the firmware sets the clock again; the quick reset skips
    /// the firmware, so the program would run at the reset clock. Xpeccy keeps the clock the same way. Default: the
    /// model has no clock select (0, nothing to restore)
    virtual uint16_t GetClockSelect() const { return 0; }
    virtual void RestoreClockSelect(uint16_t select) { (void)select; }

    /// The frame INT window in CPU clocks at the clock now in use, for a board whose INT pulse is not a fixed number
    /// of base T (the Pentagon 2.666 LE: 32 CPU clock edges at any speed). INT is taken when start < t < end. False
    /// (default): the window comes from config.intstart / intlen
    virtual bool FrameIntWindow(uint32_t& start, uint32_t& end)
    {
        (void)start;
        (void)end;
        return false;
    }

    /// Whether #7FFD paging is latched off until reset. A locked #7FFD ignores
    /// every later write, screen bit included, and keeps the value that locked
    /// it (UnrealSpeccy, Fuse, Xpeccy, ZXMAK2 and the MiSTer RTL agree), so the
    /// lock is a function of the latches alone: whatever restores them (TTD, a
    /// snapshot, a reset) restores the lock too. Models whose extension frees
    /// bit 5 override this.
    virtual bool IsPagingLocked() const { return _state && (_state->p7FFD & PORT_7FFD_LOCK) != 0; }

    /// The snapshot commit policy this machine owns (snapshot pipeline, PLAN #84): the plan step asks it before the
    /// legacy commit. nullptr (every machine today) = commit the legacy way
    virtual snapshot::ISnapshotCommitPolicy* GetSnapshotPolicy() { return _snapshotPolicy; }
    /// Give the machine a policy (a decoder does it in its constructor; tests with a fake). Not owned: the policy
    /// must outlive its use, a machine's own policy lives as long as the decoder
    void SetSnapshotPolicy(snapshot::ISnapshotCommitPolicy* policy) { _snapshotPolicy = policy; }

    /// A machine that holds a Spectrum state inside a running mode of its own (a Sprinter in a ZX mode): the banks behind its own
    /// mapping, no reset to receive a state (MachineStateTransfer). nullptr = a plain machine
    virtual const IStateTransferHost* GetStateTransferHost() const { return nullptr; }

    /// The save side (P6): how this machine shows its 128K view to a snapshot. nullptr = the default rule for the model
    /// (snapshotcapture.cpp): the Spectrum models as they are, TS-Conf and the ATMs by their live window map
    virtual snapshot::ISnapshotCapturePolicy* GetSnapshotCapturePolicy() { return _snapshotCapturePolicy; }
    void SetSnapshotCapturePolicy(snapshot::ISnapshotCapturePolicy* policy) { _snapshotCapturePolicy = policy; }

    /// endregion </Interaction with peripherals>


    /// region <Debug information>
public:
    void MuteLoggingForPort(uint16_t port);
    void UnmuteLoggingForPort(uint16_t port);

protected:
    virtual std::string DumpPortValue(uint16_t refPort, uint16_t port, uint8_t value, uint16_t pc, const char* comment = nullptr);
    virtual std::string Dump_FE_value(uint8_t value);

    /// endregion </Debug information>

};