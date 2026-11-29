#pragma once

/// @file eventkinds.h
/// @brief The event breakpoint kinds and the chip register kinds a debugger front end or an agent can set, as data
/// (debug plugins: the event-kind catalog).
///
/// An event breakpoint (BRK_EVENT) names a `GSCardEvent` kind; a chip register breakpoint (BRK_CHIPREG) a
/// `SoundChipKind`. A front end asks this catalog instead of knowing the names: every kind with its CPU side, a line
/// on what it is, what the hit's `value` and `arg` (the breakpoint's `port`) carry, and whether it can fire on this
/// machine (a card kind needs a General Sound / NeoGS card with its Z80, a Next kind the ZX Spectrum Next, ...).
/// Every plane reads it: CLI `bevent kinds`, Lua / Python `event_kinds()`, REST
/// `GET /api/v1/emulator/{id}/debug/event-kinds` (and a WebSocket `call` of it), MCP `control_execution` action
/// `bp_event_kinds`.
///
/// Adding a `GSCardEvent` kind adds one row to the table in eventkinds.cpp (the unit test fails without it); a new
/// condition for "can fire here" adds one `EventScope`.

#include <cstdint>
#include <string>
#include <vector>

#include "debugger/breakpoints/chipregister.h"
#include "emulator/sound/chips/gs/gsdebughooks.h"
#include "emulator/state/statenode.h"

class EmulatorContext;

namespace EventKinds
{
/// Where a kind can fire: the device or machine that tells it
enum class EventScope : uint8_t
{
    GsCard,              ///< a General Sound / NeoGS card running its Z80 (the GS slot: cpu gs; the ZX-MultiSound's: ms)
    NeoGs,               ///< a NeoGS card (its hardware: GSCFG0, the DMA modules)
    GsHost,              ///< any General Sound in the GS slot or on a ZX-MultiSound (the host's mailbox ports)
    Next,                ///< the ZX Spectrum Next
    NextTsConfSprinter,  ///< the Next, TS-Conf or the Sprinter (their interrupt controllers)
    NextSprinter,        ///< the Next or the Sprinter (RETI ends a hardware IM2 source)
    TsConf,              ///< TS-Conf
    Sprinter,            ///< the Sprinter (its PLD)
    FloppyController,    ///< a floppy controller: a WD1793 / WD1772 (Beta Disk, MGT +D / DISCiPLE) or the +3's uPD765
    Every,               ///< every model (the CPU's own view)
};

/// One event kind of the catalog
struct EventKindRow
{
    GSCardEvent kind;
    EventScope scope;
    const char* description;  ///< one line: what happened
    const char* value;        ///< what the hit's value byte carries ("" = nothing)
    const char* arg;          ///< what the hit's arg (the breakpoint `port`) carries ("" = nothing)
};

/// One chip register kind of the catalog
struct ChipKindRow
{
    SoundChipKind kind;
    uint16_t first;           ///< the first register a breakpoint names (the last: SoundChipLastRegister)
    const char* description;  ///< the chip and the devices that carry it
    const char* units;        ///< what `unit` tells apart ("" = one chip)
};

/// Every event kind, in GSCardEvent order (a kind without a row: the unit test fails)
const std::vector<EventKindRow>& EventRows();
/// Every chip register kind, in SoundChipKind order
const std::vector<ChipKindRow>& ChipRows();

/// The row of a kind; null when the table has none
const EventKindRow* FindEvent(GSCardEvent kind);
/// What a scope needs, for people ("a NeoGS card")
const char* ScopeText(EventScope scope);

/// Whether a kind of the scope can fire on this machine (false without one)
bool ScopeFits(EmulatorContext* context, EventScope scope);
/// Whether a chip kind is fitted on this machine (false without one)
bool ChipFitted(EmulatorContext* context, SoundChipKind kind);

/// The catalog: `{available, events: [{name, id, cpu, side, fires, requires, description, value?, arg?}], chips:
/// [{name, id, first, last, fitted, units?, description}]}`; without a machine every `fires` / `fitted` is false and
/// `available` false
StateNode Catalog(EmulatorContext* context);
/// The catalog as text: one kind a line, the ones that cannot fire here marked "-"
std::string CatalogText(const StateNode& catalog, const std::string& newline = "\n");
}  // namespace EventKinds
