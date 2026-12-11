#pragma once

// MCP tool: plan - test plans (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): a JSON list of
// steps run in one go against one paused machine, answered by one report. Each action is one call of the WebAPI's
// /plan routes (PlanControl).

#include "mcp-tools.h"

namespace mcp
{

/// Registers the plan tool
void RegisterPlan(ToolRegistry& registry);

} // namespace mcp
