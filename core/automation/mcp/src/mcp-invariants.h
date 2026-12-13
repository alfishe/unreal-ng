#pragma once

// MCP tool: invariants - live invariants (docs/emulator/analysis/invariants.md): rules a program must keep while it
// runs (readonly ranges, execution only in ranges, SP bounds, no read before write), checked by breakpoint taps, with
// a record per violation. Each action is one call of the WebAPI's /invariants routes (invariants::Execute).

#include "mcp-tools.h"

namespace mcp
{

/// Registers the invariants tool
void RegisterInvariants(ToolRegistry& registry);

} // namespace mcp
