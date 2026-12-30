#pragma once

/// @file microcodefdc.h
/// @brief The WD1793 on the chip's own microprogram: the engine behind the WD1793 class when the feature `fdcmicrocode`
/// is on. The class stays what the emulator sees (ports, messages, observers, history); this is the chip and its drives.
///
/// The chip is lazy: nothing runs per instruction. Whatever touches it between two port accesses has to bring it up to
/// that moment first: RunTo() before a disk, a wire or the clock changes, or before somebody looks.
///
/// Port accesses last two T-states here, as the /RE and /WE of a Beta 128 do; they are what holds DRQ and INTRQ off.

#include <array>
#include <cstdint>

#include "vg93chip.h"
#include "vg93drive.h"

class MicrocodeFdc
{
public:
    using Time = vg93::Time;

    MicrocodeFdc(const std::array<FDD*, 4>& drives, Vg93Host& host);

    /// Power-on, /MR low until port #FF is written. The board's wiring stays
    void Reset(uint64_t tstates);

    // ---- the host's ports; time in T-states of 3.5 MHz ----

    /// Register 0 status / command, 1 track, 2 sector, 3 data
    uint8_t Read(unsigned reg, uint64_t tstates);
    void Write(unsigned reg, uint8_t value, uint64_t tstates);
    /// INTRQ in bit 7, DRQ in bit 6
    uint8_t ReadSystem(uint64_t tstates);
    void WriteSystem(uint8_t value, uint64_t tstates);
    void RunTo(uint64_t tstates);

    // ---- the board ----

    void SetReadyFromHeadLoad(bool on, uint64_t tstates);
    void SetClock(FdcClockPolicy policy, FdcClock clock, FdcDataRate rate, uint64_t tstates);
    /// A disk was inserted or ejected, or write protect switched: the chip has run up to now on the old one
    void MediaChanged(uint64_t tstates);

    /// An idle chip with these registers: a snapshot file or the other engine, which have no command in flight to give.
    /// With /MR low in `system` it is a chip held in reset
    void SetIdle(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, bool stepIn, uint64_t tstates);

    // ---- looking at it, without a side effect; as of the last RunTo or access ----

    uint8_t Peek(unsigned reg) const { return _chip.Peek(reg, _last); }
    const vg93::State& Chip() const { return _chip.s; }
    const Vg93Drive::State& Lines() const { return _drive.Lines(); }
    bool HeadLoaded() const { return _chip.HeadLoad(_last); }
    bool TypeOneStatus() const { return _chip.s.type1; }
    uint64_t TStates(Time time) const { return static_cast<uint64_t>(static_cast<int64_t>(time) - _offset) / vg93::UNITS_PER_T; }

    // ---- snapshot ----

    static size_t StateSize();
    void SaveState(uint8_t* dst) const;
    /// @return false when the bytes are of another version
    bool LoadState(const uint8_t* src);

private:
    Vg93Drive _drive;
    vg93::Vg93<Vg93Drive> _chip;
    Time _last = 0;        ///< the chip has run up to here
    int64_t _offset = 0;   ///< chip time = T-states * 8 + this (a reset starts the chip at 0; its time never goes back)

    Time Now(uint64_t tstates);
    /// Pins change at the next moment: what has happened so far has seen the old ones
    template <class Change>
    void ChangePins(uint64_t tstates, Change change);
    /// The disk side as it is now: looked at before the chip runs over it
    void CheckMedia(uint64_t tstates);
};
