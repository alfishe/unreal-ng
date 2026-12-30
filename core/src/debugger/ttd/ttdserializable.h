#pragma once

/// @file ttdserializable.h
/// @brief Minimal in-RAM state serialization interface for TTD peripherals.
///
/// Per parent TDD §6.4: implemented by AY/TurboSound, WD1793+FDD, Tape, Covox,
/// TSFM, GeneralSound, and any future sound/expansion peripherals.
///
/// The CPU and chipset do NOT implement this interface — they are stored by
/// value in TTDCheckpoint (see ttdcheckpoint.h) because their state layout
/// is fixed and known at compile time.
///
/// Design constraints (TDD §6.4):
///   - TTDSaveState writes into a caller-provided buffer of TTDStateSize()
///     bytes and must not allocate itself (it runs every frame on the emulator
///     thread). The registry around it does allocate per checkpoint: the blob
///     vectors and the compression of each payload.
///   - Per-payload versioning is not used. Session-level versioning is the
///     session file's (engine/ttdsessionfile.h).
///   - The blob format is the implementer's choice (typically a memcpy of
///     the device's POD state) — there is no shared envelope or framing.
///
/// Blob encoding:
///   - TTDPeripheralRegistry wraps each device's state in a header and
///     compresses the payload when that makes it smaller.
///   - Every blob is self-describing: its header carries the device id, so a
///     blob filed under the wrong device is rejected rather than loaded.
///
/// The same implementations serve both TTD checkpoints and the in-RAM
/// snapshot serializer (TDD §6.1 "Serializer reuse") so the file-snapshot
/// feature and TTD can never disagree about peripheral state.

#include <cstdint>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace ttd {

