#pragma once

// Compact tool listing (schema diet) and the per-call `help` argument.
//
// An agent pays for every byte of a tool schema it loads, once as a prompt-cache write and again on every later
// request of its session (POC 057: 127-148 KB of our schemas against 3-4 KB of a minimal plugin, the whole cost gap).
// tools/list therefore carries a compact view built from the full schema at listing time: the tool description cut to
// its first sentences, property descriptions replaced by the actions they belong to (or a short first sentence),
// types / enums / defaults kept. The full text stays in the registry: a call with `help` answers it for one action or
// argument instead of running the tool. UNREAL_MCP_SCHEMAS=full lists the full schemas (old clients, schema audits).

#include <json/json.h>

#include <string>

namespace mcp
{

struct ToolDefinition;

namespace compact
{

/// Argument every tool takes in the compact listing: true (the tool's overview) or a topic - an action, an aspect or
/// an argument name. The dispatcher answers it before the tool runs
inline constexpr const char* kHelpArg = "help";

/// Longest tool description in the compact listing (cut at a sentence end)
inline constexpr size_t kMaxToolDescription = 480;

/// Longest property description in the compact listing when it names no action
inline constexpr size_t kMaxPropertyDescription = 110;

/// The budget of one tool's compact listing entry (a tool over it gets a list of core actions in mcp-compact.cpp:
/// arguments of the other actions stay out of the listing)
inline constexpr size_t kMaxToolBytes = 7000;

/// The budget of the debugging core set together (time_travel, inspect_state, control_execution, emulator_manage,
/// memory_access, load_software, debug_code): a debugging session loads about these
inline constexpr size_t kMaxCoreBytes = 32000;

/// True unless UNREAL_MCP_SCHEMAS=full
bool Enabled();

/// The compact tools/list entry of a tool: {name, description, inputSchema}
Json::Value Tool(const ToolDefinition& tool);

/// The help text of a tool: `topic` empty = the overview (description, actions, arguments by action); an action /
/// aspect = its documentation and the arguments it takes; an argument = its full description. An unknown topic answers
/// the nearest names
std::string Help(const ToolDefinition& tool, const std::string& topic);

/// Up to `count` names of `candidates` nearest to `name` (edit distance), for "unknown argument" answers
std::string NearestNames(const std::string& name, const Json::Value& properties, size_t count = 3);

} // namespace compact
} // namespace mcp
