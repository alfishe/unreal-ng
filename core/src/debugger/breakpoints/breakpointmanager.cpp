#include "breakpointmanager.h"

#include "debugger/ttd/ttdphyspage.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "common/collectionhelper.h"
#include "common/stringhelper.h"
#include "base/featuremanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/memory/memory.h"
#include "emulator/emulator.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "3rdparty/message-center/messagecenter.h"
#include "debugger/targets/debugtarget.h"
#include "stdafx.h"

/// Every change of the set (see the class comment): the CPU held - the main loop parked at an instruction boundary,
/// no direct run on another thread - then the lock against the other surfaces. Both are free when nested, and the
/// hold is free on the thread that drives the Z80 (the emulation thread, a direct run, a CpuHold) and on a machine
/// that does not run
class BreakpointManager::ChangeScope
{
public:
    explicit ChangeScope(BreakpointManager& manager)
    {
        if (manager._context && manager._context->pEmulator)
            _hold.emplace(*manager._context->pEmulator, "breakpoints");
        _lock = std::unique_lock<std::recursive_mutex>(manager._mutex);
    }

private:
    std::optional<Emulator::CpuHold> _hold;
    std::unique_lock<std::recursive_mutex> _lock;  // released before the hold
};

/// region <Constructors / destructors>

/// @brief Constructs a new Breakpoint Manager with the given emulator context
/// @param context Pointer to the emulator context
/// The breakpoint types a condition applies to: memory and ports, and the main CPU's machine breakpoints (the Next's
/// NEXTREG, copper, beam and magic opcodes, the sound chips' registers; platform-debugging P4)
static bool TakesCondition(BreakpointTypeEnum type)
{
    switch (type)
    {
        case BRK_MEMORY:
        case BRK_IO:
        case BRK_NEXTREG:
        case BRK_COPPER:
        case BRK_BEAM:
        case BRK_MAGIC:
        case BRK_CHIPREG: return true;
        default: return false;
    }
}
static constexpr const char* kConditionTypes =
    "a condition applies to memory, port, NextREG, copper, beam, magic and chip register breakpoints";

BreakpointManager::BreakpointManager(EmulatorContext* context)
{
    _context = context;
    _logger = _context->pModuleLogger;
    _candidateSets.assign(1, {});  // set 0: no candidates
    // _tapSinks[BRK_COUNT_TAP] stays empty until a record takes hits (RefreshCountSink)
}

BreakpointManager::BreakpointManager(EmulatorContext* context, IDebugTarget* target) : BreakpointManager(context)
{
    _target = target;
}

/// @brief Destroys the Breakpoint Manager and cleans up all breakpoints
BreakpointManager::~BreakpointManager()
{
    // The emulator is going away: nothing runs the hot path, and holding its CPU now is not possible
    DeleteAllBreakpoints();

    _context = nullptr;
}

/// endregion </Constructors / destructors>

/// region <Management methods>

/// @brief Clears all breakpoints from the manager
///
/// Removes all breakpoints from internal storage maps, effectively
/// clearing all breakpoints that were previously set.
void BreakpointManager::ClearBreakpoints()
{
    ChangeScope change(*this);
    DeleteAllBreakpoints();
}

void BreakpointManager::DeleteAllBreakpoints()
{
    // The hot path's tables point at the descriptors: repaint before they go
    std::vector<BreakpointDescriptor*> descriptors;
    for (const auto& [id, descriptor] : _breakpointMapByID)
        descriptors.push_back(descriptor);
    _breakpointMapByAddress.clear();
    _breakpointMapByPort.clear();
    _breakpointMapByID.clear();

    RebuildFilters();
    for (BreakpointDescriptor* descriptor : descriptors)
    {
        ReleaseHitLog(*descriptor);
        delete descriptor;
    }
}

bool BreakpointManager::IsUserBreakpoint(const BreakpointDescriptor& descriptor)
{
    return !descriptor.hidden && descriptor.owner == OWNER_INTERACTIVE;
}

void BreakpointManager::ClearUserBreakpoints()
{
    ChangeScope change(*this);
    // Collect first: removing while iterating the map is unsafe
    std::vector<uint16_t> user;
    for (const auto& [id, descriptor] : _breakpointMapByID)
    {
        if (descriptor != nullptr && IsUserBreakpoint(*descriptor))
            user.push_back(id);
    }
    for (const uint16_t id : user)
        RemoveBreakpointByID(id);
}

/// @brief Adds a new breakpoint with the given descriptor
///
/// @param descriptor Pointer to a BreakpointDescriptor containing breakpoint configuration
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// @note The descriptor object is owned by the BreakpointManager after this call: stored, or freed when it is not
/// (a duplicate of a plain breakpoint returns the existing id; it leaked before, BUGS.md 2026-10-11 #9)
/// @throws std::logic_error if an invalid breakpoint type is specified (debug builds only)
uint16_t BreakpointManager::AddBreakpoint(BreakpointDescriptor* descriptor)
{
    bool adopted = false;
    return AddBreakpoint(descriptor, adopted);
}

uint16_t BreakpointManager::AddBreakpoint(BreakpointDescriptor* descriptor, bool& adopted)
{
    const uint16_t result = AddBreakpointAdopting(descriptor, adopted);
    if (!adopted)
        delete descriptor;
    return result;
}

uint16_t BreakpointManager::AddBreakpointAdopting(BreakpointDescriptor* descriptor, bool& adopted)
{
    uint16_t result = BRK_INVALID;
    adopted = false;
    ChangeScope change(*this);

    /// region <Input parameter(s) validation>
    if (descriptor == nullptr)
    {
#ifdef _DEBUG
        MLOGWARNING("BreakpointManager::AddBreakpoint - null descriptor passed as parameter");
#endif  // _DEBUG

        return result;
    }
    /// endregion </Input parameter(s) validation>

    switch (descriptor->type)
    {
        case BRK_MEMORY:
            result = AddMemoryBreakpoint(descriptor);
            break;
        case BRK_IO:
            result = AddPortBreakpoint(descriptor);
            break;
        case BRK_NEXTREG:
        case BRK_BEAM:
        case BRK_COPPER:
        case BRK_MAGIC:
        case BRK_EVENT:
        case BRK_CHIPREG:
            result = AddNextRegBreakpoint(descriptor);
            break;
        case BRK_KEYBOARD:
            result = AddKeyboardBreakpoint(descriptor);
            break;
        default:
#ifdef _DEBUG
        {
            std::string message = StringHelper::Format("BreakpointManager::AddBreakpoint - invalid breakpoint type: %d",
                                                       descriptor->type);
            throw std::logic_error(message);
        }
#endif  // _DEBUG
        break;
    }

    if (result != BRK_INVALID)
    {
        const auto it = _breakpointMapByID.find(result);
        adopted = it != _breakpointMapByID.end() && it->second == descriptor;
    }
    return result;
}

bool BreakpointManager::ValidateSpec(const BreakpointSpec& spec, std::string& error, BreakpointConditionPtr* condition) const
{
    const uint16_t end = spec.hasEnd ? spec.addressEnd : spec.address;
    if (end < spec.address)
    {
        error = "the range ends before it starts";
        return false;
    }
    if (spec.nextSystemPage && (_target || !_context || _context->config.mem_model != MM_NEXT))
    {
        error = "the DivMMC and Multiface pages (divmmcrom, divmmcN, mfrom, mfram) are the ZX Next's";
        return false;
    }
    if (spec.bank8k != 0xFFFF && spec.pageOffset == 0xFFFF) [[unlikely]]
    {
        // An 8K bank: its 16K page, the offset its half plus the address's place in its 8K slot
        if ((spec.address >> 13) != (end >> 13))
        {
            error = "a range on an 8K bank stays inside one 8K slot";
            return false;
        }
        BreakpointSpec page = spec;
        page.pageOffset = static_cast<uint16_t>(((spec.bank8k & 1) << 13) | (spec.address & 0x1FFF));
        page.bank8k = 0xFFFF;
        return ValidateSpec(page, error, condition);
    }
    if (spec.type != BRK_NEXTREG && (spec.nrDoors != BRK_NR_DOOR_ALL ||
                                     (spec.nrMask != 0 && spec.type != BRK_EVENT && spec.type != BRK_CHIPREG)))
    {
        error = "doors and a value apply to NextREG breakpoints (a value to event and chip register breakpoints too)";
        return false;
    }
    if (spec.type != BRK_CHIPREG && (spec.chip != 0 || spec.chipUnit != kSoundChipAnyUnit))
    {
        error = "a chip and a unit apply to chip register breakpoints";
        return false;
    }
    // Another CPU (a card): its memory, its ports and its events; the main CPU takes the host side of the events
    if (_target && spec.type != BRK_MEMORY && spec.type != BRK_IO && spec.type != BRK_EVENT)
    {
        error = std::string("a ") + _target->Name() + " breakpoint watches memory, ports or card events";
        return false;
    }
    if (_target && spec.spacePage != 0xFFFF)
    {
        error = std::string("the ") + _target->Name() + " CPU has no other memory space";
        return false;
    }
    if (spec.type == BRK_MAGIC)
    {
        if (spec.hasEnd || spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF || spec.beamHc != 0)
        {
            error = "a magic breakpoint takes the opcode word only";
            return false;
        }
        if (spec.address != BRK_MAGIC_ED_FF && spec.address != BRK_MAGIC_DD_01)
        {
            error = "magic opcodes: ED FF (0xEDFF) or DD 01 (0xDD01)";
            return false;
        }
    }
    else if (spec.type != BRK_BEAM && spec.beamHc != 0)
    {
        error = "a pixel clock applies to beam breakpoints";
        return false;
    }
    if (spec.type == BRK_MAGIC)
    {
        // validated above
    }
    else if (spec.type == BRK_EVENT)
    {
        if (spec.address >= static_cast<uint16_t>(GSCardEvent::Count))
        {
            error = "unknown event kind";
            return false;
        }
        if (spec.hasEnd || spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF)
        {
            error = "an event breakpoint takes the kind and a value only";
            return false;
        }
        const bool host = GSCardEventIsHostSide(static_cast<GSCardEvent>(spec.address));
        if (host == (_target != nullptr))
        {
            error = host ? "the host side of the mailbox is the main CPU's: set it without a card CPU"
                         : "a card event is the card CPU's: set it on the gs CPU";
            return false;
        }
    }
    else if (spec.type == BRK_CHIPREG)
    {
        if (spec.chip >= static_cast<uint8_t>(SoundChipKind::Count))
        {
            error = "unknown sound chip: ay, fm, saa, opl4, opl4wave, dac or cbl";
            return false;
        }
        const SoundChipKind chip = static_cast<SoundChipKind>(spec.chip);
        if (end > SoundChipLastRegister(chip))
        {
            error = std::string("a ") + SoundChipKindName(chip) + " register is 0.." +
                    std::to_string(SoundChipLastRegister(chip));
            return false;
        }
        if (spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF)
        {
            error = "a chip register breakpoint takes a chip, a unit, registers and a value";
            return false;
        }
    }
    else if (spec.type == BRK_BEAM || spec.type == BRK_COPPER)
    {
        if (spec.hasEnd && spec.type == BRK_BEAM)
        {
            error = "a beam breakpoint is one place in the raster";
            return false;
        }
        if (end > (spec.type == BRK_BEAM ? BRK_BEAM_MAX_LINE : BRK_COPPER_LIST_MAX) || spec.beamHc > BRK_BEAM_MAX_HC)
        {
            error = spec.type == BRK_BEAM ? "a beam breakpoint takes line 0..511 and pixel clock 0..511"
                                          : "a copper breakpoint takes list index 0..1023";
            return false;
        }
        if (spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF)
        {
            error = "a beam / copper breakpoint takes a position only";
            return false;
        }
    }
    else if (spec.type == BRK_NEXTREG)
    {
        if (end > 0xFF)
        {
            error = "a NextREG breakpoint takes registers 0..255";
            return false;
        }
        if (spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF)
        {
            error = "a NextREG breakpoint takes a register, an access, doors and a value";
            return false;
        }
        if (!(spec.access & (BRK_IO_IN | BRK_IO_OUT)) || (spec.access & ~(BRK_IO_IN | BRK_IO_OUT)))
        {
            error = "a NextREG breakpoint watches read or write";
            return false;
        }
        if (spec.nrDoors == 0 || (spec.nrDoors & ~BRK_NR_DOOR_ALL))
        {
            error = "doors: nextreg, port, copper";
            return false;
        }
        if (spec.access == BRK_IO_IN && !(spec.nrDoors & BRK_NR_DOOR_PORT))
        {
            error = "a NextREG register is read through port #253B only (door port)";
            return false;
        }
    }
    else if (spec.spacePage != 0xFFFF)
    {
        // A watchpoint on another memory space: read / write, one 16 KB page
        if (spec.type != BRK_MEMORY || (spec.access & BRK_MEM_EXECUTE) || !(spec.access & (BRK_MEM_READ | BRK_MEM_WRITE)))
        {
            error = "a page of another memory space (vramN) takes read and write watchpoints";
            return false;
        }
        if (spec.hasPage || spec.slotOnly || (spec.address >> 14) != (end >> 14))
        {
            error = "a vram watchpoint's range stays inside its 16 KB page (offsets 0..#3FFF)";
            return false;
        }
    }
    else if (spec.type == BRK_MEMORY)
    {
        if (spec.portMask != 0xFFFF)
        {
            error = "a mask applies to port breakpoints";
            return false;
        }
        if (!(spec.access & (BRK_MEM_EXECUTE | BRK_MEM_READ | BRK_MEM_WRITE)))
        {
            error = "a memory breakpoint watches execute, read or write";
            return false;
        }
        if (spec.hasPage)
        {
            if (!HasPage(spec.page, spec.pageType))
            {
                error = std::string(_target ? "this CPU has no page " : "this machine has no page ") +
                        PageKindName(spec.pageType) + std::to_string(spec.page);
                return false;
            }
            if (spec.pageOffset != 0xFFFF)
            {
                if (static_cast<uint32_t>(spec.pageOffset) + (end - spec.address) > 0x3FFF)
                {
                    error = "a range on a page stays inside one 16K page";
                    return false;
                }
            }
            else if ((spec.address >> 14) != (end >> 14))
            {
                error = "a range on a page stays inside one 16K page (its offsets come from the address)";
                return false;
            }
        }
        else if (spec.pageOffset != 0xFFFF)
        {
            error = "an offset in the page applies to a breakpoint on a page";
            return false;
        }
        else if (spec.slotOnly)
        {
            error = "slot_only applies to a breakpoint on a page";
            return false;
        }
    }
    else if (spec.type == BRK_KEYBOARD)
    {
        if (spec.hasEnd || spec.hasPage || spec.slotOnly || spec.spacePage != 0xFFFF || spec.portMask != 0xFFFF)
        {
            error = "a keyboard breakpoint takes a key and press / release only";
            return false;
        }
        uint8_t row = 0;
        uint8_t bit = 0;
        if (spec.address != BRK_KEY_ANY && !Keyboard::MatrixPosition(static_cast<ZXKeysEnum>(spec.address), row, bit))
        {
            error = "a keyboard breakpoint takes a key of the matrix (a cursor or other combined key: its base key)";
            return false;
        }
        if (!(spec.access & (BRK_KEY_PRESS | BRK_KEY_RELEASE)) || (spec.access & ~(BRK_KEY_PRESS | BRK_KEY_RELEASE)))
        {
            error = "a keyboard breakpoint watches press or release";
            return false;
        }
    }
    else if (spec.type == BRK_IO)
    {
        if (spec.hasPage || spec.slotOnly)
        {
            error = "a page applies to execution, read and write breakpoints";
            return false;
        }
        if (!(spec.access & (BRK_IO_IN | BRK_IO_OUT)))
        {
            error = "a port breakpoint watches in or out";
            return false;
        }
    }
    else
    {
        error = "unsupported breakpoint type";
        return false;
    }
    if (spec.hitMode != BRK_HIT_ALWAYS && spec.hitTarget == 0)
    {
        error = "a hit policy needs a target of 1 or more";
        return false;
    }
    BreakpointConditionPtr compiled;
    if (!spec.condition.empty())
    {
        if (!TakesCondition(spec.type) || spec.spacePage != 0xFFFF)
        {
            error = kConditionTypes;
            return false;
        }
        compiled = CompileCondition(spec.type, spec.access, spec.condition, spec.conditionDialect, error);
        if (!compiled)
            return false;
    }

    if (!spec.stop && spec.tapSink != BRK_NO_TAP)
    {
        error = "a tap never stops: 'stop' false is for a breakpoint of its own";
        return false;
    }
    if (spec.stopsDirectRun &&
        (!spec.stop || spec.tapSink == BRK_NO_TAP || spec.tapSink == BRK_COUNT_TAP || spec.type != BRK_MEMORY ||
         spec.access != BRK_MEM_EXECUTE || _target))
    {
        error = "only a sink's execution tap on the main CPU may stop a direct run";
        return false;
    }
    const uint32_t hitLog = spec.hitLog == BreakpointSpec::kHitLogDefault
                                ? (spec.stop ? 0u : BreakpointHitLog::kDefaultCapacity)
                                : spec.hitLog;
    if (hitLog != 0 && spec.stop)
    {
        error = "a hit log is kept by a breakpoint that only counts: 'hit_log' needs 'stop' false";
        return false;
    }
    if (hitLog > BreakpointHitLog::kMaxCapacity)
    {
        error = "'hit_log' keeps at most " + std::to_string(BreakpointHitLog::kMaxCapacity) + " hits";
        return false;
    }
    // The card's CPU: its memory, ports and events; the main CPU's also its events and the chips' registers
    if ((spec.stop ? spec.tapSink : BRK_COUNT_TAP) != BRK_NO_TAP && spec.type != BRK_MEMORY && spec.type != BRK_IO &&
        spec.type != BRK_EVENT && !(spec.type == BRK_CHIPREG && !_target))
    {
        const char* what = spec.stop ? "a tap" : "a breakpoint that only counts";
        error = std::string(what) + (_target ? " watches memory, ports or card events"
                                             : " watches memory, ports, machine events or chip registers");
        return false;
    }
    if (condition)
        *condition = compiled;
    return true;
}

