#pragma once

/// @file invariantcontrol.h
/// @brief The `invariants` verb (docs/emulator/analysis/invariants.md) for every surface: the WebAPI (and MCP and
/// WebSocket calls through it), the CLI, Lua and Python turn their input into an operation plus options and show the
/// reply. Options, refusals, the answer's fields and its text live here (the profilecontrol.h pattern).
///
/// Operations:
///   load  file | rules     arm a rule file (JSON or Inspeccy .inv) from a path, or its text; replaces the rules and
///                          the violations
///   list                   the rules with their ranges, actions and violation counts, and the totals
///   clear                  remove the rules, their taps and the violations
///   violations [since limit]  the records from index since (0) on, at most limit (100, at most 10000); `next` is
///                          the index to poll from
///
/// @code
///   invariants::Reply reply = invariants::Execute(emulator, "load", {{"file", "rules.json"}});
/// @endcode

#include <map>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class Emulator;

namespace invariants
{

using Options = std::map<std::string, std::string>;

enum class Error : uint8_t
{
    None,
    NotAvailable,  ///< no debugger on this instance (HTTP 503)
    BadRequest,    ///< unknown operation or option, a rule file that does not parse (HTTP 400)
    NotFound,      ///< no such file (HTTP 404)
};

int ErrorHttpStatus(Error error);
const char* ErrorPhrase(Error error);

struct Reply
{
    Error error = Error::None;
    std::string message;
    std::string text;
    StateNode body = StateNode::Object();

    bool Ok() const { return error == Error::None; }
    StateNode ToValue() const;
    int HttpStatus() const { return ErrorHttpStatus(error); }
};

/// "load", "list", "clear", "violations"
const std::vector<std::string>& Operations();
/// The option names an operation takes (empty for an unknown one)
const std::vector<std::string>& OptionsFor(const std::string& op);

/// Check the operation and its options, then run it. load / clear change taps (the CPU is held for that)
Reply Execute(Emulator& emulator, const std::string& op, const Options& options = {});

}  // namespace invariants
