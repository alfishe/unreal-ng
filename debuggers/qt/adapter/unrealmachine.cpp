// unreal-debugger: eCat3's debugger API (ecatshim.h) over unreal-ng's core.
//
// The machine is two processors for the window: the main Z80 ("cpu") and, when the slot has one, the General Sound
// card's Z80 ("gs"). Below them the devices the dumps and the Devices tab show: the main Z80's page map (a mapper,
// so a dump names "ram 5 + 0123" for an address), all RAM, all ROM, every device memory region of the machine, and
// the core's device reports (DeviceState) as fields.
//
// Threading, the one real difference from ecat: ecat's window hands every change to the emulation thread through
// Emulator::invoke(). unreal-ng has no such queue for a running machine that also serves run control, so invoke()
// runs in place and every operation here synchronises itself the way unreal-qt does: memory and register edits are
// tool edits (EditMemoryFromTool / SetRegisterFromTool park the machine), the card's state is touched at a coherent
// moment, breakpoints go through their manager (thread-safe), steps are direct runs (DirectStepScope). Reads for
// display are direct, as in ecat: while the machine runs a value may be one instruction stale.

#include "unrealmachine.h"
#include "zxwindows.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSettings>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/boards/debugboards.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/history/exechistory.h"
#include "debugger/history/historycontrol.h"
#include "debugger/disassembler/z80disasm.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/listing/listingparser.h"
#include "debugger/listing/sourcecontrol.h"
#include "debugger/listing/sourcetip.h"
#include "debugger/search/memorysearch.h"
#include "debugger/targets/gscardtarget.h"
#include "debugger/timeline/twintimeline.h"
#include "debugger/ttd/ttdcontrol.h"
#include "debugger/ttd/ttdsession.h"
#include "emulator/actions/actionregistry.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/config.h"
#include "emulator/emulatormanager.h"
#include "emulator/execution/runcontrol.h"
#include "emulator/memory/devicememory.h"
#include "emulator/cpu/core.h"
#include "emulator/memory/memory.h"
#include "emulator/memory/rom.h"
#include "emulator/state/statenodejson.h"
#include "emulator/notifications.h"
#include "emulator/slots/card.h"
#include "emulator/slots/slotcontrol.h"
#include "emulator/slots/slotmanager.h"
#include "emulator/sound/chips/gs/firmware/gsfirmwareobjects.h"
#include "emulator/sound/chips/gs/generalsoundcard.h"
#include "emulator/sound/chips/gs/gsanalysisreport.h"
#include "emulator/sound/chips/gs/gscommandlog.h"
#include "emulator/sound/chips/gs/gshostdriver.h"
#include "emulator/sound/chips/gs/gsprofilereport.h"
#include "emulator/sound/chips/gs/gszxdmatrace.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/devicecatalog.h"
#include "emulator/state/devicestate.h"
#include "emulator/video/screen.h"

namespace {

using ecatshim::CpuRegister;
using ecatshim::DeviceFieldInfo;
using ecatshim::DeviceFieldValue;
using ecatshim::DisasmLine;

const char * kSource = "ecat-debugger";
const std::string kRunToOwner = "ecat-run-to";
const execution::Requester kGui{execution::Origin::Gui, "ecat-debugger"};

// A card edit or read that must not race the card's run: paused, stopped or between two frames
void at_coherent_moment(::Emulator * emu, const std::function<void()> &fn)
{
    emu->RunAtCoherentMoment(fn, 500);
}

//------------------------------------------------------------------- disassembler

// ecat's DisAsm over unreal-ng's Z80 decoder. Each CPU shows its own labels: the main machine's for its Z80, a sound
// card's own store (DebugManager::GetLabelManager(cpu), its firmware symbols) for the card's; none where a CPU has none
// (never another CPU's)
class Z80DisAsm : public ecatshim::DisAsm
{
public:
    Z80DisAsm(EmulatorContext * context, bool labels, DebugCpuId cpu = DebugCpuId::Main)
        : m_dis(context), m_context(context), m_labels(labels), m_cpu(cpu)
    {
        max_command_length = Z80Disassembler::MAX_INSTRUCTION_LENGTH;
    }

    unsigned int decode(ecatshim::CommandBytes bytes, unsigned int PC, unsigned int max_len, DisasmLine * out) override
    {
        std::vector<uint8_t> buf((*bytes), (*bytes) + std::min<unsigned int>(max_len, 15));
        if (buf.size() < Z80Disassembler::MAX_INSTRUCTION_LENGTH) buf.resize(Z80Disassembler::MAX_INSTRUCTION_LENGTH, 0);
        DecodedInstruction d;
        uint8_t len = 0;
        std::string text;
        // ecat's listing: upper case, labels for addresses only ("LD HL,#0000", not "LD HL,START (#0000)")
        Z80Disassembler::ListingStyleScope style({true, false});
        LabelManager * card_labels = (m_labels && IsCardCpu(m_cpu)) ? label_manager() : nullptr;
        if (m_labels && !IsCardCpu(m_cpu)) {
            text = m_dis.disassembleSingleCommand(buf, (uint16_t)PC, &len, &d);
        } else if (card_labels != nullptr) {
            Z80Disassembler::LabelsScope own(card_labels);
            text = m_dis.disassembleSingleCommand(buf, (uint16_t)PC, &len, &d);
        } else {
            Z80Disassembler::NoLabelsScope plain;
            text = m_dis.disassembleSingleCommand(buf, (uint16_t)PC, &len, &d);
        }
        DisasmLine l;
        l.length = len ? len : 1;
        l.valid = d.isValid;
        l.text = d.isValid ? text : "DB " + hex(buf[0]);
        if (m_labels) l.label = d.label;
        source_line((uint16_t)PC, l);
        const uint32_t f = d.opcode.flags;
        l.conditional = d.hasCondition || (f & OF_CONDITION) || d.isDjnz;
        if (d.hasReturn || (f & OF_RET)) {
            l.flow = ecatshim::FLOW_RET;
        } else if ((f & OF_CALL) || d.isRst) {
            l.flow = ecatshim::FLOW_CALL;
            l.has_target = true;
            l.target = d.isRst ? (buf[0] & 0x38) : d.jumpAddr;
        } else if (d.hasRelativeJump || d.isDjnz || (f & OF_RELJUMP)) {
            l.flow = ecatshim::FLOW_JUMP;
            l.has_target = true;
            l.target = d.relJumpAddr;
        } else if (d.hasJump || (f & OF_JUMP)) {
            l.flow = ecatshim::FLOW_JUMP;
            // JP (HL) / (IX) / (IY) goes through a register
            l.has_target = !(buf[0] == 0xE9 || ((buf[0] == 0xDD || buf[0] == 0xFD) && buf[1] == 0xE9));
            l.target = d.jumpAddr;
        }
        if (out) *out = l;
        return l.length;
    }

    unsigned int label_chars() override
    {
        LabelManager * lm = label_manager();
        if (lm == nullptr) return 0;
        const size_t count = lm->GetLabelCount();
        if (count != m_label_count) {
            m_label_count = count;
            m_label_chars = 0;
            for (const std::shared_ptr<Label> &l : lm->GetAllLabels())
                if (l && l->active) m_label_chars = std::max(m_label_chars, (unsigned int)l->name.size());
        }
        return m_label_chars;
    }
    std::string source_tip(unsigned int address) override
    {
        return sourcetip::At(listing_parser(), (uint16_t)address);
    }
    unsigned int labels_serial() override
    {
        LabelManager * lm = label_manager();
        const ListingParser * listing = listing_parser();
        // Debug info loaded or dropped (its generation) changes the serial too: the lines are decoded again
        return (lm ? (unsigned int)lm->GetLabelCount() : 0u) + (listing ? (unsigned int)listing->Generation() * 7919u : 0u);
    }

private:
    Z80Disassembler m_dis;
    EmulatorContext * m_context;
    bool m_labels;
    DebugCpuId m_cpu;
    size_t m_label_count = (size_t)-1;
    unsigned int m_label_chars = 0;

    // The main CPU's debug info (the card CPUs have none); a labels-free listing shows none either
    const ListingParser * listing_parser() const
    {
        if (!m_labels || IsCardCpu(m_cpu) || m_context == nullptr || m_context->pDebugManager == nullptr) return nullptr;
        return m_context->pDebugManager->GetListingParser();
    }

    // The source line at the address: copied under the parser's lock, never waiting for a load (busy: empty until the
    // load's generation decodes the lines again)
    void source_line(uint16_t address, DisasmLine &l) const
    {
        const ListingParser * listing = listing_parser();
        if (listing == nullptr || !listing->IsLoaded()) return;
        const ListingSourceInfo info = listing->SourceInfoAt(address);
        if (!info.found) return;
        std::string text = info.text;
        const size_t first = text.find_first_not_of(" \t");
        text = first == std::string::npos ? std::string() : text.substr(first);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.pop_back();
        l.source_pos = info.file + ":" + std::to_string(info.line);
        l.source = text;
        l.stale = info.Stale();
    }

    LabelManager * label_manager() const
    {
        if (!m_labels || m_context == nullptr || m_context->pDebugManager == nullptr) return nullptr;
        return IsCardCpu(m_cpu) ? m_context->pDebugManager->GetLabelManager(m_cpu)
                                : m_context->pDebugManager->GetLabelManager();
    }

    static std::string hex(uint8_t b)
    {
        char t[8];
        snprintf(t, sizeof(t), "#%02X", b);
        return t;
    }
};

//------------------------------------------------------------------- memories

// The physical pages of one kind (RAM, ROM) as one dump
class PageMemory : public ecatshim::Memory
{
public:
    PageMemory(::Emulator * emu, MemoryBankModeEnum kind, uint32_t pages, const char * title)
        : m_emu(emu), m_kind(kind), m_pages(pages)
    {
        name = title;
        type = (kind == BANK_RAM) ? "ram" : "rom";
    }
    unsigned int get_size() override { return m_pages * PAGE_SIZE; }
    unsigned int page_size() override { return PAGE_SIZE; }
    std::string page_title(unsigned int page) override
    {
        if (m_kind == BANK_RAM) return ZxRamNote(m_paging, page);
        // The ROM the page holds now, by its signature: a flash write or an edit gives it another name. Blank pages
        // and copies of a lower page say so (ROM::GetROMPageTitle); kept per page and signature
        ROM * rom = m_emu->GetContext()->pCore ? m_emu->GetContext()->pCore->GetROM() : nullptr;
        const uint8_t * host = MemorySearch::PageHost(m_emu->GetContext(), BANK_ROM, page);
        if (rom == nullptr || host == nullptr) return std::string();
        const std::string signature = rom->CalculateSignature(host, PAGE_SIZE);
        auto it = m_titles.find({page, signature});
        if (it == m_titles.end())
            it = m_titles.emplace(std::make_pair(page, signature), ZxRomPageNote(rom->GetROMPageTitle((uint8_t)page))).first;
        return it->second;
    }
    std::string page_role(unsigned int page) override
    {
        if (m_kind == BANK_RAM) return std::string();
        ROM * rom = m_emu->GetContext()->pCore ? m_emu->GetContext()->pCore->GetROM() : nullptr;
        const std::string role = rom ? rom->GetROMPageRole((uint8_t)page) : std::string();
        // Models without a curated layout name every slot "ROM Page N": nothing to add to "rom N"
        return role.rfind("ROM Page", 0) == 0 ? std::string() : role;
    }
    void set_paging(const ZxPaging &p) { m_paging = p; }
    unsigned int get_direct(unsigned int a) override
    {
        const uint8_t * p = MemorySearch::PageHost(m_emu->GetContext(), m_kind, a / PAGE_SIZE);
        return p ? p[a % PAGE_SIZE] : 0xFF;
    }
    void set_value(unsigned int a, unsigned int v, bool) override
    {
        ::Emulator * emu = m_emu;
        const MemoryBankModeEnum kind = m_kind;
        emu->EditMemoryFromTool(kSource, [emu, kind, a, v]() {
            ::Memory * m = emu->GetMemory();
            const uint32_t page = a / PAGE_SIZE;
            uint8_t * p = (kind == BANK_RAM) ? m->RAMPageAddress((uint16_t)page) : m->ROMPageHostAddress((uint8_t)page);
            if (p == nullptr) return;
            p[a % PAGE_SIZE] = (uint8_t)v;
            if (kind == BANK_RAM) m->MarkRamPageEdited((uint16_t)page);
        });
    }

private:
    ::Emulator * m_emu;
    MemoryBankModeEnum m_kind;
    uint32_t m_pages;
    ZxPaging m_paging;
    // A ROM's title by its signature: the lookup once per ROM image, the signature at each ask
    std::map<std::pair<unsigned int, std::string>, std::string> m_titles;
};

// A device memory region (DeviceMemory): a card's RAM and flash, video memory, a clock's CMOS. As a Memory it is a
// dump tab of its own, as a plain AddressableDevice an entry of the tabs' "+" menu
template <class Base>
class RegionMemory : public Base
{
public:
    RegionMemory(::Emulator * emu, IDeviceMemoryRegion * r) : m_emu(emu), m_name(r->Name()), m_size(r->Size())
    {
        this->name = m_name;
        this->type = short_description(r->Description());
        m_writable = r->Writable();
    }
    unsigned int get_size() override { return m_size; }
    unsigned int get_direct(unsigned int a) override
    {
        // A lookup lists every device of the machine; the dump reads a screen of bytes in order, so the region is
        // looked up again only where a run of reads starts (a card switch replaces it between two refreshes)
        if (m_region == nullptr || a != m_next) m_region = DeviceMemory::Find(m_emu->GetContext(), m_name);
        m_next = a + 1;
        return (m_region != nullptr && a < m_region->Size()) ? m_region->Read(a) : 0xFF;
    }
    void set_value(unsigned int a, unsigned int v, bool) override
    {
        std::string error;
        DeviceMemory::Write(m_emu->GetContext(), m_name, a, {(uint8_t)v}, kSource, error);
    }
    bool debug_writable(unsigned int) override { return m_writable; }

