#include "wd1793microcode.h"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "base/featuremanager.h"
#include "debugger/targets/gscardtarget.h"
#include "emulator/emulator.h"
#include "emulator/io/fdc/floppydriveslot.h"
#include "emulator/io/fdc/iwd1793observer.h"
#include "emulator/notifications.h"
#include "wd1793.h"

/// region <What the chip does to the emulator>

void Wd1793MicrocodeHost::OnChipStep(bool in)
{
    WD1793& w = _owner;
    w._stepDirectionIn = in ? 1 : 0;
    w._stepCounter++;
    if (w._hapticSteps < UINT16_MAX)
        w._hapticSteps++;
    const uint8_t rate = fdc.Chip().cmd & 3;
    w._steppingMotorRate = fdc.Lines().clkPeriod == 14 ? WD1793::STEP_TIMINGS_MS_2MHZ[rate] : WD1793::STEP_TIMINGS_MS_1MHZ[rate];
    if (w._context->machineEventWatch) [[unlikely]]
        GSReportHostEvent(w._context, GSCardEvent::FdcStep, in ? 1 : 0,
                          (w._drive & 0x03) << 8 | static_cast<uint8_t>(w._selectedDrive->getTrack()));
}

void Wd1793MicrocodeHost::OnChipWriteBegin(DiskImage::Track& track, bool whole)
{
    // Disk-write marker and the track's undo copy (media versions, TTD), before the first byte changes
    WD1793& w = _owner;
    char reason[64];
    if (whole)
        std::snprintf(reason, sizeof(reason), "Write Track (format) trk=%u side=%u", fdc.Chip().track, w._sideUp ? 1u : 0u);
    else
        std::snprintf(reason, sizeof(reason), "Write Sector trk=%u sec=%u side=%u", fdc.Chip().track, fdc.Chip().sector, w._sideUp ? 1u : 0u);
    const std::string slotId = w.SlotIdOfSelectedDrive();
    FloppyDriveSlot::NoteSlotWrite(w._context, slotId, reason);
    FloppyDriveSlot::BeforeTrackWrite(w._context, slotId, &track);
}

/// endregion

/// region <The switch>

MicrocodeFdc* WD1793::Microcode()
{
    return _microcode ? &_microcode->fdc : nullptr;
}

const MicrocodeFdc* WD1793::Microcode() const
{
    return _microcode ? &_microcode->fdc : nullptr;
}

void WD1793::ApplyConfiguration()
{
    if (!_context || !_context->pFeatureManager)
        return;
    _fastDiskChosen = _context->pFeatureManager->isChosen(Features::kFastDisk);
    SetMicrocode(_context->pFeatureManager->isEnabled(Features::kFdcMicrocode));
}

void WD1793::SetMicrocode(bool on)
{
    if (Is1772() || on == (_microcode != nullptr))
        return;

    updateTimeFromEmulatorState();
    if (on)
    {
        // The state machine ends its command: a write cut short leaves the image consistent
        if (_state != WDSTATE::S_IDLE)
            cmdForceInterrupt(0);
        _motorTimeoutTStates = 0;
        setSleeping(true);
        _microcode = std::make_unique<Wd1793MicrocodeHost>(*this, _drives);
        MicrocodeBoardChanged();
        MicrocodeSetIdle();
        return;
    }

    MicrocodeCatchUp();
    const uint8_t system = _beta128Register, track = _trackRegister, sector = _sectorRegister, data = _dataRegister, status = _statusRegister;
    const bool stepIn = _stepDirectionIn != 0;
    _microcode.reset();
    internalReset();
    RestoreSnapshotRegisters(system, track, sector, data, status, stepIn);
}

/// endregion

/// region <Port accesses>

uint8_t WD1793::MicrocodeRead(uint8_t reg)
{
    updateTimeFromEmulatorState();
    // A read of the status releases INTRQ. A program that looks once and then waits for INTRQ must not meet the end of the
    // command here: only a loop of status reads is taken to it
    constexpr unsigned STATUS_LOOP = 16;
    if ((reg & 3) != REG_COMMAND_STATUS)
        _statusReads = 0;
    else if (_statusReads < STATUS_LOOP)
        _statusReads++;
    else
        MicrocodeSkipWait();
    const uint8_t value = _microcode->fdc.Read(reg, _time);
    MicrocodeSync();
    return value;
}

