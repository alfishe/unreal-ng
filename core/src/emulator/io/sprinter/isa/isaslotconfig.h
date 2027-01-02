#pragma once

/// @file isaslotconfig.h
/// @brief What the Sprinter's two ISA-8 slots hold: the `[ISA]` keys of the machine config
/// (docs/inprogress/2026-10-02-sprinter-isa/tdd.md §5, network cards: 2026-10-02-sprinter-network/tdd.md §12).
///
/// ```ini
/// [ISA]
/// Slot1=ZXBUS            ; ISA slot 1 (J6, page #D4 / #D0): the ZX-bus adapter, the GS / NeoGS of [SOUND] GSType on it
/// Slot2=NE2000           ; ISA slot 2 (J7, page #D6 / #D2)
/// Slot2Chip=RTL8019AS    ; NE2000: RTL8019AS | UM9003 | NE1000.  EL3C509B: TPO | TP
/// Slot2Base=0x300        ; NE2000: 0x200..0x3E0 in steps of 0x20; EL3C509B: 0x200..0x3E0 in steps of 0x10 (the
///                        ; EEPROM's base). In an INI '#' starts a comment: 0x300 or 300h
/// Slot2Irq=3             ; written into the card's EEPROM (one IRQ line per slot)
/// Slot2Mac=auto          ; auto = 02:53:50:00:<instance>:<slot> (SPRINTERESP: the ESP's station MAC, auto =
///                        ; 5C:CF:7F:5A:<instance>:<slot>)
/// Slot1=SPRINTERESP      ; the SprinterESP Wi-Fi card: TL16C550C at #3E8 (fixed), IRQ 3 (wired), an ESP-12F
/// Slot1Peer=AT           ; what the 16550 is wired to (ComPortSpec): AT (default, the ESP), ESPNET, LOOPBACK,
///                        ; TCP:host:port, SERIAL:device[,baud] (a real ESP on a USB adapter), NONE
/// Slot1=MODEM            ; an ISA Hayes modem: a 16550A at 1.8432 MHz behind an internal modem (network SN4)
/// Slot1Base=0x3F8        ; MODEM: 0x3F8 | 0x2F8 | 0x3E8 | 0x2E8 (COM1-COM4)
/// Slot1Irq=4             ; MODEM: 2 | 3 | 4 | 5 | 7 (on the Sprinter every IRQ pin of a slot is one line)
/// Slot1Peer=MODEM        ; MODEM: the modem itself (default); MODEM,<guest port> also answers calls
/// Slot1=DUAL16552        ; SprinterSerial: PC16552D, COM1 #3F8 (USB, CH340) + COM2 #2F8 (RS-232, MAX232)
/// Slot1Peer=TCP:localhost:2323   ; COM1's line (default NONE); Slot1PeerB= COM2's (ComPortSpec, e.g. MODEM)
/// Slot1Irq=3             ; DUAL16552: jumper J5 joins COM1's INTR to IRQ 3 (default) or 2; 0 = open
/// Slot1IrqB=0            ; DUAL16552: jumper J6 joins COM2's INTR to IRQ 4 or 2; 0 = open (default)
/// Slot1Decode=FULL       ; DUAL16552: FULL (D3 fitted: A15-A10 decoded) | PARTIAL (D3 left out, J1 + J2 closed)
/// Slot1=ULTRAGS          ; Ultra GS; Slot1Base=0x2A0, Slot1GsAlias=0|1
/// Slot1Board=PICOGUS     ; ULTRAGS: PICOGUS (USB port) | PICOMEM (microSD socket)
/// Slot1Firmware=MEDIA    ; ULTRAGS: MEDIA (USB / SD, MP3, FLAC) | STOCK (without them)
/// Slot1=MOONSOUND        ; an OPL4 card: the wavetable at Slot1Base=0x380, FM 8 above; no IRQ
/// Slot1Board=OPL4        ; MOONSOUND: OPL4 (the wave ROM is on the card) | PICOGUS (a program loads the ROM)
/// ```
///
/// Slot numbers are 1 and 2 everywhere a person reads them (config, reports, automation), as on the board and in
/// the Peters Plus notes ("ISA1", "ISA2"); programs call them slot 0 / 1 (pages #D4 / #D6).

#include <cstdint>
#include <string>
#include <vector>

struct CONFIG;

