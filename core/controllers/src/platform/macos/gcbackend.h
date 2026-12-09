#pragma once

/// @file gcbackend.h
/// @brief The iOS backend (docs/inprogress/2026-09-19-ios-integration/ios-gamecontroller-design.md §3.2):
/// GameController.framework alone, through GcCompanion. iOS has no IOHID for apps, so every pad is a `gc:` device
/// (gcnames.h) with GameController's input (GcPad), and its motors, light and battery. macOS keeps IOHID as the primary
/// with the companion next to it (iohidbackend.cpp); it compiles this backend too but does not create it.

#include <memory>

#include "hostbackend.h"

namespace controllers
{

std::unique_ptr<IBackend> CreateGameControllerBackend();

}  // namespace controllers