/// @brief The legacy device id (`legacy_id` in ttd.ksy): the blob ids of the
/// deleted TTD v1 format, kept as the legacy id table. FROZEN at 65: no value is
/// added (D23 completed, d23-device-keys.md). A device is identified by its
/// TTDDeviceKey (type + instance); a new device declares a TTDDeviceType only
/// (TTDSerializable::TTDType) and keeps PeripheralId::None. The values here
/// never change: session files name devices by them, restore order and the
/// peripheral mask follow them, and TTDDeviceType keeps the same numbers for
/// the same devices.
enum class PeripheralId : uint8_t
{
    TurboSound = 0,
    BetaDisk   = 1,
    Tape       = 2,
    Covox      = 3,
    TSFM       = 4,
    GeneralSound = 5,
    ScorpionProfROM = 6,  // Scorpion ZS 256 paging (#1FFD, DOS trigger) + ProfROM state machine
    KempstonMouse = 7,    // Kempston Mouse counters/buttons/wheel (core device, every model)
    AtmPaging = 8,        // ATM Turbo 2+ / ATM3 / ZX-Evo BaseConf memory map
    ProfiPaging = 9,      // Profi 1024: #DFFD latch, hi-res palette
    MoonSound  = 10,      // ZXM-MoonSound (YMF278B / OPL4): Tier A chip + host latches
    GeneralSoundLightweight = 11, // GS lightweight personality (in-tree mod player, no coprocessor)
    NeoGS = 12,           // NeoGS card (neogs-tdd.md §7.4): registers and devices; RAM and flash are engine regions 4 and 5
    Plus3Paging = 13,     // +2A/+3 #1FFD latch (ROM high bit, all-RAM modes, motor)
    Upd765 = 14,          // +3 uPD765A floppy controller (drives ride the BetaDisk blob)
    EvoSdCard = 15,       // ZX-Evo Z-Controller + SD card protocol state (not the card's sectors: storage-manager TTD rule)
    TsConfPaging = 16,    // TSConf (PLAN #41): its whole machine state - registers, paging, CRAM, SFILE, INT, DMA, TSU (technical-design §3.13)
    AtaChannel = 17,      // IDE board: channel, both units (task file, transfer, ATAPI sense), adapter latches; not the media
    Ds12887 = 18,         // MC146818 / DS12887 clock: cells, address latch, time base (ATM3, Profi, Scorpion SMUC; Sprinter, TSConf)
    EvoPs2 = 19,          // ZX-Evo AVR PS/2 keyboard: scan code log, parser flags, modifiers, held keys (ATM3)
    ZxNetUsb = 20,        // ZXNETUSB card + W5300 + the virtual network's guest-side tables; received bytes by journal reference (network TDD §6.3)
    EvoTurboCache = 21,   // ZX-Evo BaseConf at 14 MHz: the DRAM's code and data cache words (EvoTurboOverlay)
    EvoFontRam = 22,      // ZX-Evo BaseConf text-mode font RAM (2 KB, #BF bit 2 loads it) and the glyph byte #0EBD reads
    KempstonJoystick = 23, // Kempston joystick state byte (core device; carried by machines whose decoder answers #1F)
    SerialPort = 24,      // the 16550 on #xxEF (ZX-Evo AVR firmware or a ZX-WiFi card) and its peer (network TDD §7)
    SprinterPld = 25,     // Sprinter Sp2000 PLD state, decoder latches, configuration module, INT source, accelerator slot (tdd-integration §2.1)
    Atm2Kbc = 26,         // ATM Turbo 2+ keyboard controller: the MCS-51 (RAM, SFRs, timers, UART), board latches, PS/2 keyboard
    MachineSerialPeer = 27, // the peer on a machine serial port that is no 16550 on #xxEF (ATM Turbo 2+ controller RS-232, ZX Profi v5 8251)
    SprinterVideoRam = 28,  // Sprinter video RAM, 256 KB whole (a TTD v2 memory region once those exist)
    Z84C15 = 29,          // Zilog Z84C15 on-chip block: system registers, wait generator, watchdog, CTC, SIO (FIFOs), PIO, daisy chain
    SprinterFastRam = 30, // Sprinter fast RAM (the four 16 KB cache pages), 64 KB whole (a TTD v2 memory region once those exist)
    SprinterInput = 31,   // Sprinter AT keyboard byte stream (SIO A) and Microsoft serial mouse packet generator (SIO B)
    SprinterCovoxBlaster = 32, // Sprinter Covox / Covox-Blaster: ring, indices, rate phase, INT request, DAC words (S6)
    SprinterIsa = 33,     // Sprinter ISA slots: the #9FBD latch, the card kind in each slot, the cards' bus state (ISA phase I1)
    // Reserved for a Sprinter device that does not exist yet (Sprinter s7-ttd-outcome.md "Reserved"): no serializer,
    // never declared. The device that lands takes its id, declares it and adds its blob - the existing Sprinter
    // blobs keep their layout, so a checkpoint only gains a blob
    SprinterPads = 34,    // reserved (input extras): the two extended joystick pads and their select counters
    Wd1793Context = 35,   // WD1793 command in flight beyond the BetaDisk blob: queued steps, transfer pointers (ttdwd1793context.h)
    AtmIoBus = 36,        // ATM Turbo 2+ INTERNAL I/O connector: the #FB bus address latch
    Atm2IoEsp = 37,       // the ATM2IOESP card on it: the 16550 and its peer (netstate::SerialPort)
    EvoMouse = 38,        // ZX-Evo AVR PS/2 mouse: the Kempston-address registers, plugged in (ATM3, TSConf)
    ZiFiLine = 39,        // the TS AVR's ZiFi UART (USART0) and its peer (netstate::SerialPort)
    ZiFi = 40,            // the TS AVR's ZiFi API block: registers, selector, last-byte times (ZiFi::State)
    CdDrive = 41,         // the IDE board's ATAPI CD drives beyond their task file (AtaChannel): CD audio play state, head,
                          // page 0Eh volume / routing, the READ CD sector waiting for the data buffer; boards with a CD unit only
    Vdac2Memory = 42,     // TS-Conf VDAC2 card: the FT812's memory regions (RAM_G, display lists, REG, CMD, ...), zero runs dropped, until TTD v2 regions
    Vdac2 = 43,           // TS-Conf VDAC2 card: card time, INT edges, monitor source, FT812 control state (EveSaveState, metrics)
    ProfiXtKbc = 44,      // Profi PROFI-XT keyboard controller: the MCS-48 (RAM, registers, ports, timer), output latch, WAIT
                          // flip-flop, the XT keyboard's wire, time base; the table engine's matrix (ProfiXtKbc::State)
    EthernetNics = 45,    // frame-level network cards in expansion slots (the Sprinter's NE2000): DP8390, packet RAM, EEPROM (network tdd §13)
    SlotSerial1 = 46,     // the UART card in expansion slot 1 (the Sprinter's SprinterESP): its 16550 and peer (netstate::SerialPort)
    SlotSerial2 = 47,     // the same for slot 2
    SlotSerial1B = 48,    // the second UART of the card in expansion slot 1 (SprinterSerial's COM2; network phase SN4)
    SlotSerial2B = 49,    // the same for slot 2
    Ppi8255 = 50,         // an 8255 PPI (the ZX Profi's: joystick, printer / Covox): mode word and output latches (Ppi8255::State)
    Pit8253 = 51,         // an 8253 PIT (the ZX Profi v5's COM baud timer): three counters and the clock position (Pit8253::State)
    Usart8251 = 52,       // an 8251 USART (the ZX Profi v5's COM port): registers, buffers, the line, the #B3 latch (Usart8251::State)
    Saa1099 = 53,         // Philips SAA1099 (tdd-saa1099.md §5): registers, generators, LFSRs, envelopes, clock-ratio phase; carried inside its card's blob set
    Smuc = 54,            // Scorpion SMUC board: #FFBA / #7FBA latches, IDE window registers, serial EEPROM link (not its contents)
    EvoAvrVolatile = 55,  // ZX-Evo AVR volatile state: ext type, EEPROM window, LEDs, the /WAIT ports' timing (TS-Conf, ATM3)
    KeyboardMatrix = 56,  // ZX keyboard: the 8 matrix rows and the pressed-key counts (key changes are journal events)
    RzxPlayback = 57,     // RZX playback position and counters (emulator/rzx/rzxttdstate.h); the recording is the medium
    MultiSound = 58,      // ZX-MultiSound card (slot-built): its time base, CPLD latches, YM2203 pair, MIDI line, DACs
    Sam2695 = 59,         // a Dream SAM2695 General MIDI synthesizer (the ZX-MultiSound's): UART, parser, channels, voices; names its bank by SHA-256
    MultiSoundGs = 60,    // the ZX-MultiSound's General Sound (GS profile MultiSound, 1-2 MB RAM): the classic GS blob, own id next to a GS card
    EvoFlash = 61,        // the ZX-Evo's ROM chip as a flash (TS-Conf, ATM3): its command state; the array is the engine region EvoFlash
    NextState = 62,       // the ZX Spectrum Next: NextREG file, memory map, video registers and palettes, sprites, copper, DMA, CTC, interrupts, I2C RTC, Multiface, DivMMC (nextstatecodec.h)
    NextSystemArea = 63,   // the Next's system area, 256 KB: the ROMs the firmware loads in config mode and the DivMMC RAM esxDOS / NextZXOS work in; not RAM pages, so not in the page store
    // Ids from 64 on need the wide peripheral mask (ttdperipheralmask.h)
    MachineSerialPeer2 = 64, // the peer on a machine's second serial port (the Next's UART 1, the Pi's line): same blob as MachineSerialPeer
    JoystickSerialPeer = 65, // the peer plugged into the Next's joystick connector (NR #0B UART mode): same blob as MachineSerialPeer
    Count,                // one past the last legacy id
    None = 0xFF           // no legacy id (every device added after the freeze)
};


