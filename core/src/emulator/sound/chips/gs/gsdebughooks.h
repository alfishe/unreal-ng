#pragma once

/// @file gsdebughooks.h
/// @brief What a card CPU debugger sees of a General Sound slot card that runs a real Z80 (classic GS, NeoGS) -
/// gs-debugger design §4.
///
/// A card with hooks set (GeneralSoundCard::setDebugHooks) runs its debug loop (GSCardRunner::runToDebug) and its
/// debug bus callbacks; without them it runs the fast loop and the plain callbacks, so a machine nobody debugs pays
/// nothing. The swap happens between two runs, on the emulation thread.
///
/// The bus calls never stop the card: the core cannot leave an instruction half done. They report the access, and
/// the hooks keep a hit pending until the next instruction boundary (beforeStep / endRun), where they may park the
/// machine: the stop is "write #4100 <- #12 by the instruction at #0C30", the card on a boundary.

#include <cstdint>
#include <cstring>

/// A General Sound event (BRK_EVENT, design §4.1 B2 / B3). The card side (the INT and NMI acceptance, a reset, a
/// page register write, the card's mailbox accesses) is reported by the card's hooks to the card CPU's breakpoints;
/// the host side (the main CPU's mailbox accesses) by the card's host ports to the main CPU's breakpoints
enum class GSCardEvent : uint8_t
{
    Int = 0,
    Nmi,
    Reset,
    PageSwitch,        ///< `port` the page register written (GS: #00 MPAG), `value` the byte
    CardCommandRead,   ///< the card read the host's command (port #01): `value` the command
    CardDataRead,      ///< the card read the host's data byte (port #02)
    CardReplyWrite,    ///< the card wrote its reply to the host (port #03)
    HostCommandWrite,  ///< the host wrote a command (OUT #BB)
    HostDataWrite,     ///< the host wrote a data byte (OUT #B3)
    HostReplyRead,     ///< the host read the card's reply (IN #B3)
    // Card hardware (appended: the values above are stored in breakpoints). `port` carries the event's detail, the
    // tap hit's `arg`
    DacFetch,          ///< a read in #6000-#7FFF latched a DAC: `port` the channel (0-3), `value` the byte
    ClockChange,       ///< the card CPU's clock changed (NeoGS GSCFG0): `port` the new clock in MHz, `value` GSCFG0
    DmaStart,          ///< a NeoGS DMA module started: `value` the module (0 ZX-DMA, 1 SD, 2 MP3)
    DmaDone,           ///< a NeoGS DMA module ended: `value` the module, `port` 1 when it finished (interrupt), 0 aborted
    ConfigWrite,       ///< the card wrote NeoGS GSCFG0 (every write, a clock change or not): `value` the byte
    // The machine's events, the main CPU's (platform-debugging P5-P7; appended). The ZX Next, TS-Conf and the
    // Sprinter tell them; `port` (the tap hit's `arg`) carries the detail
    CpuInt,            ///< a maskable interrupt accepted: `value` the source, `port` the IM2 vector the controller gave.
                       ///< The Next (NextInterruptSource): 0 line, 1-2 UART RX, 3-10 CTC 0-7, 11 ULA, 12-13 UART TX.
                       ///< TS-Conf (int_sel): 0 frame, 1 line, 2 DMA, 3 wait port. The Sprinter (the Z84C15's chain,
                       ///< then the board): 0-3 CTC 0-3, 4-5 SIO A / B, 6-7 PIO A / B, 8 the PLD's /INT.
                       ///< #FE: none pending (spurious)
    CpuReti,           ///< RETI ended the hardware IM2 source in service: `value` the source (the Sprinter: as cpu_int,
                       ///< 8 when no on-chip source was in service)
    CpuNmi,            ///< an NMI request: `value` the source (0 M1 button, 1 drive button, 2 I/O trap, 3 other), bit 7
                       ///< set when the machine refused it
    CpuRetn,           ///< RETN: `value` the session it ended (0 none, 1 Multiface, 2 DivMMC)
    MachineReset,      ///< `value` 0 soft, 1 hard
    DivMmcMap,         ///< the DivMMC automap mapped in: `value` the entry (0 RST, 1 NMI, 2 #3Dxx, 3 ROM 3 routine), `port`
                       ///< the fetch address
    DivMmcUnmap,       ///< the automap latch cleared: `value` why (1 a fetch in #1FF8-#1FFF, 2 RETN, 3 disabled), `port`
                       ///< the fetch address
    EsxDosCall,        ///< RST 8 into esxDOS (the DivMMC entry at #0008, or the esxDOS mode's trap): `value` the call
                       ///< byte, `port` the return address
    ZxnDmaStart,       ///< the zxnDMA began a transfer
    ZxnDmaDone,        ///< the zxnDMA stopped: `value` 1 at the end of the block, 0 disabled or reset
    TsDmaStart,        ///< the TS-Conf DMA began a transfer (a DMA_CTRL write): `value` the device (DMA_CTRL bits 7, 2-0)
    TsDmaDone,         ///< the TS-Conf DMA stopped: `value` 1 at its end (the DMA INT), 0 aborted by a new DMA_CTRL
    PldRead,           ///< a Sprinter port read the PLD decodes: `value` the internal code (port table), `port` the port
    PldWrite,          ///< a Sprinter port write the PLD decodes: `value` the internal code, `port` the port
    PldEvent,          ///< a Sprinter PLD journal event: `value` its kind (the journal kinds in order:
                       ///< portdecoder_sprinter.cpp kJournalKinds), `port` its value or -1
    FdcCommand,        ///< a floppy controller accepted a command. WD1793: `value` the command byte, `port` track << 8 |
                       ///< sector register. uPD765 (the +3; its last command byte came): `value` the first command
                       ///< byte, `port` HD US1 US0 (the second byte's bits 2-0) << 8 | the third byte (C of a data
                       ///< command, NCN of SEEK, N of FORMAT TRACK; 0 when the command has two bytes), -1 for SPECIFY
                       ///< and SENSE INTERRUPT STATUS (no unit byte)
    FdcDone,           ///< a floppy controller command ended. WD1793 (INTRQ): `value` the status register, `port` the
                       ///< command byte. uPD765 (its result phase began; SPECIFY, SEEK and RECALIBRATE have none, a
                       ///< seek's end is the next SENSE INTERRUPT STATUS's): `value` ST0 (ST3 of SENSE DRIVE STATUS),
                       ///< `port` the first command byte
    // The CPU's own interrupt view, every model (Z80::NoteInterruptAccepted; appended). `value` the kind: the INT's
    // mode 0-2, 3 an NMI
    IntAccept,         ///< an INT or NMI accepted, told after the acknowledge (PC the handler, SP the pushed return
                       ///< address): `port` the acknowledge's T-states (it began at the hit's T minus them)
    IntReturn,         ///< the RET / RETI / RETN that popped the return address an accepted interrupt pushed, told at
                       ///< its end (the interrupted instruction's start): `port` the return address
    // The machine's devices, every model that has the device (appended). `value` the byte a breakpoint's value /
    // vmask matches, `port` (the tap hit's `arg`) the detail
    TapeBlockStart,    ///< the tape head enters a block with a signal (its first pulse), or the fast load (the ROM's
                       ///< LD-BYTES trap) takes a block whole: `value` the block's kind (TapeBlockKindEnum: 0 header,
                       ///< 1 data, 2 custom, 3 tone, 4 pulse stream), `port` the block's index. A block a quiet loader
                       ///< made the deck rewind to its pilot starts again when the loader listens again
    TapeBlockEnd,      ///< the block's last pulse (its trailing pause included) went under the head, the deck parked
                       ///< in that pause, or the fast load delivered the block: `value` its kind, `port` its index
    TapeEnd,           ///< no block with a signal is left: `value` 0 the signal ran out, 1 the fast load took the last
                       ///< block; `port` the tape's block count
    FdcStep,           ///< the head stepped: `value` 1 in (toward higher cylinders), 0 out; `port` the drive (bits
                       ///< 8-9) and the head's physical cylinder after the step (bits 0-7). WD1793: every step pulse
                       ///< (RESTORE, SEEK, STEP, STEP IN / OUT). uPD765: the model moves the head in one jump, so one
                       ///< event per SEEK / RECALIBRATE that moved it, at the seek's end (told at the CPU's next access
                       ///< to the controller after it); bits 8-9 the unit the command named (units 2 / 3 are drives
                       ///< 0 / 1 on the +3)
    FdcCrcError,       ///< a command ended with a CRC error, told just before its fdc_done: `value` the command byte.
                       ///< WD1793 (INTRQ, status bit 3: a Type I verify, READ ADDRESS, READ SECTOR, WRITE SECTOR):
                       ///< `port` track << 8 | sector register. uPD765 (a data command's ST1 DE: the ID or the data
                       ///< field; ST2 DD the data field): `port` ST1 << 8 | ST2
    FdcRecordNotFound, ///< a sector command found no sector, told just before its fdc_done: `value` the command byte.
                       ///< WD1793 (READ ADDRESS / READ SECTOR / WRITE SECTOR with RECORD NOT FOUND, status bit 4):
                       ///< `port` track << 8 | sector register (the sector it looked for). uPD765 (a data command's
                       ///< ST1 ND no such sector, or MA no address mark; ST2 MD / WC / BC tell more): `port` ST1 << 8 |
                       ///< ST2
    BorderChange,      ///< a port write gave the border another color (#FE, the Scorpion's #FF alias; a write of
                       ///< the color it has is not told): `value` the new color (with the bright bit on a machine
                       ///< with a 16 color border), `port` the old one. TS-Conf: its BORDER register, the 8-bit
                       ///< palette (CRAM) index the border is drawn with, written by #nnAF (register #0F) or by #FE
                       ///< (PAL_SEL << 4 | the color)
    VideoModeChange,   ///< the screen switched its video mode (a port write, or the frame start's re-detection):
                       ///< `value` the new mode, `port` the old one. VideoModeEnum on every model but two whose mode
                       ///< number never changes, which tell their own code, compared at each frame start (a switch
                       ///< and back inside one frame is not told): the Next its layer setup (ScreenNext::ModeCode),
                       ///< the Sprinter its picture's kind (ScreenSprinter::ModeCode)
    BusFinding,        ///< a bus analyzer check found something (its checks on; the main CPU's buses): `value` the
                       ///< rule (BusRule: 0 early_access .. 10 dma_register_while_busy), `port` the device slot (255
                       ///< none). Told at the instruction that did it, after the finding is kept
    Count
};