    // The menu shows "name : type": the description's first clause, not its paragraph
    static std::string short_description(const std::string &d)
    {
        if (d.rfind("Device memory recorded by time travel", 0) == 0) return "device memory";
        return d.substr(0, d.find_first_of(":,;("));
    }

private:
    ::Emulator * m_emu;
    std::string m_name;
    uint32_t m_size;
    bool m_writable = true;
    IDeviceMemoryRegion * m_region = nullptr;
    unsigned int m_next = 0;
};

// A sound card's RAM or flash: its Z80 maps them a 16 KB page at a time
class CardPages : public RegionMemory<ecatshim::Memory>
{
public:
    using RegionMemory<ecatshim::Memory>::RegionMemory;
    unsigned int page_size() override { return PAGE_SIZE; }
};

// The main Z80's 64 KB as its page map: whose byte an address is
class ZxMapper : public ecatshim::MemoryMapper
{
public:
    ZxMapper(::Emulator * emu, ecatshim::AddressableDevice * ram, ecatshim::AddressableDevice * rom)
        : m_emu(emu), m_ram(ram), m_rom(rom)
    {
        name = "mapper";
        type = "z80-pages";
    }
    unsigned int get_size() override { return 0x10000; }
    unsigned int get_direct(unsigned int a) override { return m_emu->GetMemory()->DirectReadFromZ80Memory((uint16_t)a); }
    void set_value(unsigned int a, unsigned int v, bool) override
    {
        ::Emulator * emu = m_emu;
        emu->EditMemoryFromTool(kSource, [emu, a, v]() { emu->GetMemory()->DirectWriteToZ80Memory((uint16_t)a, (uint8_t)v); });
    }
    ecatshim::AddressableDevice * peek_owner(unsigned int address, unsigned int &offset) override
    {
        const MemoryPageDescriptor d = m_emu->GetMemory()->MapZ80AddressToPhysicalPage((uint16_t)address);
        offset = (unsigned int)d.page * PAGE_SIZE + d.addressInPage;
        if (d.mode == BANK_RAM) return m_ram;
        if (d.mode == BANK_ROM) return m_rom;
        return nullptr;
    }

private:
    ::Emulator * m_emu;
    ecatshim::AddressableDevice * m_ram;
    ecatshim::AddressableDevice * m_rom;
};

//------------------------------------------------------------------- devices

// The text of a report's scalar
std::string scalar_text(const StateNode &n)
{
    switch (n.kind) {
    case StateNode::Kind::Bool: return n.b ? "true" : "false";
    case StateNode::Kind::Int: return std::to_string(n.i);
    case StateNode::Kind::Double: {
        char b[32];
        snprintf(b, sizeof(b), "%g", n.d);
        return b;
    }
    case StateNode::Kind::String: return n.s;
    default: return "null";
    }
}

bool is_scalar(const StateNode &n) { return n.kind != StateNode::Kind::Object && n.kind != StateNode::Kind::Array; }

// A report's part as the Devices tab shows it (remotemachine.cpp's to_tree does the same with JSON): an object's
// members under it, named by its first naming field; a short list of scalars on one line; a longer list item by item
void to_tree(const StateNode &n, ecatshim::DeviceNode &out)
{
    if (n.kind == StateNode::Kind::Object) {
        for (const char * key : {"name", "id", "slot", "card", "device", "kind", "model"})
            if (const StateNode * v = n.find(key); v != nullptr && v->kind == StateNode::Kind::String && !v->s.empty()) {
                out.value = v->s;
                break;
            }
        for (const auto &m : n.members) {
            ecatshim::DeviceNode c;
            c.name = m.first;
            to_tree(m.second, c);
            out.children.push_back(std::move(c));
        }
    } else if (n.kind == StateNode::Kind::Array) {
        bool scalars = n.items.size() <= 32;
        for (const StateNode &i : n.items) scalars = scalars && is_scalar(i);
        if (scalars) {
            for (size_t i = 0; i < n.items.size(); i++) out.value += (i ? " " : "") + scalar_text(n.items[i]);
            if (n.items.empty()) out.value = "none";
            return;
        }
        out.value = std::to_string(n.items.size()) + (n.items.size() == 1 ? " item" : " items");
        const size_t shown = std::min<size_t>(n.items.size(), 256);
        for (size_t i = 0; i < shown; i++) {
            ecatshim::DeviceNode c;
            c.name = "[" + std::to_string(i) + "]";
            to_tree(n.items[i], c);
            out.children.push_back(std::move(c));
        }
        if (shown < n.items.size())
            out.children.push_back(ecatshim::DeviceNode{"", "+ " + std::to_string(n.items.size() - shown) + " more items", {}});
    } else {
        out.value = scalar_text(n);
    }
}

// One device's history (the machine's history registry): an entry of its own in the Devices tab, every device's
// apart. The summary is its mode and counts, opened the newest records; read as a snapshot, the machine runs on
// A history record as one line: "frame 12  pc 32785  kind ram", a nested part in braces, a list in brackets
std::string line_text(const StateNode &n)
{
    if (n.kind == StateNode::Kind::Object) {
        std::string line;
        for (const auto &m : n.members) {
            const std::string part = m.second.kind == StateNode::Kind::Object ? "{" + line_text(m.second) + "}" : line_text(m.second);
            line += (line.empty() ? "" : "  ") + m.first + " " + part;
        }
        return line;
    }
    if (n.kind == StateNode::Kind::Array) {
        std::string line;
        for (const StateNode &i : n.items) line += (line.empty() ? "" : " ") + line_text(i);
        return "[" + line + "]";
    }
    return scalar_text(n);
}

// One device's history in the core's registry for the History tab: its counts, the newest records, recording on or
// off. Read on the emulation thread (the view invokes)
class HistoryDevice : public ecatshim::History
{
public:
    HistoryDevice(::Emulator * emu, const std::string &device, std::set<std::string> * ours)
        : m_emu(emu), m_device(device), m_ours(ours)
    {
        name = device + " history";
        type = "history";
    }
    std::string device() const override { return m_device; }
    Summary summary() override
    {
        Summary out;
        m_emu->GetContext()->histories.With(m_device, [&out](history::IDeviceHistory &h) {
            const history::Stats s = h.GetStats();
            out.what = h.What();
            out.recording = s.config.mode != history::Mode::Off;
            out.kept = s.kept;
            out.written = s.written;
        });
        return out;
    }
    std::vector<std::string> records(unsigned int count) override
    {
        std::vector<std::string> out;
        StateNode records;
        m_emu->GetContext()->histories.With(m_device, [&records, count](history::IDeviceHistory &h) { records = h.Records(count); });
        for (const StateNode &r : records.items) out.push_back(line_text(r));
        return out;
    }
    void set_recording(bool on) override
    {
        bool done = false;
        m_emu->GetContext()->histories.With(m_device, [&done, on](history::IDeviceHistory &h) {
            std::string error;
            done = h.Configure(on ? history::Config{.mode = history::Mode::Ring} : history::Config{}, error);
        });
        if (!done) return;
        if (on) m_ours->insert(m_device);
        else m_ours->erase(m_device);
    }

private:
    ::Emulator * m_emu;
    std::string m_device;
    std::set<std::string> * m_ours;
};

// A core device report (DeviceState) of the device catalog: the Devices tab's entry (title, summary, the report as a
// tree) and, for scripts, ecat device fields (the leaves, dotted paths as names)
class ReportDevice : public ecatshim::ComputerDevice
{
public:
    typedef std::function<StateNode(EmulatorContext *)> Builder;
    ReportDevice(::Emulator * emu, const DeviceState::ReportEntry &entry) : m_emu(emu), m_entry(entry), m_build(entry.build)
    {
        name = entry.id;
        type = "report";
    }
    bool get_tree(bool deep, ecatshim::DeviceNode &out) override
    {
        StateNode n;
        ::Emulator * emu = m_emu;
        Builder &build = m_build;
        at_coherent_moment(emu, [&n, emu, &build]() { n = build(emu->GetContext()); });
        out = ecatshim::DeviceNode{m_entry.title, m_entry.summary ? m_entry.summary(n) : DeviceState::ReportSummary(n), {}};
        if (!deep) return true;
        ecatshim::DeviceNode parts;
        to_tree(n, parts);
        for (ecatshim::DeviceNode &c : parts.children)
            if (c.name != "available") out.children.push_back(std::move(c));
        return true;
    }
    std::vector<DeviceFieldInfo> get_device_fields() override
    {
        // The report is built once per refresh, where the machine stands still
        m_values.clear();
        StateNode n;
        ::Emulator * emu = m_emu;
        Builder &build = m_build;
        at_coherent_moment(emu, [&n, emu, &build]() { n = build(emu->GetContext()); });
        flatten(n, "");
        std::vector<DeviceFieldInfo> r;
        for (const auto &v : m_values) r.push_back(DeviceFieldInfo{v.first, false});
        return r;
    }
    bool get_field(const std::string &field, unsigned int, unsigned int, DeviceFieldValue &out) override
    {
        for (const auto &v : m_values)
            if (v.first == field) {
                out.numeric = false;
                out.text = v.second;
                return true;
            }
        return false;
    }

private:
    ::Emulator * m_emu;
    const DeviceState::ReportEntry &m_entry;
    Builder m_build;
    std::vector<std::pair<std::string, std::string>> m_values;

    void flatten(const StateNode &n, const std::string &path)
    {
        if (m_values.size() > 400) return;
        switch (n.kind) {
        case StateNode::Kind::Object:
            for (const auto &m : n.members) flatten(m.second, path.empty() ? m.first : path + "." + m.first);
            break;
        case StateNode::Kind::Array:
            for (size_t i = 0; i < n.items.size() && i < 32; i++) flatten(n.items[i], path + "[" + std::to_string(i) + "]");
            break;
        case StateNode::Kind::Bool: m_values.emplace_back(path, n.b ? "true" : "false"); break;
        case StateNode::Kind::Int: m_values.emplace_back(path, std::to_string(n.i)); break;
        case StateNode::Kind::Double: m_values.emplace_back(path, std::to_string(n.d)); break;
        case StateNode::Kind::String: m_values.emplace_back(path, n.s); break;
        default: m_values.emplace_back(path, "null"); break;
        }
    }
};

//------------------------------------------------------------------- processors

std::vector<CpuRegister> z80_registers(const Z80Registers &r)
{
    auto reg = [](const char * n, unsigned int v, unsigned int bits) { return CpuRegister{n, v, bits}; };
    const CpuRegister gap;
    return {
        reg("AF", r.af, 16), reg("BC", r.bc, 16), reg("DE", r.de, 16), reg("HL", r.hl, 16), gap,
        reg("AF'", r.alt.af, 16), reg("BC'", r.alt.bc, 16), reg("DE'", r.alt.de, 16), reg("HL'", r.alt.hl, 16), gap,
        reg("IX", r.ix, 16), reg("IY", r.iy, 16), gap,
        reg("SP", r.sp, 16), reg("PC", r.pc, 16), gap,
        reg("I", r.i, 8), reg("R", Z80::RegisterR(&r), 8), reg("IM", r.im, 8),
        reg("IFF1", r.iff1, 8), reg("IFF2", r.iff2, 8),
    };
}

const char * const kFlagNames[8] = {"S", "Z", "5", "H", "3", "P", "N", "C"};

std::vector<std::pair<std::string, std::string>> z80_flags(uint8_t f)
{
    std::vector<std::pair<std::string, std::string>> r;
    for (int i = 0; i < 8; i++) r.emplace_back(kFlagNames[i], ((f >> (7 - i)) & 1) ? "1" : "0");
    return r;
}

int flag_bit(const std::string &name)
{
    for (int i = 0; i < 8; i++)
        if (name == kFlagNames[i]) return 7 - i;
    return -1;
}

// Execution breakpoints of one CPU, kept in its BreakpointManager (the main one or the card's)
class Z80CpuBase : public ecatshim::CPU
{
public:
    explicit Z80CpuBase(::Emulator * emu) : m_emu(emu) {}

    bool stack_address(int i, unsigned int &address) override
    {
        address = (sp() + 2 * i) & 0xFFFF;
        return true;
    }

