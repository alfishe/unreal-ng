#pragma once

/// @file displaylogcontrol.h
/// @brief The `displaylog` verb (docs/emulator/analysis/display-log.md) for every surface: the WebAPI (and MCP and
/// WebSocket calls through it), the CLI, Lua and Python turn their input into an operation plus options and show the
/// reply (the waitscontrol.h pattern). The log itself: evedisplaylog.h, kept by the VDAC2 / VDAC4 card.
///
/// Operations:
///   start  [capacity hazards]  start logging the display list swaps into an empty ring of `capacity` events (4096);
///                       hazards=true: also each frame's RAM_G blocks its drawing read and the host or the coprocessor
///                       wrote in the same frame (hazard events, the host writes' PC; every frame drawn, on the CPU)
///   stop                stop; the log stays readable
///   clear               forget the events and the totals (stays on or off)
///   status              on / off, the totals: requests by source, applies, unchanged swaps, the hold histogram
///   report [last]       status plus the newest `last` events (32): machine frame and tact, the chip's frame and
///                       line, the list's version, how long the list before was held, the Z80 PC that asked
///   list [which max vertices]  the shown (or pending: which=pending) list as the chip's drawing walks it, CALL /
///                       RETURN / JUMP and MACRO followed: per word its text and the state it leaves; a vertex with
///                       its final position, handle, cell, the handle's bitmap. max: steps (2048); vertices=true:
///                       only the vertices. Works with the log off. event=N: the list logged event N left shown;
///                       frame=N: the list shown in FT812 frame N (REG_FRAMES); both from the lists the log keeps
///
/// @code
///   displaylog::Reply reply = displaylog::Execute(emulator, "report", {{"last", "64"}});
/// @endcode

#include <map>
#include <string>
#include <vector>

#include "emulator/state/statenode.h"

class Emulator;

namespace displaylog
{

using Options = std::map<std::string, std::string>;

enum class Error : uint8_t
{
    None,
    NoCard,      ///< the machine has no VDAC2 / VDAC4 card (HTTP 409)
    BadRequest,  ///< unknown operation or option, a value that does not parse (HTTP 400)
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

/// "start", "stop", "clear", "status", "report", "list"
const std::vector<std::string>& Operations();
const std::vector<std::string>& OptionsFor(const std::string& op);

Reply Execute(Emulator& emulator, const std::string& op, const Options& options = {});

}  // namespace displaylog
