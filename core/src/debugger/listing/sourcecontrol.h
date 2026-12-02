#pragma once
/// @file sourcecontrol.h
/// @brief The one place that implements the source-level debug info verbs for every surface
/// (docs/inprogress/2026-09-21-devtools-roadmap/phase1-debuginfo-plan.md §3.3): WebAPI (and MCP through it), CLI, Lua
/// and Python only turn their input into a call and the reply into their output, so the fields, refusals and texts
/// cannot drift apart. Stepping by source line is RunControl's (StepLine, RunToLine), with the line nodes made here.
///
/// Verbs:
///   Load(path)               an sjasmplus listing (.lst) or SLD (--sld), and the other file of the build beside it
///   SourceAt(address, n)     the source line of the byte the CPU sees at an address, n lines around it
///   Status()                 what is loaded and the build's bytes against memory
///
/// A line node: line, file, has_code, address, address_end, size, source; with an SLD: page, column, column_end,
/// macro_file, macro_line (where the instruction was defined); check: "match" / "differs" / "unchecked" and stale
/// (the bytes in memory are not the build's) for the byte asked about.
#include <cstdint>
#include <string>

#include "emulator/state/statenode.h"

class EmulatorContext;
class ListingParser;
struct ListingLine;
struct ListingSource;

enum class SourceControlError : uint8_t
{
    None,
    NotAvailable,  ///< no debug manager (HTTP 500)
    BadRequest,    ///< a file that cannot be read or holds no debug info (HTTP 400)
    NotFound,      ///< no line covers the address (HTTP 404)
    Conflict,      ///< nothing loaded (HTTP 409)
};

struct SourceReply
{
    SourceControlError error = SourceControlError::None;
    std::string message;  ///< one sentence a user can act on; every surface shows it verbatim
    StateNode body = StateNode::Object();
    bool Ok() const { return error == SourceControlError::None; }
    /// Success: the body. Failure: {"error": <phrase>, "message": ...} then the body's fields (hint)
    StateNode ToValue() const;
    int HttpStatus() const;
};

class SourceControl
{
public:
    explicit SourceControl(EmulatorContext* context);

    SourceReply Load(const std::string& path);
    SourceReply SourceAt(uint16_t address, int context = 5);
    SourceReply Status();

    /// A line of the loaded debug info (the step and run replies use it too); with `at`, its fields for that byte
    static StateNode LineNode(const ListingLine& line, const ListingParser& parser, const ListingSource* at = nullptr);

private:
    /// The parser, or a reply refusing: NotAvailable without one, Conflict when `loaded` is asked and nothing is
    ListingParser* Parser(SourceReply& refusal, bool loaded) const;

    EmulatorContext* _context = nullptr;
};
