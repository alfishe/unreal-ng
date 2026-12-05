#pragma once

/// @file ttdinputs.h
/// @brief The recorded input of a frame range (TTD Studio G1, docs/inprogress/2026-12-02-ttd-studio/README.md §8):
/// the input journal's events on a branch's lineage, each with its device and the controls it pressed or released,
/// and the holds paired into spans (a control from its press to its release).
///
/// A device is what the event reaches: "keyboard" (the ZX matrix, Key and KeyboardReset), "pc-keyboard" (PcKey),
/// "kempston" (Joystick), "mouse" (the Kempston mouse), "next-pad-left" / "next-pad-right" (NextPad),
/// "connector-<n>" (ConnectorState), "host-keys" (the ZX keys host controllers hold), "panel" (front-panel switches),
/// "gs" (General Sound host stimuli), "net" (the virtual network), "midi". The kinds that write a whole state (a
/// joystick byte, a pad, a connector, a half-row of host keys, the mouse buttons) are compared with the device's
/// state before: the bits that went up are presses, those that went down releases.
///
/// Worked example: Q pressed at 120:300 and released at 131:41000, the Kempston fire held from 125:10 to the end of
/// the history. inputs from 100 to 200 answers the events (Q down, fire down, Q up) and two spans: keyboard Q
/// 120:300..131:41000 and kempston fire 125:10.. (held). From 126 to 130 it answers no event and the same two spans:
/// both are held there.

#include <cstdint>
#include <string>
#include <vector>

#include "debugger/ttd/ttdcheckpoint.h"     // TTDTimePoint
#include "debugger/ttd/ttdinputjournal.h"

namespace ttd
{

/// "key", "mouse-move", ... "gs-read-data" (empty for a value out of range)
const char* TTDInputKindName(TTDInputKind kind);
/// The reverse; false for an unknown name
bool TTDInputKindByName(const std::string& name, TTDInputKind& out);

struct TTDInputsQuery
{
    uint64_t fromFrame = 0;
    uint64_t toFrame = UINT64_MAX;      ///< inclusive
    bool hasBranch = false;             ///< else the active branch
    uint32_t branch = 0;
    uint64_t kinds = 0;                 ///< bit per TTDInputKind; 0 = every kind
    uint32_t limit = 1000;              ///< events and spans, each

    static constexpr uint32_t kMaxLimit = 100000;
};

/// One journaled event
struct TTDInputsEvent
{
    TTDTimePoint time;
    TTDInputKind kind = TTDInputKind::Key;
    std::string device;
    std::vector<std::string> pressed;   ///< the controls it pressed (a key, a button, a switch turned on)
    std::vector<std::string> released;  ///< the controls it released
    bool hasState = false;
    uint32_t state = 0;                 ///< a whole-state kind's value as written (the mouse buttons active low)
    int32_t dx = 0;                     ///< mouse-move: the move; mouse-counters: x
    int32_t dy = 0;                     ///< mouse-move: the move (+y up); mouse-counters: y
    int32_t wheel = 0;                  ///< mouse-wheel: notches
    bool hasValue = false;
    uint8_t value = 0;                  ///< gs-command / gs-data: the byte
    uint32_t netIndex = 0;              ///< net-event / net-frame: the record in the journal's network table
};

/// A control held from a press to its release
struct TTDInputsSpan
{
    std::string device;
    std::string control;
    TTDTimePoint from;
    TTDTimePoint to;
    bool held = false;                  ///< not released before the history's end (to is meaningless)
};

struct TTDInputsResult
{
    std::string error;
    uint32_t branch = 0;
    uint64_t fromFrame = 0;
    uint64_t toFrame = 0;
    uint64_t eventCount = 0;            ///< in the range, of the kinds asked for
    std::vector<TTDInputsEvent> events; ///< the first `limit` of them
    std::vector<TTDInputsSpan> spans;   ///< overlapping the range, by start; the first `limit`
    bool moreSpans = false;
    std::vector<std::string> devices;   ///< the devices of the events and spans answered, in first use order
    double ms = 0;
};

/// The events and spans of @p lineage (a branch's whole input in time order) in the query's range. The spans are
/// paired over the whole lineage, so a hold that began before the range is answered with its real press. A release
/// without a recorded press (a key held when the recording started, a release of a key that was up) makes no span,
/// as explain-frame's held keys
TTDInputsResult TTDCollectInputs(const std::vector<TTDInputEvent>& lineage, const TTDInputsQuery& query);

}  // namespace ttd