uint16_t BreakpointManager::AddBreakpoint(const BreakpointSpec& spec, std::string& error)
{
    if (spec.bank8k != 0xFFFF && spec.pageOffset == 0xFFFF) [[unlikely]]
    {
        // An 8K bank: its 16K page, the offset its half plus the address's place in its 8K slot (ValidateSpec)
        const uint16_t last = spec.hasEnd ? spec.addressEnd : spec.address;
        if (last >= spec.address && (spec.address >> 13) != (last >> 13))
        {
            error = "a range on an 8K bank stays inside one 8K slot";
            return BRK_INVALID;
        }
        BreakpointSpec page = spec;
        page.pageOffset = static_cast<uint16_t>(((spec.bank8k & 1) << 13) | (spec.address & 0x1FFF));
        page.bank8k = 0xFFFF;
        return AddBreakpoint(page, error);
    }
    BreakpointConditionPtr condition;
    if (!ValidateSpec(spec, error, &condition))
        return BRK_INVALID;
    const uint16_t end = spec.hasEnd ? spec.addressEnd : spec.address;

    ChangeScope change(*this);
    auto* d = new BreakpointDescriptor();
    d->condition = condition;
    d->type = spec.type;
    if (spec.type == BRK_MEMORY)
        d->memoryType = spec.access;
    else if (spec.type == BRK_KEYBOARD)
        d->keyType = spec.access;
    else
        d->ioType = spec.access;
    d->z80address = spec.address;
    d->isRange = spec.hasEnd && end != spec.address;
    d->z80addressEnd = end;
    if (spec.hasPage)
    {
        d->matchType = BRK_MATCH_BANK_ADDR;
        d->page = spec.page;
        d->pageType = spec.pageType;
        d->slotOnly = spec.slotOnly;
        d->bankOffset = spec.pageOffset;
    }
    d->spacePage = spec.spacePage;
    d->nextSystemPage = spec.nextSystemPage;
    d->portMask = spec.portMask;
    d->nrDoors = spec.nrDoors;
    d->nrValue = spec.nrValue;
    d->nrMask = spec.nrMask;
    d->chip = spec.chip;
    d->chipUnit = spec.chipUnit;
    d->beamHc = spec.beamHc;
    d->hitMode = spec.hitMode;
    d->hitTarget = spec.hitMode == BRK_HIT_ALWAYS ? 0 : spec.hitTarget;
    d->note = spec.note;
    if (!spec.group.empty())
        d->group = spec.group;
    if (!spec.owner.empty())
        d->owner = spec.owner;
    d->shared = spec.shared;
    d->hidden = spec.hidden;
    // The per-hit record (PLAN #122 V4): a breakpoint that only counts keeps one unless asked for none
    const uint32_t hitLog = spec.hitLog == BreakpointSpec::kHitLogDefault
                                ? (spec.stop ? 0u : BreakpointHitLog::kDefaultCapacity)
                                : spec.hitLog;
    const uint8_t tapSink = spec.stop ? spec.tapSink : BRK_COUNT_TAP;
    if (tapSink != BRK_NO_TAP)
    {
        d->tapSink = tapSink;
        d->tapCookie = tapSink == BRK_COUNT_TAP ? 0 : spec.tapCookie;
        d->stopsDirectRun = spec.stopsDirectRun;
    }

    // The record exists before the breakpoint can fire: both made under one hold of the CPU
    std::optional<ChangeScope> logScope;
    if (tapSink == BRK_COUNT_TAP && hitLog != 0)
    {
        logScope.emplace(*this);
        size_t slot = 0;
        while (slot < _hitLogs.size() && _hitLogs[slot].log)
            ++slot;
        if (slot == _hitLogs.size())
            _hitLogs.emplace_back();
        _hitLogs[slot].log = std::make_unique<BreakpointHitLog>(hitLog, spec.hitLogKeep);
        _hitLogs[slot].descriptor = d;
        d->tapCookie = static_cast<uint32_t>(slot + 1);
        d->hitLogCapacity = hitLog;
        d->hitLogKeep = spec.hitLogKeep;
    }

    bool adopted = false;
    const uint16_t id = AddBreakpointAdopting(d, adopted);
    if (id == BRK_INVALID)
    {
        ReleaseHitLog(*d);
        delete d;
        error = "the breakpoint was not added";
        return BRK_INVALID;
    }
    if (!adopted)
    {
        // The same plain breakpoint existed: the note and group of the request go to it (a plain one keeps no record)
        ReleaseHitLog(*d);
        delete d;
        if (!spec.note.empty())
            SetBreakpointNote(id, spec.note);
        if (!spec.group.empty())
            SetBreakpointGroup(id, spec.group);
    }
    if (logScope)
        RefreshCountSink();
    return id;
}

bool BreakpointManager::ParseKeyboardInto(const std::string& key, const std::string& on, BreakpointSpec& spec,
                                          std::string& error)
{
    spec.type = BRK_KEYBOARD;
    if (key.empty() || key == "any")
        spec.address = BRK_KEY_ANY;
    else
    {
        const ZXKeysEnum code = DebugKeyboardManager::ResolveKeyName(key);
        if (code == ZXKEY_NONE)
        {
            error = "Unknown key '" + key + "' (space, enter, caps, symbol, a..z, 0..9; or any)";
            return false;
        }
        spec.address = static_cast<uint16_t>(code);
    }
    if (on.empty() || on == "press")
        spec.access = BRK_KEY_PRESS;
    else if (on == "release")
        spec.access = BRK_KEY_RELEASE;
    else if (on == "both")
        spec.access = BRK_KEY_PRESS | BRK_KEY_RELEASE;
    else
    {
        error = "on: press, release or both";
        return false;
    }
    return true;
}

bool BreakpointManager::ParseHitSpec(const std::string& text, BreakpointHitModeEnum& mode, uint32_t& target, std::string& error)
{
    if (text.empty() || text == "always")
    {
        mode = BRK_HIT_ALWAYS;
        target = 0;
        return true;
    }
    std::string number = text;
    mode = BRK_HIT_EQUAL;
    if (number.rfind(">=", 0) == 0)
    {
        mode = BRK_HIT_AT_LEAST;
        number = number.substr(2);
    }
    else if (number[0] == '%')
    {
        mode = BRK_HIT_MULTIPLE;
        number = number.substr(1);
    }
    else if (number.rfind("==", 0) == 0)
        number = number.substr(2);
    char* endPtr = nullptr;
    const unsigned long value = number.empty() ? 0 : std::strtoul(number.c_str(), &endPtr, 10);
    if (number.empty() || *endPtr != '\0' || value == 0 || value > 0xFFFFFFFFul)
    {
        error = "hits must be N (the Nth hit), >=N (from the Nth on) or %N (every Nth), N >= 1; got '" + text + "'";
        return false;
    }
    target = static_cast<uint32_t>(value);
    return true;
}

std::string BreakpointManager::HitSpecName(const BreakpointDescriptor& bp)
{
    switch (bp.hitMode)
    {
        case BRK_HIT_EQUAL: return std::to_string(bp.hitTarget);
        case BRK_HIT_AT_LEAST: return ">=" + std::to_string(bp.hitTarget);
        case BRK_HIT_MULTIPLE: return "%" + std::to_string(bp.hitTarget);
        default: return {};
    }
}

const char* BreakpointManager::HitModeName(BreakpointHitModeEnum mode)
{
    switch (mode)
    {
        case BRK_HIT_EQUAL: return "equal";
        case BRK_HIT_AT_LEAST: return "at_least";
        case BRK_HIT_MULTIPLE: return "multiple";
        default: return "always";
    }
}

bool BreakpointManager::ParseHitModeName(const std::string& text, BreakpointHitModeEnum& mode)
{
    if (text == "always") mode = BRK_HIT_ALWAYS;
    else if (text == "equal") mode = BRK_HIT_EQUAL;
    else if (text == "at_least") mode = BRK_HIT_AT_LEAST;
    else if (text == "multiple") mode = BRK_HIT_MULTIPLE;
    else return false;
    return true;
}

bool BreakpointManager::ApplyScriptOptions(BreakpointSpec& spec, const std::string& page, int32_t to, bool slotOnly,
                                           int32_t mask, const std::string& hits, std::string& error)
{
    if (!page.empty() && !ParsePageInto(page, spec, error))
        return false;
    if (to >= 0)
    {
        if (to > 0xFFFF)
        {
            error = "the range end must be 0..65535";
            return false;
        }
        spec.hasEnd = true;
        spec.addressEnd = static_cast<uint16_t>(to);
    }
    spec.slotOnly = slotOnly;
    if (mask >= 0)
    {
        if (mask > 0xFFFF)
        {
            error = "the mask must be 0..65535";
            return false;
        }
        spec.portMask = static_cast<uint16_t>(mask);
    }
    return ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error);
}

bool BreakpointManager::ApplyNextRegOptions(BreakpointSpec& spec, int32_t to, const std::string& doors, int32_t value,
                                            int32_t valueMask, const std::string& hits, std::string& error)
{
    if (to >= 0)
    {
        if (to > 0xFF)
        {
            error = "the register range end must be 0..255";
            return false;
        }
        spec.hasEnd = true;
        spec.addressEnd = static_cast<uint16_t>(to);
    }
    if (!ParseNextRegDoors(doors, spec.nrDoors, error))
        return false;
    if (value >= 0)
    {
        if (value > 0xFF)
        {
            error = "the value must be 0..255";
            return false;
        }
        spec.nrValue = static_cast<uint8_t>(value);
        spec.nrMask = 0xFF;
    }
    if (valueMask >= 0)
    {
        if (valueMask > 0xFF)
        {
            error = "the value mask must be 0..255";
            return false;
        }
        spec.nrMask = static_cast<uint8_t>(valueMask);
    }
    return ParseHitSpec(hits, spec.hitMode, spec.hitTarget, error);
}

bool BreakpointManager::ResetHitCount(uint16_t breakpointID)
{
    ChangeScope change(*this);
    auto it = _breakpointMapByID.find(breakpointID);
    if (it == _breakpointMapByID.end())
        return false;
    it->second->hitCount = 0;
    it->second->matchCount = 0;
    const BreakpointDescriptor* bp = it->second;
    if (bp->tapSink == BRK_COUNT_TAP && bp->tapCookie != 0 && bp->tapCookie <= _hitLogs.size() &&
        _hitLogs[bp->tapCookie - 1].log)
    {
        _hitLogs[bp->tapCookie - 1].log->Clear();
        RefreshCountSink();
    }
    return true;
}

void BreakpointManager::ResetAllHitCounts()
{
    ChangeScope change(*this);
    for (auto& [id, bp] : _breakpointMapByID)
        if (bp)
        {
            bp->hitCount = 0;
            bp->matchCount = 0;
        }
    for (HitLogSlot& slot : _hitLogs)
        if (slot.log)
            slot.log->Clear();
    RefreshCountSink();
}

/// The hits of a breakpoint its hit policy passed (stops, or for a tap the hits its sink is told), from its count
static uint64_t HitsPassingPolicy(const BreakpointDescriptor& bp)
{
    const uint64_t n = bp.hitCount;
    const uint64_t target = bp.hitTarget;
    switch (bp.hitMode)
    {
        case BRK_HIT_ALWAYS: return n;
        case BRK_HIT_EQUAL: return target != 0 && n >= target ? 1 : 0;
        case BRK_HIT_AT_LEAST: return target == 0 ? n : (n >= target ? n - target + 1 : 0);
        case BRK_HIT_MULTIPLE: return target != 0 ? n / target : 0;
    }
    return n;
}

BreakpointManager::HitLogInfo BreakpointManager::GetHitLog(uint16_t breakpointID, uint64_t from, uint32_t limit) const
{
    HitLogInfo info;
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto it = _breakpointMapByID.find(breakpointID);
    if (it == _breakpointMapByID.end() || !it->second)
        return info;
    const BreakpointDescriptor& bp = *it->second;
    info.found = true;
    info.countOnly = bp.tapSink == BRK_COUNT_TAP;
    info.hasCondition = bp.condition != nullptr;
    info.hitCount = bp.hitCount;
    info.matchCount = bp.condition ? bp.matchCount : bp.hitCount;
    // A removal needs the lock held here, so the record stays while it is read
    if (info.countOnly && bp.tapCookie != 0 && bp.tapCookie <= _hitLogs.size())
        if (const BreakpointHitLog* log = _hitLogs[bp.tapCookie - 1].log.get())
        {
            info.hasLog = true;
            info.view = log->Read(from, limit);
            // A full record of the first N no longer hears the hits: the ones the sink would have been told follow
            // from the count, as the condition gates the count and the policy (fixed when added) gates the sink
            if (info.view.keep == BreakpointHitLogKeep::First)
            {
                const uint64_t told = HitsPassingPolicy(bp);
                if (told > info.view.total)
                {
                    info.view.total = told;
                    info.view.dropped = told - info.view.stored;
                }
            }
        }
    return info;
}

const char* BreakpointManager::HitLogKeepName(BreakpointHitLogKeep keep)
{
    return keep == BreakpointHitLogKeep::Last ? "last" : "first";
}

bool BreakpointManager::ParseHitLogKeep(const std::string& text, BreakpointHitLogKeep& keep)
{
    if (text.empty() || text == "first")
        keep = BreakpointHitLogKeep::First;
    else if (text == "last")
        keep = BreakpointHitLogKeep::Last;
    else
        return false;
    return true;
}

const char* BreakpointManager::HitKindName(uint8_t kind)
{
    switch (static_cast<BreakpointTapKind>(kind))
    {
        case BRK_TAP_EXEC: return "exec";
        case BRK_TAP_READ: return "read";
        case BRK_TAP_WRITE: return "write";
        case BRK_TAP_PORT_IN: return "port_in";
        case BRK_TAP_PORT_OUT: return "port_out";
        case BRK_TAP_EVENT: return "event";
        case BRK_TAP_MACHINE_EVENT: return "machine_event";
        case BRK_TAP_CHIPREG: return "chipreg";
    }
    return "unknown";
}

