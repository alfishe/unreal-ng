#pragma once

/// @file wd1793.h
/// @brief The Beta 128's floppy controller: a WD1793 (KR1818VG93) that runs the chip's own microprogram, and the board's
/// system register. Design: docs/emulator/design/io/fdc/wd1793-microcode-engine.md

#include <functional>

#include "emulator/ports/portdecoder.h"
#include "microcodefdc.h"
#include "wdcontroller.h"

class IWD1793Observer;

/// The chip (MicrocodeFdc) is brought up to the time whenever something looks at it or changes one of its pins, so it costs
/// nothing per instruction. This class is its host: ports, messages, observers, history, and the registers as last seen
class WD1793 : public WdController, public PortDevice, private Vg93Host
{
    /// region <Constants>
public:
    // Decoded port addresses (the address lines are matched by the platform's port decoder)
    static constexpr uint16_t PORT_1F = 0x001F;  ///< write: command; read: status
    static constexpr uint16_t PORT_3F = 0x003F;  ///< track
    static constexpr uint16_t PORT_5F = 0x005F;  ///< sector
    static constexpr uint16_t PORT_7F = 0x007F;  ///< data
    static constexpr uint16_t PORT_FF = 0x00FF;  ///< write: Beta 128 system register; read: DRQ (bit 6), INTRQ (bit 7)

    /// Step periods by the bits r1 r0 of a Type I command
    static constexpr uint8_t STEP_TIMINGS_MS_1MHZ[] = {6, 12, 20, 30};
    static constexpr uint8_t STEP_TIMINGS_MS_2MHZ[] = {3, 6, 10, 15};
    /// endregion </Constants>

    /// region <Constructors / destructors>
public:
    /// With the four drives of coreState.diskDrives[], created here (the Emulator owns and deletes them)
    explicit WD1793(EmulatorContext* context);
    ~WD1793() override;
    /// endregion </Constructors / destructors>

    /// region <The chip and the board>
public:
    void reset() override;
    uint8_t ReadRegister(uint8_t reg) override;
    void WriteRegister(uint8_t reg, uint8_t value) override;
    uint8_t PeekRegister(uint8_t reg) const override { return _chip.Peek(reg & 3); }
    bool HasTypeOneStatus() const override { return _chip.TypeOneStatus(); }

    uint8_t portDeviceInMethod(uint16_t port) override;
    void portDeviceOutMethod(uint16_t port, uint8_t value) override;
    bool attachToPorts();
    void detachFromPorts();

    /// The Beta 128 system register as last written to #FF: drive, /reset, HLT, side, density
    uint8_t getBeta128Register() const { return _chip.Lines().system; }
    /// Density of the system register bit 6: 0 = double (MFM), 1 = single (FM)
    bool isDoubleDensityMode() const override { return (getBeta128Register() & 0x40) == 0; }

    /// The HLD pin: the head is loaded. It is the motor on the Beta 128. Asked between port accesses (the Profi's clock
    /// follows the pin), so it is the pin of now
    bool IsHeadLoaded() const;
    /// The chip up to now, and what the emulator shows of it
    void CatchUp();
    const MicrocodeFdc& Chip() const { return _chip; }
    void handleFrameEnd() { CatchUp(); }

    /// Registers from a snapshot file (it has no transfer in progress to give): the chip goes idle
    void RestoreSnapshotRegisters(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, bool stepIn);

    /// Fast disk trap: hands the rest of the current READ SECTOR (the byte pending in the data register too) to the consumer.
    /// False: no such transfer
    bool drainSectorRead(const std::function<void(uint8_t byte)>& consumer);
    /// Follow the feature `fastdisk` (FeatureManager::onFeatureChanged, Core)
    void ApplyConfiguration();
    /// endregion </The chip and the board>