/// region <Device descriptor (TTD v2 engine, Phase 2)>

/// Stable device kind, stored in the engine's files. Values 0-65 are
/// PeripheralId's, unchanged, so a legacy id maps to a type by value. A new
/// device takes the next value here and no PeripheralId (frozen at 65, D23).
/// Slot personalities stay separate types (TSFM is not a TurboSound): a state
/// never crosses kinds. Several instances of one kind (the UARTs) share a type
/// and differ by instance name (TTDDeviceDescriptor::instance): a second
/// instance takes no number at all.
enum class TTDDeviceType : uint16_t
{
    TurboSound = 0,
    BetaDisk = 1,
    Tape = 2,
    Covox = 3,
    TSFM = 4,
    GeneralSound = 5,
    ScorpionProfROM = 6,
    KempstonMouse = 7,
    AtmPaging = 8,
    ProfiPaging = 9,
    MoonSound = 10,
    GeneralSoundLightweight = 11,
    NeoGS = 12,
    Plus3Paging = 13,
    Upd765 = 14,
    EvoSdCard = 15,
    TsConfPaging = 16,
    AtaChannel = 17,
    Ds12887 = 18,
    EvoPs2 = 19,
    ZxNetUsb = 20,
    EvoTurboCache = 21,
    EvoFontRam = 22,
    KempstonJoystick = 23,
    SerialPort = 24,
    SprinterPld = 25,
    Atm2Kbc = 26,
    MachineSerialPeer = 27,
    SprinterVideoRam = 28,
    Z84C15 = 29,
    SprinterFastRam = 30,
    SprinterInput = 31,
    SprinterCovoxBlaster = 32,
    SprinterIsa = 33,
    SprinterPads = 34,
    Wd1793Context = 35,
    AtmIoBus = 36,
    Atm2IoEsp = 37,
    EvoMouse = 38,
    ZiFiLine = 39,
    ZiFi = 40,
    CdDrive = 41,
    Vdac2Memory = 42,
    Vdac2 = 43,
    ProfiXtKbc = 44,
    EthernetNics = 45,
    SlotSerial1 = 46,
    SlotSerial2 = 47,
    SlotSerial1B = 48,
    SlotSerial2B = 49,
    Ppi8255 = 50,
    Pit8253 = 51,
    Usart8251 = 52,
    Saa1099 = 53,
    Smuc = 54,
    EvoAvrVolatile = 55,
    KeyboardMatrix = 56,
    RzxPlayback = 57,
    MultiSound = 58,
    Sam2695 = 59,
    MultiSoundGs = 60,
    EvoFlash = 61,
    NextState = 62,
    NextSystemArea = 63,
    MachineSerialPeer2 = 64,
    JoystickSerialPeer = 65,
    // New kinds from 66 on: no PeripheralId
    Controllers = 66,   ///< controllers::ControllerManager: the controls held on the keyboard joysticks
    FullerBox = 67,     ///< a Fuller Box card (slot-built, "<slot>.fuller-box"): its time base and AY
    AmxMouse = 68,      ///< an AMX mouse card (slot-built, "<slot>.amx-mouse"): its Z80 PIO and pending motion
    KempstonInterface = 69,  ///< a Kempston joystick interface card (slot-built, "<slot>.kempston"): presence only
    GmxPaging = 70,     ///< the Scorpion GMX card's register file (ttd::TTDGmxPaging)
    P2666Board = 71,    ///< Pentagon 2.666 LE: the FPGA's latches, palette, INT pulse, CMOS (ttd::TTDP2666Device)
    P2666Sound = 72,    ///< Pentagon 2.666 LE: both YM2149 cores, Covox, the beeper bits
    P2666BetaDisk = 73, ///< Pentagon 2.666 LE: the RAM-disk Beta Disk emulator (its disk bytes ride with the RAM)
    P2666Uart = 74,     ///< Pentagon 2.666 LE: the UART, its FIFOs and the line in flight
    PlusD = 75,         ///< an MGT +D card (slot-built, "<slot>.plusd"): paging, latches, 8K RAM, its WD1772 and drives
    Disciple = 76,      ///< an MGT DISCiPLE card (slot-built, "<slot>.disciple"): the +D's blob, swap, hold-off, inhibit
    DivMmc = 77,        ///< a DivMMC card (slot-built, "<slot>.divmmc"): #E3, MAPRAM, the automap latch, two SD cards' SPI
                        ///< state; its 128K RAM is the region DivMmcRam
    Vdac4Tang = 78,     ///< the TS-Conf VDAC4 board's Tang: personality, timers, FT_CFG, LINK window (its FT812 is
                        ///< Vdac2Memory / Vdac2)
    Vdac4Esp = 79,      ///< the VDAC4 board's ESP32-S3: its clock, SPI slave, link, frame transport, firmware
    Vdac4EspCpu = 80,   ///< the VDAC4 ESP's app host: its state at the last keyframe and the input journal since;
                        ///< its memory is the regions Vdac4EspPsram / Sram / Rom (ttdvdac4.h)
    Vdac4Q2 = 81,       ///< the VDAC4 Tang's Quake II core (core_load Q2): bomzh-3D registers, tables, command stream,
                        ///< the latched picture; its 8 MB SDRAM is the region Vdac4Q2Sdram (ttdvdac4.h)
    Vg93 = 82,          ///< the WD1793 on its own microprogram (feature `fdcmicrocode`): the chip and the board's lines
                        ///< (microcodefdc.h); only while that engine is on
};
static_assert(static_cast<uint16_t>(TTDDeviceType::TurboSound) == static_cast<uint16_t>(PeripheralId::TurboSound), "TTDDeviceType::TurboSound must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::BetaDisk) == static_cast<uint16_t>(PeripheralId::BetaDisk), "TTDDeviceType::BetaDisk must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Tape) == static_cast<uint16_t>(PeripheralId::Tape), "TTDDeviceType::Tape must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Covox) == static_cast<uint16_t>(PeripheralId::Covox), "TTDDeviceType::Covox must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::TSFM) == static_cast<uint16_t>(PeripheralId::TSFM), "TTDDeviceType::TSFM must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::GeneralSound) == static_cast<uint16_t>(PeripheralId::GeneralSound), "TTDDeviceType::GeneralSound must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ScorpionProfROM) == static_cast<uint16_t>(PeripheralId::ScorpionProfROM), "TTDDeviceType::ScorpionProfROM must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::KempstonMouse) == static_cast<uint16_t>(PeripheralId::KempstonMouse), "TTDDeviceType::KempstonMouse must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::AtmPaging) == static_cast<uint16_t>(PeripheralId::AtmPaging), "TTDDeviceType::AtmPaging must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ProfiPaging) == static_cast<uint16_t>(PeripheralId::ProfiPaging), "TTDDeviceType::ProfiPaging must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::MoonSound) == static_cast<uint16_t>(PeripheralId::MoonSound), "TTDDeviceType::MoonSound must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::GeneralSoundLightweight) == static_cast<uint16_t>(PeripheralId::GeneralSoundLightweight), "TTDDeviceType::GeneralSoundLightweight must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::NeoGS) == static_cast<uint16_t>(PeripheralId::NeoGS), "TTDDeviceType::NeoGS must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Plus3Paging) == static_cast<uint16_t>(PeripheralId::Plus3Paging), "TTDDeviceType::Plus3Paging must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Upd765) == static_cast<uint16_t>(PeripheralId::Upd765), "TTDDeviceType::Upd765 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoSdCard) == static_cast<uint16_t>(PeripheralId::EvoSdCard), "TTDDeviceType::EvoSdCard must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::TsConfPaging) == static_cast<uint16_t>(PeripheralId::TsConfPaging), "TTDDeviceType::TsConfPaging must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::AtaChannel) == static_cast<uint16_t>(PeripheralId::AtaChannel), "TTDDeviceType::AtaChannel must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Ds12887) == static_cast<uint16_t>(PeripheralId::Ds12887), "TTDDeviceType::Ds12887 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoPs2) == static_cast<uint16_t>(PeripheralId::EvoPs2), "TTDDeviceType::EvoPs2 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ZxNetUsb) == static_cast<uint16_t>(PeripheralId::ZxNetUsb), "TTDDeviceType::ZxNetUsb must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoTurboCache) == static_cast<uint16_t>(PeripheralId::EvoTurboCache), "TTDDeviceType::EvoTurboCache must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoFontRam) == static_cast<uint16_t>(PeripheralId::EvoFontRam), "TTDDeviceType::EvoFontRam must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::KempstonJoystick) == static_cast<uint16_t>(PeripheralId::KempstonJoystick), "TTDDeviceType::KempstonJoystick must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SerialPort) == static_cast<uint16_t>(PeripheralId::SerialPort), "TTDDeviceType::SerialPort must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterPld) == static_cast<uint16_t>(PeripheralId::SprinterPld), "TTDDeviceType::SprinterPld must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Atm2Kbc) == static_cast<uint16_t>(PeripheralId::Atm2Kbc), "TTDDeviceType::Atm2Kbc must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::MachineSerialPeer) == static_cast<uint16_t>(PeripheralId::MachineSerialPeer), "TTDDeviceType::MachineSerialPeer must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterVideoRam) == static_cast<uint16_t>(PeripheralId::SprinterVideoRam), "TTDDeviceType::SprinterVideoRam must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Z84C15) == static_cast<uint16_t>(PeripheralId::Z84C15), "TTDDeviceType::Z84C15 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterFastRam) == static_cast<uint16_t>(PeripheralId::SprinterFastRam), "TTDDeviceType::SprinterFastRam must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterInput) == static_cast<uint16_t>(PeripheralId::SprinterInput), "TTDDeviceType::SprinterInput must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterCovoxBlaster) == static_cast<uint16_t>(PeripheralId::SprinterCovoxBlaster), "TTDDeviceType::SprinterCovoxBlaster must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterIsa) == static_cast<uint16_t>(PeripheralId::SprinterIsa), "TTDDeviceType::SprinterIsa must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SprinterPads) == static_cast<uint16_t>(PeripheralId::SprinterPads), "TTDDeviceType::SprinterPads must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Wd1793Context) == static_cast<uint16_t>(PeripheralId::Wd1793Context), "TTDDeviceType::Wd1793Context must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::AtmIoBus) == static_cast<uint16_t>(PeripheralId::AtmIoBus), "TTDDeviceType::AtmIoBus must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Atm2IoEsp) == static_cast<uint16_t>(PeripheralId::Atm2IoEsp), "TTDDeviceType::Atm2IoEsp must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoMouse) == static_cast<uint16_t>(PeripheralId::EvoMouse), "TTDDeviceType::EvoMouse must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ZiFiLine) == static_cast<uint16_t>(PeripheralId::ZiFiLine), "TTDDeviceType::ZiFiLine must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ZiFi) == static_cast<uint16_t>(PeripheralId::ZiFi), "TTDDeviceType::ZiFi must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::CdDrive) == static_cast<uint16_t>(PeripheralId::CdDrive), "TTDDeviceType::CdDrive must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Vdac2Memory) == static_cast<uint16_t>(PeripheralId::Vdac2Memory), "TTDDeviceType::Vdac2Memory must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Vdac2) == static_cast<uint16_t>(PeripheralId::Vdac2), "TTDDeviceType::Vdac2 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::ProfiXtKbc) == static_cast<uint16_t>(PeripheralId::ProfiXtKbc), "TTDDeviceType::ProfiXtKbc must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EthernetNics) == static_cast<uint16_t>(PeripheralId::EthernetNics), "TTDDeviceType::EthernetNics must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SlotSerial1) == static_cast<uint16_t>(PeripheralId::SlotSerial1), "TTDDeviceType::SlotSerial1 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SlotSerial2) == static_cast<uint16_t>(PeripheralId::SlotSerial2), "TTDDeviceType::SlotSerial2 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SlotSerial1B) == static_cast<uint16_t>(PeripheralId::SlotSerial1B), "TTDDeviceType::SlotSerial1B must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::SlotSerial2B) == static_cast<uint16_t>(PeripheralId::SlotSerial2B), "TTDDeviceType::SlotSerial2B must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Ppi8255) == static_cast<uint16_t>(PeripheralId::Ppi8255), "TTDDeviceType::Ppi8255 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Pit8253) == static_cast<uint16_t>(PeripheralId::Pit8253), "TTDDeviceType::Pit8253 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Usart8251) == static_cast<uint16_t>(PeripheralId::Usart8251), "TTDDeviceType::Usart8251 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Saa1099) == static_cast<uint16_t>(PeripheralId::Saa1099), "TTDDeviceType::Saa1099 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Smuc) == static_cast<uint16_t>(PeripheralId::Smuc), "TTDDeviceType::Smuc must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoAvrVolatile) == static_cast<uint16_t>(PeripheralId::EvoAvrVolatile), "TTDDeviceType::EvoAvrVolatile must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::KeyboardMatrix) == static_cast<uint16_t>(PeripheralId::KeyboardMatrix), "TTDDeviceType::KeyboardMatrix must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::RzxPlayback) == static_cast<uint16_t>(PeripheralId::RzxPlayback), "TTDDeviceType::RzxPlayback must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::MultiSound) == static_cast<uint16_t>(PeripheralId::MultiSound), "TTDDeviceType::MultiSound must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::Sam2695) == static_cast<uint16_t>(PeripheralId::Sam2695), "TTDDeviceType::Sam2695 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::MultiSoundGs) == static_cast<uint16_t>(PeripheralId::MultiSoundGs), "TTDDeviceType::MultiSoundGs must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::EvoFlash) == static_cast<uint16_t>(PeripheralId::EvoFlash), "TTDDeviceType::EvoFlash must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::NextState) == static_cast<uint16_t>(PeripheralId::NextState), "TTDDeviceType::NextState must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::NextSystemArea) == static_cast<uint16_t>(PeripheralId::NextSystemArea), "TTDDeviceType::NextSystemArea must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::MachineSerialPeer2) == static_cast<uint16_t>(PeripheralId::MachineSerialPeer2), "TTDDeviceType::MachineSerialPeer2 must keep its v1 number");
static_assert(static_cast<uint16_t>(TTDDeviceType::JoystickSerialPeer) == static_cast<uint16_t>(PeripheralId::JoystickSerialPeer), "TTDDeviceType::JoystickSerialPeer must keep its v1 number");