void BreakpointManager::RecordCountHit(const BreakpointTapHit& hit)
{
    if (hit.cookie == 0 || hit.cookie > _hitLogs.size())
        return;
    const HitLogSlot& slot = _hitLogs[hit.cookie - 1];
    if (!slot.log || !slot.descriptor)
        return;
    if (!slot.log->Wants())
    {
        slot.log->Skip();   // the first N are kept: the rest are only counted
        return;
    }
    BreakpointHitRecord record{};
    record.hit = slot.descriptor->hitCount;
    record.address = hit.address;
    record.value = static_cast<int16_t>(hit.value >= 0 ? hit.value : -1);
    record.kind = static_cast<uint8_t>(hit.kind);
    record.cpuTime = -1;
    if (_target)
    {
        // Another CPU (the sound card's): its moment, in the ZX frame it runs in
        DebugTargetHitClock clock;
        if (_target->HitClock(hit.kind == BRK_TAP_EVENT, clock))
        {
            record.frame = clock.frame;
            record.t = clock.t;
            record.cpuTime = clock.cpuTime;
            record.pc = clock.pc;
        }
    }
    else if (_context)
    {
        record.frame = _context->emulatorState.frame_counter;
        if (const Z80* z80 = _context->pCore ? _context->pCore->GetZ80() : nullptr)
        {
            record.t = z80->t;
            record.pc = z80->m1_pc;
        }
    }
    if (hit.kind == BRK_TAP_EXEC)
        record.pc = hit.address;   // the instruction about to run
    slot.log->Add(record);
    // The first N kept: the record takes no more hits, the reader counts the rest from the breakpoint (GetHitLog).
    // The last record that took hits empties the slot: the walk calls nothing again until a reset or a new record
    if (!slot.log->Wants() && _countSinkWanting && --_countSinkWanting == 0)
        _tapSinks[BRK_COUNT_TAP] = nullptr;
}

void BreakpointManager::ReleaseHitLog(const BreakpointDescriptor& descriptor)
{
    if (descriptor.tapSink != BRK_COUNT_TAP || descriptor.tapCookie == 0 || descriptor.tapCookie > _hitLogs.size())
        return;
    HitLogSlot& slot = _hitLogs[descriptor.tapCookie - 1];
    if (slot.descriptor != &descriptor)
        return;
    slot.log.reset();
    slot.descriptor = nullptr;
    RefreshCountSink();
}

void BreakpointManager::RefreshCountSink()
{
    _countSinkWanting = 0;
    for (const HitLogSlot& slot : _hitLogs)
        if (slot.log && slot.log->Wants())
            ++_countSinkWanting;
    _tapSinks[BRK_COUNT_TAP] = _countSinkWanting ? &_countSink : nullptr;
}

/// The accesses a condition's trigger supplies (breakpointcondition.h) for a breakpoint watching `access`. A NextREG
/// breakpoint is a port access of its register (PORT / ADDR the register, VAL the value written), a chip register
/// breakpoint a port write; copper, beam and magic breakpoints supply no access
static uint8_t ConditionTriggerOf(BreakpointTypeEnum type, uint8_t access)
{
    uint8_t trigger = 0;
    if (type == BRK_NEXTREG)
        return static_cast<uint8_t>(((access & BRK_IO_IN) ? BRK_COND_PORT_IN : 0) |
                                    ((access & BRK_IO_OUT) ? BRK_COND_PORT_OUT : 0));
    if (type == BRK_CHIPREG)
        return BRK_COND_PORT_OUT;
    if (type == BRK_COPPER || type == BRK_BEAM || type == BRK_MAGIC)
        return BRK_COND_EXEC;
    if (type == BRK_MEMORY)
    {
        if (access & BRK_MEM_EXECUTE)
            trigger |= BRK_COND_EXEC;
        if (access & BRK_MEM_READ)
            trigger |= BRK_COND_READ;
        if (access & BRK_MEM_WRITE)
            trigger |= BRK_COND_WRITE;
    }
    else if (type == BRK_IO)
    {
        if (access & BRK_IO_IN)
            trigger |= BRK_COND_PORT_IN;
        if (access & BRK_IO_OUT)
            trigger |= BRK_COND_PORT_OUT;
    }
    return trigger;
}

BreakpointConditionPtr BreakpointManager::CompileCondition(BreakpointTypeEnum type, uint8_t access,
                                                           const std::string& text, BreakpointConditionDialect dialect,
                                                           std::string& error) const
{
    if (_target)
    {
        // Another CPU: its registers and memory, the machine's frame; no labels (they name the main CPU's
        // addresses). The dry run needs the CPU: without one now the text and the trigger are checked only
        BreakpointConditionContext dryRun;
        Z80Registers registers{};
        const bool cpu = _target->Registers(registers);
        dryRun.cpu = &registers;
        dryRun.target = _target;
        dryRun.state = _context ? &_context->emulatorState : nullptr;
        // Labels in the condition are the card CPU's own (its firmware symbols)
        const LabelManager* cardLabels =
            _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager(_target->Id()) : nullptr;
        BreakpointConditionPtr program =
            BreakpointConditionProgram::Compile(text, ConditionTriggerOf(type, access) | BRK_COND_TARGET, cardLabels,
                                                error, dialect, cpu ? &dryRun : nullptr);
        if (!program)
            error = "condition: " + error;
        return program;
    }
    const LabelManager* labels =
        _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
    // The dry run needs a machine: a manager without one (unit tests) checks the text and the trigger only
    BreakpointConditionContext dryRun;
    const bool machine = _context && _context->pCore && _context->pMemory;
    if (machine)
    {
        dryRun.cpu = _context->pCore->GetZ80();
        dryRun.memory = _context->pMemory;
        dryRun.state = &_context->emulatorState;
        dryRun.machine = _context->pConditionMachine;
    }
    BreakpointConditionPtr program = BreakpointConditionProgram::Compile(text, ConditionTriggerOf(type, access), labels,
                                                                         error, dialect, machine ? &dryRun : nullptr);
    if (!program)
        error = "condition: " + error;
    return program;
}

bool BreakpointManager::SetBreakpointCondition(uint16_t breakpointID, const std::string& text, std::string& error,
                                               BreakpointConditionDialect dialect)
{
    BreakpointConditionPtr condition;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        auto it = _breakpointMapByID.find(breakpointID);
        if (it == _breakpointMapByID.end())
        {
            error = "no breakpoint " + std::to_string(breakpointID);
            return false;
        }
        const BreakpointDescriptor& bp = *it->second;
        if (!text.empty())
        {
            if (!TakesCondition(bp.type) || bp.spacePage != 0xFFFF)
            {
                error = kConditionTypes;
                return false;
            }
            condition = CompileCondition(bp.type, bp.type == BRK_MEMORY ? bp.memoryType : bp.ioType, text, dialect, error);
            if (!condition)
                return false;
        }
    }
    ChangeScope change(*this);
    auto it = _breakpointMapByID.find(breakpointID);
    if (it == _breakpointMapByID.end())
    {
        error = "no breakpoint " + std::to_string(breakpointID);
        return false;
    }
    BreakpointDescriptor* bp = it->second;
    // A conditional breakpoint is never the plain one an equal request adopts: out of the key maps
    if (condition)
    {
        if (bp->type == BRK_MEMORY)
        {
            auto key = _breakpointMapByAddress.find(bp->keyAddress);
            if (key != _breakpointMapByAddress.end() && key->second == bp)
                _breakpointMapByAddress.erase(key);
            bp->keyAddress = 0xFFFF'FFFF;
        }
        else if (bp->type == BRK_IO)
        {
            auto key = _breakpointMapByPort.find(bp->z80address);
            if (key != _breakpointMapByPort.end() && key->second == bp)
                _breakpointMapByPort.erase(key);
        }
    }
    // The matches so far were all hits: a new condition counts on from there
    if (condition && !bp->condition)
        bp->matchCount = bp->hitCount;
    bp->condition = condition;
    bp->conditionFailed = 0;
    bp->conditionError[0] = '\0';
    NotifyBreakpointsChanged();
    return true;
}

/// @brief Removes a breakpoint using its descriptor
///
/// @param descriptor Pointer to the breakpoint descriptor to remove
/// @return bool True if the breakpoint was found and removed, false otherwise
///
/// @note This method is currently not implemented and will throw an exception
/// @throws std::logic_error Always throws as this method is not implemented
bool BreakpointManager::RemoveBreakpoint(BreakpointDescriptor* descriptor)
{
    (void)descriptor;

    bool result = false;

    throw std::logic_error("BreakpointManager::RemoveBreakpoint(BreakpointDescriptor* descriptor) - Not implemented");

    return result;
}

/// @brief Removes a breakpoint by its unique ID
///
/// @param breakpointID The ID of the breakpoint to remove
/// @return bool True if the breakpoint was found and removed, false otherwise
///
/// This method removes the breakpoint from all internal storage maps and
/// frees the associated descriptor memory.
bool BreakpointManager::RemoveBreakpointByID(uint16_t breakpointID)
{
    ChangeScope change(*this);
    auto it = _breakpointMapByID.find(breakpointID);
    if (it == _breakpointMapByID.end())
        return false;

    BreakpointDescriptor* breakpoint = it->second;

    // Remove from the key maps (only plain breakpoints are in them)
    switch (breakpoint->type)
    {
        case BRK_MEMORY:
        {
            auto key = _breakpointMapByAddress.find(breakpoint->keyAddress);
            if (key != _breakpointMapByAddress.end() && key->second == breakpoint)
                _breakpointMapByAddress.erase(key);
            break;
        }
        case BRK_IO:
        {
            auto key = _breakpointMapByPort.find(breakpoint->z80address);
            if (key != _breakpointMapByPort.end() && key->second == breakpoint)
                _breakpointMapByPort.erase(key);
            break;
        }
        default:
            break;
    }

    // Remove from the ID map; the descriptor goes after the repaint (the hot path's tables point at it)
    _breakpointMapByID.erase(it);

    // Update the next ID to be one more than the current maximum ID
    if (_breakpointMapByID.empty())
    {
        _breakpointIDSeq = 1;
    }
    else
    {
        // Since the map is ordered by key, the last element has the highest ID
        _breakpointIDSeq = _breakpointMapByID.rbegin()->first + 1;
    }

    RebuildFilters();
    ReleaseHitLog(*breakpoint);
    delete breakpoint;

    return true;
}

size_t BreakpointManager::GetBreakpointsCount() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return _breakpointMapByID.size();
}

BreakpointSnapshot BreakpointManager::GetBreakpointById(uint16_t breakpointID) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto it = _breakpointMapByID.find(breakpointID);
    if (it == _breakpointMapByID.end() || !it->second)
        return nullptr;
    return std::make_shared<const BreakpointDescriptor>(*it->second);
}

BreakpointManager::BreakpointStatusInfo BreakpointManager::GetLastTriggeredBreakpointInfo() const
{
    BreakpointStatusInfo info;
    std::lock_guard<std::recursive_mutex> lock(_mutex);

    const uint16_t lastId = GetLastTriggeredBreakpointID();
    if (lastId == BRK_INVALID)
    {
        return info;  // Returns default with valid=false
    }

    auto it = _breakpointMapByID.find(lastId);
    if (it == _breakpointMapByID.end())
    {
        return info;  // Breakpoint was removed after triggering
    }

    BreakpointDescriptor* bp = it->second;

    info.valid = true;
    info.id = lastId;
    info.address = bp->z80address;
    info.active = bp->active;
    info.note = bp->note;
    info.group = bp->group;
    info.page = PageSpecName(*bp);
    info.hitCount = bp->hitCount;
    info.matchCount = bp->condition ? bp->matchCount : bp->hitCount;
    if (bp->condition)
        info.condition = bp->condition->Canonical();
    info.conditionError = bp->conditionError;
    if (bp->spacePage != 0xFFFF)
    {
        info.pageKind = "vram";
        info.pageNumber = static_cast<uint8_t>(bp->spacePage - ttd::kVramPageBase);
    }
    else if (bp->matchType == BRK_MATCH_BANK_ADDR)
    {
        info.pageKind = PageKindName(bp->pageType);
        info.pageNumber = bp->page;
    }

    // Breakpoint type
    switch (bp->type)
    {
        case BRK_MEMORY:
            info.type = "memory";
            break;
        case BRK_IO:
            info.type = "port";
            break;
        case BRK_KEYBOARD:
            info.type = "keyboard";
            break;
        case BRK_NEXTREG:
            info.type = "nextreg";
            break;
        case BRK_BEAM:
            info.type = "beam";
            break;
        case BRK_COPPER:
            info.type = "copper";
            break;
        case BRK_MAGIC:
            info.type = "magic";
            break;
        case BRK_EVENT:
            info.type = "event";
            break;
        case BRK_CHIPREG:
            info.type = "chipreg";
            break;
        default:
            info.type = "unknown";
            break;
    }

    // Access type (for memory: execution/read/write, for port: in/out)
    std::string accessStr;
    if (bp->type == BRK_MEMORY)
    {
        if (bp->memoryType & BRK_MEM_EXECUTE)
            accessStr += "execute,";
        if (bp->memoryType & BRK_MEM_READ)
            accessStr += "read,";
        if (bp->memoryType & BRK_MEM_WRITE)
            accessStr += "write,";
    }
    else if (bp->type == BRK_IO)
    {
        if (bp->ioType & BRK_IO_IN)
            accessStr += "in,";
        if (bp->ioType & BRK_IO_OUT)
            accessStr += "out,";
    }
    else if (bp->type == BRK_NEXTREG)
    {
        if (bp->ioType & BRK_IO_IN)
            accessStr += "read,";
        if (bp->ioType & BRK_IO_OUT)
            accessStr += "write,";
    }
    else if (bp->type == BRK_KEYBOARD)
    {
        if (bp->keyType & BRK_KEY_PRESS)
            accessStr += "press,";
        if (bp->keyType & BRK_KEY_RELEASE)
            accessStr += "release,";
    }
    // Trim trailing comma
    if (!accessStr.empty() && accessStr.back() == ',')
        accessStr.pop_back();
    info.access = accessStr;

    return info;
}

/// endregion </Management methods>

/// region <Management assistance methods>

