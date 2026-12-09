#pragma once

/// @file profilesigner.h
/// @brief The controller manager's signature hook (C6, D7) over this library: a loaded program's signatures, file hash
/// and TR-DOS file set as the game profiles match them (controllers::HostInputSession)

#ifdef ENABLE_CONTROLLERS

#include "emulator/io/controllers/hostinputsession.h"

namespace unrealng::swsignature
{

/// A file on disk (ComputeFile) and the bytes the guest read (Compute) into a ProfileContext
controllers::ProgramSigner ProfileSigner();

}  // namespace unrealng::swsignature

#endif  // ENABLE_CONTROLLERS