namespace sprinterisa
{

/// A card kind a slot can hold. The numbers are stored in the TTD blob (SprinterIsa, id 33): never renumber
enum class CardKind : uint8_t
{
    None = 0,
    ZxBus = 1,        ///< the ZX-bus adapter with the General Sound / NeoGS (ISA phase I2)
    Ram = 2,          ///< ISA RAM (ISA phase I3)
    Ne2000 = 3,       ///< NE2000-class Ethernet (RTL8019AS default; network phase SN1)
    El3c509b = 4,     ///< 3Com EtherLink III (network phase SN5)
    SprinterEsp = 5,  ///< SprinterESP Wi-Fi: a 16550 + an ESP8266 at #3E8 (network phase SN3)
    Modem = 6,        ///< ISA Hayes modem (network phase SN4)
    Dual16552 = 7,    ///< SprinterSerial: two 16550s (network phase SN4)
    WildSound = 8,    ///< Robus's ISA Wild Sound: two AY and an XM player on an STM32 (docs/inprogress/2026-10-09-wildsound)
    UltraGs = 9,      ///< Ultra GS: PicoGUS / PicoMEM in firmware mode 8 (docs/inprogress/2026-12-27-ultrags)
    MoonSound = 10,   ///< MoonSound: a YMF278B (OPL4) at the ports of the ISA cards with this chip
};

/// NE2000 variants (network tdd §6.4)
enum class Ne2000Chip : uint8_t
{
    Rtl8019as = 0,
    Um9003 = 1,
    Ne1000 = 2,
};

/// 3Com 3C509B boards (network tdd §9): the two the Sprinter 3C509B kit verified (EtherLink3::Variant)
enum class El3Chip : uint8_t
{
    Tpo = 0,   ///< 3C509B-TPO, product ID #9550
    Tp = 1,    ///< 3C509B-TP, product ID #9050
};

/// The board the Ultra GS firmware runs on: the storage it can reach (docs/inprogress/2026-12-27-ultrags/media.md)
enum class UltraGsBoardKind : uint8_t
{
    PicoGus = 0,   ///< PicoGUS 2.0: a USB port (a stick, or SD cards in a reader), no SD socket
    PicoMem = 1,   ///< PicoMEM 1.x: its own microSD socket, no USB host
};

/// What carries the MoonSound's chip: where its 2 MB wave ROM comes from
enum class MoonSoundBoardKind : uint8_t
{
    Opl4 = 0,      ///< a card with the chip and its ROM
    PicoGus = 1,   ///< a PicoGUS with the MoonSound firmware: a program loads the ROM into the card's memory
};

constexpr int kSlots = 2;

/// One slot's settings (plain fields: the struct lives in CONFIG, which is copied as bytes)
struct SlotConfig
{
    uint8_t kind;        ///< CardKind
    uint8_t chip;        ///< NE2000: Ne2000Chip; EL3C509B: El3Chip
    uint16_t base;       ///< I/O base of a network card (NE2000: #300)
    uint8_t irq;         ///< the IRQ the card's configuration names (informational: one line per slot)
    uint8_t macAuto;     ///< 1: 02:53:50:00:<instance>:<slot>
    uint8_t mac[6];
    char peer[64];       ///< UART cards: ComPortSpec text of the (first) UART's line; empty = the card's default
    char peerB[64];      ///< DUAL16552: COM2's line (ComPortSpec); empty = NONE
    uint8_t irqB;        ///< DUAL16552: J6 (COM2's INTR): 4 | 2 | 0 open
    uint8_t partialDecode;   ///< DUAL16552: 1 = D3 not fitted, J1 + J2 closed (A15-A10 not decoded)
    uint8_t gsAlias;         ///< ULTRAGS: 1 = the card also answers on #B3 / #BB (its GSALIAS setting)
    uint8_t board;           ///< ULTRAGS: UltraGsBoardKind; MOONSOUND: MoonSoundBoardKind
    uint8_t stockFirmware;   ///< ULTRAGS: 1 = the published firmware, without the media player (no USB / SD drives)
};

/// The SprinterESP card's fixed resources (rev 1.0.5 schematic: 74HC30 + 74HC27 decode A13-A3 = #3E8 >> 3, INTR to
/// ISA IRQ3, a 14.7456 MHz crystal at the TL16C550C's XIN)
constexpr uint16_t kSprinterEspBase = 0x3E8;
constexpr uint8_t kSprinterEspIrq = 3;
constexpr uint32_t kSprinterEspUartClock = 14745600;

/// The ISA Hayes modem (network tdd §10): a 16550A at a COM base, 1.8432 MHz, the PC convention for its
/// interrupt (MCR OUT2 enables the tri-state IRQ driver)
constexpr uint16_t kModemDefaultBase = 0x3F8;
constexpr uint8_t kModemDefaultIrq = 4;
constexpr uint32_t kPcUartClock = 1843200;

/// SprinterSerial rev 1.1.1 (Roman Boykov, 2022-02-09; https://github.com/romychs/SprinterSerial): a PC16552D,
/// a 74ALS30 compares A9, A7-A3 (and through the 74ALS27 D3 A15-A10) - A8 is the chip's CHSEL (1 = channel A =
/// COM1 #3F8, 0 = channel B = COM2 #2F8); A19-A16 and AEN are not connected. INTA -> J5 -> IRQ2 | IRQ3,
/// INTB -> J6 -> IRQ2 | IRQ4; the MF pins (OUT2) are not connected: nothing gates the interrupts
constexpr uint16_t kSerialCom1Base = 0x3F8;
constexpr uint16_t kSerialCom2Base = 0x2F8;
constexpr uint8_t kSerialDefaultIrqA = 3;

/// The Ultra GS card's factory I/O base (32 ports; #200..#3E0 in steps of #20 except #380)
constexpr uint16_t kUltraGsDefaultBase = 0x2A0;
/// The MoonSound's base: the wavetable ports, FM 8 above at its usual #388
constexpr uint16_t kMoonSoundDefaultBase = 0x380;

/// "PICOGUS" / "PICOMEM"; case-insensitive
const char* UltraGsBoardName(UltraGsBoardKind board);
bool ParseUltraGsBoard(const std::string& text, UltraGsBoardKind& board);
/// "MEDIA" (default: the build with USB / SD, MP3 and FLAC) / "STOCK"; case-insensitive
bool ParseUltraGsFirmware(const std::string& text, bool& stock);
/// "OPL4" / "PICOGUS"; case-insensitive
bool ParseMoonSoundBoard(const std::string& text, MoonSoundBoardKind& board);
/// The slot (0-based) whose MoonSound carries the machine's one OPL4: the first one on a SPRINTER; -1: none
int MoonSoundSlot(const CONFIG& config);
/// The board of the MoonSound in that slot
MoonSoundBoardKind MoonSoundBoard(const CONFIG& config, int slot);

/// The configured slots ([ISA] section)
struct IsaConfig
{
    SlotConfig slot[kSlots];   ///< not "slots": a Qt macro, and the GUI includes CONFIG
};

/// The owner's default population (2026-10-02): slot 1 = the ZX-bus adapter with the General Sound of [SOUND] GSType
/// (the NeoGS in the Sprinter config; ISA phase I2), slot 2 = the NE2000 (RTL8019AS at #300, IRQ 3, automatic MAC)
IsaConfig DefaultConfig();

/// "NONE", "ZXBUS", "RAM", "NE2000", "EL3C509B", "SPRINTERESP", "MODEM", "DUAL16552", "WILDSOUND", "ULTRAGS",
/// "MOONSOUND"
const char* KindName(CardKind kind);
/// The lower-case form automation reports ("none", "zxbus", "ne2000", ...)
std::string KindKey(CardKind kind);
/// Case-insensitive; false for an unknown name
bool ParseKind(const std::string& text, CardKind& kind);

const char* ChipName(Ne2000Chip chip);
bool ParseChip(const std::string& text, Ne2000Chip& chip);
/// "3C509B-TPO" / "3C509B-TP"; parses TPO | TP (also with a 3C509B- prefix)
const char* El3ChipName(El3Chip chip);
bool ParseEl3Chip(const std::string& text, El3Chip& chip);
/// The chip a slot's settings name, in report form (NE2000: "RTL8019AS", EL3C509B: "3C509B-TPO"; others: "")
std::string SlotChipName(const SlotConfig& slot);

/// "#300", "0x300", "300h" or "768"; NE2000 bases #200..#3E0 in steps of #20
bool ParseNe2000Base(const std::string& text, uint16_t& base);
/// An I/O base for a card kind: NE2000 as above, EL3C509B #200..#3E0 in steps of #10
bool ParseSlotBase(const std::string& text, CardKind kind, uint16_t& base);

/// MODEM bases: #3F8, #2F8, #3E8, #2E8 (the same number forms)
bool ParseModemBase(const std::string& text, uint16_t& base);
/// The IRQ a card's configuration may name: MODEM 2/3/4/5/7 (8-bit pins), DUAL16552 J5 0/2/3, J6 0/2/4
bool ValidModemIrq(uint8_t irq);
bool ValidSerialJumper(int channel, uint8_t irq);

/// "auto" or "aa:bb:cc:dd:ee:ff" (also '-' separated)
bool ParseMac(const std::string& text, SlotConfig& slot);

/// The MAC a card in `slot` (0-based) of emulator instance `instance` uses: the configured one, or
/// 02:53:50:00:<instance>:<slot + 1> (locally administered, "SP"; network open question Q3)
void EffectiveMac(const SlotConfig& slot, int slotIndex, uint8_t instance, uint8_t out[6]);

/// Whether this build has the card (the phases that are not built yet refuse the kind with a reason)
bool KindAvailable(CardKind kind, std::string* why = nullptr);

/// One slot of a machine configuration as the slot report shows it (ZX-bus slots SL-8: the ISA slots are the
/// machine's own slots, reported with the slot set)
struct SlotSummary
{
    std::string key;           ///< KindKey: "zxbus", "ne2000", "none"
    std::string name;          ///< "ISA to ZX-bus adapter", "NE2000 Ethernet", "empty"
    std::string details;       ///< "RTL8019AS, #300, IRQ 3"; "" when the card has no resources to name
    bool hostsZxBus = false;   ///< the ZX-bus adapter: a ZX-bus card sits on it ([SLOTS] isa.N)
};
/// The two slots of `config` ([ISA] Slot1, Slot2), slot 1 first
std::vector<SlotSummary> SlotSummaries(const CONFIG& config);

/// A slot population that works but is wrong on the board (empty: none). SprinterSerial with both IRQ jumpers
/// (J5 and J6) fitted: on the Sprinter every IRQ pin of a slot is one line, and the PC16552D's push-pull INTA / INTB
/// fight when their levels differ (network open question Q13, owner 2026-10-04: modeled as the high one winning)
std::string SlotWarning(const SlotConfig& slot, int slotIndex);

}  // namespace sprinterisa