/// @brief Adds an execution breakpoint at the specified Z80 address
///
/// @param z80address The 16-bit Z80 memory address where the breakpoint should be set
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that triggers when the Z80 executes the instruction
/// at the specified memory address.
uint16_t BreakpointManager::AddExecutionBreakpoint(uint16_t z80address, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_EXECUTE;
    breakpoint->z80address = z80address;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds a memory read breakpoint at the specified Z80 address
///
/// @param z80address The 16-bit Z80 memory address to monitor for read operations
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that triggers when the Z80 reads from the specified
/// memory address.
uint16_t BreakpointManager::AddMemReadBreakpoint(uint16_t z80address, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_READ;
    breakpoint->z80address = z80address;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds a memory write breakpoint at the specified Z80 address
///
/// @param z80address The 16-bit Z80 memory address to monitor for write operations
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that triggers when the Z80 writes to the specified
/// memory address.
uint16_t BreakpointManager::AddMemWriteBreakpoint(uint16_t z80address, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = BRK_MEM_WRITE;
    breakpoint->z80address = z80address;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds an input port breakpoint for the specified Z80 I/O port
///
/// @param port The 16-bit Z80 I/O port address to monitor for input operations
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that triggers when the Z80 performs an IN instruction
/// on the specified I/O port.
uint16_t BreakpointManager::AddPortInBreakpoint(uint16_t port, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = BRK_IO_IN;
    breakpoint->z80address = port;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds an output port breakpoint for the specified Z80 I/O port
///
/// @param port The 16-bit Z80 I/O port address to monitor for output operations
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that triggers when the Z80 performs an OUT instruction
/// on the specified I/O port.
uint16_t BreakpointManager::AddPortOutBreakpoint(uint16_t port, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = BRK_IO_OUT;
    breakpoint->z80address = port;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

// Combined breakpoint types

/// @brief Adds a memory breakpoint with combined access types
///
/// @param z80address The 16-bit Z80 memory address for the breakpoint
/// @param memoryType Bitmask of BRK_MEM_* flags specifying the access types to break on
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a memory breakpoint that can trigger on multiple access types (read/write/execute).
/// The memoryType parameter should be a bitwise OR of the desired BRK_MEM_* flags.
uint16_t BreakpointManager::AddCombinedMemoryBreakpoint(uint16_t z80address, uint8_t memoryType,
                                                        const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->memoryType = memoryType;
    breakpoint->z80address = z80address;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds an I/O port breakpoint with combined access types
///
/// @param port The 16-bit Z80 I/O port address for the breakpoint
/// @param ioType Bitmask of BRK_IO_* flags specifying the I/O operations to break on
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates an I/O port breakpoint that can trigger on input, output, or both operations.
/// The ioType parameter should be a bitwise OR of the desired BRK_IO_* flags.
uint16_t BreakpointManager::AddCombinedPortBreakpoint(uint16_t port, uint8_t ioType, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_IO;
    breakpoint->ioType = ioType;
    breakpoint->z80address = port;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

// Page-specific breakpoints (for ROM/RAM/Cache page matching)

/// @brief Adds an execution breakpoint at the specified address in a specific memory page
///
/// @param z80address The 16-bit Z80 memory address where the breakpoint should be set
/// @param page The memory page number (ROM 0-63, RAM 0-255, Cache 0-1)
/// @param pageType The memory type (BANK_ROM, BANK_RAM, or BANK_CACHE)
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
///
/// Creates a breakpoint that only triggers when the Z80 executes the instruction
/// at the specified memory address AND the specified page of the specified type is currently mapped.
uint16_t BreakpointManager::AddExecutionBreakpointInPage(uint16_t z80address, uint8_t page, MemoryBankModeEnum pageType,
                                                         const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->matchType = BreakpointAddressMatchEnum::BRK_MATCH_BANK_ADDR;
    breakpoint->memoryType = BRK_MEM_EXECUTE;
    breakpoint->z80address = z80address;
    breakpoint->page = page;
    breakpoint->pageType = pageType;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds a memory read breakpoint at the specified address in a specific memory page
///
/// @param z80address The 16-bit Z80 memory address to monitor for read operations
/// @param page The memory page number (ROM 0-63, RAM 0-255, Cache 0-1)
/// @param pageType The memory type (BANK_ROM, BANK_RAM, or BANK_CACHE)
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
uint16_t BreakpointManager::AddMemReadBreakpointInPage(uint16_t z80address, uint8_t page, MemoryBankModeEnum pageType,
                                                       const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->matchType = BreakpointAddressMatchEnum::BRK_MATCH_BANK_ADDR;
    breakpoint->memoryType = BRK_MEM_READ;
    breakpoint->z80address = z80address;
    breakpoint->page = page;
    breakpoint->pageType = pageType;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds a memory write breakpoint at the specified address in a specific memory page
///
/// @param z80address The 16-bit Z80 memory address to monitor for write operations
/// @param page The memory page number (ROM 0-63, RAM 0-255, Cache 0-1)
/// @param pageType The memory type (BANK_ROM, BANK_RAM, or BANK_CACHE)
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
uint16_t BreakpointManager::AddMemWriteBreakpointInPage(uint16_t z80address, uint8_t page, MemoryBankModeEnum pageType,
                                                        const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->matchType = BreakpointAddressMatchEnum::BRK_MATCH_BANK_ADDR;
    breakpoint->memoryType = BRK_MEM_WRITE;
    breakpoint->z80address = z80address;
    breakpoint->page = page;
    breakpoint->pageType = pageType;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

/// @brief Adds a combined memory breakpoint at the specified address in a specific memory page
///
/// @param z80address The 16-bit Z80 memory address for the breakpoint
/// @param memoryType Bitmask of BRK_MEM_* flags specifying the access types to break on
/// @param page The memory page number (ROM 0-63, RAM 0-255, Cache 0-1)
/// @param pageType The memory type (BANK_ROM, BANK_RAM, or BANK_CACHE)
/// @return uint16_t The ID of the newly created breakpoint, or BRK_INVALID on failure
uint16_t BreakpointManager::AddCombinedMemoryBreakpointInPage(uint16_t z80address, uint8_t memoryType, uint8_t page,
                                                              MemoryBankModeEnum pageType, const std::string& owner)
{
    uint16_t result = BRK_INVALID;

    BreakpointDescriptor* breakpoint = new BreakpointDescriptor();
    breakpoint->type = BreakpointTypeEnum::BRK_MEMORY;
    breakpoint->matchType = BreakpointAddressMatchEnum::BRK_MATCH_BANK_ADDR;
    breakpoint->memoryType = memoryType;
    breakpoint->z80address = z80address;
    breakpoint->page = page;
    breakpoint->pageType = pageType;
    breakpoint->owner = owner;

    result = AddBreakpoint(breakpoint);

    return result;
}

bool BreakpointManager::ParsePageSpec(const std::string& text, uint8_t& page, MemoryBankModeEnum& pageType,
                                      std::string& error)
{
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string kind;
    for (const char* name : {"cache", "ram", "rom"})
        if (lower.rfind(name, 0) == 0)
            kind = name;
    if (kind.empty())
    {
        error = "page must be ramN, romN or cacheN (e.g. ram5), got '" + text + "'";
        return false;
    }
    std::string number = lower.substr(kind.size());
    int base = 10;
    if (number.rfind("0x", 0) == 0)
        number = number.substr(2), base = 16;
    else if (!number.empty() && (number[0] == '#' || number[0] == '$'))
        number = number.substr(1), base = 16;
    char* end = nullptr;
    const unsigned long value = number.empty() ? 256 : std::strtoul(number.c_str(), &end, base);
    if (number.empty() || *end != '\0' || value > 0xFF)
    {
        error = "page number must be 0..255, got '" + text + "'";
        return false;
    }
    page = static_cast<uint8_t>(value);
    pageType = kind == "ram" ? BANK_RAM : (kind == "rom" ? BANK_ROM : BANK_CACHE);
    return true;
}

bool BreakpointManager::ParsePageInto(const std::string& text, BreakpointSpec& spec, std::string& error)
{
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.rfind("bank8k", 0) == 0)
    {
        // An 8K RAM bank: bank8kN, N decimal, 0x / # / $ hex
        std::string number = lower.substr(6);
        int base = 10;
        if (number.rfind("0x", 0) == 0)
            number = number.substr(2), base = 16;
        else if (!number.empty() && (number[0] == '#' || number[0] == '$'))
            number = number.substr(1), base = 16;
        char* end = nullptr;
        const unsigned long value = number.empty() ? 512 : std::strtoul(number.c_str(), &end, base);
        if (number.empty() || *end != '\0' || value > 0x1FF)
        {
            error = "an 8K bank is bank8k0..bank8k511 (half of a 16K RAM page), got '" + text + "'";
            return false;
        }
        spec.page = static_cast<uint8_t>(value >> 1);
        spec.pageType = BANK_RAM;
        spec.bank8k = static_cast<uint16_t>(value);
        spec.hasPage = true;
        return true;
    }
    // The ZX Next's system area (nextmemory.h): the DivMMC ROM the first 8K of ROM page 4, its RAM bank b half
    // b & 1 of ROM page 8 + b / 2, the Multiface's ROM and RAM the two halves of ROM page 5
    auto system = [&](uint8_t page, uint16_t half) {
        spec.page = page;
        spec.pageType = BANK_ROM;
        spec.bank8k = half;
        spec.hasPage = true;
        spec.nextSystemPage = true;
        return true;
    };
    if (lower == "divmmcrom")
        return system(4, 0);
    if (lower == "mfrom" || lower == "mfram")
        return system(5, lower == "mfram" ? 1 : 0);
    if (lower.rfind("divmmc", 0) == 0)
    {
        const std::string number = lower.substr(6);
        char* end = nullptr;
        const unsigned long value = number.empty() ? 99 : std::strtoul(number.c_str(), &end, 10);
        if (number.empty() || *end != '\0' || value > 15)
        {
            error = "a DivMMC page is divmmcrom or its RAM banks divmmc0..divmmc15 (8 KB each), got '" + text + "'";
            return false;
        }
        return system(static_cast<uint8_t>(8 + value / 2), static_cast<uint16_t>(value & 1));
    }
    if (lower.rfind("vram", 0) == 0)
    {
        const std::string number = lower.substr(4);
        char* end = nullptr;
        const unsigned long value = number.empty() ? 99 : std::strtoul(number.c_str(), &end, 10);
        if (number.empty() || *end != '\0' || value >= ttd::kSpacePages)
        {
            error = "a video RAM page is vram0..vram15 (16 KB each), got '" + text + "'";
            return false;
        }
        spec.spacePage = static_cast<uint16_t>(ttd::kVramPageBase + value);
        return true;
    }
    if (!ParsePageSpec(text, spec.page, spec.pageType, error))
    {
        error += " (or bank8kN, an 8K RAM bank; vram0..vram15, the Sprinter's video RAM; divmmcrom, divmmc0..15, mfrom, "
                 "mfram, the ZX Next's DivMMC and Multiface)";
        return false;
    }
    spec.hasPage = true;
    return true;
}

bool BreakpointManager::ParseNextRegDoors(const std::string& text, uint8_t& doors, std::string& error)
{
    doors = BRK_NR_DOOR_ALL;
    std::string token;
    uint8_t mask = 0;
    bool any = false;
    auto flush = [&]() -> bool {
        if (token.empty())
            return true;
        std::string lower;
        for (char c : token)
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        token.clear();
        any = true;
        if (lower == "all")
            mask |= BRK_NR_DOOR_ALL;
        else if (lower == "nextreg")
            mask |= BRK_NR_DOOR_NEXTREG;
        else if (lower == "port")
            mask |= BRK_NR_DOOR_PORT;
        else if (lower == "copper")
            mask |= BRK_NR_DOOR_COPPER;
        else
        {
            error = "door '" + lower + "': nextreg, port, copper or all";
            return false;
        }
        return true;
    };
    for (char c : text)
    {
        if (c == ',' || c == '+' || c == ' ')
        {
            if (!flush())
                return false;
        }
        else
            token += c;
    }
    if (!flush())
        return false;
    doors = any ? mask : BRK_NR_DOOR_ALL;
    return true;
}

std::string BreakpointManager::NextRegDoorsName(uint8_t doors)
{
    std::string out;
    auto add = [&](uint8_t bit, const char* name) {
        if (doors & bit)
            out += (out.empty() ? "" : ",") + std::string(name);
    };
    add(BRK_NR_DOOR_NEXTREG, "nextreg");
    add(BRK_NR_DOOR_PORT, "port");
    add(BRK_NR_DOOR_COPPER, "copper");
    return out;
}

const char* BreakpointManager::PageKindName(MemoryBankModeEnum pageType)
{
    return pageType == BANK_ROM ? "rom" : (pageType == BANK_CACHE ? "cache" : "ram");
}

std::string BreakpointManager::PageSpecName(const BreakpointDescriptor& breakpoint)
{
    if (breakpoint.spacePage != 0xFFFF)
        return "vram" + std::to_string(breakpoint.spacePage - ttd::kVramPageBase);
    if (breakpoint.matchType != BRK_MATCH_BANK_ADDR)
        return {};
    if (breakpoint.nextSystemPage)
    {
        const unsigned half = breakpoint.PageOffset() >> 13;
        if (breakpoint.page == 4)
            return "divmmcrom";
        if (breakpoint.page == 5)
            return half ? "mfram" : "mfrom";
        return "divmmc" + std::to_string((breakpoint.page - 8) * 2 + half);
    }
    return std::string(PageKindName(breakpoint.pageType)) + std::to_string(breakpoint.page);
}

bool BreakpointManager::HasPage(uint8_t page, MemoryBankModeEnum pageType) const
{
    if (_target)
        return page < _target->PageCount(pageType);
    switch (pageType)
    {
        case BANK_RAM:
        {
            const uint32_t ramKb = _context ? _context->config.ramsize : 0;
            const uint32_t pages = ramKb ? ramKb / 16 : MAX_RAM_PAGES;
            return page < pages;
        }
        case BANK_ROM:
            return page < MAX_ROM_PAGES;
        case BANK_CACHE:
            return page < MAX_CACHE_PAGES;
        default:
            return false;
    }
}

uint16_t BreakpointManager::AddMemoryBreakpointInPageSpec(uint16_t z80address, uint8_t memoryType,
                                                         const std::string& pageSpec, std::string& error)
{
    if (pageSpec.empty())
        return AddCombinedMemoryBreakpoint(z80address, memoryType);
    uint8_t page = 0;
    MemoryBankModeEnum pageType = BANK_RAM;
    if (!ParsePageSpec(pageSpec, page, pageType, error))
        return BRK_INVALID;
    if (!HasPage(page, pageType))
    {
        error = "this machine has no page " + pageSpec;
        return BRK_INVALID;
    }
    return AddCombinedMemoryBreakpointInPage(z80address, memoryType, page, pageType);
}

// Breakpoint listing

// Copies of all breakpoints, by id (the descriptors themselves stay the manager's)
BreakpointListByID BreakpointManager::GetAllBreakpoints() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    BreakpointListByID result;
    for (const auto& [id, descriptor] : _breakpointMapByID)
        if (descriptor)
            result.emplace(id, std::make_shared<const BreakpointDescriptor>(*descriptor));
    return result;
}

/// @brief Formats information about a specific breakpoint as a human-readable string
///
/// @param breakpointID The ID of the breakpoint to format
/// @return std::string A formatted string containing breakpoint details
///
/// The output format is designed to be displayed in a fixed-width console and includes:
/// - Breakpoint ID
/// - Type (Memory/Port/Keyboard)
/// - Address/Port
/// - Access type (R/W/X for memory, I/O for ports)
/// - Status (Active/Inactive)
/// - Optional note
std::string BreakpointManager::FormatBreakpointInfo(uint16_t breakpointID) const
{
    std::ostringstream oss;
    std::lock_guard<std::recursive_mutex> lock(_mutex);

    if (_breakpointMapByID.find(breakpointID) != _breakpointMapByID.end())
    {
        const BreakpointDescriptor* bp = _breakpointMapByID.at(breakpointID);

        // Format ID - align right with width 4
        oss << std::setw(4) << std::right << breakpointID << " ";

        // Format type - fixed width 10 characters
        std::string typeStr;
        switch (bp->type)
        {
            case BRK_MEMORY:
                typeStr = "Memory";
                break;
            case BRK_IO:
                typeStr = "Port";
                break;
            case BRK_KEYBOARD:
                typeStr = "Keyboard";
                break;
            case BRK_NEXTREG:
                typeStr = "NextREG";
                break;
            case BRK_BEAM:
                typeStr = "Beam";
                break;
            case BRK_COPPER:
                typeStr = "Copper";
                break;
            case BRK_MAGIC:
                typeStr = "Magic";
                break;
            case BRK_EVENT:
                typeStr = "Event";
                break;
            case BRK_CHIPREG:
                typeStr = "ChipReg";
                break;
            default:
                typeStr = "Unknown";
                break;
        }
        oss << std::setw(10) << std::left << typeStr << " ";

        // Format address - fixed width 8 characters
        if (bp->type == BRK_BEAM)
            oss << std::setw(8) << std::left << ("L" + std::to_string(bp->z80address));
        else if (bp->type == BRK_COPPER)
            oss << std::setw(8) << std::left << ("#" + std::to_string(bp->z80address));
        else if (bp->type == BRK_MAGIC)
            oss << std::setw(8) << std::left << (bp->z80address == BRK_MAGIC_ED_FF ? "ED FF" : "DD 01");
        else if (bp->type == BRK_EVENT)
            oss << std::setw(8) << std::left << GSCardEventName(static_cast<GSCardEvent>(bp->z80address));
        else if (bp->type == BRK_CHIPREG)
            oss << std::setw(8) << std::left
                << (std::string(SoundChipKindName(static_cast<SoundChipKind>(bp->chip))) + " " +
                    StringHelper::Format("#%X", bp->z80address));
        else if (bp->type == BRK_KEYBOARD)
            oss << std::setw(8) << std::left
                << (bp->z80address == BRK_KEY_ANY ? std::string("any key")
                                                  : DebugKeyboardManager::GetKeyDisplayName(static_cast<ZXKeysEnum>(bp->z80address)));
        else if (bp->type == BRK_NEXTREG)
        {
            oss << "NR 0x" << std::hex << std::uppercase << std::right << std::setw(2) << std::setfill('0') << (bp->z80address & 0xFF)
                << std::setfill(' ') << std::dec << "  ";  // 8 characters like the others
        }
        else if (bp->type == BRK_MEMORY || bp->type == BRK_IO)
        {
            // std::right: the type column left std::left set, which padded #38 as "3800"
            oss << "0x" << std::hex << std::uppercase << std::right << std::setw(4) << std::setfill('0') << bp->z80address
                << std::setfill(' ') << std::dec;
            // Ensure exact 8 characters width
            oss << std::string(8 - 6, ' ');  // 6 = "0x" + 4 hex digits
        }
        else
        {
            oss << std::setw(8) << std::left << "N/A";
        }

        // Format access type - exactly matching header width
        std::string access;
        if (bp->type == BRK_MEMORY)
        {
            if (bp->memoryType & BRK_MEM_READ)
                access += "R";
            if (bp->memoryType & BRK_MEM_WRITE)
                access += "W";
            if (bp->memoryType & BRK_MEM_EXECUTE)
                access += "X";
        }
        else if (bp->type == BRK_IO)
        {
            if (bp->ioType & BRK_IO_IN)
                access += "I";
            if (bp->ioType & BRK_IO_OUT)
                access += "O";
        }
        else if (bp->type == BRK_NEXTREG)
        {
            if (bp->ioType & BRK_IO_IN)
                access += "R";
            if (bp->ioType & BRK_IO_OUT)
                access += "W";
        }
        else if (bp->type == BRK_KEYBOARD)
        {
            if (bp->keyType & BRK_KEY_PRESS)
                access += "P";
            if (bp->keyType & BRK_KEY_RELEASE)
                access += "U";
        }
        // Exactly 5 characters for "Access" column
        oss << " " << std::setw(5) << std::left << access;

        // Format status - exactly matching header width
        oss << " " << std::setw(8) << std::left << (bp->active ? "Active" : "Inactive");

        // The rest of what the breakpoint is: range end, page (physical, or one slot), mask, hit policy
        oss << std::right;  // the columns above left std::left set: a zero-padded number would pad on the right
        if (bp->isRange)
            oss << " to 0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << bp->z80addressEnd
                << std::setfill(' ') << std::dec;
        if (bp->matchType == BRK_MATCH_BANK_ADDR || bp->spacePage != 0xFFFF)
            oss << " in " << PageSpecName(*bp) << (bp->slotOnly ? " (this slot only)" : "");
        if (bp->type == BRK_IO && bp->portMask != 0xFFFF)
            oss << " mask 0x" << std::hex << std::uppercase << std::setw(4) << std::setfill('0') << bp->portMask
                << std::setfill(' ') << std::dec;
        if (bp->type == BRK_BEAM)
            oss << " hc " << std::dec << bp->beamHc;
        if (bp->type == BRK_NEXTREG)
        {
            if (bp->nrDoors != BRK_NR_DOOR_ALL)
                oss << " via " << NextRegDoorsName(bp->nrDoors);
            if (bp->nrMask)
                oss << " value 0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
                    << static_cast<unsigned>(bp->nrValue & bp->nrMask) << " mask 0x" << std::setw(2)
                    << static_cast<unsigned>(bp->nrMask) << std::setfill(' ') << std::dec;
        }
        if (bp->condition)
            oss << " if " << bp->condition->Canonical();
        if (bp->conditionFailed)
            oss << " [condition failed: " << bp->conditionError << "]";
        if (bp->hitMode != BRK_HIT_ALWAYS)
            oss << " hits " << HitSpecName(*bp);
        if (bp->tapSink == BRK_COUNT_TAP)
        {
            oss << " count only";
            if (bp->hitLogCapacity)
                oss << ", log " << HitLogKeepName(bp->hitLogKeep) << " " << std::dec << bp->hitLogCapacity;
        }
        if (bp->hitCount)
            oss << " (hit " << std::dec << bp->hitCount << "x)";
        if (bp->condition && bp->matchCount != bp->hitCount)
            oss << " (matched " << std::dec << bp->matchCount << "x)";

        // Format note if available
        if (!bp->note.empty())
        {
            oss << " - " << bp->note;
        }
    }
    else
    {
        oss << "Breakpoint #" << breakpointID << " not found";
    }

    return oss.str();
}

/// @brief Generates a formatted string listing all breakpoints
///
/// @param newline The line ending sequence to use (e.g., "\n" or "\r\n")
/// @return std::string A formatted string containing information about all breakpoints
///
/// The output includes a header row followed by one row per breakpoint.
/// If no breakpoints are set, returns a message indicating this.
std::string BreakpointManager::GetBreakpointListAsString(const std::string& newline) const
{
    std::ostringstream oss;
    std::lock_guard<std::recursive_mutex> lock(_mutex);

    if (_breakpointMapByID.empty())
    {
        oss << "No breakpoints set" << newline;
        return oss.str();
    }

    // Header
    oss << "ID   Type       Address  Access Status   Note" << newline;
    oss << "---- ---------- -------- ----- -------- ---------------" << newline;

    // List all breakpoints
    for (const auto& pair : _breakpointMapByID)
    {
        oss << FormatBreakpointInfo(pair.first) << newline;
    }

    return oss.str();
}

// Breakpoint activation/deactivation

/// @brief Activates a breakpoint by its ID
///
/// @param breakpointID The ID of the breakpoint to activate
/// @return bool True if the breakpoint was found and activated, false otherwise
///
/// An active breakpoint will trigger when its conditions are met during emulation.
bool BreakpointManager::ActivateBreakpoint(uint16_t breakpointID)
{
    ChangeScope change(*this);
    if (_breakpointMapByID.find(breakpointID) != _breakpointMapByID.end())
    {
        BreakpointDescriptor* bp = _breakpointMapByID[breakpointID];
        bp->active = true;
        bp->conditionFailed = 0;  // enabled again: the condition gets another try
        bp->conditionError[0] = '\0';
        RebuildFilters();
        return true;
    }
    return false;
}

/// @brief Deactivates a breakpoint by its ID
///
/// @param breakpointID The ID of the breakpoint to deactivate
/// @return bool True if the breakpoint was found and deactivated, false otherwise
///
/// A deactivated breakpoint will not trigger when its conditions are met during emulation.
bool BreakpointManager::DeactivateBreakpoint(uint16_t breakpointID)
{
    ChangeScope change(*this);
    if (_breakpointMapByID.find(breakpointID) != _breakpointMapByID.end())
    {
        BreakpointDescriptor* bp = _breakpointMapByID[breakpointID];
        bp->active = false;
        RebuildFilters();
        return true;
    }
    return false;
}

/// @brief Activates all breakpoints in the manager
///
/// This method enables all breakpoints regardless of their type or previous state.
/// After this call, all breakpoints will trigger when their conditions are met.
void BreakpointManager::ActivateAllBreakpoints()
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        pair.second->active = true;
    }
    RebuildFilters();
}

/// @brief Deactivates all breakpoints in the manager
///
/// This method disables all breakpoints regardless of their type or previous state.
/// After this call, no breakpoints will trigger until they are explicitly activated.
void BreakpointManager::DeactivateAllBreakpoints()
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        pair.second->active = false;
    }
    RebuildFilters();
}

/// @brief Activates all breakpoints of a specific type
///
/// @param type The type of breakpoints to activate (BRK_MEMORY, BRK_IO, etc.)
///
/// This method enables all breakpoints that match the specified type.
/// Other breakpoints remain in their current state.
void BreakpointManager::ActivateBreakpointsByType(BreakpointTypeEnum type)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == type)
        {
            pair.second->active = true;
        }
    }
    RebuildFilters();
}

/// @brief Deactivates all breakpoints of a specific type
///
/// @param type The type of breakpoints to deactivate (BRK_MEMORY, BRK_IO, etc.)
///
/// This method disables all breakpoints that match the specified type.
/// Other breakpoints remain in their current state.
void BreakpointManager::DeactivateBreakpointsByType(BreakpointTypeEnum type)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == type)
        {
            pair.second->active = false;
        }
    }
    RebuildFilters();
}