void WD1793::MicrocodeWrite(uint8_t reg, uint8_t value)
{
    _statusReads = 0;
    updateTimeFromEmulatorState();
    if (_microcode->fdc.WritePending() && (_holdRegisterWrites || (_fastDiskChosen && isFastDiskArmed())))
        _microcode->fdc.FinishWrite(_time);
    if ((reg & 3) != REG_COMMAND_STATUS)
    {
        _microcode->fdc.Write(reg, value, _time);
        MicrocodeSync();
        return;
    }

    // What ran until now ends before the new command is noted
    MicrocodeCatchUp();
    const WD_COMMANDS command = decodeWD93Command(value);
    const bool force = command == WD_CMD_FORCE_INTERRUPT;
    const bool starts = force || !(_statusRegister & WDS_BUSY);  // the register is not protected, but no command starts
    if (starts)
    {
        _lastDecodedCmd = command;
        _lastCmdValue = getWD93CommandValue(command, value);
        _commandDrive = _selectedDrive;
        if (_commandHistory.On() && !_context->ttdReplayActive) [[unlikely]]
        {
            CommandRecord record;
            record.start = _time;
            record.frame = _context->emulatorState.frame_counter;
            const Z80* cpu = _context->pCore != nullptr ? _context->pCore->GetZ80() : nullptr;
            record.pc = cpu != nullptr ? cpu->pc : 0;
            record.command = value;
            record.track = _trackRegister;
            record.sector = _sectorRegister;
            record.data = _dataRegister;
            record.drive = _drive;
            record.side = _sideUp ? 1 : 0;
            _commandHistory.Push(record);
        }
        if (_context->machineEventWatch) [[unlikely]]
            GSReportHostEvent(_context, GSCardEvent::FdcCommand, value, _trackRegister << 8 | _sectorRegister);
    }
    _microcode->fdc.Write(REG_COMMAND_STATUS, value, _time);
    MicrocodeSync();
    if (starts)
    {
        for (IWD1793Observer* observer : _observers)
            observer->onFDCCommand(value, *this);
        // It takes effect at once: its history entry ends here (the command it cut short stays not done)
        if (force && _commandHistory.On() && !_context->ttdReplayActive) [[unlikely]]
            _commandHistory.UpdateLast([this](CommandRecord& record) {
                record.done = true;
                record.end = _time;
                record.status = _statusRegister;
            });
    }
}

uint8_t WD1793::MicrocodeReadSystem()
{
    updateTimeFromEmulatorState();
    MicrocodeSkipWait();
    const uint8_t lines = _microcode->fdc.ReadSystem(_time);
    MicrocodeSync();
    return static_cast<uint8_t>(lines | (_beta128Register & 0x3F));
}

/// Fast disk: a program that asks while the chip works gets the answer it waits for. Only then, so the chip is never ahead
/// of a program that is still getting ready for the data
void WD1793::MicrocodeSkipWait()
{
    if (_fastDiskChosen && _microcode->fdc.MayWait() && isFastDiskArmed())
        _microcode->fdc.SkipWait(_time);
}

bool WD1793::MicrocodeDrain(const std::function<void(uint8_t byte)>& consumer)
{
    updateTimeFromEmulatorState();
    const unsigned bytes = _microcode->fdc.Drain(_time, 1024, consumer);
    MicrocodeSync();
    return bytes != 0;
}