/// A device in the engine's device table: its kind and its instance name
/// ("betadisk", "betadisk.context", "zifi.uart"; lower case, dots, digits)
struct TTDDeviceKey
{
    TTDDeviceType type = TTDDeviceType::TurboSound;
    std::string instance;

    bool operator==(const TTDDeviceKey& o) const { return type == o.type && instance == o.instance; }
    bool operator<(const TTDDeviceKey& o) const
    {
        return type != o.type ? static_cast<uint16_t>(type) < static_cast<uint16_t>(o.type) : instance < o.instance;
    }
};

/// Raw device states by device (a session's baseline for the load guards)
using TTDDeviceStates = std::map<TTDDeviceKey, std::vector<uint8_t>>;

/// The state of the first device of @p type in @p states (a machine with one device of that kind); nullptr when none
inline const std::vector<uint8_t>* FindStateOfType(const TTDDeviceStates& states, TTDDeviceType type)
{
    for (const auto& [key, state] : states)
        if (key.type == type)
            return &state;
    return nullptr;
}

/// A counter in the state that advances with time (a clock, a position): the
/// engine stores it as its difference from a straight line through an anchor
/// (value, frame, step per frame), so a counter that keeps its pace costs
/// nothing per frame. Exact whatever the field does: a jump only costs bytes
/// (Phase 2, §5.2.3). Arithmetic wraps at the field's width
struct TTDTimeField
{
    uint16_t offset = 0;   ///< byte offset in the state
    uint8_t width = 0;     ///< 1, 2, 4 or 8 bytes, little endian
};

