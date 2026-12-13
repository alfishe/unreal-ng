#pragma once

// MCP tool: peephole - peephole hints from executed code (docs/emulator/analysis/peephole.md): instructions that did
// work the code did not need on every execution seen, ranked by what they would save. Each action is one call of the
// WebAPI's /peephole routes (peephole::Execute).

#include "mcp-tools.h"

namespace mcp
{

/// Registers the peephole tool
void RegisterPeephole(ToolRegistry& registry);

} // namespace mcp
