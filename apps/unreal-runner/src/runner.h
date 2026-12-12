#pragma once

/// @file runner.h
/// @brief unreal-runner's run: one machine on this thread (never StartAsync), the media, the budget or the plan, the
/// outputs, the status document and the exit code. Reference: docs/emulator/tools/unreal-runner.md

#include <iosfwd>
#include <string>
#include <vector>

#include "runneroptions.h"

namespace runner
{

/// Before anything runs: no two outputs on one path, no output on an input (path, symlink, hard link). False with
/// `error` (exit 4)
bool CheckOutputPaths(const std::vector<std::string>& inputs, const std::vector<std::string>& outputs,
                      std::string& error);

/// The whole run; returns the exit code. `out`: the one-line summary (and the plan's report text), `err`: refusals
int Run(const Options& options, std::ostream& out, std::ostream& err);

}  // namespace runner