    /// region <The board's wiring: set by the machine>
public:
    /// Who drives CLK
    void SetClockPolicy(FdcClockPolicy policy);
    FdcClockPolicy GetClockPolicy() const { return static_cast<FdcClockPolicy>(_chip.Lines().clockPolicy); }
    FdcClock GetClock() const { return _chip.Lines().clkPeriod == 14 ? FdcClock::Clock2MHz : FdcClock::Clock1MHz; }
    /// The rate the data separator reads at: 250 kbit/s (Beta 128), 500 (the Sprinter's 1.44 MB)
    FdcDataRate GetDataRate() const { return _chip.Lines().rate500 ? FdcDataRate::Rate500Kbps : FdcDataRate::Rate250Kbps; }
    /// Clock and separator rate of a machine with a latch for them (the Sprinter's port #BD: 720 KB or 1.44 MB). At 250
    /// kbit/s its PLD also runs the chip at 2 MHz from a STEP pulse, or from 1.44 MB before, until the read or write gate
    /// opens. False, and nothing changes, under another policy
    bool SetLatchedClock(FdcClock clock, FdcDataRate rate);
    /// READY is wired to HLD (every Beta 128 board): the drive is ready while the head is loaded. Off: ready with a disk
    void SetReadyFromHeadLoad(bool on);
    /// The chip takes a written register within two microwords (8 us at 1 MHz) and has one input latch: a write that comes
    /// earlier replaces the one before. A board with a faster CPU whose own software writes a register and the command back
    /// to back has to keep them apart. True: a write waits until the chip has the one before it
    void SetRegisterWriteHold(bool on) { _holdRegisterWrites = on; }

    /// The machine's default, or what [Beta128] TurboVG= asks for (-1 = nothing). A latched clock stays
    static FdcClockPolicy ResolveClockPolicy(FdcClockPolicy machineDefault, int turboVgOverride);
    static const char* ClockPolicyName(FdcClockPolicy policy);
    /// endregion </The board's wiring>

    /// region <Observers>
public:
    void addObserver(IWD1793Observer* observer);
    void removeObserver(IWD1793Observer* observer);
    /// The head's step pulses since the last call (haptics), with the step period of the last one in ms
    uint16_t TakeHapticSteps(uint8_t& stepMs);
    /// endregion </Observers>

    /// region <TTDSerializable>
public:
    /// The registers as last seen, the chip and the board's lines, the four drives
    size_t TTDStateSize() const override;
    void TTDSaveState(uint8_t* dst) const override;
    void TTDLoadState(const uint8_t* src) override;
    ttd::PeripheralId TTDPeripheralId() const override { return ttd::PeripheralId::BetaDisk; }
    std::string TTDDeviceName() const override { return "WD1793"; }
    ttd::TTDDeviceDescriptor TTDDescribe() const override;
    void TTDDescribeFields(ttd::TTDStateFieldList& out) const override;
    /// endregion </TTDSerializable>

private:
    static std::array<FDD*, 4> CreateDrives(EmulatorContext* context);
    void onDiskChanged(FDD* drive) override;
    uint8_t ReadSystem();
    void WriteSystem(uint8_t value);
    /// Fast disk: a program that asks while the chip works gets the answer it waits for. Only then, so the chip is never
    /// ahead of a program that is still getting ready for the data
    void SkipWait();
    void SetClock(FdcClockPolicy policy, FdcClock clock, FdcDataRate rate);
    /// The fields the emulator looks at follow the chip; what ended since the last time is told
    void Sync();
    void ReportCommandEnd();

    // Vg93Host: what the chip does to the emulator. A command's end is only noted, the chip is in the middle of a word
    void OnChipStep(bool in) override;
    void OnChipCommandEnd(vg93::Time time) override;
    void OnChipWriteBegin(DiskImage::Track& track, bool whole) override;
    void OnChipWriteEnd() override { _wrote = true; }

    MicrocodeFdc _chip;
    bool _ended = false, _wrote = false;  ///< since the last Sync()
    vg93::Time _endTime = 0;
    bool _holdRegisterWrites = false;     ///< the board's wiring (SetRegisterWriteHold)
    uint8_t _statusReads = 0;             ///< in a row, without another access: a loop that waits for BUSY to go
    bool _fastDiskChosen = true;          ///< the feature's switch, for the polls: off needs no look at the rest
    uint8_t _stepPeriodMs = 6;            ///< of the last step
    uint16_t _hapticSteps = 0;            ///< since TakeHapticSteps

    std::vector<IWD1793Observer*> _observers;
    PortDecoder* _portDecoder = nullptr;  ///< set while the ports are registered
};