    bool has_breakpoint(unsigned int address) override { return find_breakpoint(address) != BRK_INVALID; }
    void add_breakpoint(unsigned int address) override
    {
        if (has_breakpoint(address)) return;
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return;
        // The manager keeps one breakpoint per address: a run-to there would take this one's place and take it
        // away at the next stop. The user's stops there all the same
        for (const auto &b : bm->GetAllBreakpoints())
            if (b.second->owner == kRunToOwner && b.second->z80address == (address & 0xFFFF))
                bm->RemoveBreakpointByID(b.first);
        BreakpointSpec spec;
        spec.type = BRK_MEMORY;
        spec.access = BRK_MEM_EXECUTE;
        spec.address = (uint16_t)address;
        std::string error;
        bm->AddBreakpoint(spec, error);
    }
    void remove_breakpoint(unsigned int address) override
    {
        BreakpointManager * bm = breakpoints();
        for (uint16_t id = find_breakpoint(address); bm != nullptr && id != BRK_INVALID; id = find_breakpoint(address))
            bm->RemoveBreakpointByID(id);
    }
    void clear_breakpoints() override
    {
        for (unsigned int a : get_breakpoints()) remove_breakpoint(a);
    }
    std::vector<unsigned int> get_breakpoints() override
    {
        std::vector<unsigned int> r;
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return r;
        for (const auto &b : bm->GetAllBreakpoints()) {
            const BreakpointDescriptor &d = *b.second;
            if (is_user_execution(d) && std::find(r.begin(), r.end(), d.z80address) == r.end()) r.push_back(d.z80address);
        }
        std::sort(r.begin(), r.end());
        return r;
    }
    std::string breakpoint_condition(unsigned int address) override
    {
        // Several breakpoints at one address: it stops where any of them holds; one without a condition always
        std::string condition;
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return condition;
        for (const auto &b : bm->GetAllBreakpoints()) {
            const BreakpointDescriptor &d = *b.second;
            if (!is_user_execution(d) || d.z80address != (address & 0xFFFF)) continue;
            if (!d.condition) return {};
            condition += (condition.empty() ? "(" : " || (") + d.condition->Canonical() + ")";
        }
        return condition;
    }
    std::vector<std::string> event_kinds() override { return m_event_kinds; }
    std::vector<ecatshim::EventBreakpoint> get_event_breakpoints() override
    {
        std::vector<ecatshim::EventBreakpoint> r;
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return r;
        for (const auto &b : bm->GetAllBreakpoints()) {
            const BreakpointDescriptor &d = *b.second;
            if (d.type != BRK_EVENT || !BreakpointManager::IsUserBreakpoint(d)) continue;
            ecatshim::EventBreakpoint x;
            x.id = b.first;
            x.kind = GSCardEventName(static_cast<GSCardEvent>(d.z80address));
            x.value = d.nrValue & d.nrMask;
            x.mask = d.nrMask;
            x.enabled = d.active;
            x.hits = BreakpointManager::HitSpecName(d);
            x.stops = d.tapSink != BRK_COUNT_TAP;
            r.push_back(x);
        }
        return r;
    }
    bool add_event_breakpoint(const std::string &kind, unsigned int value, unsigned int mask, const std::string &hits,
                              std::string &error) override
    {
        BreakpointManager * bm = breakpoints();
        GSCardEvent k = GSCardEvent::Count;
        if (bm == nullptr) {
            error = "this processor has no breakpoints now";
            return false;
        }
        if (!ParseGSCardEvent(kind.c_str(), k)) {
            error = "unknown event kind: " + kind;
            return false;
        }
        if (value > 0xFF || mask > 0xFF) {
            error = "the value and the mask are bytes (0..255)";
            return false;
        }
        // The core's checks say which CPU a kind belongs to
        BreakpointSpec spec;
        spec.type = BRK_EVENT;
        spec.access = 0;
        spec.address = static_cast<uint16_t>(k);
        spec.nrValue = (uint8_t)value;
        spec.nrMask = (uint8_t)mask;
        if (!BreakpointManager::ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error)) return false;
        return bm->AddBreakpoint(spec, error) != BRK_INVALID;
    }
    bool reset_event_hits(unsigned int id) override
    {
        BreakpointManager * bm = breakpoints();
        return bm != nullptr && is_event(bm, id) && bm->ResetHitCount((uint16_t)id);
    }
    bool remove_event_breakpoint(unsigned int id) override
    {
        BreakpointManager * bm = breakpoints();
        return bm != nullptr && is_event(bm, id) && bm->RemoveBreakpointByID((uint16_t)id);
    }
    bool enable_event_breakpoint(unsigned int id, bool on) override
    {
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr || !is_event(bm, id)) return false;
        return on ? bm->ActivateBreakpoint((uint16_t)id) : bm->DeactivateBreakpoint((uint16_t)id);
    }
    void set_event_kinds(std::vector<std::string> kinds) { m_event_kinds = std::move(kinds); }

    void add_run_to(unsigned int address)
    {
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return;
        BreakpointSpec spec;
        spec.type = BRK_MEMORY;
        spec.access = BRK_MEM_EXECUTE;
        spec.address = (uint16_t)address;
        spec.owner = kRunToOwner;
        spec.note = "run to the cursor";
        std::string error;
        bm->AddBreakpoint(spec, error);
    }
    void clear_run_to()
    {
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return;
        for (const auto &b : bm->GetAllBreakpoints())
            if (b.second->owner == kRunToOwner) bm->RemoveBreakpointByID(b.first);
    }

    virtual BreakpointManager * breakpoints() = 0;
    virtual unsigned int sp() = 0;

protected:
    ::Emulator * m_emu;
    std::vector<std::string> m_event_kinds;

    static bool is_event(BreakpointManager * bm, unsigned int id)
    {
        const BreakpointSnapshot d = id <= 0xFFFF ? bm->GetBreakpointById((uint16_t)id) : nullptr;
        return d && d->type == BRK_EVENT;
    }
    static bool is_user_execution(const BreakpointDescriptor &d)
    {
        return d.type == BRK_MEMORY && (d.memoryType & BRK_MEM_EXECUTE) && !d.hidden && !d.isRange &&
               d.owner != kRunToOwner;
    }
    uint16_t find_breakpoint(unsigned int address)
    {
        BreakpointManager * bm = breakpoints();
        if (bm == nullptr) return BRK_INVALID;
        for (const auto &b : bm->GetAllBreakpoints())
            if (is_user_execution(*b.second) && b.second->z80address == (address & 0xFFFF)) return b.first;
        return BRK_INVALID;
    }
};

class MainZ80 : public Z80CpuBase
{
public:
    explicit MainZ80(::Emulator * emu) : Z80CpuBase(emu)
    {
        name = "cpu";
        type = "Z80";
    }
    unsigned int get_pc() override { return m_emu->GetZ80State()->pc; }
    unsigned int sp() override { return m_emu->GetZ80State()->sp; }
    unsigned int peek_mem(unsigned int a) override { return m_emu->GetMemory()->DirectReadFromZ80Memory((uint16_t)a); }
    bool poke_mem(unsigned int a, unsigned int v) override
    {
        ::Emulator * emu = m_emu;
        return emu->EditMemoryFromTool(kSource, [emu, a, v]() {
                   emu->GetMemory()->DirectWriteToZ80Memory((uint16_t)a, (uint8_t)v);
               }).empty();
    }
    ecatshim::DisAsm * create_disasm(const std::string &, emulator::Result &) override
    {
        return new Z80DisAsm(m_emu->GetContext(), true);
    }
    std::vector<CpuRegister> get_register_values() override { return z80_registers(*m_emu->GetZ80State()); }
    std::vector<std::pair<std::string, std::string>> get_flags() override { return z80_flags(m_emu->GetZ80State()->f); }
    void set_context_value(const std::string &n, unsigned int v) override
    {
        m_emu->SetRegisterFromTool(kSource, n, (uint16_t)v);
    }
    bool set_flag(const std::string &n, bool value) override
    {
        const int bit = flag_bit(n);
        if (bit < 0) return false;
        uint8_t f = m_emu->GetZ80State()->f;
        f = value ? (uint8_t)(f | (1 << bit)) : (uint8_t)(f & ~(1 << bit));
        return m_emu->SetRegisterFromTool(kSource, "F", f);
    }
    std::vector<unsigned int> get_history() override
    {
        // Oldest first, as ecat keeps it: the execution history `cpu`, a snapshot (the machine runs on)
        std::vector<unsigned int> r;
        m_emu->GetContext()->histories.With("cpu", [&r](history::IDeviceHistory &h) {
            if (auto * exec = dynamic_cast<history::DeviceHistory<ExecRecord> *>(&h))
                for (const ExecRecord &e : exec->Snapshot(256))
                    if (!e.IsEvent()) r.push_back(e.pc);  // INT / NMI records are not instructions
        });
        return r;
    }
    BreakpointManager * breakpoints() override { return m_emu->GetBreakpointManager(); }

    void set_pages(ecatshim::AddressableDevice * ram, ecatshim::AddressableDevice * rom, const ZxPaging &paging)
    {
        m_ram = ram;
        m_rom = rom;
        m_paging = paging;
    }
    std::vector<ecatshim::AddressWindow> get_windows() override
    {
        std::vector<ecatshim::AddressWindow> r;
        ::Memory * m = m_emu->GetMemory();
        //Four 16 KB windows; the Next's MMU has eight 8 KB slots, each its own page
        const unsigned int slot = 1u << m->MapZ80AddressToPhysicalPage(0).slotShift;
        for (unsigned int start = 0; start < 0x10000; start += slot) {
            ecatshim::AddressWindow x;
            const uint8_t w = (uint8_t)(start / PAGE_SIZE);
            x.start = start;
            x.size = slot;
            x.switchable = m_paging.switchable[w];
            const MemoryPageDescriptor d = m->MapZ80AddressToPhysicalPage((uint16_t)x.start);
            //The 16 KB banks' write map is not the Next's: there a ROM slot is the read-only one
            x.writable = slot == PAGE_SIZE ? m->IsWindowWritable(w) : d.mode != BANK_ROM;
            x.offset = (unsigned int)d.page * PAGE_SIZE + d.addressInPage;
            //A page in the slot's size: the Next's 8 KB pages as its MMU numbers them
            x.page = x.offset / slot;
            if (d.mode == BANK_ROM) {
                x.kind = "ROM";
                x.device = m_rom;
                if (auto * pages = dynamic_cast<ecatshim::Memory *>(m_rom)) {
                    x.name = pages->page_title(d.page);
                    x.role = pages->page_role(d.page);
                }
            } else if (d.mode == BANK_RAM) {
                x.kind = "RAM";
                x.device = m_ram;
                x.name = ZxRamNote(m_paging, d.page);
            } else if (d.mode == BANK_CACHE) {
                x.kind = "cache";
            }
            r.push_back(x);
        }
        return r;
    }

private:
    ecatshim::AddressableDevice * m_ram = nullptr;
    ecatshim::AddressableDevice * m_rom = nullptr;
    ZxPaging m_paging;
};

// A sound card's Z80: the General Sound's ("gs") or the GS of a MultiSound card ("ms"). Its registers and memory
// come through the card's debug target; a step of this tab is the card's step (RunControl::CardStep: the machine
// runs until the card's step ends)
class CardZ80 : public Z80CpuBase
{
public:
    CardZ80(::Emulator * emu, DebugCpuId id) : Z80CpuBase(emu), m_id(id)
    {
        name = DebugCpuName(id);
        type = (id == DebugCpuId::GS) ? "Z80 (General Sound)" : "Z80 (MultiSound GS)";
    }
    DebugCpuId id() const { return m_id; }
    GSCardTarget * target()
    {
        DebugManager * dm = m_emu->GetDebugManager();
        GSCardTarget * t = dm ? dm->GetCardTarget(m_id) : nullptr;
        return (t != nullptr && t->Available()) ? t : nullptr;
    }
    Z80Registers regs()
    {
        Z80Registers r{};
        if (GSCardTarget * t = target()) t->Registers(r);
        return r;
    }
    unsigned int get_pc() override { return regs().pc; }
    unsigned int sp() override { return regs().sp; }
    unsigned int peek_mem(unsigned int a) override
    {
        uint8_t v = 0xFF;
        if (GSCardTarget * t = target()) t->Peek((uint16_t)a, v);
        return v;
    }
    std::vector<unsigned int> get_history() override
    {
        // Oldest first, as ecat keeps it: the card's execution history (`<slot>.cpu`), a snapshot (the card runs on).
        // Off it comes on the first time it is looked at (it costs the card's idle sleep its records), off again when
        // the debugger goes
        std::vector<unsigned int> r;
        GSCardTarget * t = target();
        history::DeviceHistory<ExecRecord> * h = t ? t->Card()->execHistory() : nullptr;
        if (h == nullptr) return r;
        if (h->GetStats().config.mode == history::Mode::Off) {
            std::string error;
            if (!h->Configure(history::Config{.mode = history::Mode::Ring}, error)) return r;
            m_history_ours = h->Device();
        }
        for (const ExecRecord &e : h->Snapshot(256))
            if (!e.IsEvent()) r.push_back(e.pc);  // INT / NMI / clock-change records are not instructions
        return r;
    }
    // The history this CPU switched on ("" none): the machine turns it off when it goes
    const std::string &history_ours() const { return m_history_ours; }