/// @brief Activates memory breakpoints matching specific access types
///
/// @param memoryType Bitmask of BRK_MEM_* flags specifying which memory access types to activate
///
/// This method enables all memory breakpoints that have any of the specified
/// access types (read, write, execute) set in the memoryType bitmask.
void BreakpointManager::ActivateMemoryBreakpointsByType(uint8_t memoryType)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_MEMORY && (pair.second->memoryType & memoryType))
        {
            pair.second->active = true;
        }
    }
    RebuildFilters();
}

/// @brief Deactivates memory breakpoints matching specific access types
///
/// @param memoryType Bitmask of BRK_MEM_* flags specifying which memory access types to deactivate
///
/// This method disables all memory breakpoints that have any of the specified
/// access types (read, write, execute) set in the memoryType bitmask.
void BreakpointManager::DeactivateMemoryBreakpointsByType(uint8_t memoryType)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_MEMORY && (pair.second->memoryType & memoryType))
        {
            pair.second->active = false;
        }
    }
    RebuildFilters();
}

/// @brief Activates I/O port breakpoints matching specific access types
///
/// @param ioType Bitmask of BRK_IO_* flags specifying which I/O operations to activate
///
/// This method enables all I/O port breakpoints that have any of the specified
/// operation types (input, output) set in the ioType bitmask.
void BreakpointManager::ActivatePortBreakpointsByType(uint8_t ioType)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_IO && (pair.second->ioType & ioType))
        {
            pair.second->active = true;
        }
    }
    RebuildFilters();
}

/// @brief Deactivates I/O port breakpoints matching specific access types
///
/// @param ioType Bitmask of BRK_IO_* flags specifying which I/O operations to deactivate
///
/// This method disables all I/O port breakpoints that have any of the specified
/// operation types (input, output) set in the ioType bitmask.
void BreakpointManager::DeactivatePortBreakpointsByType(uint8_t ioType)
{
    ChangeScope change(*this);
    for (auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_IO && (pair.second->ioType & ioType))
        {
            pair.second->active = false;
        }
    }
    RebuildFilters();
}

// Breakpoint group management

/// @brief Adds a breakpoint to a named group
///
/// @param descriptor Pointer to the breakpoint descriptor to add to the group
/// @param groupName Name of the group to add the breakpoint to
/// @return uint16_t The breakpoint ID if successful, BRK_INVALID on failure
///
/// This method assigns a breakpoint to a named group, allowing for batch operations
/// on related breakpoints. The group is created if it doesn't already exist.
uint16_t BreakpointManager::AddBreakpointToGroup(BreakpointDescriptor* descriptor, const std::string& groupName)
{
    ChangeScope change(*this);
    if (descriptor == nullptr || groupName.empty() || descriptor->breakpointID == BRK_INVALID)
    {
        return BRK_INVALID;
    }

    // If the breakpoint is already in the specified group, return its ID
    if (descriptor->group != groupName)
    {
        // Update the group name
        descriptor->group = groupName;
    }

    return descriptor->breakpointID;
}

/// @brief Assigns a breakpoint to a named group
///
/// @param breakpointID The ID of the breakpoint to assign
/// @param groupName Name of the group to assign the breakpoint to
/// @return bool True if the breakpoint was found and assigned, false otherwise
///
/// This method moves an existing breakpoint into the specified group.
/// The group is created if it doesn't already exist.
bool BreakpointManager::SetBreakpointGroup(uint16_t breakpointID, const std::string& groupName)
{
    ChangeScope change(*this);
    if (groupName.empty() || !key_exists(_breakpointMapByID, breakpointID))
    {
        return false;
    }

    BreakpointDescriptor* breakpoint = _breakpointMapByID[breakpointID];
    breakpoint->group = groupName;
    NotifyBreakpointsChanged();

    return true;
}

bool BreakpointManager::SetBreakpointNote(uint16_t breakpointID, const std::string& note)
{
    ChangeScope change(*this);
    if (!key_exists(_breakpointMapByID, breakpointID))
        return false;
    _breakpointMapByID[breakpointID]->note = note;
    NotifyBreakpointsChanged();
    return true;
}

/// @brief Retrieves a list of all breakpoint group names
///
/// @return std::vector<std::string> A list of unique group names that have breakpoints assigned to them
///
/// This method scans all breakpoints and collects the names of all groups that
/// have at least one breakpoint assigned to them.
std::vector<std::string> BreakpointManager::GetBreakpointGroups() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    std::set<std::string> groups;

    for (const auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (!breakpoint->group.empty())
        {
            groups.insert(breakpoint->group);
        }
    }

    return std::vector<std::string>(groups.begin(), groups.end());
}

BreakpointManager::BreakpointSummary BreakpointManager::GetSummary() const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    BreakpointSummary summary;
    std::map<std::string, BreakpointSummary::Group> groups;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (bp == nullptr)
            continue;
        if (!IsUserBreakpoint(*bp))
        {
            summary.owned++;
            continue;
        }
        summary.total++;
        if (bp->active)
            summary.active++;
        switch (bp->type)
        {
            case BRK_MEMORY:
                summary.memory++;
                summary.exec += (bp->memoryType & BRK_MEM_EXECUTE) ? 1u : 0u;
                summary.read += (bp->memoryType & BRK_MEM_READ) ? 1u : 0u;
                summary.write += (bp->memoryType & BRK_MEM_WRITE) ? 1u : 0u;
                break;
            case BRK_IO:
                summary.port++;
                summary.portIn += (bp->ioType & BRK_IO_IN) ? 1u : 0u;
                summary.portOut += (bp->ioType & BRK_IO_OUT) ? 1u : 0u;
                break;
            case BRK_KEYBOARD:
                summary.keyboard++;
                break;
            case BRK_NEXTREG:
                summary.nextreg++;
                break;
            case BRK_BEAM:
                summary.beam++;
                break;
            case BRK_COPPER:
                summary.copper++;
                break;
            case BRK_MAGIC:
                summary.magic++;
                break;
            case BRK_EVENT:
                summary.event++;
                break;
            case BRK_CHIPREG:
                summary.chipreg++;
                break;
        }
        BreakpointSummary::Group& group = groups[bp->group];
        group.name = bp->group;
        group.total++;
        if (bp->active)
            group.active++;
        group.ids.push_back(id);
    }
    for (auto& [name, group] : groups)
        summary.groups.push_back(std::move(group));
    return summary;
}

/// @brief Retrieves all breakpoint IDs belonging to a specific group
///
/// @param groupName The name of the group to query
/// @return std::vector<uint16_t> A list of breakpoint IDs in the specified group
///
/// If the group doesn't exist or is empty, returns an empty vector.
std::vector<uint16_t> BreakpointManager::GetBreakpointsByGroup(const std::string& groupName) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    std::vector<uint16_t> breakpointIDs;

    if (groupName.empty())
    {
        return breakpointIDs;
    }

    for (const auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (breakpoint->group == groupName)
        {
            breakpointIDs.push_back(id);
        }
    }

    return breakpointIDs;
}

/// @brief Generates a formatted string listing all breakpoints in a specific group
///
/// @param groupName The name of the group to list breakpoints for
/// @return std::string A formatted string with breakpoint information
///
/// The output format is similar to GetBreakpointListAsString() but only includes
/// breakpoints that belong to the specified group.
std::string BreakpointManager::GetBreakpointListAsStringByGroup(const std::string& groupName) const
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (groupName.empty())
    {
        return "No group name specified\n";
    }

    std::string result = StringHelper::Format("Breakpoints in group '%s':\n", groupName.c_str());
    bool found = false;

    for (const auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (breakpoint->group == groupName)
        {
            result += FormatBreakpointInfo(id) + "\n";
            found = true;
        }
    }

    if (!found)
    {
        result += "  No breakpoints found in this group\n";
    }

    return result;
}

/// @brief Activates all breakpoints in a specific group
///
/// @param groupName The name of the group to activate
///
/// This method enables all breakpoints that belong to the specified group.
/// Breakpoints in other groups are not affected.
void BreakpointManager::ActivateBreakpointGroup(const std::string& groupName)
{
    ChangeScope change(*this);
    if (groupName.empty())
    {
        return;
    }

    for (auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (breakpoint->group == groupName)
        {
            breakpoint->active = true;
        }
    }
    RebuildFilters();
}

/// @brief Deactivates all breakpoints in a specific group
///
/// @param groupName The name of the group to deactivate
///
/// This method disables all breakpoints that belong to the specified group.
/// Breakpoints in other groups are not affected.
void BreakpointManager::DeactivateBreakpointGroup(const std::string& groupName)
{
    ChangeScope change(*this);
    if (groupName.empty())
    {
        return;
    }

    for (auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (breakpoint->group == groupName)
        {
            breakpoint->active = false;
        }
    }
    RebuildFilters();
}

/// @brief Removes a breakpoint from its current group
///
/// @param breakpointID The ID of the breakpoint to remove from its group
/// @return bool True if the breakpoint was found and removed from its group, false otherwise
///
/// This method clears the group assignment for the specified breakpoint.
/// The breakpoint itself remains active and functional.
bool BreakpointManager::RemoveBreakpointFromGroup(uint16_t breakpointID)
{
    ChangeScope change(*this);
    if (!key_exists(_breakpointMapByID, breakpointID))
    {
        return false;
    }

    BreakpointDescriptor* breakpoint = _breakpointMapByID[breakpointID];

    // Remove from group by setting to default group
    breakpoint->group = "default";

    return true;
}

