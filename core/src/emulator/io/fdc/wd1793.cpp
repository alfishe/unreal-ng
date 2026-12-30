#include "wd1793.h"

#include <algorithm>
#include <cstdio>

#include "base/featuremanager.h"
#include "debugger/targets/gscardtarget.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/io/fdc/floppydriveslot.h"
#include "emulator/io/fdc/iwd1793observer.h"
#include "emulator/notifications.h"

/// region <Constructors / destructors>

WD1793::WD1793(EmulatorContext* context) : WdController(context, CreateDrives(context), "beta128"), _chip(_drives, *this)
{
    reset();
}

std::array<FDD*, 4> WD1793::CreateDrives(EmulatorContext* context)
{
    std::array<FDD*, 4> drives{};
    for (size_t i = 0; i < drives.size(); i++)
        drives[i] = context->coreState.diskDrives[i] = new FDD(context);
    return drives;
}

WD1793::~WD1793()
{
    // The drives may be gone already (Emulator::Release deletes them before the Core deletes this controller and nulls their
    // slots): they are reached through coreState, never through the copies in _drives
    for (FDD* drive : _context->coreState.diskDrives)
        if (drive)
            drive->setDiskChangedCallback(nullptr);
}

/// endregion </Constructors / destructors>

/// region <The chip and the board>

/// Power-on: the chip is held in reset until port #FF is written. The board's wiring stays
void WD1793::reset()
{
    _statusReads = 0;
    _drive = 0;
    _sideUp = false;
    // A spinning motor stops with its message: nothing would report it later
    if (_selectedDrive && _selectedDrive->getMotor())
        _selectedDrive->setMotor(false);
    selectDrive(0);
    _lastDecodedCmd = WD_CMD_RESTORE;
    _lastCmdValue = 0;
    _fdcNotifyCacheValid = false;
    updateTimeFromEmulatorState();
    _chip.Reset(_time);
    _ended = _wrote = false;
    Sync();
}

uint8_t WD1793::ReadRegister(uint8_t reg)
{
    updateTimeFromEmulatorState();
    // A read of the status releases INTRQ. A program that looks once and then waits for INTRQ must not meet the end of the
    // command here: only a loop of status reads is taken to it
    constexpr uint8_t STATUS_LOOP = 16;
    if ((reg & 3) != REG_COMMAND_STATUS)
        _statusReads = 0;
    else if (_statusReads < STATUS_LOOP)
        _statusReads++;
    else
        SkipWait();
    const uint8_t value = _chip.Read(reg, _time);
    Sync();
    return value;
}

void WD1793::WriteRegister(uint8_t reg, uint8_t value)
{
    _statusReads = 0;
    updateTimeFromEmulatorState();
    if (_chip.WritePending() && (_holdRegisterWrites || (_fastDiskChosen && isFastDiskArmed())))
        _chip.FinishWrite(_time);
    if ((reg & 3) != REG_COMMAND_STATUS)
    {
        _chip.Write(reg, value, _time);
        Sync();
        return;
    }

    // What ran until now ends before the new command is noted
    CatchUp();
    const WD_COMMANDS command = decodeWD93Command(value);
    const bool force = command == WD_CMD_FORCE_INTERRUPT;
    const bool starts = force || !(_statusRegister & WDS_BUSY);  // the register is not protected, but no command starts
    if (starts)
    {
        _lastDecodedCmd = command;
        _lastCmdValue = getWD93CommandValue(command, value);
        NoteCommand(value);
        if (_context->machineEventWatch) [[unlikely]]
            GSReportHostEvent(_context, GSCardEvent::FdcCommand, value, _trackRegister << 8 | _sectorRegister);
    }
    _chip.Write(REG_COMMAND_STATUS, value, _time);
    Sync();
    if (starts)
    {
        for (IWD1793Observer* observer : _observers)
            observer->onFDCCommand(value, *this);
        // It takes effect at once: its history entry ends here (the command it cut short stays not done)
        if (force)
            NoteCommandEnd(_time);
    }
}

uint8_t WD1793::ReadSystem()
{
    updateTimeFromEmulatorState();
    SkipWait();
    const uint8_t lines = _chip.ReadSystem(_time);
    Sync();
    return static_cast<uint8_t>(lines | (getBeta128Register() & 0x3F));
}