void WD1793::MicrocodeWriteSystem(uint8_t value)
{
    MicrocodeCatchUp();
    _beta128Register = value;
    selectDrive(value & 0b0000'0011);
    _sideUp = !(value & 0b0001'0000);
    _microcode->fdc.WriteSystem(value, _time);
    MicrocodeSync();
}

/// endregion

/// region <Between the accesses>

void WD1793::MicrocodeCatchUp()
{
    updateTimeFromEmulatorState();
    _microcode->fdc.RunTo(_time);
    MicrocodeSync();
}

void WD1793::MicrocodeDiskChanged()
{
    updateTimeFromEmulatorState();
    _microcode->fdc.MediaChanged(_time);
    MicrocodeSync();
}

void WD1793::MicrocodeBoardChanged()
{
    if (!_microcode)
        return;
    updateTimeFromEmulatorState();
    _microcode->fdc.SetReadyFromHeadLoad(_readyFromHeadLoad, _time);
    _microcode->fdc.SetClock(_clockPolicy, _fdcClock, _dataRate, _time);
}

void WD1793::MicrocodeSetIdle()
{
    updateTimeFromEmulatorState();
    selectDrive(_beta128Register & 0b0000'0011);
    _sideUp = !(_beta128Register & 0b0001'0000);
    _microcode->fdc.SetIdle(_beta128Register, _trackRegister, _sectorRegister, _dataRegister, _stepDirectionIn != 0, _time);
    MicrocodeSync();
}

/// The fields the emulator looks at follow the chip
void WD1793::MicrocodeSync()
{
    MicrocodeFdc& fdc = _microcode->fdc;
    const vg93::State& chip = fdc.Chip();
    _commandRegister = chip.cmd;
    _trackRegister = fdc.Peek(REG_TRACK);
    _sectorRegister = fdc.Peek(REG_SECTOR);
    _dataRegister = fdc.Peek(REG_DATA);
    _statusRegister = fdc.Peek(REG_COMMAND_STATUS);
    _intrq_out = chip.intrqPin;
    _drq_out = chip.drqPin;
    _beta128status = static_cast<uint8_t>((_intrq_out ? INTRQ : 0) | (_drq_out ? DRQ : 0));
    _stepDirectionIn = chip.dirc ? 1 : 0;
    _index = chip.ip;
    _fdcClock = fdc.Lines().clkPeriod == 14 ? FdcClock::Clock2MHz : FdcClock::Clock1MHz;

    // HLD is the motor on the Beta 128
    _headLoaded = fdc.HeadLoaded();
    _extStatus = static_cast<uint8_t>(_headLoaded ? _extStatus | SIG_OUT_HLD : _extStatus & ~SIG_OUT_HLD);
    if (_selectedDrive && _selectedDrive->getMotor() != _headLoaded)
        _selectedDrive->setMotor(_headLoaded);

    if (_microcode->ended)
    {
        _microcode->ended = false;
        if (_commandHistory.On() && !_context->ttdReplayActive) [[unlikely]]
            _commandHistory.UpdateLast([&](CommandRecord& record) {
                if (record.done)
                    return;
                record.done = true;
                record.end = fdc.TStates(_microcode->endTime);
                record.status = _statusRegister;
            });
        if (_context->machineEventWatch) [[unlikely]]
        {
            // The status bits by what the command makes of them (a Type I command's bit 4 is SEEK ERROR). A stop comes when
            // the emulator next looks at the chip: at a port access or the end of the frame
            const bool typeOne = fdc.TypeOneStatus();
            const bool sectorCommand = !typeOne && (_commandRegister & 0xE0) != 0xE0;
            const int registers = _trackRegister << 8 | _sectorRegister;
            if ((typeOne || sectorCommand) && (_statusRegister & WDS_CRCERR))
                GSReportHostEvent(_context, GSCardEvent::FdcCrcError, _commandRegister, registers);
            if (sectorCommand && (_statusRegister & WDS_NOTFOUND))
                GSReportHostEvent(_context, GSCardEvent::FdcRecordNotFound, _commandRegister, registers);
            GSReportHostEvent(_context, GSCardEvent::FdcDone, _statusRegister, _commandRegister);
        }
        for (IWD1793Observer* observer : _observers)
            observer->onFDCCommandComplete(_statusRegister, *this);
    }
    if (_microcode->wrote)
    {
        _microcode->wrote = false;
        DiskImage* image = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;
        if (image && image->isDirty() && _context->pEmulator)
            MessageCenter::DefaultMessageCenter().Post(
                NC_FDD_DISK_PENDING_WRITE, new FDDDiskPayload(_context->pEmulator->GetId(), _drive, image->getFilePath()), true);
    }
    notifyFDDStateChanged();
    notifyFdcStateChanged();
}

/// Asked between port accesses (the Profi's clock follows the pin): it has to be the pin of now
bool WD1793::MicrocodeHeadLoaded() const
{
    WD1793& self = const_cast<WD1793&>(*this);
    self.updateTimeFromEmulatorState();
    self._microcode->fdc.RunTo(_time);
    return _microcode->fdc.HeadLoaded();
}

bool WD1793::MicrocodeTypeOneStatus() const
{
    return _microcode->fdc.TypeOneStatus();
}

uint8_t WD1793::MicrocodePeek(uint8_t reg) const
{
    return _microcode->fdc.Peek(reg & 3);
}

/// endregion

namespace ttd
{
void TTDVg93::TTDSaveState(uint8_t* dst) const
{
    if (const MicrocodeFdc* fdc = static_cast<const WD1793&>(_controller).Microcode())
        fdc->SaveState(dst);
    else
        std::fill_n(dst, TTDStateSize(), uint8_t(0));
}

void TTDVg93::TTDLoadState(const uint8_t* src)
{
    if (MicrocodeFdc* fdc = _controller.Microcode())
        fdc->LoadState(src);
}

uint64_t TTDVg93::TTDHashState() const
{
    std::vector<uint8_t> blob(TTDStateSize());
    TTDSaveState(blob.data());
    uint64_t h = 0xcbf29ce484222325ULL;
    for (uint8_t b : blob)
        h = (h ^ b) * 0x100000001b3ULL;
    return h;
}

TTDDeviceDescriptor TTDVg93::TTDDescribe() const
{
    TTDDeviceDescriptor d = TTDSerializable::TTDDescribe();
    const TTDDeviceKey controller = _controller.TTDDescribe().Key();
    d.instance = controller.instance + ".vg93";
    d.restoreAfter.push_back(controller);
    return d;
}
}  // namespace ttd