/// @brief Removes a breakpoint group and all its breakpoints
///
/// @param groupName The name of the group to remove
///
/// This method removes all breakpoints that belong to the specified group.
/// The group itself is also removed from the manager.
void BreakpointManager::RemoveBreakpointGroup(const std::string& groupName)
{
    ChangeScope change(*this);
    if (groupName.empty())
    {
        return;
    }

    // First collect all breakpoint IDs to remove
    std::vector<uint16_t> breakpointsToRemove;
    for (const auto& [id, breakpoint] : _breakpointMapByID)
    {
        if (breakpoint->group == groupName)
        {
            breakpointsToRemove.push_back(id);
        }
    }

    // Then remove them (can't remove while iterating)
    for (uint16_t id : breakpointsToRemove)
    {
        RemoveBreakpointByID(id);
    }
}

// Breakpoint removal by address/port/type

/// @brief Removes all breakpoints at a specific memory address
///
/// @param address The 16-bit Z80 memory address to remove breakpoints from
/// @return bool True if any breakpoints were found and removed, false otherwise
///
/// This method removes all breakpoints (regardless of type) that are set at
/// the specified memory address.
bool BreakpointManager::RemoveBreakpointByAddress(uint16_t address)
{
    ChangeScope change(*this);
    BreakpointDescriptor* bp = FindAddressBreakpoint(address);
    if (bp != nullptr)
    {
        return RemoveBreakpointByID(bp->breakpointID);
    }
    return false;
}

/// @brief Removes all breakpoints for a specific I/O port
///
/// @param port The 16-bit Z80 I/O port address to remove breakpoints from
/// @return bool True if any breakpoints were found and removed, false otherwise
///
/// This method removes all I/O breakpoints that are set for the specified port,
/// regardless of whether they are for input, output, or both operations.
bool BreakpointManager::RemoveBreakpointByPort(uint16_t port)
{
    ChangeScope change(*this);
    BreakpointDescriptor* bp = FindPortBreakpoint(port);
    if (bp != nullptr)
    {
        return RemoveBreakpointByID(bp->breakpointID);
    }
    return false;
}

/// @brief Removes all breakpoints of a specific type
///
/// @param type The type of breakpoints to remove (BRK_MEMORY, BRK_IO, etc.)
///
/// This method completely removes all breakpoints that match the specified type.
/// Use with caution as this operation cannot be undone.
void BreakpointManager::RemoveBreakpointsByType(BreakpointTypeEnum type)
{
    ChangeScope change(*this);
    // Create a list of IDs to remove to avoid modifying the map during iteration
    std::vector<uint16_t> idsToRemove;

    for (const auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == type)
        {
            idsToRemove.push_back(pair.first);
        }
    }

    // Remove all breakpoints of the specified type
    for (uint16_t id : idsToRemove)
    {
        RemoveBreakpointByID(id);
    }
}

/// @brief Removes all memory breakpoints matching specific access types
///
/// @param memoryType Bitmask of BRK_MEM_* flags specifying which memory access types to remove
///
/// This method removes all memory breakpoints that have any of the specified
/// access types (read, write, execute) set in the memoryType bitmask.
void BreakpointManager::RemoveMemoryBreakpointsByType(uint8_t memoryType)
{
    ChangeScope change(*this);
    // Create a list of IDs to remove to avoid modifying the map during iteration
    std::vector<uint16_t> idsToRemove;

    for (const auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_MEMORY && (pair.second->memoryType & memoryType))
        {
            idsToRemove.push_back(pair.first);
        }
    }

    // Remove all memory breakpoints of the specified type
    for (uint16_t id : idsToRemove)
    {
        RemoveBreakpointByID(id);
    }
}

/// @brief Removes all I/O port breakpoints matching specific access types
///
/// @param ioType Bitmask of BRK_IO_* flags specifying which I/O operations to remove
///
/// This method removes all I/O port breakpoints that have any of the specified
/// operation types (input, output) set in the ioType bitmask.
void BreakpointManager::RemovePortBreakpointsByType(uint8_t ioType)
{
    ChangeScope change(*this);
    // Create a list of IDs to remove to avoid modifying the map during iteration
    std::vector<uint16_t> idsToRemove;

    for (const auto& pair : _breakpointMapByID)
    {
        if (pair.second->type == BRK_IO && (pair.second->ioType & ioType))
        {
            idsToRemove.push_back(pair.first);
        }
    }

    // Remove all port breakpoints of the specified type
    for (uint16_t id : idsToRemove)
    {
        RemoveBreakpointByID(id);
    }
}

/// endregion </Management assistance methods>

/// region <Runtime methods>

/// The out-of-line half of HandlePCChange / HandleMemoryRead / HandleMemoryWrite: the filter said "maybe"
void BreakpointManager::BeginReplayEvaluate()
{
    _replayEvaluateCounts.clear();
    for (const auto& [id, bp] : _breakpointMapByID)
        if (bp)
            _replayEvaluateCounts[id] = {bp->hitCount, bp->matchCount};
    _replayEvaluateLast = _lastTriggeredBreakpointID.load(std::memory_order_relaxed);
    _replayEvaluate = true;
}

void BreakpointManager::EndReplayEvaluate()
{
    _replayEvaluate = false;
    for (const auto& [id, counts] : _replayEvaluateCounts)
    {
        const auto it = _breakpointMapByID.find(id);
        if (it != _breakpointMapByID.end() && it->second)
        {
            it->second->hitCount = counts.first;
            it->second->matchCount = counts.second;
        }
    }
    _replayEvaluateCounts.clear();
    _lastTriggeredBreakpointID.store(_replayEvaluateLast, std::memory_order_relaxed);
}

bool BreakpointManager::Silenced()
{
    _replayWalk = false;
    if (_replayEvaluate) [[unlikely]]
        return false;
    if (!_context || !(_context->ttdReplayActive || _context->toolAccessActive))
        return false;
    // TTD silent-replay suppression (parent TDD 8.2 + Appendix C): the replay re-executes known history. Only a
    // replay query's own sink hears it
    _replayWalk = _replaySink != BRK_NO_TAP && _context->ttdReplayActive && !_context->toolAccessActive;
    return !_replayWalk;
}

template <bool Tapped>
uint16_t BreakpointManager::ResolveMemoryAt(int kind, uint16_t address, int value)
{
    if (Silenced())
        return BRK_INVALID;

    // Stepping on from the execution breakpoint the emulator is stopped at: no hit, no count (a taps-only walk
    // stops nothing, so it leaves the pass to the breakpoint)
    if (kind == BRK_KIND_EXEC && !_replayWalk && !_tapsOnlyWalk && !_replayEvaluate && _execPassArmed &&
        address == _execPassAddress)
    {
        _execPassArmed = false;
        return BRK_INVALID;
    }

    uint16_t result = BRK_INVALID;
    if (!_cpuHeads[kind].empty())
        result = WalkCandidates(_cpuHeads[kind][address], -1, result, static_cast<BreakpointTapKind>(kind), address, value);

    // Physical breakpoints: the page the slot shows now, from the memory model (no remap tracking needed:
    // the filter does not depend on the mapping, design §5.2)
    if (_hasPageSlices[kind] && (_target || (_context && _context->pMemory)))
    {
        const MemoryPageDescriptor where =
            _target ? _target->MapAddress(address) : _context->pMemory->MapZ80AddressToPhysicalPage(address);
        if (where.mode == BANK_ROM || where.mode == BANK_RAM || where.mode == BANK_CACHE)
        {
            const size_t pageId = (static_cast<size_t>(where.mode) << 8) | where.page;
            if (pageId < kPageIds && _pageSlices[kind][pageId])
                result = WalkCandidates(_pageSlices[kind][pageId]->heads[where.addressInPage & 0x3FFF], where.slotShift,
                                        result, static_cast<BreakpointTapKind>(kind), address, value);
        }
    }

    if (result != BRK_INVALID)
    {
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);  // Track for automation API queries
        if constexpr (Tapped)
            if (IsTapStop(result) && _context && _context->pEmulator)
                _context->pEmulator->OnBreakpointHit(result, address,
                                                     kind == BRK_KIND_WRITE ? BreakpointHitKind::MemoryWrite
                                                                            : BreakpointHitKind::MemoryRead);
    }
    return result;
}
template uint16_t BreakpointManager::ResolveMemoryAt<false>(int, uint16_t, int);
template uint16_t BreakpointManager::ResolveMemoryAt<true>(int, uint16_t, int);