    bool poke_mem(unsigned int a, unsigned int v) override
    {
        bool done = false;
        CardZ80 * self = this;
        at_coherent_moment(m_emu, [self, a, v, &done]() {
            if (GSCardTarget * t = self->target()) done = t->Card()->pokeCardMemory((uint16_t)a, (uint8_t)v);
        });
        return done;
    }
    ecatshim::DisAsm * create_disasm(const std::string &, emulator::Result &) override
    {
        // The card's own labels (its firmware symbols), never the main CPU's
        return new Z80DisAsm(m_emu->GetContext(), true, m_id);
    }
    std::vector<CpuRegister> get_register_values() override { return z80_registers(regs()); }
    std::vector<std::pair<std::string, std::string>> get_flags() override { return z80_flags(regs().f); }
    // The card's clock (GeneralSoundCard::cardCycles): its cycle in the ZX frame and since it started, read as the
    // registers are
    bool card_cycle(CardCycle &out) override
    {
        GSCardTarget * t = target();
        const GeneralSoundCard * card = t ? t->Card() : nullptr;
        if (card == nullptr || card->cardCpuClockHz() == 0) return false;
        out.frame_cycle = card->cardCycles(card->cardFrameTime());
        out.total = card->cardCycles(card->cardTime());
        EmulatorContext * ctx = m_emu->GetContext();
        out.frame = ctx ? ctx->emulatorState.frame_counter : 0;
        out.clock_hz = card->cardCpuClockHz();
        return true;
    }
    void set_context_value(const std::string &n, unsigned int v) override { set_card_register(n, v); }
    bool set_flag(const std::string &n, bool value) override
    {
        const int bit = flag_bit(n);
        if (bit < 0) return false;
        uint8_t f = regs().f;
        f = value ? (uint8_t)(f | (1 << bit)) : (uint8_t)(f & ~(1 << bit));
        return set_card_register("F", f);
    }
    BreakpointManager * breakpoints() override
    {
        DebugManager * dm = m_emu->GetDebugManager();
        return dm ? dm->GetBreakpointsManager(m_id) : nullptr;
    }

    // The card's RAM and ROM (flash on the NeoGS) as paged memories, when the machine lists them
    void set_ram(ecatshim::AddressableDevice * ram) { m_ram = ram; }
    void set_rom(ecatshim::AddressableDevice * rom) { m_rom = rom; }
    // The prefix of the card's device memories
    std::string region_prefix()
    {
        if (m_id == DebugCpuId::MultiSoundGS) return "multisound.gs";
        GSCardTarget * t = target();
        return (t != nullptr && t->Card()->implementation() == GSCardImplementation::NGS) ? "neogs" : "gs";
    }
    // The classic card maps ROM at #0000 and RAM page 0 at #4000 for good, its #00 port pages #8000-#FFFF; the
    // NeoGS also puts RAM at #0000 (GSCFG0.NOROM) and pages #C000 on its own (MPAGEX)
    std::vector<ecatshim::AddressWindow> get_windows() override
    {
        std::vector<ecatshim::AddressWindow> r;
        GSCardTarget * t = target();
        if (t == nullptr) return r;
        const bool neo = t->Card()->implementation() == GSCardImplementation::NGS;
        for (unsigned int w = 0; w < 4; w++) {
            ecatshim::AddressWindow x;
            x.start = w * PAGE_SIZE;
            x.size = PAGE_SIZE;
            x.switchable = (w >= 2) || (w == 0 && neo);
            const MemoryPageDescriptor d = t->MapAddress((uint16_t)x.start);
            x.page = d.page;
            x.offset = (unsigned int)d.page * PAGE_SIZE;
            if (d.mode == BANK_ROM) {
                x.kind = neo ? "flash" : "ROM";
                x.device = m_rom;
                x.writable = false;
            } else if (d.mode == BANK_RAM) {
                x.kind = "RAM";
                x.device = m_ram;
            }
            r.push_back(x);
        }
        return r;
    }

private:
    DebugCpuId m_id;
    std::string m_history_ours;
    ecatshim::AddressableDevice * m_ram = nullptr;
    ecatshim::AddressableDevice * m_rom = nullptr;

    bool set_card_register(const std::string &n, unsigned int v)
    {
        bool done = false;
        CardZ80 * self = this;
        at_coherent_moment(m_emu, [self, n, v, &done]() {
            GSCardTarget * t = self->target();
            Z80CpuRegisters r{};
            if (t == nullptr || !t->Card()->cardRegisters(r)) return;
            done = GSCardTarget::SetRegister(r, n, (uint16_t)v) && t->Card()->setCardRegisters(r);
        });
        return done;
    }
};

//------------------------------------------------------------------- the machine

class UnrealMachine : public ecatshim::Emulator
{
public:
    explicit UnrealMachine(std::shared_ptr<::Emulator> emu) : m_emu(std::move(emu)), m_settings("unreal-ng", "unreal-debugger")
    {
        ::Emulator * e = m_emu.get();
        EmulatorContext * ctx = e->GetContext();

        m_main = std::make_shared<MainZ80>(e);
        m_dm.add(m_main);
        // A processor tab for each sound card's Z80 the machine has
        for (DebugCpuId id : {DebugCpuId::GS, DebugCpuId::MultiSoundGS}) {
            GSCardTarget * t = ctx->pDebugManager ? ctx->pDebugManager->GetCardTarget(id) : nullptr;
            if (t == nullptr || !t->Available()) continue;
            m_cards.push_back(std::make_shared<CardZ80>(e, id));
            m_dm.add(m_cards.back());
        }

        // The ROM pages the machine loaded (16 KB each): 1 on the 48K, 32 on the TS-Conf
        auto ram = std::make_shared<PageMemory>(e, BANK_RAM, MemorySearch::RamPageCount(ctx), "ram");
        const ROM * romImage = ctx->pCore ? ctx->pCore->GetROM() : nullptr;
        const uint32_t romPages = (romImage && romImage->GetROMBanksLoaded()) ? romImage->GetROMBanksLoaded() : 4;
        auto rom = std::make_shared<PageMemory>(e, BANK_ROM, std::min<uint32_t>(romPages, MAX_ROM_PAGES), "rom");
        // The page map names the owner of each byte in the CPU's tab; as a tab of its own it would repeat that tab
        m_mapper = std::make_shared<ZxMapper>(e, ram.get(), rom.get());
        m_main->mm = m_mapper.get();
        const ZxPaging paging = ZxModelPaging(Config::GetModelFullName(ctx->config.mem_model));
        m_main->set_pages(ram.get(), rom.get(), paging);
        m_main->set_event_kinds(ZxMainEventKinds(Config::GetModelFullName(ctx->config.mem_model), !m_cards.empty()));
        for (const auto &c : m_cards) c->set_event_kinds(ZxCardEventKinds(c->region_prefix() == "neogs"));
        ram->set_paging(paging);
        m_dm.add(ram);
        m_dm.add(rom);
        // A tab for what a processor runs or a screen shows (a card's RAM, video and fast RAM); the rest, firmware
        // flash, EEPROM, CMOS, palettes and sprite tables, in the "+" menu
        for (IDeviceMemoryRegion * r : DeviceMemory::Regions(ctx)) {
            const std::string n = r->Name();
            const std::string kind = n.substr(n.rfind('.') + 1);
            const std::string owner = n.substr(0, n.rfind('.'));
            // A sound card's RAM and ROM: its Z80's pages ("gs.ram", "neogs.flash", "multisound.gs.ram")
            CardZ80 * card = nullptr;
            for (const auto &c : m_cards)
                if (owner == c->region_prefix()) card = c.get();
            if (card != nullptr && (kind == "ram" || kind == "rom" || kind == "flash")) {
                auto pages = std::make_shared<CardPages>(e, r);
                if (kind == "ram") card->set_ram(pages.get());
                else card->set_rom(pages.get());
                m_dm.add(pages);
                continue;
            }
            if (kind == "ram" || kind == "vram" || kind == "fastram")
                m_dm.add(std::make_shared<RegionMemory<ecatshim::Memory>>(e, r));
            else
                m_dm.add(std::make_shared<RegionMemory<ecatshim::AddressableDevice>>(e, r));
        }

        // The reports this machine has, as the device catalog lists them (its cards are fixed: a slot change makes a
        // new machine)
        StateNode catalog;
        at_coherent_moment(e, [&catalog, ctx]() { catalog = DeviceState::Catalog(ctx); });
        std::set<std::string> present;
        if (const StateNode * reports = catalog.find("reports"))
            for (const StateNode &r : reports->items) present.insert(r.find("id")->s);
        for (const DeviceState::ReportEntry &entry : DeviceState::CatalogEntries())
            if (present.count(entry.id)) m_dm.add(std::make_shared<ReportDevice>(e, entry));
        // Every device's history for the History tab; a processor's ("cpu", "zxbus.1.cpu") comes through its CPU
        const StateNode histories = ctx->histories.List();
        for (const StateNode &h : histories.items) {
            const StateNode * device = h.find("device");
            if (device == nullptr || device->s == "cpu" ||
                (device->s.size() > 4 && device->s.compare(device->s.size() - 4, 4, ".cpu") == 0))
                continue;
            m_dm.add(std::make_shared<HistoryDevice>(e, device->s, &m_histories_ours));
        }

        dm = &m_dm;
        loaded = true;
        data_path = QDir::currentPath().toStdString();

        // The core's events come on the message center's thread; the window's listener posts itself
        MessageCenter &mc = MessageCenter::DefaultMessageCenter();
        const unreal::UUID id = m_emu->GetUUID();
        auto on_event = [this, id](int, Message * message) {
            if (message != nullptr && message->obj != nullptr) {
                if (auto * s = dynamic_cast<EmulatorStateChangePayload *>(message->obj)) {
                    if (!(s->emulatorId == id)) return;
                } else if (auto * b = dynamic_cast<BreakpointTriggeredPayload *>(message->obj)) {
                    if (!(b->emulatorId == id)) return;
                } else if (auto * c = dynamic_cast<CpuStepPayload *>(message->obj)) {
                    if (!(c->emulatorId == id)) return;
                }
            }
            on_core_event();
        };
        for (const char * topic : {NC_EMULATOR_STATE_CHANGE, NC_EXECUTION_CPU_STEP, NC_EXECUTION_BREAKPOINT})
            m_observers.emplace_back(topic, mc.AddObserver(topic, ObserverCallbackFunc(on_event)));
        // The section timer's word: a counter the view compares while it is in sight (no wake of the window)
        auto on_section_timer = [this, id](int, Message * message) {
            if (message != nullptr && message->obj != nullptr)
                if (auto * p = dynamic_cast<SectionTimerPayload *>(message->obj))
                    if (!(p->emulatorId == id)) return;
            m_section_timer_serial.fetch_add(1);
        };
        m_observers.emplace_back(NC_SECTION_TIMER, mc.AddObserver(NC_SECTION_TIMER, ObserverCallbackFunc(on_section_timer)));
    }

    ~UnrealMachine() override
    {
        MessageCenter &mc = MessageCenter::DefaultMessageCenter();
        for (const auto &o : m_observers) mc.RemoveObserverById(o.first, o.second);
        set_debug_listener(nullptr);
        // The histories the debugger switched on, off again
        std::set<std::string> ours = m_histories_ours;
        for (const auto &card : m_cards)
            if (!card->history_ours().empty()) ours.insert(card->history_ours());
        for (const std::string &device : ours)
            m_emu->GetContext()->histories.With(device, [](history::IDeviceHistory &h) {
                std::string error;
                h.Configure(history::Config{}, error);
            });
        EmulatorManager::GetInstance()->RemoveEmulator(m_emu->GetId());
    }

    ::Emulator * core() const { return m_emu.get(); }

