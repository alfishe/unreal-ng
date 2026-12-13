#pragma once

// MCP tool: irq - frame INT diagnostics (docs/emulator/analysis/interrupts.md): the always-on pulse counters (raised,
// accepted, missed with the reason, latency) and the optional event capture (missed pulses with the CPU state, guards,
// late acceptances). Each action is one call of the WebAPI's /irq routes (irq::Execute).

#include "mcp-tools.h"

namespace mcp
{

/// Registers the irq tool
void RegisterIrq(ToolRegistry& registry);

} // namespace mcp
