#include "debugger/breakpoints/eventkinds.h"

#include <algorithm>
#include <memory>

#include "emulator/emulatorcontext.h"
#include "emulator/ports/models/portdecoder_next.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/slots/card.h"
#include "emulator/slots/slotmanager.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/devicestate.h"

namespace EventKinds
{

const std::vector<EventKindRow>& EventRows()
{
    // One row per GSCardEvent, in its order: {kind, scope, description, value, arg}
    static const std::vector<EventKindRow> rows = {
        {GSCardEvent::Int, EventScope::GsCard, "the card CPU accepted its INT (the card's 37.5 kHz timer)", "", ""},
        {GSCardEvent::Nmi, EventScope::GsCard, "the card CPU accepted an NMI", "", ""},
        {GSCardEvent::Reset, EventScope::GsCard, "the card CPU was reset", "", ""},
        {GSCardEvent::PageSwitch, EventScope::GsCard, "the card wrote a page register", "the byte", "the page register's port (GS: #00 MPAG)"},
        {GSCardEvent::CardCommandRead, EventScope::GsCard, "the card read the host's command (port #01)", "the command", ""},
        {GSCardEvent::CardDataRead, EventScope::GsCard, "the card read the host's data byte (port #02)", "the byte", ""},
        {GSCardEvent::CardReplyWrite, EventScope::GsCard, "the card wrote its reply to the host (port #03)", "the byte", ""},
        {GSCardEvent::HostCommandWrite, EventScope::GsHost, "the host wrote a command to the card (OUT #BB)", "the command", ""},
        {GSCardEvent::HostDataWrite, EventScope::GsHost, "the host wrote a data byte to the card (OUT #B3)", "the byte", ""},
        {GSCardEvent::HostReplyRead, EventScope::GsHost, "the host read the card's reply (IN #B3)", "the byte", ""},
        {GSCardEvent::DacFetch, EventScope::GsCard, "a card read in #6000-#7FFF latched a DAC", "the sample", "the channel 0-3"},
        {GSCardEvent::ClockChange, EventScope::NeoGs, "the card CPU's clock changed (GSCFG0)", "GSCFG0", "the new clock in MHz"},
        {GSCardEvent::DmaStart, EventScope::NeoGs, "a NeoGS DMA module started", "the module: 0 ZX-DMA, 1 SD, 2 MP3", ""},
        {GSCardEvent::DmaDone, EventScope::NeoGs, "a NeoGS DMA module ended", "the module: 0 ZX-DMA, 1 SD, 2 MP3", "1 finished (interrupt), 0 aborted"},
        {GSCardEvent::ConfigWrite, EventScope::NeoGs, "the card wrote GSCFG0 (every write)", "the byte", ""},
        {GSCardEvent::CpuInt, EventScope::NextTsConfSprinter, "the interrupt controller gave a maskable interrupt", "the source (Next: 0 line, 1-2 UART RX, 3-10 CTC, 11 ULA, 12-13 UART TX; TS-Conf: 0 frame, 1 line, 2 DMA, 3 wait port; Sprinter: 0-3 CTC, 4-5 SIO, 6-7 PIO, 8 the PLD; #FE spurious)", "the IM2 vector"},
        {GSCardEvent::CpuReti, EventScope::NextSprinter, "RETI ended the hardware IM2 source in service", "the source, as cpu_int (Sprinter: 8 none on chip)", ""},
        {GSCardEvent::CpuNmi, EventScope::Next, "an NMI request", "the source: 0 M1 button, 1 drive button, 2 I/O trap, 3 other; bit 7 refused", ""},
        {GSCardEvent::CpuRetn, EventScope::Next, "RETN ended an NMI session", "the session: 0 none, 1 Multiface, 2 DivMMC", ""},
        {GSCardEvent::MachineReset, EventScope::Next, "the machine was reset", "0 soft, 1 hard", ""},
        {GSCardEvent::DivMmcMap, EventScope::Next, "the DivMMC automap mapped in", "the entry: 0 RST, 1 NMI, 2 #3Dxx, 3 ROM 3 routine", "the fetch address"},
        {GSCardEvent::DivMmcUnmap, EventScope::Next, "the DivMMC automap latch cleared", "why: 1 a fetch in #1FF8-#1FFF, 2 RETN, 3 disabled", "the fetch address"},
        {GSCardEvent::EsxDosCall, EventScope::Next, "RST 8 into esxDOS", "the call byte", "the return address"},
        {GSCardEvent::ZxnDmaStart, EventScope::Next, "the zxnDMA began a transfer", "", ""},
        {GSCardEvent::ZxnDmaDone, EventScope::Next, "the zxnDMA stopped", "1 the end of the block, 0 disabled or reset", ""},
        {GSCardEvent::TsDmaStart, EventScope::TsConf, "the TS-Conf DMA began a transfer (a DMA_CTRL write)", "the device (DMA_CTRL bits 7, 2-0)", ""},
        {GSCardEvent::TsDmaDone, EventScope::TsConf, "the TS-Conf DMA stopped", "1 its end (the DMA INT), 0 aborted by a new DMA_CTRL", ""},
        {GSCardEvent::PldRead, EventScope::Sprinter, "a port read the Sprinter's PLD decodes", "the internal code (the port table)", "the port"},
        {GSCardEvent::PldWrite, EventScope::Sprinter, "a port write the Sprinter's PLD decodes", "the internal code (the port table)", "the port"},
        {GSCardEvent::PldEvent, EventScope::Sprinter, "a Sprinter PLD journal event", "its kind (the journal kinds in order)", "its value, -1 none"},
        {GSCardEvent::FdcCommand, EventScope::FloppyController, "the floppy controller accepted a command (uPD765: its last byte came)", "the command byte (uPD765: the first)", "WD1793: track << 8 | sector register; uPD765: HD US1 US0 << 8 | the third byte (C, NCN, N), -1 none (SPECIFY, SENSE INTERRUPT STATUS)"},
        {GSCardEvent::FdcDone, EventScope::FloppyController, "a floppy controller command ended (WD1793: INTRQ; uPD765: its result phase began)", "WD1793: the status register; uPD765: ST0 (ST3 of SENSE DRIVE STATUS)", "the command byte"},
        {GSCardEvent::IntAccept, EventScope::Every, "the CPU accepted an INT or NMI (after the acknowledge: PC the handler)", "the INT's mode 0-2, 3 an NMI", "the acknowledge's T-states"},
        {GSCardEvent::IntReturn, EventScope::Every, "the return that popped the address an accepted interrupt pushed", "the INT's mode 0-2, 3 an NMI", "the return address"},
        {GSCardEvent::TapeBlockStart, EventScope::Every, "the tape began a block (its first edge, or the fast load took it)", "the block's kind: 0 header, 1 data, 2 custom, 3 tone, 4 pulse stream", "the block index"},
        {GSCardEvent::TapeBlockEnd, EventScope::Every, "the tape ended a block (its last edge, or the fast load took it)", "the block's kind, as tape_block_start", "the block index"},
        {GSCardEvent::TapeEnd, EventScope::Every, "the tape ran out of blocks", "0 the signal ran out, 1 the fast load took the last block", "the block count"},
        {GSCardEvent::FdcStep, EventScope::FloppyController, "the head stepped (WD1793: every pulse, SEEK and RESTORE too; uPD765: one per SEEK / RECALIBRATE that moved it, at its end)", "1 in, 0 out", "drive (uPD765: unit) << 8 | the cylinder after it"},
        {GSCardEvent::FdcCrcError, EventScope::FloppyController, "a command ended with a CRC error (WD1793: status bit 3; uPD765: ST1 DE)", "the command byte", "WD1793: track << 8 | sector register; uPD765: ST1 << 8 | ST2"},
        {GSCardEvent::FdcRecordNotFound, EventScope::FloppyController, "a sector command found no sector (WD1793: record not found; uPD765: ST1 ND or MA)", "the command byte", "WD1793: track << 8 | sector register; uPD765: ST1 << 8 | ST2"},
        {GSCardEvent::BorderChange, EventScope::Every, "a port write changed the border color (not every #FE write; TS-Conf: its BORDER register, #FE or #nnAF)", "the new color (TS-Conf: the palette index)", "the old color"},
        {GSCardEvent::VideoModeChange, EventScope::Every, "the screen's video mode changed (models with modes; the Next and the Sprinter by their own code, at the frame start)", "the new mode: VideoModeEnum; the Next: the layer setup (ScreenNext::ModeCode); the Sprinter: the picture's kind (ScreenSprinter::ModeCode)", "the old mode"},
        {GSCardEvent::BusFinding, EventScope::Every, "a bus analyzer check found something (its checks on: bus <id> enable checks=1; the main CPU's buses)", "the rule: 0 early_access, 1 select_mid_byte, 2 deselect_mid_command, 3 command_while_busy, 4 command_drops_answer, 5 crc_error, 6 dma_collision, 7 ata_data_without_drq, 8 ata_command_drops_data, 9 ata_write_while_busy, 10 dma_register_while_busy", "the device slot (255: none)"},
    };
    return rows;
}

const std::vector<ChipKindRow>& ChipRows()
{
    // One row per SoundChipKind, in its order: {kind, first register, description, units}
    static const std::vector<ChipKindRow> rows = {
        {SoundChipKind::Ay, 0x00, "AY-3-8910 / YM2149 and the SSG part of a YM2203 (TS-FM, MultiSound)", "TurboSound / TS-FM 0-1, the Next's AYs 0-2"},
        {SoundChipKind::Fm, 0x10, "the FM part of a YM2203 (TS-FM, MultiSound)", "TS-FM 0-1"},
        {SoundChipKind::Saa, 0x00, "SAA1099 (MultiSound)", ""},
        {SoundChipKind::Opl4, 0x000, "MoonSound OPL4 FM: bank 0 #000-#0FF, bank 1 #100-#1FF", ""},
        {SoundChipKind::Opl4Wave, 0x00, "MoonSound OPL4 wave part", ""},
        {SoundChipKind::Dac, 0x00, "Covox / SounDrive (MultiSound too): the register is the channel, the value the sample", ""},
        {SoundChipKind::Cbl, 0x00, "the Sprinter's Covox Blaster: 0 the data, 1 the control", ""},
    };
    return rows;
}

const EventKindRow* FindEvent(GSCardEvent kind)
{
    for (const EventKindRow& row : EventRows())
        if (row.kind == kind)
            return &row;
    return nullptr;
}

const char* ScopeText(EventScope scope)
{
    switch (scope)
    {
        case EventScope::GsCard: return "a General Sound / NeoGS card running its Z80 (the ZX-MultiSound's GS: cpu ms)";
        case EventScope::NeoGs: return "a NeoGS card";
        case EventScope::GsHost: return "a General Sound card (GS slot or ZX-MultiSound)";
        case EventScope::Next: return "the ZX Spectrum Next";
        case EventScope::NextTsConfSprinter: return "the ZX Spectrum Next, TS-Conf or the Sprinter";
        case EventScope::NextSprinter: return "the ZX Spectrum Next or the Sprinter";
        case EventScope::TsConf: return "TS-Conf";
        case EventScope::Sprinter: return "the Sprinter";
        case EventScope::FloppyController: return "a floppy controller (WD1793 / WD1772: Beta Disk, MGT +D; uPD765: the +3)";
        case EventScope::Every: return "every model";
    }
    return "";
}

namespace
{
/// The General Sound a ZX-MultiSound carries (the debugger's `ms` CPU); null when none
const GeneralSoundCard* MultiSoundGs(EmulatorContext* context)
{
    if (!context->pSlotManager)
        return nullptr;
    for (const std::unique_ptr<ICard>& card : context->pSlotManager->Cards())
        if (GeneralSoundCard* gs = card->DebugGeneralSound())
            return gs;
    return nullptr;
}

const GeneralSoundCard* SlotGs(EmulatorContext* context)
{
    return context->pSoundManager ? context->pSoundManager->getGeneralSound() : nullptr;
}

bool Available(const StateNode& report)
{
    const StateNode* available = report.find("available");
    return available != nullptr && available->kind == StateNode::Kind::Bool && available->b;
}

std::string TextOf(const StateNode& report, const char* key)
{
    const StateNode* v = report.find(key);
    return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
}

template <typename T>
bool DecoderIs(EmulatorContext* context)
{
    return dynamic_cast<T*>(context->pPortDecoder) != nullptr;
}

bool HasWdController(EmulatorContext* context)
{
    const StateNode fdc = DeviceState::Fdc(context);
    if (!Available(fdc))
        return false;
    const std::string controller = TextOf(fdc, "controller");
    if (controller.rfind("WD", 0) != 0)
        return false;  // the +3's uPD765, the P2.666's RAM-disk imitation
    // The Beta Disk's WD1793 object exists on every model; its ports are there only with TR-DOS
    return controller.find("Beta Disk") == std::string::npos || context->config.trdos_present;
}

/// The Sprinter answers its own paging report (Sprinter state stays in its files, technical-design §5)
bool IsSprinter(EmulatorContext* context)
{
    return Available(DeviceState::SprinterPaging(context));
}
}  // namespace

bool ScopeFits(EmulatorContext* context, EventScope scope)
{
    if (context == nullptr)
        return false;
    switch (scope)
    {
        case EventScope::GsCard:
        {
            const GeneralSoundCard* gs = SlotGs(context);
            return (gs != nullptr && gs->hasCoprocessor()) || MultiSoundGs(context) != nullptr;
        }
        case EventScope::NeoGs:
        {
            NeoGSStateInfo s;
            const GeneralSoundCard* gs = SlotGs(context);
            return gs != nullptr && gs->neogsState(s);
        }
        case EventScope::GsHost: return SlotGs(context) != nullptr || MultiSoundGs(context) != nullptr;
        case EventScope::Next: return DecoderIs<PortDecoder_Next>(context);
        case EventScope::NextTsConfSprinter:
            return DecoderIs<PortDecoder_Next>(context) || DecoderIs<PortDecoder_TSConf>(context) ||
                   IsSprinter(context);
        case EventScope::NextSprinter: return DecoderIs<PortDecoder_Next>(context) || IsSprinter(context);
        case EventScope::TsConf: return DecoderIs<PortDecoder_TSConf>(context);
        case EventScope::Sprinter: return IsSprinter(context);
        case EventScope::FloppyController: return HasWdController(context) || context->pUPD765 != nullptr;
        case EventScope::Every: return true;
    }
    return false;
}

bool ChipFitted(EmulatorContext* context, SoundChipKind kind)
{
    if (context == nullptr)
        return false;
    const auto multiSound = [context] { return Available(DeviceState::MultiSound(context)); };
    switch (kind)
    {
        case SoundChipKind::Ay:
        {
            const StateNode ay = DeviceState::Ay(context);
            const StateNode* chips = ay.find("available_chips");
            return (chips != nullptr && chips->i > 0) || DecoderIs<PortDecoder_Next>(context) || multiSound();
        }
        case SoundChipKind::Fm: return Available(DeviceState::Fm(context)) || multiSound();
        case SoundChipKind::Saa: return multiSound();
        case SoundChipKind::Opl4:
        case SoundChipKind::Opl4Wave: return Available(DeviceState::MoonSound(context));
        case SoundChipKind::Dac:
        {
            // The machine's own DAC in the Covox slot (the Sprinter's) reports as cbl, not dac
            const StateNode covox = DeviceState::Covox(context);
            return (Available(covox) && TextOf(covox, "fitment") != "machine") || multiSound();
        }
        case SoundChipKind::Cbl: return IsSprinter(context);
        case SoundChipKind::Count: break;
    }
    return false;
}

StateNode Catalog(EmulatorContext* context)
{
    StateNode n = StateNode::Object();
    n["available"] = context != nullptr;
    if (context == nullptr)
        n["description"] = "No machine: every kind is listed, none can fire";

    // A scope's answer once per read
    bool fits[static_cast<size_t>(EventScope::Every) + 1] = {};
    for (size_t s = 0; s <= static_cast<size_t>(EventScope::Every); s++)
        fits[s] = ScopeFits(context, static_cast<EventScope>(s));

    StateNode events = StateNode::Array();
    for (const EventKindRow& row : EventRows())
    {
        StateNode e = StateNode::Object();
        const bool host = GSCardEventIsHostSide(row.kind);
        e["name"] = GSCardEventName(row.kind);
        e["id"] = static_cast<int>(row.kind);
        e["cpu"] = host ? "main" : "gs";
        e["side"] = !host ? "card" : (row.scope == EventScope::GsHost ? "host" : "machine");
        e["fires"] = fits[static_cast<size_t>(row.scope)];
        e["requires"] = ScopeText(row.scope);
        e["description"] = row.description;
        if (row.value[0] != '\0')
            e["value"] = row.value;
        if (row.arg[0] != '\0')
            e["arg"] = row.arg;
        events.push(std::move(e));
    }
    n["events"] = std::move(events);

    StateNode chips = StateNode::Array();
    for (const ChipKindRow& row : ChipRows())
    {
        StateNode c = StateNode::Object();
        c["name"] = SoundChipKindName(row.kind);
        c["id"] = static_cast<int>(row.kind);
        c["first"] = static_cast<int>(row.first);
        c["last"] = static_cast<int>(SoundChipLastRegister(row.kind));
        c["fitted"] = ChipFitted(context, row.kind);
        if (row.units[0] != '\0')
            c["units"] = row.units;
        c["description"] = row.description;
        chips.push(std::move(c));
    }
    n["chips"] = std::move(chips);
    return n;
}

std::string CatalogText(const StateNode& catalog, const std::string& newline)
{
    auto text = [](const StateNode& node, const char* key) {
        const StateNode* v = node.find(key);
        return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
    };
    auto flag = [](const StateNode& node, const char* key) {
        const StateNode* v = node.find(key);
        return v != nullptr && v->b;
    };
    auto hex = [](int64_t value, int digits) {
        static const char* kDigits = "0123456789ABCDEF";
        std::string out = "#";
        for (int d = digits - 1; d >= 0; d--)
            out += kDigits[(value >> (d * 4)) & 0xF];
        return out;
    };
    std::string out;
    if (const StateNode* description = catalog.find("description"))
        out += description->s + newline;
    const StateNode* events = catalog.find("events");
    const StateNode* chips = catalog.find("chips");
    size_t width = 0;
    for (const StateNode& e : events ? events->items : std::vector<StateNode>{})
        width = std::max(width, text(e, "name").size());
    out += "Event kinds (bevent <kind>; + can fire here, - cannot):" + newline;
    for (const StateNode& e : events ? events->items : std::vector<StateNode>{})
    {
        std::string line = std::string("  ") + (flag(e, "fires") ? "+ " : "- ") + text(e, "name");
        line.append(width + 6 - line.size(), ' ');
        line += text(e, "cpu") + (text(e, "cpu") == "gs" ? "    " : "  ") + text(e, "description");
        if (!text(e, "value").empty())
            line += "; value: " + text(e, "value");
        if (!text(e, "arg").empty())
            line += "; arg: " + text(e, "arg");
        if (!flag(e, "fires"))
            line += " [needs " + text(e, "requires") + "]";
        out += line + newline;
    }
    out += "Chip register kinds (bchip <chip> <reg>; + fitted, - not):" + newline;
    for (const StateNode& c : chips ? chips->items : std::vector<StateNode>{})
    {
        const StateNode* first = c.find("first");
        const StateNode* last = c.find("last");
        const int digits = last != nullptr && last->i > 0xFF ? 3 : 2;
        std::string line = std::string("  ") + (flag(c, "fitted") ? "+ " : "- ") + text(c, "name");
        line.append(width + 6 - line.size(), ' ');
        line += hex(first ? first->i : 0, digits) + "-" + hex(last ? last->i : 0, digits) + "  " + text(c, "description");
        if (!text(c, "units").empty())
            line += "; unit: " + text(c, "units");
        out += line + newline;
    }
    return out;
}

}  // namespace EventKinds