/// The host side's events and the machine's fire on the main CPU, the others on the card's
constexpr bool GSCardEventIsHostSide(GSCardEvent kind)
{
    return (kind >= GSCardEvent::HostCommandWrite && kind <= GSCardEvent::HostReplyRead) ||
           (kind >= GSCardEvent::CpuInt && kind < GSCardEvent::Count);
}

/// The surfaces' names ("int", "nmi", "reset", "page", "card_command", ...)
inline const char* GSCardEventName(GSCardEvent kind)
{
    switch (kind)
    {
        case GSCardEvent::Int: return "int";
        case GSCardEvent::Nmi: return "nmi";
        case GSCardEvent::Reset: return "reset";
        case GSCardEvent::PageSwitch: return "page";
        case GSCardEvent::CardCommandRead: return "card_command";
        case GSCardEvent::CardDataRead: return "card_data";
        case GSCardEvent::CardReplyWrite: return "card_reply";
        case GSCardEvent::HostCommandWrite: return "host_command";
        case GSCardEvent::HostDataWrite: return "host_data";
        case GSCardEvent::HostReplyRead: return "host_reply";
        case GSCardEvent::DacFetch: return "dac_fetch";
        case GSCardEvent::ClockChange: return "clock_change";
        case GSCardEvent::DmaStart: return "dma_start";
        case GSCardEvent::DmaDone: return "dma_done";
        case GSCardEvent::ConfigWrite: return "gscfg0";
        case GSCardEvent::CpuInt: return "cpu_int";
        case GSCardEvent::CpuReti: return "cpu_reti";
        case GSCardEvent::CpuNmi: return "cpu_nmi";
        case GSCardEvent::CpuRetn: return "cpu_retn";
        case GSCardEvent::MachineReset: return "machine_reset";
        case GSCardEvent::DivMmcMap: return "divmmc_map";
        case GSCardEvent::DivMmcUnmap: return "divmmc_unmap";
        case GSCardEvent::EsxDosCall: return "esxdos_call";
        case GSCardEvent::ZxnDmaStart: return "zxndma_start";
        case GSCardEvent::ZxnDmaDone: return "zxndma_done";
        case GSCardEvent::TsDmaStart: return "tsdma_start";
        case GSCardEvent::TsDmaDone: return "tsdma_done";
        case GSCardEvent::PldRead: return "pld_read";
        case GSCardEvent::PldWrite: return "pld_write";
        case GSCardEvent::PldEvent: return "pld_event";
        case GSCardEvent::FdcCommand: return "fdc_command";
        case GSCardEvent::FdcDone: return "fdc_done";
        case GSCardEvent::IntAccept: return "int_accept";
        case GSCardEvent::IntReturn: return "int_return";
        case GSCardEvent::TapeBlockStart: return "tape_block_start";
        case GSCardEvent::TapeBlockEnd: return "tape_block_end";
        case GSCardEvent::TapeEnd: return "tape_end";
        case GSCardEvent::FdcStep: return "fdc_step";
        case GSCardEvent::FdcCrcError: return "fdc_crc_error";
        case GSCardEvent::FdcRecordNotFound: return "fdc_rnf";
        case GSCardEvent::BorderChange: return "border_change";
        case GSCardEvent::VideoModeChange: return "video_mode";
        case GSCardEvent::BusFinding: return "bus_finding";
        case GSCardEvent::Count: break;
    }
    return "unknown";
}

