#pragma once

/// @file plancontrol.h
/// @brief The `plan` verb every plane calls (CLI `plan run|validate`, Lua / Python `plan_run` / `plan_validate`, REST
/// `POST /plan/run|validate`, MCP `plan`, WebSocket): the plan from JSON text or a file, parsed, validated against the
/// machine, run on the caller's thread, answered as one report (plan.h). The machine must be paused (or never
/// started): a plan on a running machine is refused (409), as nothing else may drive it meanwhile.

#include <string>

#include "emulator/execution/executionarbiter.h"
#include "emulator/state/statenode.h"

class Emulator;

namespace plan
{

struct ControlOutcome
{
    int status = 200;     ///< 200 (ran or validated; the report's `ok` says whether it passed), 400, 404, 409
    std::string code;     ///< "" on 200; invalid_argument, not_found, conflict
    StateNode body = StateNode::Object();  ///< the report (ReportNode), or {ok: false, error}
    std::string text;     ///< ReportText, or the refusal
};

/// `plan`: JSON text (it starts with '{') or a file path. `validateOnly`: parse and validate, run nothing.
/// `outPath` (optional): the report's JSON is also written there. `requester` (a plane's session): refused 409 while
/// another surface holds run control (RunControl::HeldByOther); null (in-process scripts, tests): not checked
ControlOutcome Control(Emulator* emulator, const std::string& plan, bool validateOnly, const std::string& outPath = "",
                       const execution::Requester* requester = nullptr);

}  // namespace plan