/// What kind of value a state field holds (TTDStateField::flags)
enum TTDStateFieldFlag : uint8_t
{
    /// Free-running: it moves while the program does nothing (a tone / noise / envelope counter, a phase, a clock, a
    /// timer, an index pulse). A diff of two moments lists such fields apart ("only counters changed"). A declared
    /// time field (TTDDeviceDescriptor::timeFields) is one whatever the layout says
    kStateFieldCounter = 1u << 0,
};

/// One named field of a device's state blob (TTDSerializable::TTDDescribeFields): where its bytes sit in what
/// TTDSaveState writes and what kind of value it is, so a diff of two states names the fields that changed
/// instead of a byte count. Values up to 8 bytes read little endian
struct TTDStateField
{
    std::string name;      ///< "R7", "tone_a.counter", "fdd[0].track": lower case, dots for parts, [n] for copies
    uint32_t offset = 0;   ///< byte offset in the state
    uint32_t size = 1;     ///< bytes
    uint8_t flags = 0;     ///< TTDStateFieldFlag
};
using TTDStateFieldList = std::vector<TTDStateField>;

/// Appends one field; a part's fields (a chip on a board) take the part's prefix ("ay0.") and its offset (base)
inline void AddStateField(TTDStateFieldList& out, const std::string& prefix, uint32_t base, const char* name,
                          uint32_t offset, uint32_t size, uint8_t flags = 0)
{
    out.push_back({prefix + name, base + offset, size, flags});
}

