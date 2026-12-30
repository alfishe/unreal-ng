#include "wdcontroller.h"

#include "diskfastload.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "floppydriveslot.h"

/// region <Constructors / destructors>

WdController::WdController(EmulatorContext* context, const std::array<FDD*, 4>& drives, const char* historyId)
    : _context(context),
      _logger(context->pModuleLogger),
      _commandHistory(historyId, "FDC commands", kCommandHistorySize),
      _drives(drives),
      _noDrive(std::make_unique<FDD>(context))
{
    for (FDD* drive : _drives)
        if (drive)
            drive->setDiskChangedCallback([this](FDD* changed) { onDiskChanged(changed); });
    _selectedDrive = _drives[0] ? _drives[0] : _noDrive.get();

    // The command history runs as the standby ring from the start; the planes reach it by its id
    std::string error;
    _commandHistory.Configure({.mode = history::Mode::Ring, .limit = kCommandHistorySize}, error);
    _context->histories.Add(&_commandHistory);
}

/// The drives and their images are not owned: the owner's destructor detaches the callbacks, it knows which are alive
WdController::~WdController()
{
    _context->histories.Remove(&_commandHistory);
}

/// endregion </Constructors / destructors>

/// region <Commands>

void WdController::CommandRecord::ToState(StateNode& node) const
{
    node["start"] = static_cast<int64_t>(start);
    node["frame"] = static_cast<int64_t>(frame);
    node["pc"] = int(pc);
    node["command"] = int(command);
    node["name"] = getWD_COMMANDName(decodeWD93Command(command));
    node["track"] = int(track);
    node["sector"] = int(sector);
    node["data"] = int(data);
    node["drive"] = int(drive);
    node["side"] = int(side);
    node["done"] = done;
    if (done)
    {
        node["end"] = static_cast<int64_t>(end);
        node["duration"] = static_cast<int64_t>(end - start);
        node["status"] = int(status);
    }
}

WdController::WD_COMMANDS WdController::decodeWD93Command(uint8_t value)
{
    // All 11 WD1793 commands supported
    // - Restore: This command is used to move the read/write head to the outermost track (track 0).
    // - Seek: The seek command is used to move the read/write head to a specified track on the floppy disk.
    // - Step: The step command moves the read/write head in the direction previously specified (inwards or outwards) by
    // the "step in" or "step out" command.
    // - Step In: This command moves the read/write head one track towards the center of the disk.
    // - Step Out: This command moves the read/write head one track away from the center of the disk.
    // - Read Sector: This command allows you to read a single sector from the current track.
    // - Write Sector: The write sector command enables you to write data to a specified sector on the current track.
    // - Read Address: This command reads the address field (track number, side number, sector number) of the current
    // sector.
    // - Read Track: This command is used to read the entire contents of a track into the FDC's internal buffer.
    // - Write Track: The write track command allows you to write an entire track worth of data from the FDC's internal
    // buffer to the floppy disk.
    // - Force Interrupt: This command forces an interrupt to occur, regardless of the current state of the FDC.
    // ╔═════════╤═════════════════╤═══════════════════════════════════════════════╗
    // ║ Command │     Command     │                     Bits                      ║
    // ║   type  │       name      │  7  │  6  │  5  │  4  │  3  │  2  │  1  │  0  ║
    // ╟─────────┼─────────────────┼─────┼─────┼─────┼─────┼─────┼─────┼─────┼─────╢
    // ║    1    │ Restore         │  0  │  0  │  0  │  0  │  h  │  V  │  r1 │  r0 ║
    // ║    1    │ Seek            │  0  │  0  │  0  │  1  │  h  │  V  │  r1 │  r0 ║
    // ║    1    │ Step            │  0  │  0  │  1  │  u  │  h  │  V  │  r1 │  r0 ║
    // ║    1    │ Step In         │  0  │  1  │  0  │  u  │  h  │  V  │  r1 │  r0 ║
    // ║    1    │ Step Out        │  0  │  1  │  1  │  u  │  h  │  V  │  r1 │  r0 ║
    // ╟─────────┼─────────────────┼─────┼─────┼─────┼─────┼─────┼─────┼─────┼─────╢
    // ║    2    │ Read Sector     │  1  │  0  │  0  │  m  │  s  │  E  │  C  │  0  ║
    // ║    2    │ Write Sector    │  1  │  0  │  1  │  m  │  s  │  E  │  C  │  a0 ║
    // ╟─────────┼─────────────────┼─────┼─────┼─────┼─────┼─────┼─────┼─────┼─────╢
    // ║    3    │ Read Address    │  1  │  1  │  0  │  0  │  0  │  E  │  0  │  0  ║
    // ║    3    │ Read Track      │  1  │  1  │  1  │  0  │  0  │  E  │  0  │  0  ║
    // ║    3    │ Write Track     │  1  │  1  │  1  │  1  │  0  │  E  │  0  │  0  ║
    // ╟─────────┼─────────────────┼─────┼─────┼─────┼─────┼─────┼─────┼─────┼─────╢
    // ║    4    │ Force Interrupt │  1  │  1  │  0  │  1  │  J3 │  J2 │  J3 │  J0 ║
    // ╚═════════╧═════════════════╧═════╧═════╧═════╧═════╧═════╧═════╧═════╧═════╝
    static constexpr uint8_t commandMasksMatches[WD93_COMMAND_COUNT][2] = {
        //    Mask   ,   Match
        {0b1111'0000, 0b0000'0000},  // [ 0] Restore          Match value: (  0, 0x00)
        {0b1111'0000, 0b0001'0000},  // [ 1] Seek             Match value: ( 16, 0x10)
        {0b1110'0000, 0b0010'0000},  // [ 2] Step             Match value: ( 32, 0x20)
        {0b1110'0000, 0b0100'0000},  // [ 3] Step In          Match value: ( 64, 0x40)
        {0b1110'0000, 0b0110'0000},  // [ 4] Step Out         Match value: ( 96, 0x60)
        {0b1110'0000, 0b1000'0000},  // [ 5] Read Sector      Match value: (128, 0x80)
        {0b1110'0000, 0b1010'0000},  // [ 6] Write Sector     Match value: (160, 0xA0)
        {0b1111'0000, 0b1100'0000},  // [ 7] Read Address     Match value: (192, 0xC0)
        {0b1111'0000, 0b1110'0000},  // [ 8] Read Track       Match value: (224, 0xE0)
        {0b1111'0000, 0b1111'0000},  // [ 9] Write Track      Match value: (240, 0xF0)
        {0b1111'0000, 0b1101'0000}   // [10] Force Interrupt. Match value: (208, 0xD0)
    };

    WdController::WD_COMMANDS result = WD_CMD_RESTORE;

    int index = -1;
    for (size_t i = 0; i < WD93_COMMAND_COUNT; i++)
    {
        // result = (value & mask) == match
        if ((value & commandMasksMatches[i][0]) == commandMasksMatches[i][1])
        {
            index = static_cast<int>(i);
            break;
        }
    }

    if (index >= 0)
    {
        result = (WdController::WD_COMMANDS)index;
    }

    return result;
}

