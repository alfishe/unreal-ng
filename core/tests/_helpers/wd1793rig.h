#pragma once

#include <memory>
#include <vector>

#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"

/// A WD1793 built by hand (no Emulator) on a context with a Core and a Z80, used through its registers as a program does. It
/// frees the four drives the constructor makes, which an Emulator would do. The images are the test's
class WD1793Rig
{
public:
    explicit WD1793Rig(EmulatorContext* context) : _fdc(std::make_unique<WD1793>(context)), fdc(*_fdc), _context(context) {}
    ~WD1793Rig()
    {
        _fdc.reset();
        for (FDD*& drive : _context->coreState.diskDrives)
        {
            delete drive;
            drive = nullptr;
        }
    }
    WD1793Rig(const WD1793Rig&) = delete;
    WD1793Rig& operator=(const WD1793Rig&) = delete;

    void Pass(uint64_t tstates) { _context->emulatorState.t_states += tstates; }

    /// A write and the time a program spends before the next one: the chip takes a register within 8 us
    void Out(uint16_t port, uint8_t value)
    {
        fdc.portDeviceOutMethod(port, value);
        Pass(port == WD1793::PORT_1F ? 80 : 32);
    }

    /// Run a command to its INTRQ (at most 8 revolutions), taking every byte it offers, up to `limit`
    std::vector<uint8_t> Command(uint8_t command, size_t limit = SIZE_MAX)
    {
        fdc.portDeviceInMethod(WD1793::PORT_1F);
        Out(WD1793::PORT_1F, command);
        std::vector<uint8_t> bytes;
        for (uint64_t t = 0; t < 8 * 700'000 && bytes.size() < limit; t += 10)
        {
            Pass(10);
            const uint8_t lines = fdc.portDeviceInMethod(WD1793::PORT_FF);
            if (lines & WD1793::INTRQ)
                break;
            if (lines & WD1793::DRQ)
                bytes.push_back(fdc.portDeviceInMethod(WD1793::PORT_7F));
        }
        return bytes;
    }

    /// Drive A out of reset with this disk, the head loaded on the cylinder
    void Prepare(DiskImage* image, uint8_t cylinder, uint8_t side)
    {
        fdc.getDrive()->insertDisk(image);
        Out(WD1793::PORT_FF, side ? 0x2C : 0x3C);
        Pass(700'000);
        Command(0x08);  // RESTORE, h = 1
        Out(WD1793::PORT_7F, cylinder);
        Command(0x18);  // SEEK, h = 1
    }

private:
    std::unique_ptr<WD1793> _fdc;

public:
    WD1793& fdc;

private:
    EmulatorContext* _context;
};