/// The fingerprint of a firmware image a device runs but a session does not
/// record (TTDDeviceDescriptor::firmwareFingerprint): FNV-1a, 64 bits, over
/// the whole image (the MoonSound wave ROM's hash since TTD D6)
inline uint64_t FirmwareFingerprint(const uint8_t* data, size_t size)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

/// What the engine needs to know about a device, given once at registration
struct TTDDeviceDescriptor
{
    TTDDeviceType type = TTDDeviceType::TurboSound;
    std::string instance;                     ///< default: TTDDeviceName() in lower case
    PeripheralId legacyId = PeripheralId::None;    ///< the legacy id, None for a device added after the freeze
                                                   ///< (restore order ties follow it)
    /// The byte before layoutVersion, named so it is never uninitialized: gcc compares layoutVersion and stateSize
    /// as one 64-bit word with it and masks it off, which valgrind reports as a jump on uninitialized memory
    uint8_t reserved = 0;
    uint16_t layoutVersion = 1;               ///< bumped when the device's bytes change meaning
    uint32_t stateSize = 0;                   ///< TTDStateSize(): exact, or the largest when variableSize
    bool variableSize = false;
    uint64_t firmwareFingerprint = 0;         ///< firmware the session does not record (0 = none)
    std::vector<TTDDeviceKey> restoreAfter;   ///< devices to load first
    std::vector<TTDTimeField> timeFields;
    bool runsBehindCpu = false;               ///< must be synced to the frame boundary before a capture