uint8_t WdController::getWD93CommandValue(WdController::WD_COMMANDS command, uint8_t value)
{
    static constexpr uint8_t commandMaskValues[WD93_COMMAND_COUNT] = {
        //    Mask
        0b0000'1111,  // [ 0] Restore
        0b0000'1111,  // [ 1] Seek
        0b0001'1111,  // [ 2] Step
        0b0001'1111,  // [ 3] Step In
        0b0001'1111,  // [ 4] Step Out
        0b0001'1110,  // [ 5] Read Sector
        0b0001'1111,  // [ 6] Write Sector
        0b0000'0100,  // [ 7] Read Address
        0b0000'0100,  // [ 8] Read Track
        0b0000'0100,  // [ 9] Write Track
        0b0000'1111,  // [10] Force Interrupt
    };

    uint8_t result = 0x00;

    if (command < sizeof(commandMaskValues) / sizeof(commandMaskValues[0]))
    {
        result = value & commandMaskValues[command];
    }

    return result;
}

void WdController::NoteCommand(uint8_t command)
{
    if (!_commandHistory.On() || _context->ttdReplayActive) [[likely]]
        return;
    CommandRecord record;
    record.start = _time;
    record.frame = _context->emulatorState.frame_counter;
    const Z80* cpu = _context->pCore != nullptr ? _context->pCore->GetZ80() : nullptr;
    record.pc = cpu != nullptr ? cpu->pc : 0;
    record.command = command;
    record.track = _trackRegister;
    record.sector = _sectorRegister;
    record.data = _dataRegister;
    record.drive = _drive;
    record.side = _sideUp ? 1 : 0;
    _commandHistory.Push(record);
}

void WdController::NoteCommandEnd(uint64_t time)
{
    if (!_commandHistory.On() || _context->ttdReplayActive) [[likely]]
        return;
    _commandHistory.UpdateLast([&](CommandRecord& record) {
        if (record.done)
            return;
        record.done = true;
        record.end = time;
        record.status = _statusRegister;
    });
}

/// endregion </Commands>

/// region <Drives and time>

void WdController::selectDrive(uint8_t drive)
{
    _drive = drive & 0b0000'0011;
    if (_drives[_drive])
        SelectFdd(_drives[_drive]);
}

void WdController::SelectFdd(FDD* target)
{
    if (target == _selectedDrive)
        return;
    const bool motorOn = _selectedDrive && _selectedDrive->getMotor();
    if (motorOn)
        _selectedDrive->setMotor(false);
    _selectedDrive = target;
    if (motorOn)
        _selectedDrive->setMotor(true);
}

uint8_t WdController::DriveIndexOf(const FDD* drive) const
{
    if (!drive)
        return 0xFF;
    for (uint8_t i = 0; i < 4; i++)
    {
        if (_drives[i] == drive)
            return i;
    }
    return 0xFF;
}