    void debug_attach(bool on) override
    {
        if (!on) return;
        m_emu->DebugOn();
        // The execution history `cpu` on while the debugger is (a ring), unless the user has it some way already
        m_emu->GetContext()->histories.With("cpu", [this](history::IDeviceHistory &h) {
            if (h.GetStats().config.mode != history::Mode::Off) return;
            std::string error;
            if (h.Configure(history::Config{.mode = history::Mode::Ring}, error)) m_histories_ours.insert("cpu");
        });
        m_main->m_debug = ecatshim::DEBUG_BRAKES;
    }
    void debug_detach() override
    {
        clear_run_to();
        if (DebugManager * debug = m_emu->GetContext()->pDebugManager) debug->SelectCpu(DebugCpuId::Main);
        if (m_emu->IsPaused()) m_emu->Resume(kGui);
    }
    bool debug_paused() const override { return m_emu->IsPaused(); }
    bool debug_stepping() const override { return m_emu->IsDirectStepping(); }
    void debug_pause() override
    {
        m_emu->DebugOn();
        m_emu->Pause(kGui, "debugger");
    }
    void debug_run(bool breakpoints) override
    {
        // A run-to of an earlier command is over whatever happened since: a new command never meets it (on a CPU in
        // HALT at its address it would stop the run at once)
        if (!m_arming_run_to) clear_run_to();
        // Breakpoints only fire in debug mode: a run without them is a run with it off
        if (breakpoints) m_emu->DebugOn();
        else m_emu->DebugOff();
        for (ecatshim::CPU * c : m_dm.get_cpus()) c->m_debug = breakpoints ? ecatshim::DEBUG_BRAKES : ecatshim::DEBUG_OFF;
        if (!m_emu->IsPaused()) return;
        const execution::Result r = m_emu->Resume(kGui);
        if (r.outcome != execution::Outcome::Applied && r.outcome != execution::Outcome::Coalesced)
            fprintf(stderr, "ecat-debugger: resume not applied (outcome %d): %s\n", (int)r.outcome, r.detail.c_str());
    }
    // A step of a card's tab is the card's step (RunControl::CardStep): the machine runs until it ends
    void debug_step(ecatshim::CPU * c, unsigned int count) override
    {
        clear_run_to();
        if (card_step(c, "in", count)) return;
        for (unsigned int i = 0; i < count; i++) m_emu->RunSingleCPUCycle(true);
    }
    void debug_step_over(ecatshim::CPU * c) override
    {
        clear_run_to();
        if (card_step(c, "over", 1)) return;
        m_emu->StepOver();
    }
    void debug_step_out(ecatshim::CPU * c) override
    {
        clear_run_to();
        if (card_step(c, "out", 1)) return;
        m_emu->StepOut();
    }
    // A card's run to a moment (RunControl::CardRunTo): the machine runs until it gets there, a breakpoint or 5 s
    CardRunAnswer debug_card_run_to(ecatshim::CPU * c, const std::string &until, uint64_t value) override
    {
        CardRunAnswer a;
        auto * card = dynamic_cast<CardZ80 *>(c);
        if (card == nullptr) {
            a.message = "A card run takes a card's CPU (gs, ms)";
            return a;
        }
        clear_run_to();
        const execution::RunReply r = execution::RunControl(m_emu).CardRunTo(kGui, card->id(), until, value);
        a.ok = r.Ok();
        a.message = r.message;
        const StateNode &b = r.body;
        auto number = [&b](const char * key) -> int64_t {
            const StateNode * n = b.find(key);
            return (n != nullptr && n->kind == StateNode::Kind::Int) ? n->i : -1;
        };
        if (const StateNode * hit = b.find("hit")) a.hit = hit->kind == StateNode::Kind::Bool && hit->b;
        if (const StateNode * stop = b.find("stop"))
            if (const StateNode * reason = stop->find("reason")) a.stop_reason = reason->s;
        a.card_cycle = number("card_cycle");
        a.main_t = number("main_t");
        a.frame = number("frame");
        if (!a.ok) fprintf(stderr, "ecat-debugger: card run refused: %s\n", r.message.c_str());
        return a;
    }
    // The tab's CPU shown (DebugManager::SelectCpu): a card's follows the main CPU's steps of the paused machine
    void debug_select(ecatshim::CPU * c) override
    {
        auto * card = dynamic_cast<CardZ80 *>(c);
        if (DebugManager * debug = m_emu->GetContext()->pDebugManager) debug->SelectCpu(card ? card->id() : DebugCpuId::Main);
    }
    void debug_run_to(ecatshim::CPU * c, unsigned int address) override
    {
        // A breakpoint of its own that goes away at the next stop, whatever stops the machine: a stop after this run
        // starts (the run start and the stop each move the debug seq), not the stop it was set at, whose event may
        // come only now
        clear_run_to();
        m_run_to_seq = m_emu->DebugSeq();
        if (auto * z = dynamic_cast<Z80CpuBase *>(c)) z->add_run_to(address);
        m_arming_run_to = true;
        debug_run(true);
        m_arming_run_to = false;
    }
    unsigned int debug_serial() const override { return m_serial.load(); }
    ecatshim::CPU * debug_stop_cpu() const override
    {
        const ::Emulator::DebugStop s = m_emu->LastStop();
        if (s.reason == ::Emulator::DebugStop::Reason::Breakpoint || s.reason == ::Emulator::DebugStop::Reason::Step)
            for (const auto &c : m_cards)
                if (s.breakpoint.cpu == c->id()) return c.get();
        return m_main.get();
    }
    std::string debug_stop_main_text() const override
    {
        const ::Emulator::DebugStop s = m_emu->LastStop();
        if (s.reason != ::Emulator::DebugStop::Reason::Breakpoint && s.reason != ::Emulator::DebugStop::Reason::Step)
            return std::string();
        return s.breakpoint.main.known ? execution::MainPositionText(s.breakpoint.main) : std::string();
    }
    uint64_t debug_stop_serial() const override { return m_emu->LastStop().serial; }
    int debug_stop_reason() const override
    {
        switch (m_emu->LastStop().reason) {
        case ::Emulator::DebugStop::Reason::Pause:
        case ::Emulator::DebugStop::Reason::Watch: return DSTOP_PAUSE;
        case ::Emulator::DebugStop::Reason::Breakpoint: return DSTOP_BREAKPOINT;
        case ::Emulator::DebugStop::Reason::Step: return DSTOP_STEP;
        default: return DSTOP_NONE;
        }
    }
    void set_debug_listener(const std::function<void()> &fn) override
    {
        std::lock_guard<std::mutex> lock(m_listener_mutex);
        m_listener = fn;
    }

    std::string read_setup(const std::string &section, const std::string &key, const std::string &def) override
    {
        return m_settings.value(QString::fromStdString(section + "/" + key), QString::fromStdString(def)).toString().toStdString();
    }
    void write_setup(const std::string &section, const std::string &key, const std::string &value) override
    {
        m_settings.setValue(QString::fromStdString(section + "/" + key), QString::fromStdString(value));
    }
    std::string get_last_path() override { return read_setup("Paths", "last", QDir::homePath().toStdString()); }
    void set_last_path(const std::string &path) override { write_setup("Paths", "last", path); }
    std::string translate_char(unsigned int code) override
    {
        if (code == 0x7F) return "\xC2\xA9";
        if (code >= 0x20 && code < 0x7F) return std::string(1, (char)code);
        return ".";
    }
    int char_code(const std::string &text) override
    {
        if (text == "\xC2\xA9") return 0x7F;
        return (text.size() == 1 && (unsigned char)text[0] < 0x80) ? (unsigned char)text[0] : -1;
    }

private:
    std::shared_ptr<::Emulator> m_emu;
    ecatshim::DeviceManager m_dm;
    std::shared_ptr<MainZ80> m_main;
    std::vector<std::shared_ptr<CardZ80>> m_cards;
    std::shared_ptr<ZxMapper> m_mapper;
    QSettings m_settings;
    std::vector<std::pair<std::string, uint64_t>> m_observers;
    std::set<std::string> m_histories_ours;  // the histories the debugger turned on: off again when it goes
    std::mutex m_listener_mutex;
    std::function<void()> m_listener;
    std::atomic<unsigned int> m_serial{0};
    std::atomic<uint64_t> m_section_timer_serial{0};
    std::atomic<uint64_t> m_run_to_seq{0};
    bool m_arming_run_to = false;

    void clear_run_to()
    {
        m_main->clear_run_to();
        for (const auto &c : m_cards) c->clear_run_to();
    }
    // A card's step when the tab is a card's: false for the main CPU's tab
    bool card_step(ecatshim::CPU * c, const char * kind, unsigned int count)
    {
        auto * card = dynamic_cast<CardZ80 *>(c);
        if (card == nullptr) return false;
        const execution::RunReply r = execution::RunControl(m_emu).CardStep(kGui, card->id(), kind, std::max(1u, count));
        if (!r.Ok()) fprintf(stderr, "ecat-debugger: card step refused: %s\n", r.message.c_str());
        return true;
    }

