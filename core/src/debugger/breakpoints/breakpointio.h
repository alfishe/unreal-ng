#pragma once

/// @file breakpointio.h
/// @brief Breakpoint import / export (debugger model protocol §4.3, §6.3): the user's breakpoints of every CPU as one
/// versioned JSON document, and back. The one serializer every surface uses (CLI, Lua, Python, MCP, REST,
/// WebSocket); no surface builds or reads the document itself.
///
/// The document:
///
///     {"format": "unreal-ng-breakpoints", "version": 1, "breakpoints": [
///      {"cpu": "main", "type": "memory", "access": ["exec"], "address": "0x8000", "condition": "(A == 7)",
///       "group": "loop", "note": "main loop", "enabled": true},
///      {"cpu": "gs", "type": "port", "access": ["in"], "address": "0x0002", "port_mask": "0x00FF", "enabled": false}
///     ]}
///
/// Entry fields (docs/emulator/design/debugger/breakpoints-and-traces.md, "Import and export"): `cpu` main | gs | ms;
/// `type` memory | port | nextreg | keyboard | beam | copper | magic | event | chipreg; `access` the accesses watched
/// (memory: exec, read, write; port: in, out; nextreg: read, write); `address`, `address_end` (inclusive; numbers or
/// "0x..", "#..", "$.." text); `page` ("ram5", "rom0", "vram3", "divmmc2", ...), `page_offset`, `slot_only`;
/// `port_mask`; `doors`, `value`, `value_mask` (nextreg, event, chipreg); `hc` (beam); `opcode` ed_ff | dd_01 (magic);
/// `key`, `on` (keyboard); `event` (event); `chip`, `unit` (chipreg); `condition` (the Unreal language);
/// `hit_mode` + `hit_target`; `stop` false + `hit_log` + `hit_log_keep` (a breakpoint that only counts); `group`,
/// `note`, `enabled`. Ids and hit counts are not part of it: an import gets new ids.

#include <cstddef>
#include <string>
#include <vector>

#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/breakpoints/breakpointselection.h"
#include "debugger/targets/debugcpuid.h"
#include "emulator/state/statenode.h"

class EmulatorContext;

namespace BreakpointIO
{
inline constexpr const char* kFormat = "unreal-ng-breakpoints";
inline constexpr int kVersion = 1;

/// Which breakpoints an export writes and an import reads (and, with replace, clears first): one CPU or all of them,
/// and a selection (BreakpointSelection: all, a kind, group:<name>; an id only on export)
struct Scope
{
    std::string cpu;     ///< "" all CPUs, else main | gs | ms
    std::string select;  ///< "" all, else BreakpointSelection's text form
};

/// One refused entry of an import: its index in "breakpoints" (0-based), the error code (debugerror.h) and why
struct EntryError
{
    size_t index = 0;
    std::string code;
    std::string message;
};

/// The answer of every call. ok false: `code` (debugerror.h) and `message`; an import's per-entry refusals in
/// `errors`. `body` the document (export) or the import's outcome; on failure the same shape with ok false
struct Reply
{
    bool ok = false;
    std::string code;
    std::string message;
    std::vector<EntryError> errors;
    StateNode body;
};

/// The user's breakpoints in `scope` as the document
Reply Export(EmulatorContext* context, const Scope& scope = {});
/// The document `document` into the breakpoints of `scope` (entries outside it are skipped). Every entry is checked
/// first (its fields, its CPU there now: a card CPU without its card is cpu_unavailable, the machine's checks of
/// BreakpointManager::ValidateSpec): one refused entry and nothing is added or removed. Then `replace` removes the
/// user breakpoints of the scope and the entries are added. body: {ok, imported, removed, skipped, ids: [{index, cpu,
/// id}]}; refused: {ok: false, error, code, errors: [{index, code, message}]}
Reply Import(EmulatorContext* context, const StateNode& document, const Scope& scope = {}, bool replace = false);
/// The same from JSON text
Reply ImportText(EmulatorContext* context, const std::string& text, const Scope& scope = {}, bool replace = false);

/// Export into a file (`body`: {ok, path, count}) / import from a file (Import's body plus path)
Reply ExportFile(EmulatorContext* context, const std::string& path, const Scope& scope = {});
Reply ImportFile(EmulatorContext* context, const std::string& path, const Scope& scope = {}, bool replace = false);

/// The document as text: the header, then one entry per line (a file diffs line by line)
std::string DocumentText(const StateNode& document);

/// One breakpoint as an entry of the document
StateNode Entry(const BreakpointDescriptor& breakpoint, DebugCpuId cpu);
}  // namespace BreakpointIO