std::string WdController::SlotIdOfSelectedDrive() const
{
    // A card's drive names its slot (fdd.plusd1); a Beta 128 drive is the slot of its select line (fdd.a ... fdd.d)
    if (_selectedDrive && !_selectedDrive->getSlotId().empty())
        return _selectedDrive->getSlotId();
    return FloppyDriveSlot::IdFor(_drive);
}

void WdController::updateTimeFromEmulatorState()
{
    const EmulatorState& state = _context->emulatorState;
    const Z80* cpu = _context->pCore ? _context->pCore->GetZ80() : nullptr;
    uint64_t frameTime = cpu ? cpu->t : 0;  // the controller is made before the CPU
    if (state.hw_turbo_ratio_applied > 1 || state.hw_clock_den_applied > 1)
        frameTime = state.AudioTstate(static_cast<uint32_t>(frameTime));  // the ratio and the denominator
    _time = state.t_states + frameTime;
}

bool WdController::isFastDiskArmed() const
{
    return _context->pDiskFastLoad && _context->pDiskFastLoad->IsArmed();
}

/// endregion </Drives and time>

/// region <Messages>

/// Current floppy state (selected drive, head position, registers, motor, media)
FDDStateInfo WdController::getFDDState()
{
    FDDStateInfo state;
    state.driveId = _drive;
    state.side = _sideUp ? 1 : 0;
    state.sector = _sectorRegister;
    state.busy = (_statusRegister & WDS_BUSY) != 0;
    if (_selectedDrive)
    {
        state.track = static_cast<uint8_t>(_selectedDrive->getTrack());
        state.motorOn = _selectedDrive->getMotor();
        state.diskInserted = _selectedDrive->isDiskInserted();
        state.writeProtected = _selectedDrive->isWriteProtect();
    }
    return state;
}

/// Publish the FDD state to UI consumers (status bar) when it differs from the last published one
void WdController::notifyFDDStateChanged()
{
    if (!_selectedDrive)
        return;

    const FDDStateInfo state = getFDDState();
    if (_fddStatePublished && state == _publishedFddState)
        return;

    _publishedFddState = state;
    _fddStatePublished = true;

    std::string emulatorId = (_context && _context->pEmulator) ? _context->pEmulator->GetId() : "";
    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_FDD_STATE_CHANGED, new FDDStatePayload(emulatorId, state), true);
}

/// Post NC_FDC_STATE_CHANGED (FDCStatePayload) when any display-relevant value changed
/// since the last post. Diff-gated: repeated calls with unchanged state post nothing.
/// Thread: emulator CPU thread (called from writePort / process / TTD restore paths).
void WdController::notifyFdcStateChanged()
{
    const uint8_t driveId = _drive;
    const uint8_t side = _sideUp ? 1 : 0;
    const uint8_t physicalTrack = _selectedDrive ? static_cast<uint8_t>(_selectedDrive->getTrack()) : 0;
    const bool busy = (_statusRegister & WDS_BUSY) != 0;
    const bool drq = _drq_out;
    const bool motorOn = _selectedDrive && _selectedDrive->getMotor();

    // Diff gate: skip when the visible tuple did not change since the last post
    if (_fdcNotifyCacheValid)
    {
        const FdcNotifyCache& last = _lastNotifiedFdcState;
        if (last.driveId == driveId && last.side == side && last.trackRegister == _trackRegister &&
            last.sectorRegister == _sectorRegister && last.physicalTrack == physicalTrack && last.busy == busy &&
            last.motorOn == motorOn)
        {
            return;
        }
    }

    _lastNotifiedFdcState.driveId = driveId;
    _lastNotifiedFdcState.side = side;
    _lastNotifiedFdcState.trackRegister = _trackRegister;
    _lastNotifiedFdcState.sectorRegister = _sectorRegister;
    _lastNotifiedFdcState.physicalTrack = physicalTrack;
    _lastNotifiedFdcState.busy = busy;
    _lastNotifiedFdcState.motorOn = motorOn;
    _fdcNotifyCacheValid = true;

    // Resolve owning emulator instance (same pattern as FDD::insertDisk); the
    // parsed UUID is cached - the id is fixed for the controller's lifetime
    const std::string emulatorId = (_context && _context->pEmulator) ? _context->pEmulator->GetId() : "";
    if (emulatorId != _notifyEmulatorId)
    {
        _notifyEmulatorId = emulatorId;
        _notifyEmulatorUuid = emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId);
    }

    FDCStatePayload* payload = new FDCStatePayload(_notifyEmulatorUuid);
    payload->_driveId = driveId;
    payload->_side = side;
    payload->_trackRegister = _trackRegister;
    payload->_sectorRegister = _sectorRegister;
    payload->_physicalTrack = physicalTrack;
    payload->_command = _commandRegister;
    payload->_status = _statusRegister;
    payload->_busy = busy;
    payload->_drq = drq;
    payload->_motorOn = motorOn;
    payload->_diskInserted = _selectedDrive && _selectedDrive->isDiskInserted();

    MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
    messageCenter.Post(NC_FDC_STATE_CHANGED, payload, true);
}

/// endregion </Messages>
