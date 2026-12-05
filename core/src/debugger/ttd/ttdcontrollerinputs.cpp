/// @file ttdcontrollerinputs.cpp
/// @brief TimeTravelController::QueryInputs: the recorded input of a frame range on a branch's lineage (TTD Studio
/// G1). The pairing is ttdinputs.cpp's; this reads the lineage's journals under a session read.

#include "stdafx.h"

#include "timetravelcontroller.h"

#include <algorithm>
#include <chrono>

namespace ttd
{

TTDInputsResult TimeTravelController::QueryInputs(const TTDInputsQuery& query) const
{
    const auto started = std::chrono::steady_clock::now();
    // A read of the journals: a recording machine is held for it (it appends to them), nothing moves
    const SessionOperation op{*this, SessionOperation::Kind::Read};
    TTDInputsResult result;
    const uint32_t tip = query.hasBranch ? query.branch : _tip;
    if (query.hasBranch && (tip >= _lines.size() || !_lines[tip] || (tip != kTTDTrunk && !_engine->HasLine(tip))))
    {
        result.error = "Unknown branch: " + std::to_string(tip);
        return result;
    }
    if (_lines.front()->timeline.empty())
    {
        result.error = "no recorded history";
        return result;
    }
    const std::vector<TTDInputEvent> lineage = LineageInputEvents(tip);
    result = TTDCollectInputs(lineage, query);
    result.branch = tip;
    // No end given: the answer names the lineage's end (its last checkpoint, or a later event of the frame a
    // recording is in)
    if (query.toFrame == UINT64_MAX)
    {
        const ControllerLine& line = *_lines[tip];
        result.toFrame = line.timeline.empty() ? 0 : line.timeline.back().time.frame;
        if (!lineage.empty())
            result.toFrame = std::max(result.toFrame, lineage.back().time.frame);
    }
    result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return result;
}

}  // namespace ttd