/// The kind of a surface name; false when there is none
inline bool ParseGSCardEvent(const char* name, GSCardEvent& out)
{
    for (uint8_t k = 0; k < static_cast<uint8_t>(GSCardEvent::Count); k++)
    {
        if (std::strcmp(GSCardEventName(static_cast<GSCardEvent>(k)), name) == 0)
        {
            out = static_cast<GSCardEvent>(k);
            return true;
        }
    }
    return false;
}

class IGSDebugHooks
{
public:
    /// The card stands at the boundary before the instruction at `pc`: an execute breakpoint there, or a hit the bus
    /// calls of the last instruction left pending, parks the machine inside this call
    virtual void beforeStep(uint16_t pc) = 0;
    /// The run reached its target, the card on the boundary before `pc`: a pending hit is reported now, not at the
    /// next run's first instruction (no execute check: the instruction at `pc` has not started)
    virtual void endRun(uint16_t pc) = 0;

    /// Memory data accesses (no opcode fetch) and port accesses of the instruction at `pc`, after the card did them.
    /// A read returns the byte the CPU gets (`value` unless a hook replaces it)
    virtual uint8_t onMemoryRead(uint16_t pc, uint16_t addr, uint8_t value) = 0;
    virtual void onMemoryWrite(uint16_t pc, uint16_t addr, uint8_t value) = 0;
    virtual uint8_t onPortIn(uint16_t pc, uint16_t port, uint8_t value) = 0;
    virtual void onPortOut(uint16_t pc, uint16_t port, uint8_t value) = 0;

    /// A card event; reported at the next boundary like a bus hit
    virtual void onEvent(GSCardEvent kind, uint16_t port, uint8_t value) = 0;

    /// A bus master other than the card CPU (a NeoGS DMA module: 0 ZX-DMA, 1 SD) wrote a RAM page of the card:
    /// `ramPage` the 16 KB page, `offset` in it. Only a watchpoint tied to that page sees it (the CPU's address is
    /// not involved); reported at the next boundary like a bus hit
    virtual void onBusMasterWrite(uint8_t master, uint8_t ramPage, uint16_t offset, uint8_t value)
    {
        (void)master;
        (void)ramPage;
        (void)offset;
        (void)value;
    }

protected:
    ~IGSDebugHooks() = default;
};