    // A device board in process: DebugBoards::Read where the machine stands still, its layout as the shim's board
    Board read_board(const std::string &id) override
    {
        DebugBoardReply reply;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&reply, emu, &id]() { reply = DebugBoards::Read(emu->GetContext(), id); });
        Board out;
        out.id = id;
        out.ok = reply.status == 200;
        if (!out.ok) {
            out.message = reply.text;
            return out;
        }
        const StateNode &body = reply.body;
        auto str = [](const StateNode &n, const char * key) {
            const StateNode * v = n.find(key);
            return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
        };
        out.title = str(body, "title");
        if (const StateNode * available = body.find("available")) out.available = available->kind == StateNode::Kind::Bool && available->b;
        if (const StateNode * columns = body.find("columns"))
            for (const StateNode &column : columns->items)
                if (const StateNode * groups = column.find("groups"))
                    for (const StateNode &g : groups->items) {
                        BoardGroup group{str(g, "title"), str(g, "raw"), {}};
                        if (const StateNode * controls = g.find("controls"))
                            for (const StateNode &c : controls->items) {
                                BoardControl control;
                                control.id = str(c, "id");
                                control.label = str(c, "label");
                                control.type = str(c, "type");
                                control.note = str(c, "note");
                                if (const StateNode * v = c.find("value")) control.value = scalar_text(*v);
                                if (const StateNode * names = c.find("names"))
                                    for (const StateNode &name : names->items) control.names.push_back(name.s);
                                if (const StateNode * max = c.find("max"); max != nullptr && max->kind == StateNode::Kind::Int) control.max = max->i;
                                group.controls.push_back(std::move(control));
                            }
                        out.groups.push_back(std::move(group));
                    }
        if (const StateNode * actions = body.find("actions"))
            for (const StateNode &a : actions->items) {
                out.actions.emplace_back(str(a, "id"), str(a, "title"));
                out.action_params.push_back(str(a, "param"));
            }
        return out;
    }
    // The boards in process: DebugBoards::List where the machine stands still
    bool list_boards(std::vector<BoardInfo> &out) override
    {
        DebugBoardReply reply;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&reply, emu]() { reply = DebugBoards::List(emu->GetContext()); });
        out.clear();
        const StateNode * boards = reply.body.find("boards");
        if (boards == nullptr) return true;
        auto str = [](const StateNode &n, const char * key) {
            const StateNode * v = n.find(key);
            return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
        };
        for (const StateNode &b : boards->items)
            out.push_back(BoardInfo{str(b, "id"), str(b, "title"), str(b, "device"), str(b, "cpu"), str(b, "source")});
        return true;
    }
    std::string machine_id() const override { return m_emu->GetId(); }
    // A board's action in process: DebugBoards::Action (the NeoGS media requests: checked here, applied on the
    // machine's thread)
    BoardAnswer load_debug_info(const std::string &path) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * context = lease.get();
        if (context == nullptr) return {false, "No machine"};
        const SourceReply reply = SourceControl(context).Load(path);
        if (!reply.Ok()) return {false, reply.message};
        return {true, "Debug info loaded: " + path};
    }

    BoardAnswer board_action(const std::string &board, const std::string &action, const std::string &arg) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * context = lease.get();
        if (context == nullptr) return {false, "No machine"};
        const DebugBoardReply reply = DebugBoards::Action(context, board, action, arg);
        return {reply.status == 200, reply.text};
    }

    // The ZX-DMA banner in process: DeviceState::ZxDmaBanner where the machine stands still (the module peeked)
    ZxDmaBanner zxdma_banner() override
    {
        ZxDmaBanner out;
        if (m_cards.empty()) return out;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&out, emu]() {
            EmulatorContext * ctx = emu->GetContext();
            GeneralSoundCard * gs = ctx != nullptr && ctx->pSoundManager != nullptr ? ctx->pSoundManager->getGeneralSound() : nullptr;
            NeoGSStateInfo ngs;
            if (gs == nullptr || !gs->neogsState(ngs)) return;
            const int rom = ctx->pMemory != nullptr ? (ctx->pMemory->IsBank0ROM() ? 1 : 0) : -1;
            out.text = DeviceState::ZxDmaBanner(ngs, rom);
            out.card_bytes = !out.text.empty() && ngs.zxOverlayInstalled && std::strcmp(ngs.zxMode, "divert") == 0 && rom != 0;
        });
        return out;
    }

    // The ZX-DMA trace in process: DeviceState::GsZxDmaTrace where the machine stands still (the report peeks)
    ZxDmaTrace read_zxdma_trace(size_t last, uint64_t since) override
    {
        StateNode n;
        ::Emulator * emu = m_emu.get();
        GSZxDmaTraceQuery query;
        query.last = last;
        query.since = since;
        at_coherent_moment(emu, [&n, emu, &query]() { n = DeviceState::GsZxDmaTrace(emu->GetContext(), query); });
        ZxDmaTrace out;
        auto field = [](const StateNode &o, const char * key) -> const StateNode * { return o.find(key); };
        auto str = [&field](const StateNode &o, const char * key) {
            const StateNode * v = field(o, key);
            return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
        };
        auto truth = [&field](const StateNode &o, const char * key) {
            const StateNode * v = field(o, key);
            return v != nullptr && v->kind == StateNode::Kind::Bool && v->b;
        };
        auto num = [&field](const StateNode &o, const char * key) -> int64_t {
            const StateNode * v = field(o, key);
            return v != nullptr && v->kind == StateNode::Kind::Int ? v->i : 0;
        };
        if (field(n, "available") == nullptr) {
            out.message = "No machine";
            return out;
        }
        out.ok = true;
        out.available = truth(n, "available");
        if (!out.available) {
            out.message = str(n, "description");
            return out;
        }
        out.card = str(n, "card");
        out.device = str(n, "device");
        out.capturing = truth(n, "capturing");
        out.armed = truth(n, "armed");
        out.total_bytes_kept = (uint64_t)num(n, "total_bytes_kept");
        out.evicted = (uint64_t)num(n, "evicted");
        out.last_seq = (uint64_t)num(n, "last_seq");
        out.restarted = truth(n, "restarted");
        if (const StateNode * c = field(n, "counters")) {
            out.bytes_read = (uint64_t)num(*c, "bytes_read");
            out.bytes_written = (uint64_t)num(*c, "bytes_written");
            out.bytes_dropped = (uint64_t)num(*c, "bytes_dropped");
            out.wait_t_states = (uint64_t)num(*c, "wait_t_states");
        }
        if (const StateNode * rows = field(n, "rows"))
            for (const StateNode &r : rows->items) {
                ZxDmaRow row;
                row.seq = (uint64_t)num(r, "seq");
                row.frame = num(r, "frame");
                row.host_t = num(r, "host_t");
                row.card_time = num(r, "card_time");
                row.write = str(r, "direction") == "write";
                row.card_address = (unsigned int)num(r, "card_address");
                row.page = (unsigned int)num(r, "page");
                row.value = (unsigned int)num(r, "value");
                row.wait = (unsigned int)num(r, "wait");
                row.host_pc = (unsigned int)num(r, "host_pc");
                row.dropped = truth(r, "dropped");
                out.rows.push_back(row);
            }
        out.text = str(n, "text");
        out.how_to_start = str(n, "how_to_start");
        return out;
    }
    // The port trace's capture in process: the card's own start / stop / clear, where the machine stands still
    BoardAnswer zxdma_trace_capture(const std::string &action) override
    {
        if (action != "start" && action != "stop" && action != "clear")
            return {false, "Unknown action '" + action + "' (expected start, stop or clear)"};
        ::Emulator * emu = m_emu.get();
        BoardAnswer a{false, "General Sound card not fitted"};
        at_coherent_moment(emu, [&a, emu, &action]() {
            EmulatorContext * ctx = emu->GetContext();
            GeneralSoundCard * gs = ctx != nullptr && ctx->pSoundManager != nullptr ? ctx->pSoundManager->getGeneralSound() : nullptr;
            if (gs == nullptr) return;
            if (action == "start") gs->startPortTrace();
            else if (action == "stop") gs->stopPortTrace();
            else gs->clearPortTrace();
            a = {true, action == "start" ? "port trace started" : action == "stop" ? "port trace stopped" : "port trace cleared"};
        });
        return a;
    }

    // The card a GS monitor reads: the GS slot's General Sound ("gs") or the ZX-MultiSound's ("ms"); null when none
    static GeneralSoundCard * monitor_card(EmulatorContext * ctx, const std::string &card)
    {
        if (ctx == nullptr) return nullptr;
        if (card == "ms") {
            if (ctx->pSlotManager == nullptr) return nullptr;
            for (const std::unique_ptr<ICard> &c : ctx->pSlotManager->Cards())
                if (GeneralSoundCard * gs = c->DebugGeneralSound()) return gs;
            return nullptr;
        }
        return ctx->pSoundManager != nullptr ? ctx->pSoundManager->getGeneralSound() : nullptr;
    }

    // The GS monitor in process: the card's report, its command log's newest records (or the ones after `since`) and the firmware's unknown
    // commands, all read where the machine stands still (one coherent moment)
    GsMonitor read_gs_monitor(const std::string &card, size_t last, std::optional<uint64_t> since) override
    {
        GsMonitor out;
        StateNode report, log, unknown;
        bool found = false;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&]() {
            EmulatorContext * ctx = emu->GetContext();
            GeneralSoundCard * gs = monitor_card(ctx, card);
            if (gs == nullptr) return;
            found = true;
            out.ttd_units = std::max<unsigned int>(1, ctx->emulatorState.TtdTInFrame(1));
            report = card == "ms" ? DeviceState::GeneralSoundReport(*gs, nullptr) : DeviceState::Gs(ctx);
            const GSCommandLog * commands = gs->commandLog();
            if (commands == nullptr) return;
            out.log_device = commands->History().Device();
            HistoryRequest request;
            request.verb = "read";
            request.device = out.log_device;
            request.last = last;
            request.since = since;
            const HistoryReply reply = HistoryControl::Execute(ctx, request);
            if (reply.httpStatus == 200) log = reply.body;
            if (!commands->On()) return;
            GSFirmwareObjectsQuery query;
            query.object = "unknown_commands";
            query.cpu = card;
            const GSFirmwareObjectsReply firmware = GSFirmwareObjectsRead(ctx, query);
            if (firmware.status == 200) unknown = firmware.body;
        });
        if (!found) {
            out.message = card == "ms" ? "No ZX-MultiSound with a General Sound" : "General Sound card not fitted";
            return out;
        }
        out.ok = true;
        auto str = [](const StateNode &o, const char * key) {
            const StateNode * v = o.find(key);
            return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
        };
        auto truth = [](const StateNode &o, const char * key) {
            const StateNode * v = o.find(key);
            return v != nullptr && v->kind == StateNode::Kind::Bool && v->b;
        };
        auto num = [](const StateNode &o, const char * key, int64_t def = 0) -> int64_t {
            const StateNode * v = o.find(key);
            return v != nullptr && v->kind == StateNode::Kind::Int ? v->i : def;
        };
        if (const StateNode * protocol = report.find("protocol")) {
            out.protocol_on = truth(*protocol, "on");
            out.protocol_text = str(*protocol, "text");
        }
        out.status = (int)num(report, "status", -1);
        out.command_pending = truth(report, "command_pending");
        out.data_pending = truth(report, "data_pending");
        out.command_from_host = (int)num(report, "command_from_host", -1);
        out.data_from_host = (int)num(report, "data_from_host", -1);
        out.data_to_host = (int)num(report, "data_to_host", -1);
        if (const StateNode * send = report.find("last_send"); send != nullptr && send->kind == StateNode::Kind::Object) {
            out.has_last_send = true;
            out.last_send_command = (int)num(*send, "command", -1);
            out.last_send_name = str(*send, "name");
            out.last_send_state = str(*send, "state");
            if (const StateNode * replies = send->find("replies"))
                for (const StateNode &r : replies->items) out.last_send_replies.push_back(r.kind == StateNode::Kind::Int ? (int)r.i : 0);
        }
        out.log_mode = str(log, "mode");
        out.written = (uint64_t)num(log, "written");
        out.kept = (uint64_t)num(log, "kept");
        out.dropped = (uint64_t)num(log, "dropped");
        if (log.find("next_since") != nullptr) {
            out.cursor = true;
            out.next_since = (uint64_t)num(log, "next_since");
            out.missed = (uint64_t)num(log, "missed");
            out.restarted = truth(log, "restarted");
        }
        if (const StateNode * records = log.find("records"))
            for (const StateNode &r : records->items) {
                GsMonitorRow row;
                row.seq = (uint64_t)num(r, "seq");
                row.frame = num(r, "frame");
                row.t = num(r, "t");
                row.card_cycle = num(r, "card_cycle");
                row.command = (int)num(r, "command", -1);
                row.kind = str(r, "kind");
                row.name = str(r, "name");
                row.text = str(r, "text");
                row.anomaly = str(r, "anomaly");
                row.bytes = num(r, "bytes", -1);
                row.direction = str(r, "direction");
                row.host_data = truth(r, "host_data");
                out.rows.push_back(std::move(row));
            }
        if (const StateNode * list = unknown.find("unknown_commands")) {
            out.unknown_present = true;
            for (const StateNode &u : list->items) {
                const uint64_t count = (uint64_t)num(u, "count");
                out.unknown.emplace_back((int)num(u, "command"), count);
                out.unknown_total += count;
            }
        }
        return out;
    }
    // The command log on or off in process: the history verb config (mode ring / off)
    BoardAnswer gs_command_log(const std::string &card, bool on) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        GeneralSoundCard * gs = monitor_card(ctx, card);
        const GSCommandLog * commands = gs != nullptr ? gs->commandLog() : nullptr;
        if (commands == nullptr) return {false, "This card has no command log"};
        HistoryRequest request;
        request.verb = "config";
        request.device = commands->History().Device();
        request.mode = on ? "ring" : "off";
        const HistoryReply reply = HistoryControl::Execute(ctx, request);
        if (reply.httpStatus != 200) {
            const StateNode * error = reply.body.find("error");
            return {false, error != nullptr && error->kind == StateNode::Kind::String ? error->s : std::string("refused")};
        }
        return {true, "command log " + request.device + (on ? ": ring" : ": off")};
    }

    // A StateNode's member as text, number or truth (absent: "", the default, false)
    static std::string node_str(const StateNode &o, const char * key)
    {
        const StateNode * v = o.find(key);
        return v != nullptr && v->kind == StateNode::Kind::String ? v->s : std::string();
    }
    static int64_t node_num(const StateNode &o, const char * key, int64_t def = 0)
    {
        const StateNode * v = o.find(key);
        return v != nullptr && v->kind == StateNode::Kind::Int ? v->i : def;
    }
    static bool node_truth(const StateNode &o, const char * key)
    {
        const StateNode * v = o.find(key);
        return v != nullptr && v->kind == StateNode::Kind::Bool && v->b;
    }
    static unsigned int hex_value(const std::string &s)
    {
        if (s.empty()) return 0;
        return (unsigned int)std::strtoul(s.c_str() + (s[0] == '#' ? 1 : 0), nullptr, 16);
    }
    // A struct field's value as a cell: a number under 256 decimal, a bigger one #hex; a list or a struct in brackets
    static std::string field_text(const StateNode &v)
    {
        char b[16];
        switch (v.kind) {
        case StateNode::Kind::Int:
            if (v.i < 256 || v.i > 0xFFFF) return std::to_string(v.i);
            std::snprintf(b, sizeof(b), "#%04X", (unsigned int)v.i);
            return b;
        case StateNode::Kind::String: return v.s;
        case StateNode::Kind::Array: {
            std::string t = "[";
            for (size_t i = 0; i < v.items.size(); i++) t += (i ? " " : "") + field_text(v.items[i]);
            return t + "]";
        }
        case StateNode::Kind::Object: {
            std::string t = "{";
            for (size_t i = 0; i < v.members.size(); i++) t += (i ? ", " : "") + v.members[i].first + " " + field_text(v.members[i].second);
            return t + "}";
        }
        default: return std::string();
        }
    }
    // The label at @p pc in @p lm: the exact one (the mapped page's), else the nearest below within 256 bytes
    // ("NAME+4"); "" none
    static std::string label_near(LabelManager * lm, unsigned int pc)
    {
        if (lm == nullptr) return std::string();
        if (std::shared_ptr<Label> l = lm->GetLabelByZ80Address((uint16_t)pc); l && l->active) return l->name;
        const Label * best = nullptr;
        for (const std::shared_ptr<Label> &l : lm->GetAllLabels())
            if (l && l->active && l->address < pc && pc - l->address < 0x100 && (best == nullptr || l->address > best->address))
                best = l.get();
        return best != nullptr ? best->name + "+" + std::to_string(pc - best->address) : std::string();
    }
    static LabelManager * card_labels(EmulatorContext * ctx, const std::string &card)
    {
        if (ctx == nullptr || ctx->pDebugManager == nullptr) return nullptr;
        return ctx->pDebugManager->GetLabelManager(card == "ms" ? DebugCpuId::MultiSoundGS : DebugCpuId::GS);
    }

    // The firmware objects in process (Dispatch, Unknown, Objects): GSFirmwareObjectsRead, the card's report and the
    // handlers' labels, all where the machine stands still
    GsFirmware read_gs_firmware(const std::string &card, const std::string &profile) override
    {
        GsFirmware out;
        StateNode body, report;
        int status = 0;
        bool found = false;
        std::map<unsigned int, std::string> labels;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&]() {
            EmulatorContext * ctx = emu->GetContext();
            GeneralSoundCard * gs = monitor_card(ctx, card);
            if (gs == nullptr) return;
            found = true;
            report = card == "ms" ? DeviceState::GeneralSoundReport(*gs, nullptr) : DeviceState::Gs(ctx);
            GSFirmwareObjectsQuery query;
            query.profile = profile;
            query.cpu = card;
            GSFirmwareObjectsReply reply = GSFirmwareObjectsRead(ctx, query);
            status = reply.status;
            body = std::move(reply.body);
            LabelManager * lm = card_labels(ctx, card);
            if (const StateNode * d = body.find("dispatch"); d != nullptr && lm != nullptr)
                if (const StateNode * entries = d->find("entries"))
                    for (const StateNode &e : entries->items) {
                        const std::string h = node_str(e, "handler");
                        if (h.empty()) continue;
                        const unsigned int a = hex_value(h);
                        if (labels.count(a)) continue;
                        std::shared_ptr<Label> l = lm->GetLabelByZ80Address((uint16_t)a);
                        labels[a] = l && l->active ? l->name : std::string();
                    }
        });
        if (!found) {
            out.message = card == "ms" ? "No ZX-MultiSound with a General Sound" : "General Sound card not fitted";
            return out;
        }
        if (status != 200) {
            out.message = node_str(body, "error");
            if (out.message.empty()) out.message = "not read";
            return out;
        }
        out.ok = true;
        out.profile = node_str(body, "profile");
        out.title = node_str(body, "title");
        out.source = node_str(body, "source");
        if (const StateNode * fp = report.find("firmware_profile")) {
            out.rom_profile = node_str(*fp, "id");
            out.rom_title = node_str(*fp, "title");
        }
        if (const StateNode * protocol = report.find("protocol")) {
            out.log_on = node_truth(*protocol, "on");
            out.top_profile = node_str(*protocol, "profile");
            if (const StateNode * uploads = protocol->find("uploads"))
                for (const StateNode &u : uploads->items) {
                    GsUpload up;
                    up.address = (unsigned int)node_num(u, "address");
                    up.length = (uint64_t)node_num(u, "length");
                    up.matched_length = (uint64_t)node_num(u, "matched_length", (int64_t)up.length);
                    up.sha256 = node_str(u, "sha256");
                    up.profile = node_str(u, "profile");
                    up.frame = node_num(u, "frame");
                    up.started = node_truth(u, "started");
                    out.uploads.push_back(std::move(up));
                }
        }
        if (const StateNode * d = body.find("dispatch")) {
            out.has_dispatch = true;
            out.table = node_str(*d, "table");
            out.table_high = node_str(*d, "table_high");
            out.patched = node_num(*d, "patched");
            out.unknown = node_num(*d, "unknown");
            if (const StateNode * entries = d->find("entries"))
                for (const StateNode &e : entries->items) {
                    GsDispatchEntry de;
                    de.command = (int)node_num(e, "command");
                    de.name = node_str(e, "name");
                    de.readable = e.find("readable") == nullptr || node_truth(e, "readable");
                    de.handler = hex_value(node_str(e, "handler"));
                    if (de.readable) de.label = labels[de.handler];
                    de.has_baseline = e.find("baseline") != nullptr;
                    de.baseline = hex_value(node_str(e, "baseline"));
                    de.patched = node_truth(e, "patched");
                    de.patched_by = node_str(e, "patched_by");
                    de.unknown = node_truth(e, "unknown");
                    out.entries.push_back(std::move(de));
                }
        }
        if (const StateNode * list = body.find("unknown_commands")) {
            out.unknown_present = true;
            for (const StateNode &u : list->items) out.unknown_commands.emplace_back((int)node_num(u, "command"), (uint64_t)node_num(u, "count"));
        }
        if (const StateNode * instances = body.find("instances"))
            for (const StateNode &inst : instances->items) {
                GsStructTable t;
                t.name = node_str(inst, "name");
                t.struct_name = node_str(inst, "struct");
                t.at = node_str(inst, "at");
                t.count = node_num(inst, "count");
                t.size = node_num(inst, "size");
                if (const StateNode * rows = inst.find("rows"))
                    for (const StateNode &r : rows->items) {
                        const StateNode * fields = r.find("fields");
                        if (fields == nullptr) continue;
                        if (t.columns.empty())
                            for (const auto &m : fields->members) t.columns.push_back(m.first);
                        std::vector<std::string> cells;
                        for (const auto &m : fields->members) cells.push_back(field_text(m.second));
                        t.row_at.push_back(node_str(r, "at"));
                        t.rows.push_back(std::move(cells));
                    }
                out.structs.push_back(std::move(t));
            }
        if (const StateNode * vars = body.find("variables"))
            for (const StateNode &v : vars->items) {
                GsVariable gv;
                gv.name = node_str(v, "name");
                gv.kind = node_str(v, "kind");
                gv.at = node_str(v, "at");
                if (gv.at.empty()) gv.at = node_str(v, "register") + " " + node_str(v, "pc_range");
                gv.meaning = node_str(v, "meaning");
                gv.reason = node_str(v, "reason");
                gv.valid = node_truth(v, "valid") && v.find("value") != nullptr;
                gv.value = node_num(v, "value");
                out.variables.push_back(std::move(gv));
            }
        return out;
    }
    std::vector<GsProfileInfo> gs_firmware_profiles() override
    {
        std::vector<GsProfileInfo> out;
        const StateNode body = GSFirmwareProfilesState();
        if (const StateNode * list = body.find("profiles"))
            for (const StateNode &p : list->items) {
                GsProfileInfo info;
                info.id = node_str(p, "id");
                info.title = node_str(p, "title");
                info.source = node_str(p, "source");
                info.commands = node_num(p, "commands");
                info.structs = node_num(p, "structs");
                info.instances = node_num(p, "instances");
                info.variables = node_num(p, "variables");
                out.push_back(std::move(info));
            }
        return out;
    }

    // The port writes in process (Writers): the command log's host records and the port trace's host and card sides
    // read apart, where the machine stands still; the writers' labels from the main CPU's and the card's symbols
    GsWrites read_gs_writes(const std::string &card) override
    {
        GsWrites out;
        StateNode log;
        bool found = false;
        std::vector<GSTraceEvent> host, own;
        ::Emulator * emu = m_emu.get();
        at_coherent_moment(emu, [&]() {
            EmulatorContext * ctx = emu->GetContext();
            GeneralSoundCard * gs = monitor_card(ctx, card);
            if (gs == nullptr) return;
            found = true;
            out.card_cpu = gs->hasCoprocessor();
            if (const GSCommandLog * commands = gs->commandLog()) {
                out.log_device = commands->History().Device();
                HistoryRequest request;
                request.verb = "read";
                request.device = out.log_device;
                request.last = 400;
                const HistoryReply reply = HistoryControl::Execute(ctx, request);
                if (reply.httpStatus == 200) log = reply.body;
            }
            out.trace_present = true;
            out.trace_capturing = gs->isPortTraceCapturing();
            out.trace_kept = gs->getPortTraceEventCount();
            out.trace_evicted = gs->getPortTraceTotalEvicted();
            size_t matched = 0;
            uint64_t last_seq = 0, evicted = 0;
            for (const auto &e : gs->getPortTraceSide(GSTraceSide::Host, 0, 256, matched, last_seq, evicted))
                if (e.second.isOut()) host.push_back(e.second);
            for (const auto &e : gs->getPortTraceSide(GSTraceSide::GsInternal, 0, 1024, matched, last_seq, evicted))
                if (e.second.isOut()) own.push_back(e.second);
            out.trace_note = "the trace's host and card sides read apart";
            // The writers' labels: the host's from the main CPU's symbols, the card's from its own
            LabelManager * main_labels = ctx->pDebugManager != nullptr ? ctx->pDebugManager->GetLabelManager() : nullptr;
            LabelManager * own_labels = card_labels(ctx, card);
            std::map<unsigned int, std::string> main_cache, card_cache;
            auto label_of = [](LabelManager * lm, std::map<unsigned int, std::string> &cache, unsigned int pc) {
                auto it = cache.find(pc);
                if (it == cache.end()) it = cache.emplace(pc, label_near(lm, pc)).first;
                return it->second;
            };
            if (const StateNode * records = log.find("records"))
                for (const StateNode &r : records->items) {
                    const std::string kind = node_str(r, "kind");
                    GsPortWrite w;
                    w.host = true;
                    w.kind = kind;
                    if (kind == "command") {
                        w.port = 0xBB;
                        w.value = (unsigned int)node_num(r, "command");
                    } else if (kind == "param" || kind == "data") {
                        w.port = 0xB3;
                        w.value = (unsigned int)node_num(r, "value");
                    } else if (kind == "marker") {
                        w.port = 0x33;
                        w.value = 0x80;  // the card reset (#33 bit 7): the only #33 write the log keeps
                    } else {
                        continue;
                    }
                    w.frame = node_num(r, "frame");
                    w.t = node_num(r, "t");
                    w.card_cycle = node_num(r, "card_cycle", -1);
                    w.has_pc = true;
                    w.pc = (unsigned int)node_num(r, "pc");
                    w.label = label_of(main_labels, main_cache, w.pc);
                    w.source = "command log";
                    out.writes.push_back(std::move(w));
                }
            for (const GSTraceEvent &e : host) {
                GsPortWrite w;
                w.host = true;
                w.port = e.port & 0xFF;
                w.value = e.value;
                w.frame = e.frameNumber;
                w.card_cycle = e.timestamp;
                w.source = "port trace";
                out.writes.push_back(std::move(w));
            }
            for (const GSTraceEvent &e : own) {
                GsPortWrite w;
                w.port = e.port & 0xFF;
                w.value = e.value;
                w.frame = e.frameNumber;
                w.card_cycle = e.timestamp;
                w.has_pc = true;
                w.pc = e.pc;
                w.label = label_of(own_labels, card_cache, w.pc);
                w.source = "port trace";
                out.writes.push_back(std::move(w));
            }
        });
        if (!found) {
            out.message = card == "ms" ? "No ZX-MultiSound with a General Sound" : "General Sound card not fitted";
            return out;
        }
        out.ok = true;
        out.log_mode = node_str(log, "mode");
        return out;
    }
    BoardAnswer gs_port_trace(const std::string &card, const std::string &action) override
    {
        if (action != "start" && action != "stop" && action != "clear")
            return {false, "Unknown action '" + action + "' (expected start, stop or clear)"};
        ::Emulator * emu = m_emu.get();
        BoardAnswer a{false, card == "ms" ? "No ZX-MultiSound with a General Sound" : "General Sound card not fitted"};
        at_coherent_moment(emu, [&]() {
            GeneralSoundCard * gs = monitor_card(emu->GetContext(), card);
            if (gs == nullptr) return;
            if (action == "start") gs->startPortTrace();
            else if (action == "stop") gs->stopPortTrace();
            else gs->clearPortTrace();
            a = {true, "port trace " + action + (action == "stop" ? "ped" : "ed")};
        });
        return a;
    }

    // The profiler and analysis reports in process: the core's report on this thread under a lease of the context
    // (the reads never park the machine: the WebAPI's handlers call the same on theirs)
    GsJson read_gs_report(const std::string &report, const std::map<std::string, std::string> &query) override
    {
        auto get = [&query](const std::string &key) {
            const auto it = query.find(key);
            return it == query.end() ? std::string() : it->second;
        };
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        std::string error;
        StateNode n;
        if (report == "profile") {
            GSProfileQuery q;
            if (!GSProfileQueryFromStrings(get("cpu"), get("routines"), get("activity"), q, error)) return {false, std::string(), error};
            n = DeviceState::GsProfile(ctx, q);
        } else if (report == "events") {
            GSEventsQuery q;
            if (!GSEventsQueryFromStrings(get("cpu"), get("first"), get("count"), get("rows"), q, error))
                return {false, std::string(), error};
            n = DeviceState::GsEvents(ctx, q);
        } else if (report == "analysis") {
            n = DeviceState::GsAnalysisStatus(ctx, get("cpu"));
        } else if (report == "coverage" || report == "heatmap") {
            GSAnalysisQuery q;
            if (!GSAnalysisQueryFromParams(get, q, error)) return {false, std::string(), error};
            n = report == "coverage" ? DeviceState::GsCoverage(ctx, q) : DeviceState::GsHeatmap(ctx, q);
        } else {
            return {false, std::string(), "Unknown GS report '" + report + "'"};
        }
        return {true, StateNodeToJsonText(n), std::string()};
    }
    GsJson gs_profiler(const std::string &card, const std::string &action) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        const GSProfileControlReply r = GSProfileControl(ctx, action, card);
        return {r.status == 200, StateNodeToJsonText(r.body), r.text};
    }
    GsJson gs_analysis(const std::string &card, const std::string &action, int decay) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        GSAnalysisControlRequest request;
        request.action = action;
        request.cpu = card;
        request.decay = decay;
        const GSAnalysisReply r = GSAnalysisControl(ctx, request);
        std::string message;
        if (const StateNode * error = r.body.find("error")) message = error->s;
        else if (const StateNode * text = r.body.find("text")) message = text->s;
        return {r.status == 200, StateNodeToJsonText(r.body), message};
    }

    // The send tab in process: the host driver's verbs under a lease of the context, never waiting (the emulation
    // runs the steps; the tab reads how far a send got by its id)
    static constexpr const char * kNoMsSend = "The ZX-MultiSound's card has no send: the send addresses the GS slot's card (gs send)";
    GsJson gs_commands(const std::string &card) override
    {
        if (card == "ms") return {false, std::string(), kNoMsSend};
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        GSFirmwareObjectsQuery query;
        query.object = "commands";
        const GSFirmwareObjectsReply r = GSFirmwareObjectsRead(ctx, query);
        if (r.status != 200) return {false, std::string(), r.text.empty() ? node_str(r.body, "error") : r.text};
        return {true, StateNodeToJsonText(r.body), std::string()};
    }
    // A send's answer as the WebAPI gives it: the conversation plus its line
    static GsJson send_answer(const GSSendReply &r)
    {
        if (r.status != 200) return {false, std::string(), r.text};
        StateNode body = r.body;
        body["text"] = r.text;
        return {true, StateNodeToJsonText(body), r.text};
    }
    GsJson gs_send(const std::string &card, int command, std::optional<int> pre, const std::vector<int> &params,
                   std::optional<int> replies) override
    {
        if (card == "ms") return {false, std::string(), kNoMsSend};
        auto is_byte = [](int v) { return v >= 0 && v <= 0xFF; };
        GSSendRequest request;
        bool ok = is_byte(command) && (!pre || is_byte(*pre)) && (!replies || is_byte(*replies));
        for (int p : params) ok = ok && is_byte(p);
        if (!ok) return {false, std::string(), "send: the command, pre, params and replies are bytes 0..255"};
        request.command = (uint8_t)command;
        if (pre) request.pre = (uint8_t)*pre;
        for (int p : params) request.params.push_back((uint8_t)p);
        if (replies) request.replies = (uint8_t)*replies;
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        return send_answer(GSSend(ctx, request, 0));
    }
    GsJson gs_conversation(const std::string &card, uint32_t id) override
    {
        if (card == "ms") return {false, std::string(), kNoMsSend};
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        if (ctx == nullptr) return {false, std::string(), "The machine is gone"};
        return send_answer(GSConversationRead(ctx, id));
    }

    // The section timer in process: the core's analyzer on this thread under a lease of the context (its own lock
    // only: a read never parks the machine); a change dispatched as the WebAPI's POST section-timer does it
    GsJson read_section_timer(uint64_t offset, unsigned int limit) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        SectionTimerAnalyzer * timer = SectionTimerAnalyzer::Find(lease.get());
        if (timer == nullptr) return {false, std::string(), "This machine has no section timer"};
        const size_t take = std::min<size_t>(limit, SectionTimerAnalyzer::kMaxReadLimit);
        return {true, SectionTimerAnalyzer::ToJson(timer->GetResult((size_t)offset, take)), std::string()};
    }
    void section_timer_async(const std::string &request, const std::function<void(const GsJson &)> &done) override
    {
        done(section_timer_call(request));
    }
    bool section_timer_events() const override { return true; }
    uint64_t section_timer_serial() const override { return m_section_timer_serial.load(); }
    GsJson section_timer_call(const std::string &request)
    {
        const QJsonObject body = QJsonDocument::fromJson(QByteArray::fromStdString(request)).object();
        const std::string action = body.value("action").toString("start").toStdString();
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        EmulatorContext * ctx = lease.get();
        SectionTimerAnalyzer * timer = SectionTimerAnalyzer::Find(ctx);
        FeatureManager * features = m_emu->GetFeatureManager();
        if (timer == nullptr || features == nullptr) return {false, std::string(), "This machine has no section timer"};
        auto strings = [&body](const char * key) {
            std::vector<std::string> out;
            for (const QJsonValue &v : body.value(key).toArray()) out.push_back(v.toString().toStdString());
            return out;
        };
        std::string error;
        bool ok = true;
        if (action == "feature") {
            const bool on = body.value("enabled").toBool();
            ok = features->setFeature(Features::kSectionTimer, on);
            if (!ok) error = features->refusalReason(Features::kSectionTimer, on);
        } else if (action != "stop" && action != "clear" && !features->isEnabled(Features::kSectionTimer)) {
            ok = false;
            error = "the feature 'sectiontimer' is off: switch it on first";
        } else if (action == "add") {
            const std::string kind = body.value("kind").toString("address").toStdString();
            if (kind != "address" && kind != "opcode") {
                ok = false;
                error = "kind is address or opcode: " + kind;
            } else {
                ok = timer->AddPair(kind == "opcode" ? SectionTimerAnalyzer::Kind::Opcode : SectionTimerAnalyzer::Kind::Address,
                                    body.value("pair").toString().toStdString(), error);
            }
        } else if (action == "update") {
            ok = timer->UpdatePair(body.value("name").toString().toStdString(), body.value("pair").toString().toStdString(), error);
        } else if (action == "remove") {
            ok = timer->RemovePair(body.value("name").toString().toStdString(), error);
        } else if (action == "opcodes") {
            if (!body.value("enabled").isBool()) {
                ok = false;
                error = "opcodes needs enabled: true | false";
            } else {
                ok = timer->SetOpcodeMarkers(body.value("enabled").toBool(), error);
            }
        } else if (action == "start") {
            SectionTimerAnalyzer::Spec spec;
            spec.sections = strings("sections");
            spec.opcodePairs = strings("opcode_pairs");
            spec.stack = body.value("stack").toBool(false);
            spec.capacity = (size_t)body.value("capacity").toDouble((double)SectionTimerAnalyzer::kDefaultCapacity);
            if (body.value("opcodes").isBool())
                spec.opcodes = body.value("opcodes").toBool() ? SectionTimerAnalyzer::Opcodes::On : SectionTimerAnalyzer::Opcodes::Off;
            ok = timer->Start(spec, error);
        } else if (action == "stop") {
            timer->Stop();
        } else if (action == "clear") {
            timer->Clear();
        } else {
            ok = false;
            error = "action is start, stop, clear, add, update, remove, opcodes or feature: " + action;
        }
        if (!ok) return {false, std::string(), error};
        return {true, SectionTimerAnalyzer::ToJson(timer->GetResult(0, 0)), std::string()};
    }

    // The twin timeline in process: the core's read (twintimeline.h) on this thread under a lease of the context; a
    // paused machine's detail at a coherent moment, a running one's published density (never a pause). The strip's
    // lease lasts until it releases it (the window's hide and close): a process that ends takes it along
    std::string timeline_client() const override
    {
        return "ecat-" + std::to_string(QCoreApplication::applicationPid());
    }
    GsJson read_timeline(const std::string &card, double span_t, unsigned int recent, unsigned int density, bool arm) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        if (lease.get() == nullptr) return {false, std::string(), "The machine is gone"};
        timeline::Query query;
        query.cpu = card;
        query.spanT = span_t;
        query.recent = recent;
        query.density = density;
        query.client = timeline_client();
        query.leaseMs = 0;
        query.arm = arm;
        query.waitMs = 0;  // the GUI thread: one try, a busy machine is read again later (never a wait)
        const timeline::Reply r = timeline::Read(m_emu.get(), query);
        if (r.status == 503) {
            GsJson busy{false, std::string(), r.error};
            busy.busy = true;
            return busy;
        }
        if (r.status == 404) {
            StateNode na = StateNode::Object();
            na["available"] = false;
            na["message"] = r.error;
            return {true, StateNodeToJsonText(na), std::string()};
        }
        if (r.status != 200) return {false, std::string(), r.error};
        return {true, StateNodeToJsonText(r.body), std::string()};
    }
    GsJson timeline_arm(bool on) override
    {
        const ::Emulator::ContextLease lease = m_emu->LeaseContext();
        if (lease.get() == nullptr) return {false, std::string(), "The machine is gone"};
        const timeline::Reply r = timeline::SetArmed(m_emu.get(), timeline_client(), on, 0);
        if (r.status != 200) return {false, std::string(), r.error};
        return {true, StateNodeToJsonText(r.body), std::string()};
    }

    // Time travel in process: the verb on the machine's context (the views follow through the window, which reads
    // them again after a move)
    bool ttd_supported() const override { return true; }
    TtdAnswer ttd_call(const std::string &verb, const std::map<std::string, std::string> &options) override
    {
        ttd::TTDReply reply;
        {
            const ::Emulator::ContextLease lease = m_emu->LeaseContext();
            EmulatorContext * context = lease.get();
            if (context == nullptr || !ttd::HasTimeTravelSession(context))
                return {false, R"({"error":"Not Implemented","message":"This machine has no time travel"})"};
            reply = ttd::TTDControl(context).Execute({verb, options});
        }
        return {reply.Ok(), StateNodeToJsonText(reply.ToValue())};
    }

    void on_core_event()
    {
        m_serial++;
        if (m_emu->IsPaused() && m_emu->DebugSeq() >= m_run_to_seq + 2) clear_run_to();
        std::lock_guard<std::mutex> lock(m_listener_mutex);
        if (m_listener) m_listener();
    }
};

} // namespace