    TTDDeviceKey Key() const { return {type, instance}; }
};

/// Passed to TTDSerializable::TTDAfterRestore
struct TTDRestoreContext
{
    uint64_t frame = 0;          ///< the restored position
    uint32_t tInFrame = 0;
    bool replayFollows = false;  ///< a replay runs from here to a later target
};

/// endregion </Device descriptor>

class TTDSerializable
{
public:
    virtual ~TTDSerializable() = default;

    /// Fixed-size payload length for this device. Stable for the lifetime of
    /// the device instance (i.e. does not change as the device is configured).
    /// Callers use this to size the destination buffer before calling
    /// TTDSaveState.
    /// @return Number of bytes needed for TTDSaveState's dst buffer.
    virtual size_t TTDStateSize() const = 0;

    /// Snapshot the device's complete runtime state into dst.
    ///
    /// Must be a plain write of exactly TTDStateSize() bytes — no allocation,
    /// no side effects on the device. Runs on the emulator thread at every
    /// captured frame boundary.
    ///
    /// @param dst Destination buffer, at least TTDStateSize() bytes. Caller
    ///            owns the buffer; implementer must not retain the pointer.
    virtual void TTDSaveState(uint8_t* dst) const = 0;

    /// Restore the device's runtime state from src.
    ///
    /// Must fully restore the device to the state captured by TTDSaveState.
    /// Runs on the control thread during SeekTo, with the emulator paused
    /// (TDD §7.2). The implementer must not assume src points at any
    /// particular alignment beyond uint8_t.
    ///
    /// @param src Source buffer of exactly TTDStateSize() bytes. Caller owns
    ///            the buffer; implementer must not retain the pointer.
    virtual void TTDLoadState(const uint8_t* src) = 0;

