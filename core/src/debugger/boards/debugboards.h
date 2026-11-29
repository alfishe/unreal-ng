#pragma once

/// @file debugboards.h
/// @brief Device boards (debugger-model widget catalog §4, protocol §3.10 / §6.4): a device's hardware state as data,
/// a layout of columns -> groups -> controls with their values, which any front-end renders with one generic renderer.
///
/// Boards are built on read from the device's report getters (side-effect free, the same data as `DeviceState`); a
/// board's actions are requests through the device's managers (an SD card insert goes through the media manager's
/// slot `sd.ngs`). Every plane calls these: WebAPI `/debug/boards`, CLI `board`, MCP, Lua and Python.
///
/// Two sources: the hand-written device boards (the GS-slot card's `gs`, `neogs*`, `gs_stats`; `source` "device"),
/// and a board for every available report of the device catalog (`DeviceState::CatalogEntries`; `source` "catalog"),
/// converted by one generic converter (CatalogBoard) with no per-device code. A catalog board's id is the catalog id
/// ("screen", "fdc", "next-regs"); the catalog reports a hand-written board covers are not converted (CatalogCovered).

#include <cstdint>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class EmulatorContext;

namespace DeviceState
{
struct ReportEntry;
}

/// Builds one board (the schema of widget catalog §4): `{id, title, device, cpu, available, columns[{groups[{title,
/// raw, controls[{id, label, type, value, names / values / min / max, note}]}]}], actions[{id, title, param}]}`
class DebugBoardBuilder
{
public:
    DebugBoardBuilder(std::string id, std::string title, std::string device, std::string cpu, bool available = true);

    DebugBoardBuilder& Column();
    /// A group in the current column; @p raw is the register shown next to the title ("GSCFG0=#05")
    DebugBoardBuilder& Group(const std::string& title, const std::string& raw = "");

    DebugBoardBuilder& Hex8(const std::string& id, const std::string& label, uint8_t value, const std::string& note = "");
    DebugBoardBuilder& Hex16(const std::string& id, const std::string& label, uint16_t value, const std::string& note = "");
    /// A 21-bit card address (NeoGS DMA)
    DebugBoardBuilder& Hex21(const std::string& id, const std::string& label, uint32_t value, const std::string& note = "");
    DebugBoardBuilder& Dec(const std::string& id, const std::string& label, int64_t value, const std::string& note = "");
    DebugBoardBuilder& Counter(const std::string& id, const std::string& label, uint64_t value, const std::string& note = "");
    DebugBoardBuilder& Rate(const std::string& id, const std::string& label, double value, const std::string& note = "");
    DebugBoardBuilder& Bool(const std::string& id, const std::string& label, bool value, const std::string& note = "");
    DebugBoardBuilder& Led(const std::string& id, const std::string& label, bool value, const std::string& note = "");
    DebugBoardBuilder& Text(const std::string& id, const std::string& label, const std::string& value, const std::string& note = "");
    /// A register with its bits named, bit 0 first ("" = unused bit)
    DebugBoardBuilder& Bits(const std::string& id, const std::string& label, uint8_t value, const std::vector<std::string>& names,
                            const std::string& note = "");
    DebugBoardBuilder& Enum(const std::string& id, const std::string& label, const std::string& value,
                            const std::vector<std::string>& values, const std::string& note = "");
    DebugBoardBuilder& Bar(const std::string& id, const std::string& label, int64_t value, int64_t min, int64_t max,
                           const std::string& note = "");

    /// An action the board offers; @p param names its argument ("" = none)
    DebugBoardBuilder& Action(const std::string& id, const std::string& title, const std::string& param = "");

    const std::string& Id() const { return _id; }
    /// The layout with the values; @p valuesOnly: `{id, available, values{control: value}}`
    StateNode Build(bool valuesOnly) const;
    /// The list entry: `{id, title, device, cpu, available, actions[]}`
    StateNode Summary() const;

private:
    StateNode& Add(const std::string& id, const std::string& label, const char* type, StateNode value, const std::string& note);

    std::string _id, _title, _device, _cpu;
    bool _available;
    StateNode _columns = StateNode::Array();
    StateNode _actions = StateNode::Array();
    std::vector<std::pair<std::string, StateNode>> _values;
};

/// What the planes get from a board read or action (CLI, Lua, Python, WebAPI; MCP through the WebAPI)
struct DebugBoardReply
{
    int status = 200;   ///< as HTTP: 404 no such board / action, 400 a missing argument, 409 refused (TTD), 422 failed
    StateNode body;     ///< the list, the board, the action's result, or {error}
    std::string text;   ///< the same for people
};

namespace DebugBoards
{
/// Every board the machine has now: `{boards: [summary...]}`
DebugBoardReply List(EmulatorContext* context);
/// One board, its layout and values (or the values only)
DebugBoardReply Read(EmulatorContext* context, const std::string& id, bool valuesOnly = false);
/// A board's action: `neogs_sd` insert <path> / eject, `neogs_flash` save
DebugBoardReply Action(EmulatorContext* context, const std::string& id, const std::string& action, const std::string& arg);

/// The boards as built now (tests; the planes use List / Read). @p statsBoard "": the statistics board `gs_stats`
/// without its values (reading them turns the stats publishing on), "gs_stats" with them
std::vector<DebugBoardBuilder> Build(EmulatorContext* context, const std::string& statsBoard = "gs_stats");
/// A board (Build's layout) as lines: "group: label value ..."
std::string Text(const StateNode& board);

/// The caps of the catalog converter: the elements of an array of objects shown as groups, the items of an array of
/// scalars shown in its text, the controls of one board. What a cap leaves out is said on the board ("not shown")
constexpr size_t kCatalogArrayGroups = 16;
constexpr size_t kCatalogArrayItems = 64;
constexpr size_t kCatalogControls = 1024;

/// A catalog report as a board (id = the catalog id, cpu by the report: gs-* the card's, ms-gs-* the ZX-MultiSound
/// GS's, the others main): the report's scalars become controls by type (bool -> bool; an integer -> hex8 / hex16 /
/// hex21 when the report gives its `<name>_hex` text (that text is then not repeated) or the name is an address
/// (`pc`, `sp`, `port`, `address`, `addr`, `vector`, `*_addr`, `*_address`, `*_port`, `*_pc`, `*_vector`) and the value
/// fits, else dec; a double -> text; a string -> text); the top level's scalars form the group "general", every
/// nested object a group titled by its path ("config.turbosound"), every element of an array of objects a group
/// ("chips[0]") up to kCatalogArrayGroups; an array of scalars is one text control ("1 2 3"); control ids are the
/// paths ("config.chip_model", "chips[0].volume"). `available` becomes the board's, the summary its `device`
DebugBoardBuilder CatalogBoard(const DeviceState::ReportEntry& entry, const StateNode& report);
/// The catalog reports a hand-written board covers, never converted: `gs` (the card boards `gs` / `neogs*`),
/// `gs-stats` (the board `gs_stats`), `ms-gs-stats` (reading the statistics turns their publishing on and may wait for
/// a frame: not a side-effect free read)
bool CatalogCovered(const std::string& id);
} // namespace DebugBoards