void WD1793::WriteSystem(uint8_t value)
{
    CatchUp();
    selectDrive(value & 0b0000'0011);
    _sideUp = !(value & 0b0001'0000);
    _chip.WriteSystem(value, _time);
    Sync();
}

void WD1793::SkipWait()
{
    if (_fastDiskChosen && _chip.MayWait() && isFastDiskArmed())
        _chip.SkipWait(_time);
}

bool WD1793::drainSectorRead(const std::function<void(uint8_t byte)>& consumer)
{
    updateTimeFromEmulatorState();
    const unsigned bytes = _chip.Drain(_time, 1024, consumer);
    Sync();
    return bytes != 0;
}

void WD1793::ApplyConfiguration()
{
    if (_context->pFeatureManager)
        _fastDiskChosen = _context->pFeatureManager->isChosen(Features::kFastDisk);
}

void WD1793::CatchUp()
{
    updateTimeFromEmulatorState();
    _chip.RunTo(_time);
    Sync();
}

bool WD1793::IsHeadLoaded() const
{
    WD1793& self = const_cast<WD1793&>(*this);
    self.updateTimeFromEmulatorState();
    self._chip.RunTo(_time);
    return _chip.HeadLoaded();
}

void WD1793::onDiskChanged(FDD*)
{
    updateTimeFromEmulatorState();
    _chip.MediaChanged(_time);
    Sync();
}

void WD1793::RestoreSnapshotRegisters(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, bool stepIn)
{
    updateTimeFromEmulatorState();
    selectDrive(system & 0b0000'0011);
    _sideUp = !(system & 0b0001'0000);
    _chip.SetIdle(system, track, sector, data, stepIn, _time);
    Sync();
}

/// endregion </The chip and the board>

/// region <The board's wiring>

void WD1793::SetClock(FdcClockPolicy policy, FdcClock clock, FdcDataRate rate)
{
    updateTimeFromEmulatorState();
    _chip.SetClock(policy, clock, rate, _time);
}

void WD1793::SetClockPolicy(FdcClockPolicy policy)
{
    SetClock(policy, policy == FdcClockPolicy::Latched ? GetClock() : FdcClock::Clock1MHz, GetDataRate());
}

bool WD1793::SetLatchedClock(FdcClock clock, FdcDataRate rate)
{
    if (GetClockPolicy() != FdcClockPolicy::Latched)
        return false;
    SetClock(FdcClockPolicy::Latched, clock, rate);
    return true;
}

void WD1793::SetReadyFromHeadLoad(bool on)
{
    updateTimeFromEmulatorState();
    _chip.SetReadyFromHeadLoad(on, _time);
}

FdcClockPolicy WD1793::ResolveClockPolicy(FdcClockPolicy machineDefault, int turboVgOverride)
{
    if (turboVgOverride < 0 || machineDefault == FdcClockPolicy::Latched)
        return machineDefault;
    return turboVgOverride == 0 ? FdcClockPolicy::Fixed1MHz : FdcClockPolicy::AutoStepTurbo;
}

const char* WD1793::ClockPolicyName(FdcClockPolicy policy)
{
    switch (policy)
    {
        case FdcClockPolicy::Fixed1MHz:
            return "Fixed1MHz";
        case FdcClockPolicy::AutoStepTurbo:
            return "AutoStepTurbo";
        case FdcClockPolicy::Latched:
            return "Latched";
    }
    return "Unknown";
}

/// endregion </The board's wiring>

/// region <What the chip does to the emulator>

void WD1793::OnChipStep(bool in)
{
    _stepDirectionIn = in;
    if (_hapticSteps < UINT16_MAX)
        _hapticSteps++;
    const uint8_t rate = _chip.Chip().cmd & 3;
    _stepPeriodMs = GetClock() == FdcClock::Clock2MHz ? STEP_TIMINGS_MS_2MHZ[rate] : STEP_TIMINGS_MS_1MHZ[rate];
    if (_context->machineEventWatch) [[unlikely]]
        GSReportHostEvent(_context, GSCardEvent::FdcStep, in ? 1 : 0,
                          _drive << 8 | static_cast<uint8_t>(_selectedDrive->getTrack()));
}

void WD1793::OnChipCommandEnd(vg93::Time time)
{
    _ended = true;
    _endTime = time;
}

void WD1793::OnChipWriteBegin(DiskImage::Track& track, bool whole)
{
    // Disk-write marker and the track's undo copy (media versions, TTD), before the first byte changes
    const vg93::State& chip = _chip.Chip();
    char reason[64];
    if (whole)
        std::snprintf(reason, sizeof(reason), "Write Track (format) trk=%u side=%u", chip.track, _sideUp ? 1u : 0u);
    else
        std::snprintf(reason, sizeof(reason), "Write Sector trk=%u sec=%u side=%u", chip.track, chip.sector, _sideUp ? 1u : 0u);
    const std::string slotId = SlotIdOfSelectedDrive();
    FloppyDriveSlot::NoteSlotWrite(_context, slotId, reason);
    FloppyDriveSlot::BeforeTrackWrite(_context, slotId, &track);
}

void WD1793::Sync()
{
    const vg93::State& chip = _chip.Chip();
    _commandRegister = chip.cmd;
    _trackRegister = _chip.Peek(REG_TRACK);
    _sectorRegister = _chip.Peek(REG_SECTOR);
    _dataRegister = _chip.Peek(REG_DATA);
    _statusRegister = _chip.Peek(REG_COMMAND_STATUS);
    _intrq_out = chip.intrqPin;
    _drq_out = chip.drqPin;
    _stepDirectionIn = chip.dirc;

    // HLD is the motor on the Beta 128
    const bool headLoaded = _chip.HeadLoaded();
    if (_selectedDrive && _selectedDrive->getMotor() != headLoaded)
        _selectedDrive->setMotor(headLoaded);

    if (_ended)
        ReportCommandEnd();
    if (_wrote)
    {
        _wrote = false;
        DiskImage* image = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;
        if (image && image->isDirty() && _context->pEmulator)
            MessageCenter::DefaultMessageCenter().Post(
                NC_FDD_DISK_PENDING_WRITE, new FDDDiskPayload(_context->pEmulator->GetId(), _drive, image->getFilePath()), true);
    }
    notifyFDDStateChanged();
    notifyFdcStateChanged();
}

/// It comes when the emulator next looks at the chip: at a port access or the end of the frame
void WD1793::ReportCommandEnd()
{
    _ended = false;
    NoteCommandEnd(_chip.TStates(_endTime));
    if (_context->machineEventWatch) [[unlikely]]
    {
        // The status bits by what the command makes of them (a Type I command's bit 4 is SEEK ERROR)
        const bool typeOne = _chip.TypeOneStatus();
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

void WD1793::addObserver(IWD1793Observer* observer)
{
    if (observer && std::find(_observers.begin(), _observers.end(), observer) == _observers.end())
        _observers.push_back(observer);
}

void WD1793::removeObserver(IWD1793Observer* observer)
{
    _observers.erase(std::remove(_observers.begin(), _observers.end(), observer), _observers.end());
}

uint16_t WD1793::TakeHapticSteps(uint8_t& stepMs)
{
    const uint16_t steps = _hapticSteps;
    _hapticSteps = 0;
    stepMs = _stepPeriodMs;
    return steps;
}

/// endregion </What the chip does to the emulator>

/// region <Ports>

uint8_t WD1793::portDeviceInMethod(uint16_t port)
{
    switch (port)
    {
        case PORT_1F:
            return ReadRegister(REG_COMMAND_STATUS);
        case PORT_3F:
            return ReadRegister(REG_TRACK);
        case PORT_5F:
            return ReadRegister(REG_SECTOR);
        case PORT_7F:
            return ReadRegister(REG_DATA);
        case PORT_FF:
            return ReadSystem();
        default:
            return 0xFF;
    }
}

void WD1793::portDeviceOutMethod(uint16_t port, uint8_t value)
{
    switch (port)
    {
        case PORT_1F:
            WriteRegister(REG_COMMAND_STATUS, value);
            break;
        case PORT_3F:
            WriteRegister(REG_TRACK, value);
            break;
        case PORT_5F:
            WriteRegister(REG_SECTOR, value);
            break;
        case PORT_7F:
            WriteRegister(REG_DATA, value);
            break;
        case PORT_FF:
            WriteSystem(value);
            break;
        default:
            break;
    }
}

bool WD1793::attachToPorts()
{
    PortDecoder* decoder = _context->pPortDecoder;
    if (!decoder)
        return false;
    bool result = true;
    for (const uint16_t port : {PORT_1F, PORT_3F, PORT_5F, PORT_7F, PORT_FF})
        result &= decoder->RegisterPortHandler(port, this);
    if (result)
        _portDecoder = decoder;
    return result;
}

void WD1793::detachFromPorts()
{
    if (!_portDecoder)
        return;
    for (const uint16_t port : {PORT_1F, PORT_3F, PORT_5F, PORT_7F, PORT_FF})
        _portDecoder->UnregisterPortHandler(port);
    _portDecoder = nullptr;
}

/// endregion </Ports>

/// region <TTDSerializable>

namespace
{
constexpr size_t OWN_STATE_SIZE = 5;   // last command, its value, step period, status reads, step direction
constexpr size_t FDD_STATE_SIZE = 27;
}  // namespace

size_t WD1793::TTDStateSize() const
{
    return OWN_STATE_SIZE + MicrocodeFdc::StateSize() + 4 * FDD_STATE_SIZE;
}

void WD1793::TTDSaveState(uint8_t* dst) const
{
    *dst++ = static_cast<uint8_t>(_lastDecodedCmd);
    *dst++ = _lastCmdValue;
    *dst++ = _stepPeriodMs;
    *dst++ = _statusReads;
    *dst++ = _stepDirectionIn ? 1 : 0;
    _chip.SaveState(dst);
    dst += MicrocodeFdc::StateSize();
    for (const FDD* drive : _drives)
    {
        drive->TTDSaveState(dst);
        dst += FDD_STATE_SIZE;
    }
}

void WD1793::TTDLoadState(const uint8_t* src)
{
    _lastDecodedCmd = static_cast<WD_COMMANDS>(std::min<uint8_t>(*src++, WD_CMD_INVALID));
    _lastCmdValue = *src++;
    _stepPeriodMs = *src++;
    _statusReads = *src++;
    _stepDirectionIn = *src++ != 0;
    // The drives first: the chip looks at the track under the head
    const uint8_t* chip = src;
    src += MicrocodeFdc::StateSize();
    for (FDD* drive : _drives)
    {
        drive->TTDLoadState(src);
        src += FDD_STATE_SIZE;
    }
    _chip.LoadState(chip);
    const uint8_t system = getBeta128Register();
    _drive = system & 0b0000'0011;
    _selectedDrive = _drives[_drive];  // the motor lines came back with the drives
    _sideUp = !(system & 0b0001'0000);

    // The registers were replaced wholesale: a post so that observers resync. The end of a command is not told again
    _ended = _wrote = false;
    _fdcNotifyCacheValid = false;
    Sync();
}

ttd::TTDDeviceDescriptor WD1793::TTDDescribe() const
{
    ttd::TTDDeviceDescriptor d = ttd::TTDSerializable::TTDDescribe();
    d.instance = "betadisk";
    d.timeFields = MicrocodeFdc::TimeFields(OWN_STATE_SIZE);
    return d;
}

void WD1793::TTDDescribeFields(ttd::TTDStateFieldList& out) const
{
    using ttd::AddStateField;
    AddStateField(out, "", 0, "last_command", 0, 1, 0);
    AddStateField(out, "", 0, "last_command_value", 1, 1, 0);
    AddStateField(out, "", 0, "stepping_rate", 2, 1, 0);
    AddStateField(out, "", 0, "status_reads", 3, 1, 0);
    AddStateField(out, "", 0, "step_direction_in", 4, 1, 0);
    MicrocodeFdc::DescribeFields(out, OWN_STATE_SIZE);
    static const char* const kDrives[4] = {"fdd[0].", "fdd[1].", "fdd[2].", "fdd[3]."};
    const auto drives = static_cast<uint32_t>(OWN_STATE_SIZE + MicrocodeFdc::StateSize());
    for (uint32_t i = 0; i < 4; i++)
        FDD::TTDFields(out, kDrives[i], drives + i * static_cast<uint32_t>(FDD_STATE_SIZE));
}

/// endregion </TTDSerializable>