uint16_t BreakpointManager::ResolvePage(int kind, MemoryBankModeEnum mode, uint8_t page, uint16_t offset, int value)
{
    if (Silenced())
        return BRK_INVALID;
    const size_t pageId = (static_cast<size_t>(mode) << 8) | page;
    if (pageId >= kPageIds || !_pageSlices[kind][pageId])
        return BRK_INVALID;
    const uint16_t result = WalkCandidates(_pageSlices[kind][pageId]->heads[offset & 0x3FFF], -1, BRK_INVALID,
                                           static_cast<BreakpointTapKind>(kind), offset & 0x3FFF, value);
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveSpace(uint16_t spacePage, uint16_t offset, bool write)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->spacePage != spacePage || !(bp->memoryType & (write ? BRK_MEM_WRITE : BRK_MEM_READ)))
            continue;
        if (offset < (bp->z80address & 0x3FFF) || offset > (bp->EndAddress() & 0x3FFF))
            continue;
        const uint32_t n = ++bp->hitCount;
        bool stop = true;
        switch (bp->hitMode)
        {
            case BRK_HIT_ALWAYS: stop = true; break;
            case BRK_HIT_EQUAL: stop = n == bp->hitTarget; break;
            case BRK_HIT_AT_LEAST: stop = n >= bp->hitTarget; break;
            case BRK_HIT_MULTIPLE: stop = bp->hitTarget != 0 && n % bp->hitTarget == 0; break;
        }
        // A tap or a breakpoint that only counts never stops: its sink is told
        if (bp->tapSink != BRK_NO_TAP)
        {
            if (stop)
                if (IBreakpointTapSink* sink = _tapSinks[bp->tapSink])
                {
                    BreakpointTapHit hit;
                    hit.cookie = bp->tapCookie;
                    hit.breakpointID = bp->breakpointID;
                    hit.address = offset;
                    hit.kind = write ? BRK_TAP_WRITE : BRK_TAP_READ;
                    sink->OnTap(hit);
                    if (_tapStop) [[unlikely]]
                    {
                        _tapStop = false;
                        if (result == BRK_INVALID)
                            result = bp->breakpointID;
                    }
                }
            continue;
        }
        if (stop && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolvePort(int direction, uint16_t port, int value)
{
    if (Silenced())
        return BRK_INVALID;
    if (_portHeads[direction].empty())
        return BRK_INVALID;
    const uint16_t result =
        WalkCandidates(_portHeads[direction][port], -1, BRK_INVALID,
                       direction == BRK_PORT_IN ? BRK_TAP_PORT_IN : BRK_TAP_PORT_OUT, port, value);
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

/// Every matching access counts; the hit policy decides whether it stops
static bool HitStops(BreakpointDescriptor& bp)
{
    const uint32_t n = ++bp.hitCount;
    switch (bp.hitMode)
    {
        case BRK_HIT_ALWAYS: return true;
        case BRK_HIT_EQUAL: return n == bp.hitTarget;
        case BRK_HIT_AT_LEAST: return n >= bp.hitTarget;
        case BRK_HIT_MULTIPLE: return bp.hitTarget != 0 && n % bp.hitTarget == 0;
    }
    return true;
}

uint16_t BreakpointManager::ResolveCopperPc(uint16_t pc)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_COPPER || pc < bp->z80address || pc > bp->EndAddress())
            continue;
        if (bp->condition && !ConditionHolds(*bp, BRK_TAP_EXEC, pc, -1))
            continue;
        if (HitStops(*bp) && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveMagic(uint16_t opcodeWord)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_MAGIC || bp->z80address != opcodeWord)
            continue;
        if (bp->condition && !ConditionHolds(*bp, BRK_TAP_EXEC, opcodeWord, -1))
            continue;
        if (HitStops(*bp) && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveEvent(GSCardEvent kind, uint8_t value, int arg, bool stops)
{
    if (!_replayEvaluate && _context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_EVENT || bp->z80address != static_cast<uint16_t>(kind) ||
            (value & bp->nrMask) != (bp->nrValue & bp->nrMask))
            continue;
        if (_replayEvaluate && bp->tapSink != BRK_NO_TAP)   // a card scan: no sink hears a replay
            continue;
        if (!stops && bp->tapSink == BRK_NO_TAP)
            continue;
        if (!HitStops(*bp))
            continue;
        // A tap never stops: its sink is told
        if (bp->tapSink != BRK_NO_TAP)
        {
            if (IBreakpointTapSink* sink = _tapSinks[bp->tapSink])
            {
                BreakpointTapHit hit;
                hit.cookie = bp->tapCookie;
                hit.breakpointID = bp->breakpointID;
                hit.address = static_cast<uint16_t>(kind);
                hit.value = value;
                hit.arg = arg;
                hit.kind = _target ? BRK_TAP_EVENT : BRK_TAP_MACHINE_EVENT;
                sink->OnTap(hit);
            }
            continue;
        }
        if (result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveChipRegister(SoundChipKind kind, uint8_t unit, uint16_t reg, uint8_t value,
                                                bool stops)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_CHIPREG || bp->chip != static_cast<uint8_t>(kind) ||
            (bp->chipUnit != kSoundChipAnyUnit && bp->chipUnit != unit) || reg < bp->z80address ||
            reg > bp->EndAddress() || (value & bp->nrMask) != (bp->nrValue & bp->nrMask))
            continue;
        if (!stops && bp->tapSink == BRK_NO_TAP)
            continue;
        if (bp->condition && !ConditionHolds(*bp, BRK_TAP_PORT_OUT, reg, value))
            continue;
        if (!HitStops(*bp))
            continue;
        // A tap never stops: its sink is told
        if (bp->tapSink != BRK_NO_TAP)
        {
            if (IBreakpointTapSink* sink = _tapSinks[bp->tapSink])
            {
                BreakpointTapHit hit;
                hit.cookie = bp->tapCookie;
                hit.breakpointID = bp->breakpointID;
                hit.address = reg;
                hit.value = value;
                hit.arg = unit;
                hit.kind = BRK_TAP_CHIPREG;
                sink->OnTap(hit);
            }
            continue;
        }
        if (result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveKeyboard(uint8_t selectedRows, const uint8_t rows[8])
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_KEYBOARD)
            continue;
        // What this read shows of the key: per selected row, down or not
        uint8_t downRows = 0;
        uint8_t seenRows = selectedRows;
        if (bp->z80address == BRK_KEY_ANY)
        {
            for (uint8_t r = 0; r < 8; r++)
                if ((selectedRows & (1u << r)) && (rows[r] & 0x1F) != 0x1F)
                    downRows |= static_cast<uint8_t>(1u << r);
        }
        else
        {
            uint8_t row = 0;
            uint8_t bit = 0;
            if (!Keyboard::MatrixPosition(static_cast<ZXKeysEnum>(bp->z80address), row, bit) ||
                !(selectedRows & (1u << row)))
                continue;  // the read does not look at the key's row
            seenRows = static_cast<uint8_t>(1u << row);
            if (!(rows[row] & (1u << bit)))
                downRows = seenRows;
        }
        const uint8_t before = bp->keySeenRows & seenRows;
        bp->keySeenRows = static_cast<uint8_t>((bp->keySeenRows & ~seenRows) | downRows);
        const bool pressed = (downRows & ~before) != 0;   // a row seen up is now seen down
        const bool released = (before & ~downRows) != 0;  // a row seen down is now seen up
        if (!((pressed && (bp->keyType & BRK_KEY_PRESS)) || (released && (bp->keyType & BRK_KEY_RELEASE))))
            continue;
        if (HitStops(*bp) && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveBeam(const std::function<bool(uint16_t line, uint16_t hc)>& crossed)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_BEAM || !crossed(bp->z80address, bp->beamHc))
            continue;
        if (bp->condition && !ConditionHolds(*bp, BRK_TAP_EXEC, bp->z80address, -1))
            continue;
        if (HitStops(*bp) && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::ResolveNextReg(int direction, uint8_t reg, uint8_t value, uint8_t door)
{
    if (_context && (_context->ttdReplayActive || _context->toolAccessActive))
        return BRK_INVALID;
    const uint8_t access = direction == BRK_NR_READ ? BRK_IO_IN : BRK_IO_OUT;
    uint16_t result = BRK_INVALID;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active || bp->type != BRK_NEXTREG || !(bp->ioType & access) || !(bp->nrDoors & door))
            continue;
        if (reg < bp->z80address || reg > bp->EndAddress())
            continue;
        if ((value & bp->nrMask) != (bp->nrValue & bp->nrMask))
            continue;
        if (bp->condition &&
            !ConditionHolds(*bp, direction == BRK_NR_READ ? BRK_TAP_PORT_IN : BRK_TAP_PORT_OUT, reg, value))
            continue;
        if (HitStops(*bp) && result == BRK_INVALID)
            result = bp->breakpointID;
    }
    if (result != BRK_INVALID)
        _lastTriggeredBreakpointID.store(result, std::memory_order_relaxed);
    return result;
}

uint16_t BreakpointManager::WalkCandidates(uint32_t set, int slotShift, uint16_t first, BreakpointTapKind kind,
                                           uint16_t address, int value)
{
    if (set == 0 || set >= _candidateSets.size())
        return first;
    for (BreakpointDescriptor* bp : _candidateSets[set])
    {
        // A replay query's walk: its own taps only, before anything is counted; a taps-only walk: no breakpoint
        if (_replayWalk && bp->tapSink != _replaySink) [[unlikely]]
            continue;
        if (_tapsOnlyWalk && bp->tapSink == BRK_NO_TAP) [[unlikely]]
            continue;
        // A card scan's walk (BeginReplayEvaluate): the breakpoints only, no sink hears a replay
        if (_replayEvaluate && bp->tapSink != BRK_NO_TAP) [[unlikely]]
            continue;
        // A slot-only physical breakpoint fires only through the slot it was set in
        if (bp->slotOnly && slotShift >= 0 && (address >> slotShift) != (bp->z80address >> slotShift))
            continue;
        // Every matching access counts as a match; a condition then decides whether it is a hit (a failed one no
        // longer matches), and the policy whether the hit stops, or for a tap whether its sink is told. Without a
        // condition every match is a hit: only hitCount is kept (the snapshot reports it as both)
        if (bp->condition) [[unlikely]]
            if (!ConditionHolds(*bp, kind, address, value))
                continue;
        const uint32_t n = ++bp->hitCount;
        bool stop = true;
        switch (bp->hitMode)
        {
            case BRK_HIT_ALWAYS: stop = true; break;
            case BRK_HIT_EQUAL: stop = n == bp->hitTarget; break;
            case BRK_HIT_AT_LEAST: stop = n >= bp->hitTarget; break;
            case BRK_HIT_MULTIPLE: stop = bp->hitTarget != 0 && n % bp->hitTarget == 0; break;
        }
        // A tap never stops: its sink is told (breakpoint-taps §3)
        if (bp->tapSink != BRK_NO_TAP)
        {
            if (stop)
                if (IBreakpointTapSink* sink = _tapSinks[bp->tapSink])
                {
                    BreakpointTapHit hit;
                    hit.cookie = bp->tapCookie;
                    hit.breakpointID = bp->breakpointID;
                    hit.address = address;
                    hit.value = value;
                    hit.kind = kind;
                    if ((kind == BRK_TAP_READ || kind == BRK_TAP_PORT_IN) && !_replayWalk)
                        hit.replace = _replace;
                    _walkTapStopsDirectRun = bp->stopsDirectRun;
                    sink->OnTap(hit);
                    _walkTapStopsDirectRun = false;
                    if (_tapStop) [[unlikely]]
                    {
                        _tapStop = false;
                        // A taps-only walk (a run that skips breakpoints): only a stopsDirectRun tap ends it
                        if (!_replayWalk && (!_tapsOnlyWalk || bp->stopsDirectRun) && first == BRK_INVALID)
                            first = bp->breakpointID;
                    }
                }
            continue;
        }
        if (stop && first == BRK_INVALID)
            first = bp->breakpointID;
    }
    return first;
}

bool BreakpointManager::ConditionHolds(BreakpointDescriptor& bp, BreakpointTapKind kind, uint16_t address, int value)
{
    if (bp.conditionFailed)
        return false;
    ++bp.matchCount;
    BreakpointConditionContext x;
    Z80Registers target{};
    if (_target)
    {
        // Another CPU's breakpoint (rare, in that CPU's debug loop): its registers copied per evaluation
        if (_target->Registers(target))
            x.cpu = &target;
        x.target = _target;
        x.state = _context ? &_context->emulatorState : nullptr;
    }
    else if (_context)
    {
        x.cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
        x.memory = _context->pMemory;
        x.state = &_context->emulatorState;
        x.machine = _context->pConditionMachine;
    }
    const uint32_t known = value >= 0 ? static_cast<uint32_t>(value) : BreakpointConditionAccess::kNone;
    switch (kind)
    {
        case BRK_TAP_EXEC: break;
        case BRK_TAP_READ:
            x.access.readAddress = address;
            x.access.memoryValue = known;
            break;
        case BRK_TAP_WRITE:
            x.access.writeAddress = address;
            x.access.memoryValue = known;
            break;
        case BRK_TAP_PORT_IN: x.access.portIn = address; break;
        case BRK_TAP_PORT_OUT:
            x.access.portOut = address;
            x.access.portValue = known;
            break;
        case BRK_TAP_EVENT:
        case BRK_TAP_MACHINE_EVENT: break;  // events take no condition
        case BRK_TAP_CHIPREG: break;        // a chip register's condition comes as its OUT (BRK_TAP_PORT_OUT)
    }
    x.hits = bp.hitCount;
    std::string why;
    switch (bp.condition->Evaluate(x, &why))
    {
        case BreakpointConditionResult::True: return true;
        case BreakpointConditionResult::False: return false;
        case BreakpointConditionResult::Error: break;
    }

    // Marked once, never stopped on (conditions-and-callbacks.md §8.6): the reason with where it happened, and one
    // breakpoints_changed so every surface sees the state
    const uint16_t pc = x.cpu ? x.cpu->pc : 0;
    const unsigned long long frame = x.state ? static_cast<unsigned long long>(x.state->frame_counter) : 0;
    std::snprintf(bp.conditionError, sizeof(bp.conditionError), "%s (frame %llu, PC #%04X)", why.c_str(), frame, pc);
    bp.conditionFailed = 1;
    _revision.fetch_add(1, std::memory_order_relaxed);
    if (_context && _context->pEmulator)
    {
        auto* payload = new BreakpointsChangedPayload(_context->pEmulator->GetId());
        payload->ids = {bp.breakpointID};
        MessageCenter::DefaultMessageCenter().Post(NC_BREAKPOINTS_CHANGED, payload, true);
    }
    return false;
}

bool BreakpointManager::CoversMemory(const BreakpointDescriptor& bp, uint16_t address, const MemoryPageDescriptor& page)
{
    if (bp.type != BRK_MEMORY || bp.spacePage != 0xFFFF)
        return false;   // a space page's watchpoint never matches a CPU address
    if (bp.matchType == BRK_MATCH_ADDR)
        return address >= bp.z80address && address <= bp.EndAddress();
    // Physical: the page, the offsets, and for slot-only the slot
    if (page.mode != bp.pageType || page.page != bp.page)
        return false;
    if (bp.slotOnly && (address >> page.slotShift) != (bp.z80address >> page.slotShift))
        return false;
    const uint16_t offset = page.addressInPage & 0x3FFF;
    return offset >= bp.PageOffset() && offset <= bp.PageOffsetEnd();
}

// endregion </Runtime methods>

/// region <Helper methods>

uint16_t BreakpointManager::GenerateNewBreakpointID()
{
    // If no breakpoints exist, start with ID 1
    if (_breakpointMapByID.empty())
    {
        _breakpointIDSeq = 1;
        return _breakpointIDSeq;
    }

    // Since the map is ordered by key, the last element has the highest ID
    uint16_t maxID = _breakpointMapByID.rbegin()->first;

    // Check for overflow (unlikely with uint16_t, but good practice)
    if (maxID == 0xFFFF)
    {
        throw std::logic_error(
            "BreakpointManager::GenerateNewBreakpointID - max number of breakpoint IDs: 0xFFFF (65535) already "
            "generated. No more breakpoints can be created");
    }

    // Set the next ID to be one more than the maximum
    _breakpointIDSeq = maxID + 1;
    return _breakpointIDSeq;
}

/// A single-address breakpoint without range, slot filter or hit policy: adding the same one again returns
/// the existing id (the key maps). Anything richer is its own breakpoint
/// A plain breakpoint shares its address with an equal one; a tap is always its own (it must not adopt a user's
/// breakpoint, nor a user's adopt it)
static bool IsPlainMemory(const BreakpointDescriptor& d)
{
    return d.shared && !d.isRange && !d.slotOnly && d.bankOffset == 0xFFFF && d.hitMode == BRK_HIT_ALWAYS &&
           d.tapSink == BRK_NO_TAP && !d.condition;
}
static bool IsPlainPort(const BreakpointDescriptor& d)
{
    return d.shared && d.portMask == 0xFFFF && d.hitMode == BRK_HIT_ALWAYS && d.tapSink == BRK_NO_TAP && !d.condition;
}

uint16_t BreakpointManager::AddMemoryBreakpoint(BreakpointDescriptor* descriptor)
{
    if (!IsPlainMemory(*descriptor))
    {
        descriptor->breakpointID = GenerateNewBreakpointID();
        descriptor->keyAddress = 0xFFFF'FFFF;
        _breakpointMapByID.insert({descriptor->breakpointID, descriptor});
        RebuildFilters();
        return descriptor->breakpointID;
    }

    uint16_t result = BRK_INVALID;
    uint32_t key = 0;
    switch (descriptor->matchType)
    {
        case BRK_MATCH_ADDR:
            // A space page's watchpoint keys apart from the CPU address of the same number
            key = descriptor->spacePage != 0xFFFF
                      ? (0xFE00'0000u | (static_cast<uint32_t>(descriptor->spacePage & 0xFF) << 16) | descriptor->z80address)
                      : (0xFFFF'0000 | descriptor->z80address);
            break;
        case BRK_MATCH_BANK_ADDR:
            // Key format: [pageType:8][page:8][z80address:16]
            key = (static_cast<uint32_t>(descriptor->pageType) << 24) |
                  (static_cast<uint32_t>(descriptor->page) << 16) | descriptor->z80address;
            break;
        default:
            break;
    }

    if (key_exists(_breakpointMapByAddress, key))
    {
        // Such breakpoint already exist, returning it's ID
        result = _breakpointMapByAddress[key]->breakpointID;
    }
    else
    {
        result = GenerateNewBreakpointID();
        descriptor->breakpointID = result;
        descriptor->keyAddress = key;
        _breakpointMapByAddress.insert({key, descriptor});
        _breakpointMapByID.insert({result, descriptor});
        RebuildFilters();
    }
    return result;
}

uint16_t BreakpointManager::AddPortBreakpoint(BreakpointDescriptor* descriptor)
{
    if (!IsPlainPort(*descriptor))
    {
        descriptor->breakpointID = GenerateNewBreakpointID();
        _breakpointMapByID.insert({descriptor->breakpointID, descriptor});
        RebuildFilters();
        return descriptor->breakpointID;
    }

    uint16_t result = BRK_INVALID;
    const uint16_t key = descriptor->z80address;
    auto it = _breakpointMapByPort.find(key);
    if (it != _breakpointMapByPort.end())
    {
        // Such breakpoint already exist, returning it's ID
        result = it->second->breakpointID;
    }
    else
    {
        result = GenerateNewBreakpointID();
        descriptor->breakpointID = result;
        _breakpointMapByPort.insert({key, descriptor});
        _breakpointMapByID.insert({result, descriptor});
        RebuildFilters();
    }
    return result;
}

uint16_t BreakpointManager::AddNextRegBreakpoint(BreakpointDescriptor* descriptor)
{
    // Every NextREG breakpoint is its own (doors, a value, a hit policy make two on one register different)
    descriptor->breakpointID = GenerateNewBreakpointID();
    descriptor->keyAddress = 0xFFFF'FFFF;
    _breakpointMapByID.insert({descriptor->breakpointID, descriptor});
    RebuildFilters();
    return descriptor->breakpointID;
}

uint16_t BreakpointManager::AddKeyboardBreakpoint(BreakpointDescriptor* descriptor)
{
    // Every keyboard breakpoint is its own (press and release, a hit policy make two on one key different)
    descriptor->breakpointID = GenerateNewBreakpointID();
    descriptor->keyAddress = 0xFFFF'FFFF;
    descriptor->keySeenRows = 0;
    _breakpointMapByID.insert({descriptor->breakpointID, descriptor});
    RebuildFilters();
    return descriptor->breakpointID;
}

BreakpointDescriptor* BreakpointManager::FindAddressBreakpoint(uint16_t address)
{
    if (_target)
        return FindAddressBreakpoint(address, _target->MapAddress(address));
    Memory& memory = *_context->pMemory;
    return FindAddressBreakpoint(address, memory.MapZ80AddressToPhysicalPage(address));
}

/// @brief The breakpoint covering a CPU address with the given page behind it (not the hot path): a physical
/// one first, then a CPU-address one; active or not
BreakpointDescriptor* BreakpointManager::FindAddressBreakpoint(uint16_t address, const MemoryPageDescriptor& pageInfo)
{
    BreakpointDescriptor* byAddress = nullptr;
    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !CoversMemory(*bp, address, pageInfo))
            continue;
        if (bp->matchType == BRK_MATCH_BANK_ADDR)
            return bp;
        if (!byAddress)
            byAddress = bp;
    }
    return byAddress;
}

/// @brief The port breakpoint matching a port (masks applied; not the hot path)
BreakpointDescriptor* BreakpointManager::FindPortBreakpoint(uint16_t port)
{
    for (const auto& [id, bp] : _breakpointMapByID)
        if (bp && bp->type == BRK_IO && (port & bp->portMask) == (bp->z80address & bp->portMask))
            return bp;
    return nullptr;
}

/// @brief Repaints the hot path from the breakpoint set (hotpath-matching-design.md §5.1)
///
/// Called after every mutation (add, remove, enable, disable, change), or once at the end of a batch. Clears
/// the gates, the filters and the resolve tables, then paints every active breakpoint:
///   - CPU addresses and ranges: the filter bits and the CPU-address heads;
///   - physical ones: their page slice, and the filter in all four slots (slot-only: its slot);
///   - ports: the mask expanded into the port filter and heads.
/// The heads come from a sweep over each address space: the set of covering breakpoints only changes at a
/// range boundary, so N ranges make at most 2N + 1 distinct sets, each built once and interned (shared
/// between kinds and pages). At most 64K entries per kind plus 16K per page with breakpoints.
void BreakpointManager::RebuildFilters()
{
    if (_batchDepth > 0)
    {
        _rebuildPending = true;
        return;
    }

    _hotState = BreakpointHotState{};
    _candidateSets.assign(1, {});
    // The slot size the physical breakpoints' CPU addresses follow (16K; the Next's MMU: 8K)
    const uint32_t slotShift = !_target && _context && _context->pMemory ? _context->pMemory->PhysicalSlotShift() : 14;
    const uint32_t slotMask = (1u << slotShift) - 1;
    std::map<std::vector<BreakpointDescriptor*>, uint32_t> interned;
    auto intern = [&](const std::vector<BreakpointDescriptor*>& set) -> uint32_t {
        if (set.empty())
            return 0;
        auto it = interned.find(set);
        if (it != interned.end())
            return it->second;
        _candidateSets.push_back(set);
        const uint32_t id = static_cast<uint32_t>(_candidateSets.size() - 1);
        interned.emplace(set, id);
        return id;
    };

    struct Interval
    {
        uint32_t from, to;
        BreakpointDescriptor* bp;
    };
    // Paints `heads[0..size)` from intervals by a sweep (the active set kept in id order)
    auto sweep = [&](std::vector<Interval>& intervals, uint32_t* heads, uint32_t size) {
        std::vector<std::pair<uint32_t, int>> events;  // position, +index (start) / -index-1 (end + 1)
        events.reserve(intervals.size() * 2);
        for (size_t i = 0; i < intervals.size(); i++)
        {
            events.emplace_back(intervals[i].from, static_cast<int>(i));
            events.emplace_back(intervals[i].to + 1, -static_cast<int>(i) - 1);
        }
        std::sort(events.begin(), events.end());
        std::vector<BreakpointDescriptor*> active;
        uint32_t current = 0;
        size_t e = 0;
        for (uint32_t pos = 0; pos < size;)
        {
            bool changed = false;
            while (e < events.size() && events[e].first == pos)
            {
                const int code = events[e].second;
                BreakpointDescriptor* bp = intervals[code >= 0 ? code : -code - 1].bp;
                auto at = std::lower_bound(active.begin(), active.end(), bp, [](BreakpointDescriptor* x, BreakpointDescriptor* y) {
                    return x->breakpointID < y->breakpointID;
                });
                if (code >= 0)
                    active.insert(at, bp);
                else if (at != active.end() && *at == bp)
                    active.erase(at);
                changed = true;
                e++;
            }
            if (changed)
                current = intern(active);
            // Fill up to the next event in one run
            const uint32_t next = e < events.size() ? std::min<uint32_t>(events[e].first, size) : size;
            for (uint32_t p = pos; p < next; p++)
                heads[p] = current;
            pos = next;
        }
    };

    BreakpointTapDemand demand;
    std::vector<Interval> cpu[3];
    std::map<size_t, std::vector<Interval>> pages[3];
    std::map<uint16_t, std::vector<BreakpointDescriptor*>> ports[2];

    for (const auto& [id, bp] : _breakpointMapByID)
    {
        if (!bp || !bp->active)
            continue;
        if (bp->tapSink == BRK_NO_TAP)
            demand.stop = true;
        else if (bp->type != BRK_MEMORY)
            demand.other = true;
        if (bp->type == BRK_IO)
        {
            for (int d = 0; d < 2; d++)
            {
                if (!(bp->ioType & (d == BRK_PORT_IN ? BRK_IO_IN : BRK_IO_OUT)))
                    continue;
                (d == BRK_PORT_IN ? _hotState.hasPortIn : _hotState.hasPortOut) = 1;
                // Every port the mask lets through: the subsets of the free bits
                const uint16_t want = bp->z80address & bp->portMask;
                const uint16_t free = static_cast<uint16_t>(~bp->portMask);
                uint16_t sub = 0;
                do
                {
                    const uint16_t p = static_cast<uint16_t>(want | sub);
                    _hotState.portFilter[d][p >> 6] |= 1ull << (p & 63);
                    ports[d][p].push_back(bp);  // id order: the map is iterated by id
                    sub = static_cast<uint16_t>((sub - free) & free);
                } while (sub != 0);
            }
            continue;
        }
        if (bp->type == BRK_MAGIC)
        {
            _hotState.hasMagic = 1;
            continue;
        }
        if (bp->type == BRK_EVENT)
        {
            _hotState.hasEvent = 1;
            if (bp->tapSink != BRK_NO_TAP)
                _hotState.hasEventTap = 1;
            continue;
        }
        if (bp->type == BRK_CHIPREG)
        {
            _hotState.hasChipReg = 1;
            if (bp->tapSink != BRK_NO_TAP)
                _hotState.hasChipRegTap = 1;
            continue;
        }
        if (bp->type == BRK_KEYBOARD)
        {
            _hotState.hasKeyboard = 1;
            continue;
        }
        if (bp->type == BRK_BEAM || bp->type == BRK_COPPER)
        {
            (bp->type == BRK_BEAM ? _hotState.hasBeam : _hotState.hasCopperPc) = 1;
            _hotState.copperWatch = 1;
            continue;
        }
        if (bp->type == BRK_NEXTREG)
        {
            for (int d = 0; d < 2; d++)
            {
                if (!(bp->ioType & (d == BRK_NR_READ ? BRK_IO_IN : BRK_IO_OUT)))
                    continue;
                (d == BRK_NR_READ ? _hotState.hasNextRegRead : _hotState.hasNextRegWrite) = 1;
                if (d == BRK_NR_WRITE && (bp->nrDoors & BRK_NR_DOOR_COPPER))
                    _hotState.copperWatch = 1;
                for (uint32_t r = bp->z80address; r <= bp->EndAddress() && r <= 0xFF; r++)
                    _hotState.nextRegFilter[d][r >> 6] |= 1ull << (r & 63);
            }
            continue;
        }
        if (bp->type != BRK_MEMORY)
            continue;
        if (bp->spacePage != 0xFFFF)
        {
            _hotState.hasSpace = 1;   // matched by its memory's hooks (ResolveSpace), not the CPU filters
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            const uint8_t bit = k == BRK_KIND_EXEC ? BRK_MEM_EXECUTE : (k == BRK_KIND_READ ? BRK_MEM_READ : BRK_MEM_WRITE);
            if (!(bp->memoryType & bit))
                continue;
            (k == BRK_KIND_EXEC ? _hotState.hasExec : k == BRK_KIND_READ ? _hotState.hasRead : _hotState.hasWrite) = 1;
            if (bp->tapSink != BRK_NO_TAP)
                (k == BRK_KIND_EXEC ? demand.exec : k == BRK_KIND_READ ? demand.read : demand.write) = true;
            if (bp->matchType == BRK_MATCH_ADDR)
            {
                cpu[k].push_back({bp->z80address, bp->EndAddress(), bp});
                for (uint32_t a = bp->z80address; a <= bp->EndAddress(); a++)
                    _hotState.memoryFilter[k][a >> 6] |= 1ull << (a & 63);
                continue;
            }
            const size_t pageId = (static_cast<size_t>(bp->pageType) << 8) | bp->page;
            if (pageId >= kPageIds)
                continue;
            const uint32_t from = bp->PageOffset();
            const uint32_t to = bp->PageOffsetEnd();
            pages[k][pageId].push_back({from, to, bp});
            // The CPU addresses the offsets may show at: every slot (of the model's slot size), or the breakpoint's
            for (uint32_t offset = from; offset <= to; offset++)
            {
                const uint32_t inSlot = offset & slotMask;
                if (bp->slotOnly)
                {
                    const uint32_t a = (bp->z80address & ~slotMask & 0xFFFF) | inSlot;
                    _hotState.memoryFilter[k][a >> 6] |= 1ull << (a & 63);
                }
                else
                    for (uint32_t slot = 0; slot < (0x10000u >> slotShift); slot++)
                    {
                        const uint32_t a = (slot << slotShift) | inSlot;
                        _hotState.memoryFilter[k][a >> 6] |= 1ull << (a & 63);
                    }
            }
        }
    }

    for (int k = 0; k < 3; k++)
    {
        _cpuHeads[k].clear();
        if (!cpu[k].empty())
        {
            _cpuHeads[k].assign(0x10000, 0);
            sweep(cpu[k], _cpuHeads[k].data(), 0x10000);
        }
        _pageSlices[k].clear();
        _hasPageSlices[k] = !pages[k].empty();
        if (_hasPageSlices[k])
        {
            _pageSlices[k].resize(kPageIds);
            for (auto& [pageId, intervals] : pages[k])
            {
                _pageSlices[k][pageId] = std::make_unique<PageSlice>();
                sweep(intervals, _pageSlices[k][pageId]->heads.data(), 0x4000);
            }
        }
    }
    for (int d = 0; d < 2; d++)
    {
        _portHeads[d].clear();
        if (ports[d].empty())
            continue;
        _portHeads[d].assign(0x10000, 0);
        for (auto& [port, set] : ports[d])
            _portHeads[d][port] = intern(set);
    }

    // The chips report their register writes only while the main CPU has a chip register breakpoint
    if (!_target && _context)
    {
        _context->chipRegisterWatch = _hotState.hasChipReg != 0;
        _context->machineEventWatch = _hotState.hasEvent != 0;
        _context->beamWatch = _hotState.hasBeam != 0;
    }

    // The opcode taps (SetOpcodeTaps) need the instruction start's check at every address
    if (_opcodeTapSink != BRK_NO_TAP && !_target)
    {
        _hotState.hasExec |= BreakpointHotState::kExecOpcodeTaps;
        demand.exec = true;
    }

    ApplyTapDemand(demand);

    // Every mutation of the set ends here: tell the surfaces
    NotifyBreakpointsChanged();
}

/// The CPU checks the instruction start without the debug mode while exec taps are armed; the memory tests the write
/// filter in its fast write while write taps are, and the read-tap interface tests the read filter while read taps are
/// (a machine with its own memory interface takes the debug path for those)
void BreakpointManager::ApplyTapDemand(const BreakpointTapDemand& demand)
{
    if (demand == _tapDemand)
        return;
    _tapDemand = demand;
    // Another CPU's breakpoints: its own hooks, never the main CPU's switches
    if (_target)
    {
        _target->OnBreakpointDemand(demand);
        return;
    }
    if (_context == nullptr || _context->pCore == nullptr)
        return;
    _context->pCore->GetZ80()->execTapHold = demand.exec;
    Memory* memory = _context->pCore->GetMemory();
    const bool hooked = demand.write && memory != nullptr && memory->SupportsWriteTapHook();
    const bool readHooked = demand.read && memory != nullptr && memory->SupportsReadTapHook();
    if (memory != nullptr)
    {
        memory->SetWriteTapDemand(hooked, &_hotState);
        const bool readChanged = memory->ReadTapDemand() != readHooked;
        memory->SetReadTapDemand(readHooked, &_hotState);
        if (readChanged)
            _context->pCore->SelectMemoryInterface();  // the read-tap interface on or off
    }
    if (_context->pFeatureManager != nullptr)
    {
        _context->pFeatureManager->setTapDebugHold((demand.read && !readHooked) || (demand.write && !hooked));
        _context->pFeatureManager->setBreakpointDebugHold(demand.stop);
    }
}

uint8_t BreakpointManager::RegisterTapSink(IBreakpointTapSink* sink)
{
    if (sink == nullptr)
        return BRK_NO_TAP;
    ChangeScope change(*this);
    for (size_t id = 1; id < BRK_COUNT_TAP; id++)
        if (_tapSinks[id] == nullptr)
        {
            _tapSinks[id] = sink;
            return static_cast<uint8_t>(id);
        }
    return BRK_NO_TAP;
}

void BreakpointManager::UnregisterTapSink(uint8_t sinkId)
{
    if (sinkId == BRK_NO_TAP || sinkId == BRK_COUNT_TAP)
        return;
    ChangeScope change(*this);
    std::vector<uint16_t> taps;
    for (const auto& [id, descriptor] : _breakpointMapByID)
        if (descriptor != nullptr && descriptor->tapSink == sinkId)
            taps.push_back(id);
    {
        Batch batch(*this);
        for (const uint16_t id : taps)
            RemoveBreakpointByID(id);
        ClearOpcodeTaps(sinkId);
    }
    _tapSinks[sinkId] = nullptr;
    if (_replaySink == sinkId)
        _replaySink = BRK_NO_TAP;
}

bool BreakpointManager::SetOpcodeTaps(uint8_t sinkId, const std::array<bool, 256>& opcodes, uint32_t cookie,
                                      uint16_t stopId)
{
    if (_target || sinkId == BRK_NO_TAP || sinkId == BRK_COUNT_TAP)
        return false;
    ChangeScope scope(*this);
    if (_opcodeTapSink != BRK_NO_TAP && _opcodeTapSink != sinkId)
        return false;
    const bool any = std::any_of(opcodes.begin(), opcodes.end(), [](bool on) { return on; });
    _opcodeTaps = opcodes;
    _opcodeTapSink = any ? sinkId : BRK_NO_TAP;
    _opcodeTapCookie = cookie;
    _opcodeTapStopId = stopId;
    RebuildFilters();
    return true;
}

void BreakpointManager::ClearOpcodeTaps(uint8_t sinkId)
{
    if (_opcodeTapSink == BRK_NO_TAP || _opcodeTapSink != sinkId)
        return;
    ChangeScope scope(*this);
    _opcodeTaps.fill(false);
    _opcodeTapSink = BRK_NO_TAP;
    RebuildFilters();
}

uint16_t BreakpointManager::ResolveOpcode(uint16_t pc)
{
    // As every tap: silent in a TTD replay (a replay query hears only its memory and port taps) and a tool's access
    if (Silenced() || _replayWalk || _replayEvaluate)
        return BRK_INVALID;
    if (_context == nullptr || _context->pCore == nullptr || _context->pMemory == nullptr)
        return BRK_INVALID;
    // A halted CPU repeats no instruction start; stepping on from the stop at this instruction does not tell it again
    if (_context->pCore->GetZ80()->halted)
        return BRK_INVALID;
    if (!_tapsOnlyWalk && _execPassArmed && pc == _execPassAddress)
        return BRK_INVALID;
    const uint8_t opcode = _context->pMemory->DirectReadFromZ80Memory(pc);
    if (!_opcodeTaps[opcode])
        return BRK_INVALID;
    IBreakpointTapSink* sink = _tapSinks[_opcodeTapSink];
    if (sink == nullptr)
        return BRK_INVALID;
    BreakpointTapHit hit;
    hit.cookie = _opcodeTapCookie;
    hit.breakpointID = _opcodeTapStopId;
    hit.address = pc;
    hit.value = opcode;
    hit.kind = BRK_TAP_EXEC;
    sink->OnTap(hit);
    if (!_tapStop) [[likely]]
        return BRK_INVALID;
    _tapStop = false;
    return _tapsOnlyWalk ? BRK_INVALID : _opcodeTapStopId;
}

BreakpointManager::Batch::Batch(BreakpointManager& manager) : _manager(manager), _scope(std::make_unique<ChangeScope>(manager))
{
    _manager.BeginBatch();
}

BreakpointManager::Batch::~Batch()
{
    _manager.EndBatch();
}

void BreakpointManager::BeginBatch()
{
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _batchDepth++;
}

void BreakpointManager::EndBatch()
{
    ChangeScope change(*this);
    if (_batchDepth > 0 && --_batchDepth == 0 && _rebuildPending)
    {
        _rebuildPending = false;
        RebuildFilters();
    }
}

std::string BreakpointManager::PublishedFields(const BreakpointDescriptor& bp)
{
    return std::to_string(bp.nrDoors) + "/" + std::to_string(bp.nrValue) + "/" + std::to_string(bp.nrMask) + "/" +
           std::to_string(bp.beamHc) + "|" +
           std::to_string(bp.type) + "|" + std::to_string(bp.matchType) + "|" + std::to_string(bp.memoryType) + "|" +
           std::to_string(bp.ioType) + "|" + std::to_string(bp.keyType) + "|" + std::to_string(bp.z80address) + "|" +
           std::to_string(bp.page) + "|" + std::to_string(bp.pageType) + "|" + (bp.active ? "1" : "0") + "|" +
           std::to_string(bp.EndAddress()) + "|" + (bp.slotOnly ? "s" : "-") + "|" + std::to_string(bp.portMask) + "|" +
           std::to_string(bp.hitMode) + "|" + std::to_string(bp.hitTarget) + "|" +
           (bp.condition ? bp.condition->Canonical() : std::string()) + "|" + (bp.conditionFailed ? "f" : "-") + "|" +
           bp.owner + "|" + bp.group + "|" + bp.note;
}

void BreakpointManager::NotifyBreakpointsChanged()
{
    _revision.fetch_add(1, std::memory_order_relaxed);
    // A manager without an emulator (unit tests) has nobody to tell: the changes wait for the next report
    if (!_context || !_context->pEmulator)
        return;
    std::vector<uint16_t> ids = TakeChangedIds();
    if (ids.empty())
        return;
    auto* payload = new BreakpointsChangedPayload(_context->pEmulator->GetId());
    if (_target)
        payload->cpu = _target->Name();
    payload->ids = std::move(ids);
    MessageCenter::DefaultMessageCenter().Post(NC_BREAKPOINTS_CHANGED, payload, true);
}

std::vector<uint16_t> BreakpointManager::TakeChangedIds()
{
    std::map<uint16_t, std::string> current;
    for (const auto& [id, bp] : _breakpointMapByID)
        if (bp && !bp->hidden)
            current.emplace(id, PublishedFields(*bp));

    std::vector<uint16_t> ids;
    for (const auto& [id, fields] : current)
    {
        auto was = _published.find(id);
        if (was == _published.end() || was->second != fields)
            ids.push_back(id);  // added or changed
    }
    for (const auto& [id, fields] : _published)
        if (!current.count(id))
            ids.push_back(id);  // removed
    _published.swap(current);
    std::sort(ids.begin(), ids.end());
    return ids;
}

/// endregion </Helper methods>