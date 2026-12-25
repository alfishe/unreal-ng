#pragma once

/// @file waitscontrol.h
/// @brief The `waits` verb (docs/emulator/analysis/waits.md) for every surface: the WebAPI (and MCP and WebSocket
/// calls through it), the CLI, Lua and Python turn their input into an operation plus options and show the reply
/// (the profilecontrol.h pattern).
///
/// Operations:
///   start  [max_gap sources ports]  start counting the time spent polling a status (pollmonitor.h); the counters
///                                    start from zero. max_gap: CPU T-states between two reads of one poll loop
///                                    (4096); sources: "ft812,tsconf,vdac4_link" (the default) or "all", plus "port"
///                                    when ports are named; ports: "0x27AF,0x00FE/0x00FF" (port[/mask])
///   stop                             stop; the counters stay readable
///   clear                            zero the counters (stays on or off)
///   status                           on / off, the totals, the last frame's wait
///   report [top]                     status plus the `top` statuses (20) with most wait: reads, wait T-states, the
///                                    share of the time, the last frame, the longest wait, the last value, the PCs
///
/// @code
///   waits::Reply reply = waits::Execute(emulator, "start", {{"max_gap", "2000"}});
/// @endcode

#include <map>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class Emulator;
class PollMonitor;

namespace waits
{

using Options = std::map<std::string, std::string>;

enum class Error : uint8_t
{
    None,
    NotAvailable,  ///< no debug manager (HTTP 503)
    BadRequest,    ///< unknown operation or option, a value that does not parse (HTTP 400)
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

/// "start", "stop", "clear", "status", "report"
const std::vector<std::string>& Operations();
const std::vector<std::string>& OptionsFor(const std::string& op);

Reply Execute(Emulator& emulator, const std::string& op, const Options& options = {});

/// The name of a status for the reports: "REG_DLSWAP", "DMA_STATUS", "buffer +0", "#00FE"
std::string StatusName(uint8_t source, uint32_t address);

/// The frame cost's block (GET /frame_cost) while the accounting is on: the last frame's wait and work. Null object
/// when off
StateNode FrameCostNode(Emulator& emulator);

}  // namespace waits