    /// Human-readable device name for logging/debugging.
    virtual std::string TTDDeviceName() const { return "unknown"; }

    /// The device's legacy id (frozen, D23): a device added after the freeze
    /// keeps None and declares TTDType only
    virtual PeripheralId TTDPeripheralId() const { return PeripheralId::None; }

    /// The device's kind: what identifies it, with its instance name
    /// (TTDDescribe). Default: the kind of its legacy id, the same number
    virtual TTDDeviceType TTDType() const { return static_cast<TTDDeviceType>(TTDPeripheralId()); }

    /// Compute a hash contribution for divergence detection.
    /// The framework mixes this with the common chipset hash so model-specific
    /// state participates in divergence detection without the framework
    /// knowing about machine specifics.
    /// Default returns 0 (no contribution). Override for devices with state
    /// that affects determinism (e.g., Scorpion ProfROM quadrant).
    virtual uint64_t TTDHashState() const { return 0; }

    /// Blank the bytes of a state blob (TTDSaveState / TTDSaveStateTo) that are no machine state: a measurement of
    /// the host's own work, which another host or another load gives otherwise (the VDAC2 chip's line cost metrics).
    /// The replay check compares blobs with them blanked; TTDHashState leaves them out the same way. The blob itself
    /// keeps them (a restore puts them back). Default: every byte is state
    virtual void TTDMaskNonState(uint8_t* state, size_t size) const
    {
        (void)state;
        (void)size;
    }

    /// Recording starts / returns to idle (TimeTravelController's recording lock).
    /// Called before the baseline checkpoint is captured, so a device that
    /// switches to a deterministic time base here has the switch in its first
    /// blob. Default: nothing (most devices have no host-time dependence)
    virtual void TTDRecordingStarted() {}
    virtual void TTDRecordingStopped() {}

    /// Variable-size state (default: no). A device whose state is large but
    /// usually compresses away by its own encoding (the VDAC2 card's FT812
    /// memory, zero runs dropped) saves only what it needs: TTDSaveStateTo
    /// fills `out` with at most TTDStateSize() bytes, and a restore hands
    /// TTDLoadState a blob of any size up to that (the blob is self-delimiting).
    /// Then the capture does not allocate, clear and compress the worst case
    /// every frame
    virtual bool TTDVariableSize() const { return false; }
    virtual void TTDSaveStateTo(std::vector<uint8_t>& out) const
    {
        out.resize(TTDStateSize());
        TTDSaveState(out.data());
    }

    /// The device's descriptor for the engine's device table (Phase 2, Step 1).
    /// The default fits a single-instance device whose bytes never changed
    /// meaning: its type is TTDType, its instance its name in lower case
    virtual TTDDeviceDescriptor TTDDescribe() const
    {
        TTDDeviceDescriptor d;
        d.legacyId = TTDPeripheralId();
        d.type = TTDType();
        d.instance = TTDDeviceName();
        for (char& c : d.instance)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        d.stateSize = static_cast<uint32_t>(TTDStateSize());
        d.variableSize = TTDVariableSize();
        return d;
    }

    /// The state blob's layout as named fields (optional; default: none, a diff then names byte ranges). Asked
    /// only by queries (diff of two moments), never per frame. Bytes no field covers show as `@offset` ranges; the
    /// descriptor's time fields count as counters either way
    virtual void TTDDescribeFields(TTDStateFieldList& out) const { (void)out; }

    /// Called once per device after a whole restore (CPU, chipset, every
    /// device, banking, every memory region), in restore order: for state a
    /// device derives from other parts of the machine. Work that already sits
    /// in TTDLoadState stays there
    virtual void TTDAfterRestore(const TTDRestoreContext& context) { (void)context; }

    /// A device that runs its own clock behind the CPU (runsBehindCpu: a card
    /// CPU, a sound chip synced lazily): is that clock where a frame boundary
    /// needs it - caught up to the current frame's start, and not past the
    /// CPU? Asked at every capture (after the frame end and the next frame's
    /// start ran) and after every restore. offset: the clock's distance from
    /// the frame start in the device's own units, for the report (FR-19)
    virtual bool TTDSyncedTime(int64_t& offset) const
    {
        offset = 0;
        return true;
    }
};

} // namespace ttd
