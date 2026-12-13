#pragma once

/// @file peepholecontrol.h
/// @brief The `peephole` verb (docs/emulator/analysis/peephole.md) for every surface: the WebAPI (and MCP and
/// WebSocket calls through it), the CLI, Lua and Python turn their input into an operation plus options and show the
/// reply (the profilecontrol.h pattern).
///
/// Operations:
///   start  [max_sites replay reset profile min_ratio]  switch the analyzer on (the CPU held for the switch): the
///                          sites seen so far stay unless reset=true or max_sites changes; profile / min_ratio are the
///                          report's defaults from now
///   stop                   switch it off; the sites stay readable
///   reset                  forget every site
///   status                 the totals
///   report [top profile min_ratio smc]  the findings ranked by what they would save: speed (T-states saved over
///                          the run, default both), size (bytes); min_ratio (1.0): the share of executions the pattern
///                          held on; smc=true lists the sites whose bytes changed too
///
/// @code
///   peephole::Reply reply = peephole::Execute(emulator, "report", {{"top", "10"}});
/// @endcode

#include <map>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class Emulator;

namespace peephole
{

using Options = std::map<std::string, std::string>;

enum class Error : uint8_t
{
    None,
    NotAvailable,  ///< no debug manager / analyzer (HTTP 503)
    BadRequest,    ///< unknown operation or option, a value that does not parse (HTTP 400)
    Conflict,      ///< not possible now (HTTP 409)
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

/// "start", "stop", "reset", "status", "report"
const std::vector<std::string>& Operations();
const std::vector<std::string>& OptionsFor(const std::string& op);

Reply Execute(Emulator& emulator, const std::string& op, const Options& options = {});

}  // namespace peephole
