#pragma once

/// @file irqcontrol.h
/// @brief The `irq` verb (docs/emulator/analysis/interrupts.md) for every surface: the WebAPI (and MCP and WebSocket
/// calls through it), the CLI, Lua and Python turn their input into an operation plus options and show the reply
/// (the profilecontrol.h pattern).
///
/// Operations:
///   start  [config | file] [events max_events late_t]  start the event capture (intdiagnostics.h): the configuration
///                          as JSON text (`config`) or a file; `events` ("missed,guard_busy,late"), `max_events` and
///                          `late_t` alone or over the document's. What was captured before is forgotten
///   stop                   stop the capture; what it captured stays readable
///   reset                  zero the CPU's frame INT counters and forget the captured events
///   status                 the counters (raised, accepted, retriggered, missed by reason, masked, latency) and the
///                          capture's state
///   report [top]           status plus the newest `top` events (20) and the places pulses were lost, symbolized
///
/// The counters are always on (Z80::IntPulseStats); the capture costs nothing until started.
///
/// @code
///   irq::Reply reply = irq::Execute(emulator, "start", {{"events", "missed,late"}, {"late_t", "100"}});
/// @endcode

#include <map>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class Emulator;

namespace irq
{

using Options = std::map<std::string, std::string>;

enum class Error : uint8_t
{
    None,
    NotAvailable,  ///< no CPU / debug manager (HTTP 503)
    BadRequest,    ///< unknown operation or option, a value that does not parse, a bad configuration (HTTP 400)
    NotFound,      ///< no configuration file there (HTTP 404)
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

/// The monitor topic debug.irq: the counters, the capture's counts and its newest 8 events
StateNode MonitorNode(Emulator& emulator);

}  // namespace irq
