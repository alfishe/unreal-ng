#pragma once

/// @file wd1793microcode.h
/// @brief The WD1793 class as the host of its microcode engine (wd1793microcode.cpp).

#include "debugger/ttd/ttdserializable.h"
#include "microcodefdc.h"

class WD1793;

/// What the chip does to the emulator. A command's end is only noted here: the chip is in the middle of a word
class Wd1793MicrocodeHost : public Vg93Host
{
public:
    Wd1793MicrocodeHost(WD1793& owner, const std::array<FDD*, 4>& drives) : fdc(drives, *this), _owner(owner) {}

    void OnChipStep(bool in) override;
    void OnChipCommandEnd(vg93::Time time) override
    {
        ended = true;
        endTime = time;
    }
    void OnChipWriteBegin(DiskImage::Track& track, bool whole) override;
    void OnChipWriteEnd() override { wrote = true; }

    MicrocodeFdc fdc;
    bool ended = false, wrote = false;  ///< since the last MicrocodeSync()
    vg93::Time endTime = 0;

private:
    WD1793& _owner;
};

namespace ttd
{
/// The engine's state in a recording (TTDDeviceType::Vg93): registered when the engine is on, after the controller's own
/// blob, whose registers are a copy for looking at. A stopped session outlives a switch of the engine: then there is
/// nothing to save or load, and the session's configuration check says why it is not exact
class TTDVg93 : public TTDSerializable
{
public:
    explicit TTDVg93(WD1793& controller) : _controller(controller) {}

    size_t TTDStateSize() const override { return MicrocodeFdc::StateSize(); }
    void TTDSaveState(uint8_t* dst) const override;
    void TTDLoadState(const uint8_t* src) override;
    std::string TTDDeviceName() const override { return "Vg93"; }
    TTDDeviceType TTDType() const override { return TTDDeviceType::Vg93; }
    uint64_t TTDHashState() const override;
    TTDDeviceDescriptor TTDDescribe() const override;

private:
    WD1793& _controller;
};
}  // namespace ttd