std::unique_ptr<ecatshim::Emulator> CreateUnrealMachine(const MachineOptions &options, std::string &error)
{
    std::function<void(CONFIG &)> override;
    if (options.card == "multisound") {
        // ZX-MultiSound with its GS part on: the card's own Z80
        if (!SlotControl::CreateOverride({{"zxbus.1", "multisound"}, {"zxbus.1.dip", "ym,saa,gs"}}, override, error))
            return nullptr;
    } else if (!options.card.empty() && !SlotControl::CreateOverride({{"zxbus.1", options.card}}, override, error)) {
        return nullptr;
    }

    EmulatorManager * manager = EmulatorManager::GetInstance();
    std::shared_ptr<::Emulator> emu = manager->CreateEmulatorWithModel("unreal-debugger", options.model, LoggerLevel::LogError, &error, override);
    if (!emu) return nullptr;
    emu->DebugOff();
    emu->GetLogger()->TurnOffLoggingForAll();

    if (!options.file.empty()) {
        const std::string &f = options.file;
        std::string ext = f.substr(f.find_last_of('.') + 1);
        for (char &c : ext) c = (char)tolower((unsigned char)c);
        bool ok = true;
        if (ext == "sna" || ext == "z80" || ext == "szx") ok = emu->LoadSnapshot(f);
        else if (ext == "tap" || ext == "tzx") ok = emu->LoadTape(f, &error);
        else if (ext == "trd" || ext == "scl" || ext == "fdi" || ext == "udi") ok = emu->AutostartDisk(f, 0).mounted;
        if (!ok) {
            if (error.empty()) error = "cannot load " + f;
            manager->RemoveEmulator(emu->GetId());
            return nullptr;
        }
    }
    manager->StartEmulatorAsync(emu->GetId());
    return std::unique_ptr<ecatshim::Emulator>(new UnrealMachine(emu));
}

