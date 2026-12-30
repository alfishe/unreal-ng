#pragma once

#include <array>

#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1772.h"

/// The WD1772 with four drives of its own, for a test that builds a controller by hand (no Emulator, no card). The drives
/// are in coreState.diskDrives[] too while it lives, for the tests that look there
class WD1772TestCUT : public WD1772CUT
{
public:
    explicit WD1772TestCUT(EmulatorContext* context) : WD1772TestCUT(context, MakeDrives(context)) {}

    ~WD1772TestCUT() override
    {
        // The drives' callbacks go first (~WD1772 would do it on dead drives). No eject: the FDD does not own the image, and
        // a test-local DiskImage may be gone already
        for (size_t i = 0; i < _own.size(); i++)
        {
            if (_context->coreState.diskDrives[i] == _own[i])
                _context->coreState.diskDrives[i] = nullptr;
            delete _own[i];
        }
        _drives = {};
        _selectedDrive = nullptr;
    }

    WD1772TestCUT(const WD1772TestCUT&) = delete;
    WD1772TestCUT& operator=(const WD1772TestCUT&) = delete;

private:
    WD1772TestCUT(EmulatorContext* context, const std::array<FDD*, 4>& drives)
        : WD1772CUT(context, drives, "wd1772"), _own(drives)
    {
    }

    static std::array<FDD*, 4> MakeDrives(EmulatorContext* context)
    {
        std::array<FDD*, 4> drives{};
        for (size_t i = 0; i < drives.size(); i++)
            drives[i] = context->coreState.diskDrives[i] = new FDD(context);
        return drives;
    }

    std::array<FDD*, 4> _own;
};