bool UnrealMachineScreen(ecatshim::Emulator * e, std::vector<uint32_t> &pixels, int &width, int &height)
{
    auto * m = dynamic_cast<UnrealMachine *>(e);
    if (m == nullptr) return false;
    const FramebufferDescriptor fb = m->core()->GetFramebuffer();
    if (fb.memoryBuffer == nullptr || fb.width == 0 || fb.memoryBufferSize < (size_t)fb.width * fb.height * 4) return false;
    width = fb.width;
    height = fb.height;
    pixels.resize((size_t)width * height);
    // RGBA bytes in memory to 0xAARRGGBB
    const uint8_t * p = fb.memoryBuffer;
    for (size_t i = 0; i < pixels.size(); i++, p += 4)
        pixels[i] = 0xFF000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
    return true;
}

uint64_t UnrealMachineFrames(ecatshim::Emulator * e)
{
    auto * m = dynamic_cast<UnrealMachine *>(e);
    return m ? m->core()->GetContext()->emulatorState.frame_counter : 0;
}

ecatshim::DisAsm * CreatePlainZ80DisAsm()
{
    return new Z80DisAsm(nullptr, false);
}

bool UnrealMachineSetBreakpointCondition(ecatshim::Emulator * e, unsigned int address, const std::string &condition,
                                         std::string &error)
{
    auto * m = dynamic_cast<UnrealMachine *>(e);
    BreakpointManager * bm = m ? m->core()->GetBreakpointManager() : nullptr;
    if (bm == nullptr) {
        error = "no machine";
        return false;
    }
    for (const auto &b : bm->GetAllBreakpoints()) {
        const BreakpointDescriptor &d = *b.second;
        if (d.type == BRK_MEMORY && (d.memoryType & BRK_MEM_EXECUTE) && !d.isRange && d.owner != kRunToOwner &&
            d.z80address == (address & 0xFFFF))
            return bm->SetBreakpointCondition(b.first, condition, error);
    }
    error = "no breakpoint there";
    return false;
}

std::string UnrealMachineId(ecatshim::Emulator * e)
{
    auto * m = dynamic_cast<UnrealMachine *>(e);
    return m ? m->core()->GetId() : std::string();
}

void UnrealMachineAction(ecatshim::Emulator * e, const std::string &action, const std::string &params, QObject * context,
                         MachineActionDone done)
{
    auto * m = dynamic_cast<UnrealMachine *>(e);
    actions::ActionValue value;
    std::string error;
    if (m == nullptr || !StateNodeFromJsonText(params.empty() ? std::string("{}") : params, value.params, &error)) {
        done(MachineActionResult{false, m ? "Bad Request" : "not_now", m ? error : "no machine", "{}"});
        return;
    }
    actions::ActionOrigin origin;
    origin.origin = execution::Origin::Gui;  // as the debugger's own buttons
    origin.identity = "gui-control|unreal-debugger";
    origin.client = "unreal-debugger";
    // The registry answers on the machine's actions worker: the answer goes over to the GUI thread, where the
    // context's life is known
    const QPointer<QObject> alive(context);
    actions::ActionRegistry::Instance().Submit(
        action, std::move(value), m->core()->GetId(), std::move(origin), [alive, done](actions::ActionResult result) {
            MachineActionResult r{result.ok, result.error, result.message, StateNodeToJsonText(result.body)};
            QMetaObject::invokeMethod(
                QCoreApplication::instance(), [alive, done, r]() {
                    if (alive) done(r);
                },
                Qt::QueuedConnection);
        });
}
