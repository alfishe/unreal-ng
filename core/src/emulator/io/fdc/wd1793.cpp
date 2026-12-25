#include "wd1793.h"

#include <algorithm>
#include <sstream>

#include "common/dumphelper.h"
#include "common/filehelper.h"
#include "common/stringhelper.h"
#include "debugger/targets/gscardtarget.h"
#include "emulator/cpu/core.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulator.h"
#include "emulator/notifications.h"
#include "iwd1793observer.h"
#include "base/featuremanager.h"
#include "diskfastload.h"
#include "flakysectoremulator.h"
#include "floppydriveslot.h"
#include <cstdio>
#include <cstring>

bool WD1793::isFastDiskArmed() const
{
    return _context && _context->pDiskFastLoad && _context->pDiskFastLoad->IsArmed();
}

bool WD1793::drainSectorRead(const std::function<void(uint8_t byte)>& byteConsumer)
{
    // Only a Read Sector command in its byte-transfer phase can be drained
    if (_lastDecodedCmd != WD_CMD_READ_SECTOR || !_rawDataBuffer || _bytesToRead <= 0)
        return false;

    const bool inTransfer = (_state == S_READ_BYTE) || (_state == S_WAIT && _state2 == S_READ_BYTE);
    if (!inTransfer)
        return false;

    // Byte already latched in the data register and not yet read by the CPU
    if (_drq_out)
    {
        if (byteConsumer)
            byteConsumer(_dataRegister);
        clearDrq();
    }
    _drq_served = true;

    // Remaining bytes of the sector
    while (_bytesToRead > 0)
    {
        if (byteConsumer)
            byteConsumer(*_rawDataBuffer);
        _rawDataBuffer++;
        _bytesToRead--;
    }

    // State machine is left untouched: the pending S_READ_BYTE tick sees _bytesToRead == 0
    // and moves on to S_READ_CRC, which verifies CRC, chains multi-sector reads and raises INTRQ.
    return true;
}

/// region <Constructors / destructors>

WD1793::WD1793(EmulatorContext* context) : WD1793(context, WdVariant::Wd1793, CreateBetaDrives(context), "beta128")
{
    _betaDrives = true;
}

std::array<FDD*, 4> WD1793::CreateBetaDrives(EmulatorContext* context)
{
    // The Beta 128 drives live in coreState.diskDrives[] (the Emulator owns and deletes them)
    std::array<FDD*, 4> drives{};
    for (size_t i = 0; i < drives.size(); i++)
    {
        context->coreState.diskDrives[i] = new FDD(context);
        drives[i] = context->coreState.diskDrives[i];
    }
    return drives;
}

WD1793::WD1793(EmulatorContext* context, WdVariant variant, const std::array<FDD*, 4>& drives, const char* historyId)
    : PortDecoder(context), _commandHistory{historyId, "FDC commands", kCommandHistorySize}
{
    _context = context;
    _logger = context->pModuleLogger;
    _variant = variant;
    _drives = drives;

    _stateHandlers.resize(WDSTATE::WDSTATE_MAX);
    _stateHandlers[S_IDLE] = &WD1793::processIdle;
    _stateHandlers[S_WAIT] = &WD1793::processWait;
    _stateHandlers[S_FETCH_FIFO] = &WD1793::processFetchFIFO;
    _stateHandlers[S_STEP] = &WD1793::processStep;
    _stateHandlers[S_VERIFY] = &WD1793::processVerify;
    _stateHandlers[S_SEARCH_ID] = &WD1793::processSearchID;
    _stateHandlers[S_READ_SECTOR] = &WD1793::processReadSector;
    _stateHandlers[S_WRITE_SECTOR] = &WD1793::processWriteSector;
    _stateHandlers[S_READ_TRACK] = &WD1793::processReadTrack;
    _stateHandlers[S_WRITE_TRACK] = &WD1793::processWriteTrack;
    _stateHandlers[S_READ_BYTE] = &WD1793::processReadByte;
    _stateHandlers[S_WRITE_BYTE] = &WD1793::processWriteByte;
    _stateHandlers[S_READ_CRC] = &WD1793::processReadCRC;
    _stateHandlers[S_WRITE_CRC] = &WD1793::processWriteCRC;
    _stateHandlers[S_WAIT_INDEX] = &WD1793::processWaitIndex;
    _stateHandlers[S_END_COMMAND] = &WD1793::processEndCommand;

    /// region <Attach FDD instances>

    for (FDD* drive : _drives)
    {
        if (drive)
        {
            drive->setDiskChangedCallback([this](FDD* changed) { onDiskChanged(changed); });
        }
    }
    _noDrive = std::make_unique<FDD>(_context);

    /// endregion </Attach FDD instances>

    // Set drive A: as default
    _selectedDrive = _drives[0] ? _drives[0] : _noDrive.get();

    reset();

    // The command history runs as the standby ring from the start; the planes reach it as `beta128`
    std::string error;
    _commandHistory.Configure({ .mode = history::Mode::Ring, .limit = kCommandHistorySize }, error);
    _context->histories.Add(&_commandHistory);
}

WD1793::~WD1793()
{
    _context->histories.Remove(&_commandHistory);

    // Note: the drives and their disk images are not owned by the controller (the Beta 128 ones by the
    // Emulator / CoreState, a card's by the card). The drives may outlive this controller: detach the
    // disk-change callbacks. The Beta 128 drives may also be gone already (Emulator::Release deletes them
    // before the Core deletes this controller and nulls their slots): they are reached through coreState,
    // never through the copies in _drives
    if (_betaDrives)
    {
        if (_context)
        {
            for (FDD* drive : _context->coreState.diskDrives)
            {
                if (drive)
                    drive->setDiskChangedCallback(nullptr);
            }
        }
    }
    else
    {
        for (FDD* drive : _drives)
        {
            if (drive)
                drive->setDiskChangedCallback(nullptr);
        }
    }
}

/// endregion </Constructors / destructors>

/// region <Methods>

void WD1793::reset()
{
    // Reset all fields and states
    internalReset();
}

void WD1793::internalReset()
{
    // Clear operations FIFO
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    // In-place re-initialization
    _wd93State = WD93State();

    // Clear FDC state machine
    _state = S_IDLE;
    _state2 = S_IDLE;

    // Clear WD1793 registers
    _commandRegister = 0x00;
    _statusRegister = 0x00;
    _trackRegister = 0;
    _sectorRegister = 1;  // As per datasheet. Sector is set to 1 after the RESTORE command
    _dataRegister = 0x00;

    // Clear Beta128 state
    _beta128Register = 0x00;
    _beta128status = 0x00;
    _extStatus = 0x00;
    _drive = 0;
    _sideUp = false;

    // Clear command state
    _lastDecodedCmd = WD_CMD_RESTORE;
    _lastCmdValue = 0x00;

    // Clear Type 1 command state
    _loadHead = false;
    _verifySeek = false;
    _steppingMotorRate = 6;
    _stepDirectionIn = false;

    // The turbo VG phase restarts at 1 MHz. The policy, the latched clock and the separator rate are machine
    // configuration: a chip reset (Beta 128 #FF bit 2) does not touch them
    if (_clockPolicy == FdcClockPolicy::AutoStepTurbo)
    {
        _fdcClock = FdcClock::Clock1MHz;
    }
    _stepCounter = 0;
    _headLoaded = false;

    // Clear Type 2/3 command state
    _sectorSize = 256;
    _idamData = nullptr;
    _sectorData = nullptr;
    _rawDataBuffer = nullptr;
    _currentReadTrack = nullptr;
    _bytesToRead = 0;
    _bytesToWrite = 0;
    _useDeletedDataMark = false;
    _rawDataBufferIndex = 0;
    _crcAccumulator = 0xFFFF;
    _writeTrackTarget = nullptr;
    _crcStartPosition = 0;
    _writeTrackEscapeNext = false;

    // Clear timing state
    _time = 0;
    _lastTime = 0;
    _diffTime = 0;
    _delayTStates = 0;

    // Clear FDD/index state
    _index = false;
    _prevIndex = false;
    _lastIndexPulseStartTime = 0;
    _indexPulseCounter = 0;
    _waitIndexPulseCount = SIZE_MAX;
    _motorTimeoutTStates = 0;
    _spinUpDoneAt = SIZE_MAX;

    // Stop a spinning motor before the controller goes to sleep below: a sleeping
    // controller never runs processFDDMotorState(), so a motor left spinning here
    // would never time out and NC_FDD_MOTOR_STOPPED / NC_FDD_STATE_CHANGED would
    // never be published (stale motor LED in the UI). Guarded so a fresh construction
    // (motor already off) posts nothing.
    if (_selectedDrive && _selectedDrive->getMotor())
    {
        stopFDDMotor();
    }
    // The select latch follows _drive = 0 (drive A)
    if (_drives[0])
    {
        _selectedDrive = _drives[0];
    }

    _rateRetryState = WDSTATE::S_IDLE;
    _rateRetryDeadline = 0;

    // Clear Force Interrupt condition monitoring
    _interruptConditions = 0;
    _prevReady = false;

    // Clear error flags
    clearAllErrors();

    // Deassert output signals
    _drq_served = false;
    clearIntrq();
    clearDrq();

    // Clear debug state
    _lastDebugLogTime = 0;

    // Start in sleep mode - will wake on first port access
    setSleeping(true);
    _wakeTimestamp = 0;

    // Force the next notifyFdcStateChanged() to post (registers were replaced wholesale)
    _fdcNotifyCacheValid = false;
}

void WD1793::process()
{
    // Timing synchronization between host and FDC (specific for software emulation)
    processClockTimings();

    // Emulate disk rotation and index strobe changes
    processFDDIndexStrobe();

    // Maintain FDD motor state
    processFDDMotorState();

    // Monitor Force Interrupt conditions (I0, I1, I2)
    // I2 is handled in processFDDIndexStrobe(), I0/I1 are handled here
    processForceInterruptConditions();

    // Process counters and timeouts
    // - DRQ (Data Request) serving timeout
    // - RNF (Record Not Found)
    // - Seek error
    // - Index timeout
    processCountersAndTimeouts();

    /// region <HandlerMap as the replacement for lengthy switch()>

    // Get the handler for State1
    FSMHandler handler = _stateHandlers[_state];

    if (handler)  // Handler found
    {
        // Call the correspondent handler through the pointer or reference
        (this->*handler)();
    }
    else  // Handler is not available
    {
        MLOGERROR("No handler available for the state %d (%s)", _state, WDSTATEToString(_state).c_str());
    }

    /// endregion </HandlerMap as the replacement for lengthy switch()>

    // Publish the visible FDC state after the FSM advanced (diff-gated — posts
    // only when drive/side/track/sector/busy/motor actually changed)
    notifyFdcStateChanged();
}

/// endregion </Methods>

/// region <Helper methods>

void WD1793::onDiskChanged(FDD* drive)
{
    // A disk was inserted or ejected. The caller releases the previous image
    // right after this, so every pointer into it goes now - wherever the
    // command in progress is. The command then ends on its next step the way
    // the chip ends one when the medium goes away: the read and write paths
    // find no buffer and finish with NOT READY.
    // The pointers belong to the drive the command started on, which need not be the selected one: a program may
    // select another drive in the middle of a command or after it (the sector in hand stays). A change there freed
    // their target as well (heap use after free under the format's writes: WD1793_Fuzz_Test)
    if (drive != _selectedDrive && _commandDrive != nullptr && drive != _commandDrive)
        return;
    _currentSector = nullptr;
    _currentReadTrack = nullptr;
    _idamData = nullptr;
    _sectorData = nullptr;
    _rawDataBuffer = nullptr;
    _writeTrackTarget = nullptr;
}

void WD1793::ejectDisk()
{
    if (_selectedDrive)
    {
        _selectedDrive->ejectDisk();
    }
}

/// Wake FDD from sleep mode (called on port access)
void WD1793::wakeUp()
{
    if (_sleeping)
    {
        setSleeping(false);
        updateTimeFromEmulatorState();
        _wakeTimestamp = _time;
        MLOGDEBUG("WD1793 waking up from sleep mode");
    }
}

/// Put FDD into sleep mode (called when idle for too long)
void WD1793::enterSleepMode()
{
    if (!_sleeping)
    {
        setSleeping(true);
        MLOGDEBUG("WD1793 entering sleep mode");
    }
}

void WD1793::setSleeping(bool sleeping)
{
    _sleeping = sleeping;
    // An edge card's controller (MGT +D) steps through the work gate only while awake: asleep, handleStep does
    // nothing, so its machine runs the plain step (EmulatorContext::RefreshCardFdcWork). Sleep changes are rare
    if (_context && _context->cardFdcCount != 0)
        _context->RefreshCardFdcWork();
}

/// Handle Beta128 interface system controller commands
/// @param value
void WD1793::processBeta128(uint8_t value)
{
    // Set active drive, Bits[0,1] (0..3)
    selectDrive(value & 0b0000'0011);

    // Set side Bit[4] (0..1)
    _sideUp = ~(value >> 4) & 0b0000'0001;

    // Reset Bit[3] (active low)
    bool reset = !(value & 0b0000'0100);

    if (reset)
    {
        // Perform full WD1793 chip reset. internalReset() also stops a spinning
        // motor (with notifications) and zeroes the motor timeout and index counters.
        this->reset();

        // The drive select lines are the Beta 128 latch, not the chip: the reset leaves them as written
        selectDrive(value & 0b0000'0011);

        _statusRegister &= ~WDS_NOTRDY;
        raiseIntrq();
    }
    else
    {
        _beta128Register = value;

        // Sync time and update index strobe based on actual disk rotation position
        updateTimeFromEmulatorState();
        processFDDIndexStrobe();
    }

    notifyFDDStateChanged();
}

/// Drive select (Beta 128 system register bits 1-0): the chip talks to that drive from now on. The motor line
/// is shared by the drives, so a spinning motor carries over to the newly selected drive (its timeout runs on)
void WD1793::selectDrive(uint8_t drive)
{
    _drive = drive & 0b0000'0011;
    FDD* target = _drives[_drive];
    if (!target || target == _selectedDrive)
    {
        return;
    }

    const bool motorOn = _selectedDrive && _selectedDrive->getMotor();
    if (motorOn)
    {
        _selectedDrive->setMotor(false);
    }
    _selectedDrive = target;
    if (motorOn)
    {
        _selectedDrive->setMotor(true);
    }
}

/// WD1772 spin-up (data sheet, Type I / II / III flowcharts): a command that finds MO low raises it; with h = 0 it
/// then waits 6 index pulses before doing anything, with h = 1 it goes on at once (and status bit 5 stays clear).
/// The command handler has already scheduled its first FSM state: the wait is put in front of it
void WD1793::applySpinUp1772(uint8_t command, bool motorWasOn)
{
    if (motorWasOn)
    {
        return;  // MO was high: no spin-up, bit 5 keeps its value
    }

    if (command & CMD_SEEK_HEADLOAD)  // h = 1: spin-up disabled
    {
        _spinUpDoneAt = SIZE_MAX;
        return;
    }

    // Without a disk there are no index pulses and the chip would wait for ever; the emulation ends the spin-up after
    // the same time and lets the command fail the way it fails without a disk (seek error / record not found)
    size_t spinUp = SPIN_UP_REVOLUTIONS_1772 * DISK_ROTATION_PERIOD_TSTATES;
    if (isFastDiskArmed())
    {
        spinUp = fastDelay(_state == WDSTATE::S_WAIT ? _state2 : _state, spinUp);
    }
    _spinUpDoneAt = _time + spinUp;

    if (_state == WDSTATE::S_WAIT)
    {
        _delayTStates += static_cast<int64_t>(spinUp);
    }
    else if (_state != WDSTATE::S_IDLE)
    {
        _state2 = _state;
        _state = WDSTATE::S_WAIT;
        _delayTStates = static_cast<int64_t>(spinUp);
    }
}

/// The status register as a WD1772 shows it. The FSM keeps the WD1793 meaning of the bits; the 1772 differs in:
/// bit 7 = motor on (MO), not NOT READY; Type I bit 5 = spin-up complete, not head loaded. A Type II / III command
/// the FSM ended as not ready (no disk) reads as record not found: the 1772 has no READY input
uint8_t WD1793::Status1772(uint8_t status) const
{
    const bool notReady = (status & WDS_NOTRDY) != 0;
    status &= static_cast<uint8_t>(~WDS_NOTRDY);
    if (_selectedDrive && _selectedDrive->getMotor())
    {
        status |= WDS_MOTORON_1772;
    }

    if (HasTypeOneStatus())
    {
        status &= static_cast<uint8_t>(~WDS_SPINUP_1772);
        if (_time >= _spinUpDoneAt)
        {
            status |= WDS_SPINUP_1772;
        }
    }
    else if (notReady && !(status & WDS_BUSY))
    {
        status |= WDS_NOTFOUND;
    }
    return status;
}

void WD1793::RestoreNoDriveSelected()
{
    if (_noDrive)
        _selectedDrive = _noDrive.get();
}

void WD1793::selectDriveLine(int drive)
{
    wakeUp();
    process();

    if (drive >= 0 && drive < static_cast<int>(_drives.size()) && _drives[drive])
    {
        selectDrive(static_cast<uint8_t>(drive));
    }
    else if (_selectedDrive != _noDrive.get())
    {
        // No drive on the select lines: the chip sees no disk and no index. The motor line stays the chip's: the
        // drive that was selected stops listening to it
        const bool motorOn = _selectedDrive && _selectedDrive->getMotor();
        if (motorOn)
        {
            _selectedDrive->setMotor(false);
        }
        _selectedDrive = _noDrive.get();
        if (motorOn)
        {
            _selectedDrive->setMotor(true);
        }
    }

    notifyFDDStateChanged();
    notifyFdcStateChanged();
}

void WD1793::setSide(bool side1)
{
    wakeUp();
    process();
    _sideUp = side1;
    notifyFdcStateChanged();
}

void WD1793::setDensityLine(bool singleDensity)
{
    const uint8_t value = singleDensity ? static_cast<uint8_t>(_beta128Register | BETA_CMD_DENSITY)
                                        : static_cast<uint8_t>(_beta128Register & ~BETA_CMD_DENSITY);
    if (value == _beta128Register)
        return;
    wakeUp();
    process();
    _beta128Register = value;
    notifyFdcStateChanged();
}

void WD1793::RestoreSnapshotRegisters(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, uint8_t status,
                                      bool stepIn)
{
    processBeta128(system);
    RestoreTaskRegisters(track, sector, data, status, stepIn);
}

void WD1793::RestoreTaskRegisters(uint8_t track, uint8_t sector, uint8_t data, uint8_t status, bool stepIn)
{
    _trackRegister = track;
    _sectorRegister = sector;
    _dataRegister = data;
    _statusRegister = static_cast<uint8_t>(status & ~(WDS_BUSY | WDS_DRQ));
    _stepDirectionIn = stepIn ? 1 : 0;
}

/// Current floppy state (selected drive, head position, registers, motor, media)
FDDStateInfo WD1793::getFDDState()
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
void WD1793::notifyFDDStateChanged()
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
void WD1793::notifyFdcStateChanged()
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

/// Handle motor start/stop events as well as timeouts
void WD1793::processFDDMotorState()
{
    // Only process timeout if motor is actually running
    if (_motorTimeoutTStates <= 0)
    {
        return;  // Motor already stopped or timeout not set
    }

    // WD1772: the 9 revolutions are counted from the end of the command, the motor never stops under one
    if (Is1772() && (_statusRegister & WDS_BUSY))
    {
        _motorTimeoutTStates = static_cast<int64_t>(MOTOR_OFF_REVOLUTIONS_1772 * DISK_ROTATION_PERIOD_TSTATES);
        return;
    }

    // Apply time difference from the previous call
    _motorTimeoutTStates -= _diffTime;

    if (_motorTimeoutTStates <= 0)
    {
        // Motor timeout passed. Prepare to stop
        _motorTimeoutTStates = 0;

        _statusRegister |= WDS_NOTRDY;  // Set NOT READY status bit

        // Unload head (and set all required flags)
        if (_headLoaded)
        {
            unloadHead();
        }

        // Send stop motor command to FDD
        if (_selectedDrive->getMotor())
        {
            stopFDDMotor();
        }
    }
}

/// Monitor Force Interrupt conditions I0 and I1 (ready state transitions)
/// I0: Not-Ready to Ready transition
/// I1: Ready to Not-Ready transition  
/// I2 is monitored in processFDDIndexStrobe()
void WD1793::processForceInterruptConditions()
{
    // Skip if no interrupt conditions are being monitored
    if (_interruptConditions == 0)
    {
        return;
    }

    // Get current ready state
    bool currentReady = isReady();
    
    // Check for I0: Not-Ready to Ready transition
    if (_interruptConditions & WD_FORCE_INTERRUPT_NOT_READY)
    {
        if (!_prevReady && currentReady)
        {
            MLOGINFO("Force Interrupt I0: INTRQ raised on Not-Ready->Ready transition");
            raiseIntrq();

            // NOTE: Do NOT clear the condition - it persists until a new command is issued
            // This allows software to detect multiple disk insertions without re-issuing $D1
        }
    }

    // Check for I1: Ready to Not-Ready transition
    if (_interruptConditions & WD_FORCE_INTERRUPT_READY)
    {
        if (_prevReady && !currentReady)
        {
            MLOGINFO("Force Interrupt I1: INTRQ raised on Ready->Not-Ready transition");
            raiseIntrq();
            
            // NOTE: Do NOT clear the condition - it persists until a new command is issued
            // This allows software to detect multiple disk ejections without re-issuing $D2
        }
    }

    // Update previous ready state for next cycle
    _prevReady = currentReady;
}

/// Emulate disk rotation and index strobe changes
void WD1793::processFDDIndexStrobe()
{
    // Based on:
    // - 300 revolutions per minute => 5 revolutions per second => 200ms or 1/5 second for single revolution
    // - base Z80 frequency 3.5MHz
    // We're getting 700'000 Z80 clock cycles period for each disk revolution / rotation
    static constexpr const size_t INDEX_STROBE_DURATION_IN_TSTATES =
        TSTATES_PER_MS * FDD::DISK_INDEX_STROBE_DURATION_MS;

    bool diskInserted = _selectedDrive && _selectedDrive->isDiskInserted();
    bool motorOn = _motorTimeoutTStates > 0 && _selectedDrive->getMotor();
    bool oldIndex = _index;

    if (diskInserted && motorOn)
    {
        // Calculate the current position in the disk rotation
        size_t diskRotationPhaseCounter = _time % DISK_ROTATION_PERIOD_TSTATES;

        // Index pulse is active for the first few ms of each revolution
        _index = (diskRotationPhaseCounter < INDEX_STROBE_DURATION_IN_TSTATES);

        // Detect rising edge of index pulse (transition from low to high)
        if (!_prevIndex && _index)
        {
            _indexPulseCounter++;

            MLOGDEBUG("Index pulse #%u detected at T-state: %llu. Motor timeout remaining: %d T-states (%.2f ms)",
                      _indexPulseCounter, _time, _motorTimeoutTStates, _motorTimeoutTStates * 1000.0 / Z80_FREQUENCY);

            // Force Interrupt I2 condition: generate interrupt on EACH index pulse
            // Per WD1793 datasheet: "The interrupt is generated on every index pulse"
            if (_interruptConditions & WD_FORCE_INTERRUPT_INDEX_PULSE)
            {
                MLOGINFO("Force Interrupt I2: INTRQ raised on index pulse #%u", _indexPulseCounter);
                raiseIntrq();
                // NOTE: Do NOT clear the condition - I2 triggers on EVERY index pulse
                // until a new command is issued that clears _interruptConditions
            }
        }

        // Debug log for index pulse state changes
        if (oldIndex != _index)
        {
            if (_index)
            {
                // Pulse started
                _lastIndexPulseStartTime = _time;
                MLOGDEBUG(">> Index pulse #%d started at T-state: %llu", _indexPulseCounter, _time);
            }
            else if (_lastIndexPulseStartTime > 0)
            {
                // Pulse ended - log duration
                uint64_t pulseDurationTStates = _time - _lastIndexPulseStartTime;
                double pulseDurationMs = pulseDurationTStates * 1000.0 / Z80_FREQUENCY;
                std::string formattedTStates =
                    StringHelper::FormatWithCustomThousandsDelimiter(pulseDurationTStates, '\'');

                MLOGDEBUG("<< Index pulse #%d ended at T-state: %llu (duration: %s T-states, %.2f ms)",
                          _indexPulseCounter, _time, formattedTStates.c_str(), pulseDurationMs);
            }
            else
            {
                MLOGDEBUG("Index pulse state changed at T-state: %llu (unknown duration)", _time);
            }
        }
    }
    else
    {
        _index = false;  // No index pulse when disk not inserted or motor off
    }

    // Update previous index state for edge detection in the next call
    _prevIndex = _index;

    // Status bit 1 is the index pulse in the Type I layout and DRQ in every other one
    if (HasTypeOneStatus())
    {
        if (_index)
        {
            _statusRegister |= WDS_INDEX;
        }
        else
        {
            _statusRegister &= ~WDS_INDEX;
        }
    }

    // Debug: Log if we're not getting any index pulses
    // Use instance member to avoid race conditions across multiple WD1793 instances
    if (_time - _lastDebugLogTime > Z80_FREQUENCY)  // Log once per second
    {
        _lastDebugLogTime = _time;
        double milliseconds = (static_cast<double>(_time) * 1000.0) / Z80_FREQUENCY;
        MLOGDEBUG("Motor state: %s, Disk inserted: %s, Index pulses: %u, Time: %.2f ms (%llu T-states)",
                  motorOn ? "ON" : "OFF", diskInserted ? "YES" : "NO", _indexPulseCounter, milliseconds, _time);
    }
}

/// Process counters and timeouts
/// - DRQ (Data Request) serving timeout
/// - RNF (Record Not Found)
/// - Seek error
/// - Index timeout
void WD1793::processCountersAndTimeouts() {}

/// Ensure FDD motor is spinning and set default stop timeout
/// @details Condition for Timeout: The FDC is in an idle state (Busy status bit S0 = 0,
/// meaning no command is currently being executed).
/// Timeout Trigger: 15 Index Pulses (IP) have occurred while the FDC remains idle and the head is loaded (HLD is
/// active). Action: After the 15th Index Pulse is detected under these conditions, the FDC automatically de-asserts the
/// HLD (Head Load) signal, causing the R/W head to unload from the disk surface.
///
/// Since an Index Pulse occurs once per disk revolution:
///   The timeout is 15 disk revolutions.
void WD1793::prolongFDDMotorRotation()
{
    // Set motor timeout to 15 disk revolutions (3 seconds at 5 RPS)
    static constexpr const size_t REVOLUTIONS_FOR_TIMEOUT = 15;  // 15 revolutions at 5 RPS = 3 seconds
    static constexpr const size_t TSTATES_PER_REVOLUTION = Z80_FREQUENCY / FDD::DISK_REVOLUTIONS_PER_SECOND;
    // WD1772: MO drops after 9 revolutions with no command (counted while idle, see processFDDMotorState())
    const size_t revolutions = Is1772() ? MOTOR_OFF_REVOLUTIONS_1772 : REVOLUTIONS_FOR_TIMEOUT;
    _motorTimeoutTStates = static_cast<int64_t>(revolutions * TSTATES_PER_REVOLUTION);

    // Start motor if not spinning yet
    if (!_selectedDrive->getMotor())
    {
        startFDDMotor();
    }
}

/// Activates FDD motor
void WD1793::startFDDMotor()
{
    _selectedDrive->setMotor(true);
    notifyFDDStateChanged();

    double milliseconds = ((double)_time * 1000.0) / Z80_FREQUENCY;
    MLOGINFO("FDD motor started: %.2f ms (T-states: %llu)", milliseconds, _time);
}

/// Stops FDD motor
void WD1793::stopFDDMotor()
{
    _selectedDrive->setMotor(false);
    _motorTimeoutTStates = 0;
    _spinUpDoneAt = SIZE_MAX;  // WD1772 status bit 5: a new spin-up is needed
    notifyFDDStateChanged();

    // Reset index pulse counter and related state when motor is stopped
    _index = false;
    _prevIndex = false;
    _lastIndexPulseStartTime = 0;

    MLOGINFO("FDD motor stopped");

#if defined(_DEBUG)
    {
        double milliseconds = ((double)_time * 1000.0) / Z80_FREQUENCY;
        MLOGINFO("FDD motor stopped: %.2f ms (T-states: %llu)", milliseconds, _time);
    }
#endif  // _DEBUG

    MLOGEMPTY();
    MLOGEMPTY();
}

/// Load head
void WD1793::loadHead()
{
    if (isType1Command(_commandRegister))
    {
        _statusRegister |= WDS_HEADLOADED;
    }

    _extStatus |= SIG_OUT_HLD;
    _headLoaded = true;

    MLOGINFO("> Head loaded");

    // Reset FDD motor stop timer
    prolongFDDMotorRotation();
}

/// Unload head
void WD1793::unloadHead()
{
    // Update status register only if Type1 command was executed
    if (isType1Command(_commandRegister))
    {
        _statusRegister &= ~WDS_HEADLOADED;
    }

    _extStatus &= ~SIG_OUT_HLD;  // Unload read-write head
    _headLoaded = false;

    MLOGINFO("< Head unloaded");
}

bool WD1793::HasTypeOneStatus() const
{
    if (_lastDecodedCmd == WD_CMD_FORCE_INTERRUPT)
        return (_lastCmdValue & FI_KEEPS_COMMAND_STATUS) == 0;
    return isType1Command(_commandRegister);
}

uint8_t WD1793::getStatusRegister()
{
    if (HasTypeOneStatus())
    {
        // Type I or type IV command

        // Clear all bits that will be recalculated
        _statusRegister &= ~(WDS_INDEX | WDS_TRK00 | WDS_SEEKERR | WDS_HEADLOADED | WDS_WRITEPROTECTED);

        // Update index strobe state according to rotation timings
        processFDDIndexStrobe();

        // Set Status Register bits specific for Type I commands
        if (_selectedDrive->isWriteProtect())
        {
            _statusRegister |= WDS_WRITEPROTECTED;
        }
        else
        {
            _statusRegister &= ~WDS_WRITEPROTECTED;
        };

        // Set head load state based on HLD and HLT signals
        uint8_t headStatus = ((_extStatus & SIG_OUT_HLD) && (_beta128Register & 0b0000'1000)) ? WDS_HEADLOADED : 0;
        if (headStatus)
        {
            _statusRegister |= headStatus;
        }
        else
        {
            _statusRegister &= ~headStatus;
        };

        if (_seek_error)
        {
            _statusRegister |= WDS_SEEKERR;
        }
        else
        {
            _statusRegister &= ~WDS_SEEKERR;
        };

        if (_crc_error)
        {
            _statusRegister |= WDS_CRCERR;
        }
        else
        {
            _statusRegister &= ~WDS_CRCERR;
        };

        if (_selectedDrive->isTrack00())
        {
            _statusRegister |= WDS_TRK00;
        }
        else
        {
            _statusRegister &= ~WDS_TRK00;
        };

        if (_index)
        {
            _statusRegister |= WDS_INDEX;
        }
        else
        {
            _statusRegister &= ~WDS_INDEX;
        };

        // NOT READY (bit 7) - same logic for Type I commands
        if (isReady())
        {
            _statusRegister &= ~WDS_NOTRDY;
        }
        else
        {
            _statusRegister |= WDS_NOTRDY;
        }
    }
    else
    {
        // Type II or III command specific status register bits
        // Main differences:
        // - Bit 1 means DRQ (Data Request)
        // - Bit 2 means LOST DATA (CPU was unable to read or write the data from data register during 13us waiting
        // period)
        // - Bits 3 to 6 are specific for each command
        // - Bit 7 means NOT READY (FDC is not ready to accept commands)

        // Reset bits according each command requirements from the datasheet.
        // The error bits of a Type II / III command are set in the register by the command itself (the FIFO
        // actions, the CRC check, the write protect check) and cleared when the next command starts
        // (startType2Command / startType3Command): a status read only adds the error flags, it never clears
        // a bit. Clearing on a false flag erased RECORD NOT FOUND and CRC ERROR (the FSM sets the bits, not the
        // flags), so TR-DOS and programs saw status #00 after a failed READ / WRITE SECTOR
        switch (_lastDecodedCmd)
        {
            case WD_CMD_READ_ADDRESS:
                _statusRegister &= 0b1001'1111;  // Reset bit5 and bit6 as stated in the datasheet
                _statusRegister |= (_record_not_found ? WDS_NOTFOUND : 0) | (_crc_error ? WDS_CRCERR : 0);
                break;
            case WD_CMD_READ_SECTOR:
                _statusRegister &= 0b1011'1111;  // Reset bit 6 as stated in the datasheet
                _statusRegister |= (_record_not_found ? WDS_NOTFOUND : 0) | (_crc_error ? WDS_CRCERR : 0);
                break;
            case WD_CMD_WRITE_SECTOR:
                // No bits reset => All bits are used for the Write Sector command
                _statusRegister |= (_write_protect ? WDS_WRITEPROTECTED : 0) | (_write_fault ? WDS_WRITEFAULT : 0) |
                                   (_record_not_found ? WDS_NOTFOUND : 0) | (_crc_error ? WDS_CRCERR : 0);
                break;
            case WD_CMD_READ_TRACK:
                _statusRegister &= 0b1000'0111;  // Reset bits 3 to 6 as stated in the datasheet

                // DRQ bit means that a raw data byte, including gaps and sync marks, is placed into the Data Register
                break;
            case WD_CMD_WRITE_TRACK:
                _statusRegister &= 0b1110'0111;  // Reset bit3 and bit4 as stated in the datasheet
                _statusRegister |= (_write_protect ? WDS_WRITEPROTECTED : 0) | (_write_fault ? WDS_WRITEFAULT : 0);
                break;
            case WD_CMD_FORCE_INTERRUPT:
                // It cut a Type II / III command short: that command's bits stay as they were
                break;
            default:
                throw std::logic_error("Unknown FDC command");
                break;
        }

        // NOT READY (bit 7) is driven by FDC state machine
        if (isReady())
        {
            _statusRegister &= ~WDS_NOTRDY;
        }
        else
        {
            _statusRegister |= WDS_NOTRDY;
        }

        if (_lost_data)
            _statusRegister |= WDS_LOSTDATA;
        if (_drq_out)
        {
            _statusRegister |= WDS_DRQ;
        }
        else
        {
            _statusRegister &= ~WDS_DRQ;
        }
    }

    // BUSY (bit 0) is driven by an FDC state machine and set directly during command processing

    return _statusRegister;
}

bool WD1793::isReady()
{
    // FDC is ready when disk is inserted and motor is running
    bool diskInserted = _selectedDrive->isDiskInserted();
    bool motorOn = _selectedDrive->getMotor();
    bool result = diskInserted && motorOn;

    return result;
}

void WD1793::addObserver(IWD1793Observer* observer)
{
    if (observer && std::find(_observers.begin(), _observers.end(), observer) == _observers.end())
    {
        _observers.push_back(observer);
    }
}

void WD1793::CommandRecord::ToState(StateNode& node) const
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

void WD1793::removeObserver(IWD1793Observer* observer)
{
    _observers.erase(std::remove(_observers.begin(), _observers.end(), observer), _observers.end());
}

/// endregion </Helper methods>

/// region <Command handling>

/// Detect Type1 command (RESTORE, SEEK, STEP, STEP IN, STEP OUT)
/// @param command
/// @return
bool WD1793::isType1Command(uint8_t command)
{
    // Type 1 commands have Bit7 low
    static constexpr uint8_t TYPE1_MASK = 0b1000'0000;

    bool result = false;
    uint8_t masked = command & TYPE1_MASK;

    if (masked == 0)
    {
        result = true;
    }

    return result;
}

/// Detect Type2 command (READ SECTOR, WRITE SECTOR)
/// @param command
/// @return
bool WD1793::isType2Command(uint8_t command)
{
    // Type 2 commands have Bit7 high and decoded using highest 3 bits
    static constexpr uint8_t TYPE2_MASK = 0b1110'0000;

    bool result = false;
    uint8_t masked = command & TYPE2_MASK;

    // If READ SECTOR or WRITE SECTOR command codes met
    if (masked == 0b1000'0000 || masked == 0b1010'0000)
    {
        result = true;
    }

    return result;
}

/// Detect Type3 command (READ ADDRESS, READ TRACK, WRITE TRACK)
/// @param command
/// @return
bool WD1793::isType3Command(uint8_t command)
{
    // Type 3commands have Bit7 high and decoded using highest 4 bits
    static constexpr uint8_t TYPE3_MASK = 0b1111'0000;

    bool result = false;
    uint8_t masked = command & TYPE3_MASK;

    // If READ ADDRESS or READ TRACK or WRITE TRACK command codes met
    if (masked == 0b1100'0000 || masked == 0b1110'0000 || masked == 0b1111'0000)
    {
        result = true;
    }

    return result;
}

/// Detect Type4 command (FORCE INTERUPT)
/// @param command
/// @return
bool WD1793::isType4Command(uint8_t command)
{
    // Type 3commands have Bit7 high and decoded using highest 4 bits
    static constexpr uint8_t TYPE3_MASK = 0b1111'0000;

    bool result = false;
    uint8_t masked = command & TYPE3_MASK;

    // If FORCE INTERRUPT command codes met
    if (masked == 0b1101'0000)
    {
        result = true;
    }

    return result;
}

WD1793::WD_COMMANDS WD1793::decodeWD93Command(uint8_t value)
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

    WD1793::WD_COMMANDS result = WD_CMD_RESTORE;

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
        result = (WD1793::WD_COMMANDS)index;
    }

    return result;
}

uint8_t WD1793::getWD93CommandValue(WD1793::WD_COMMANDS command, uint8_t value)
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

/// Handles port #1F (CMD) port writes
/// @param value Command written
void WD1793::processWD93Command(uint8_t value)
{
    static constexpr CommandHandler const commandTable[] = {
        &WD1793::cmdRestore,   &WD1793::cmdSeek,       &WD1793::cmdStep,          &WD1793::cmdStepIn,
        &WD1793::cmdStepOut,   &WD1793::cmdReadSector, &WD1793::cmdWriteSector,   &WD1793::cmdReadAddress,
        &WD1793::cmdReadTrack, &WD1793::cmdWriteTrack, &WD1793::cmdForceInterrupt};

    // Decode command
    WD1793::WD_COMMANDS command = decodeWD93Command(value);
    uint8_t commandValue = getWD93CommandValue(command, value);

    if (command < sizeof(commandTable) / sizeof(commandTable[0]))
    {
        const CommandHandler& handler = commandTable[command];
        bool isBusy = _statusRegister & WDS_BUSY;

        // All commands except Force Interrupt are ignored while busy. An ignored write must not touch the
        // running command's context: status format and the Type I FSM read it (a loader writing READ SECTOR
        // during a SEEK must still see the SEEK's Type I status, as TR-DOS #2F1B retries on it)
        if (command != WD_CMD_FORCE_INTERRUPT && isBusy)
        {
            notifyFdcStateChanged();
            return;
        }

        // A Force Interrupt that cuts a Type II / III command short leaves its status layout (read before the
        // registers below change)
        const bool keepsCommandStatus = command == WD_CMD_FORCE_INTERRUPT && _state != S_IDLE && !HasTypeOneStatus();

        // Persist information about command
        if (command != WD_CMD_FORCE_INTERRUPT)
            _commandDrive = _selectedDrive;
        _commandRegister = value;
        _lastDecodedCmd = command;
        _lastCmdValue = commandValue | (keepsCommandStatus ? FI_KEEPS_COMMAND_STATUS : 0);

        // The command history: one flag check while it is off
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

        // Notify observers
        for (auto* obs : _observers)
        {
            obs->onFDCCommand(value, *this);
        }

        if (command == WD_CMD_FORCE_INTERRUPT)  // Force interrupt command executes in any state
        {
            // Call the corresponding command method
            (this->*handler)(commandValue);

            // It takes effect at once: its history entry ends here (the command it cut short stays not done)
            if (_commandHistory.On() && !_context->ttdReplayActive) [[unlikely]]
            {
                _commandHistory.UpdateLast([this](CommandRecord& record) {
                    record.done = true;
                    record.end = _time;
                    record.status = _statusRegister;
                });
            }
        }
        else
        {
            _statusRegister |= WDS_BUSY;
            _beta128status = 0;
            _indexPulseCounter = 0;

            const bool motorWasOn = _selectedDrive && _selectedDrive->getMotor();

            // Call the corresponding command method
            (this->*handler)(commandValue);

            if (Is1772())
            {
                applySpinUp1772(value, motorWasOn);
            }
        }
    }

    // Command start is a stable point — BUSY went active, publish it
    notifyFdcStateChanged();
}

/// Resolves Type1 Command r0r1 bits into stepping rate in ms
/// @param command Type1 command
/// @return Resolved stepping speed rate in milliseconds
uint8_t WD1793::getPositioningRateForType1CommandMs(uint8_t command)
{
    uint8_t rateIndex = command & 0b0000'0011;
    uint8_t result = Is1772()                             ? STEP_TIMINGS_MS_1772[rateIndex]
                     : (_fdcClock == FdcClock::Clock2MHz) ? STEP_TIMINGS_MS_2MHZ[rateIndex]
                                                          : STEP_TIMINGS_MS_1MHZ[rateIndex];

    return result;
}

/// region <Controller clock and data rate>

void WD1793::SetClockPolicy(FdcClockPolicy policy)
{
    _clockPolicy = policy;
    if (policy != FdcClockPolicy::Latched)
    {
        _fdcClock = FdcClock::Clock1MHz;
    }
}

bool WD1793::SetLatchedClock(FdcClock clock, FdcDataRate rate)
{
    if (_clockPolicy != FdcClockPolicy::Latched)
    {
        return false;
    }

    const bool rateChanged = rate != _dataRate;
    _fdcClock = clock;
    _dataRate = rate;
    if (rateChanged && _rateRetryState != WDSTATE::S_IDLE)
    {
        retrySearchAtNewRate();
    }
    return true;
}

void WD1793::retrySearchAtNewRate()
{
    // Bring the FSM up to now first (the elapsed time is charged to the pending wait), then look again
    process();
    if (_state != WDSTATE::S_WAIT || _rateRetryState == WDSTATE::S_IDLE)
    {
        return;
    }

    MLOGDEBUG("Data rate now %s: the ID search runs again", _dataRate == FdcDataRate::Rate500Kbps ? "500k" : "250k");
    _record_not_found = false;
    _seek_error = false;
    _crc_error = false;
    _statusRegister &= static_cast<uint8_t>(~(WDS_NOTFOUND | WDS_SEEKERR | WDS_CRCERR));
    _state = _rateRetryState;
    FSMHandler handler = _stateHandlers[_state];
    (this->*handler)();
}

size_t WD1793::notFoundDelay(WDSTATE search, size_t full)
{
    if (_rateRetryState == search && _rateRetryDeadline > _time)
    {
        return static_cast<size_t>(_rateRetryDeadline - _time);
    }
    _rateRetryState = search;
    _rateRetryDeadline = _time + full;
    return full;
}

FdcClockPolicy WD1793::ResolveClockPolicy(FdcClockPolicy machineDefault, int turboVgOverride)
{
    if (turboVgOverride < 0 || machineDefault == FdcClockPolicy::Latched)
    {
        return machineDefault;
    }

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

size_t WD1793::StepPeriodTStates(uint8_t rateIndex) const
{
    rateIndex &= 0b0000'0011;
    const size_t ms = Is1772()                             ? STEP_TIMINGS_MS_1772[rateIndex]
                      : (_fdcClock == FdcClock::Clock2MHz) ? STEP_TIMINGS_MS_2MHZ[rateIndex]
                                                           : STEP_TIMINGS_MS_1MHZ[rateIndex];
    return ms * TSTATES_PER_MS;
}

size_t WD1793::HeadSettleTStates() const
{
    const size_t ms = Is1772()                             ? HEAD_SETTLE_MS_1772
                      : (_fdcClock == FdcClock::Clock2MHz) ? HEAD_SETTLE_MS_2MHZ
                                                           : HEAD_SETTLE_MS_1MHZ;
    return ms * TSTATES_PER_MS;
}

void WD1793::ScheduleStep()
{
    // The chip issues the step pulse and then waits one step period. On a turbo VG board the pulse itself
    // switches CLK to 2 MHz, so the period that follows (and the verify settle) already run at 2 MHz
    if (_clockPolicy == FdcClockPolicy::AutoStepTurbo)
    {
        _fdcClock = FdcClock::Clock2MHz;
    }

    _steppingMotorRate = getPositioningRateForType1CommandMs(_commandRegister);
    transitionFSMWithDelay(WDSTATE::S_STEP, StepPeriodTStates(_commandRegister));
}

uint32_t WD1793::NoiseSeed(size_t cylinder, uint8_t side)
{
    return 0x9E3779B9u ^ static_cast<uint32_t>(cylinder * 2 + side);
}

void WD1793::FillReadTrackNoise(uint32_t seed, size_t length)
{
    _readTrackNoiseSeed = seed;
    // Deterministic (the same track reads the same noise every time: replay / TTD stay exact). xorshift32;
    // the MFM sync values A1 / C2 and the address mark bytes are moved off so nothing in it looks like a mark
    _readTrackNoise.resize(length);
    uint32_t x = seed ? seed : 1u;
    for (size_t i = 0; i < length; i++)
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        uint8_t b = static_cast<uint8_t>(x >> 24);
        switch (b)
        {
            case 0xA1: case 0xC2: case 0xF8: case 0xFB: case 0xFC: case 0xFE:
                b ^= 0x10;
                break;
            default:
                break;
        }
        _readTrackNoise[i] = b;
    }
}

void WD1793::ContinueAfterHeadSettle(WDSTATE nextState)
{
    // Datasheet p.6: "There is also a 15 ms head settling time if the E flag is set in any Type II or III
    // command" - 30 ms at 1 MHz (flowchart footnote: "If TEST = 1 AND CLK = 1 MHZ 30 MS DELAY")
    if (_commandRegister & CMD_DELAY)
    {
        MLOGINFO("E-flag set: head settle delay %zu T-states", HeadSettleTStates());
        transitionFSMWithDelay(nextState, HeadSettleTStates());
    }
    else
    {
        transitionFSM(nextState);
    }
}

/// endregion </Controller clock and data rate>

/// Restore (Seek track 0)
/// @param value
void WD1793::cmdRestore(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Restore: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // We're not sure about the current head position at this moment. Will be determined during step positioning
    _trackRegister = 0xFF;

    // Direction must always be out (towards Track 0)
    _stepDirectionIn = false;

    // Check if already at track 0 - if so, complete immediately (see type1CommandVerify()
    // for how BUSY is still kept briefly visible even on this immediate-completion path)
    if (_selectedDrive->isTrack00())
    {
        _trackRegister = 0;
        type1CommandVerify();
        return;
    }

    // FSM will transition across steps (making required wait cycles as needed):
    // S_STEP -> S_VERIFY -> S_IDLE
    ScheduleStep();
}

/// This command assumes that Track Register contains the track number of the current position
/// of the Read-Write head and the Data Register contains the desired track number.
/// Controller will update the Track register and issue stepping pulses in the appropriate direction
/// until the contents of the Track register are equal to the contents of the Data Register.
/// A verification operation takes place if the V flag is on.
/// The h bit allows the head to be loaded at the start of the command.
/// An interrupt is generated at the completion of the command
/// @param value
void WD1793::cmdSeek(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Seek: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    message += StringHelper::Format(" From trk: %d, to trk: %d", _trackRegister, _dataRegister);
    MLOGINFO(message.c_str());

    startType1Command();

    // Check if already at target track - if so, complete immediately (see type1CommandVerify()
    // for how BUSY is still kept briefly visible even on this immediate-completion path)
    if (_trackRegister == _dataRegister)
    {
        // No step pulses: the head stays where it is. The track register is
        // the controller's belief, not the head position (TR-DOS relies on
        // this for 40-track disks in an 80-track drive: TR = n, head = 2n)
        type1CommandVerify();
        return;
    }

    _stepDirectionIn = _dataRegister > _trackRegister;

    // FSM will transition across steps (making required wait cycles as needed):
    // S_STEP -> ... -> S_STEP -> S_VERIFY -> S_IDLE
    ScheduleStep();
}

/// Performs single head step movement remaining previously set direction
/// @param value STEP command parameter bits
void WD1793::cmdStep(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // FSM will transition across steps (making required wait cycles as needed):
    // S_STEP -> S_VERIFY -> S_IDLE
    ScheduleStep();
}

void WD1793::cmdStepIn(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step In: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // Yes, we move the head towards the central ring (increasing track number)
    _stepDirectionIn = true;

    // FSM will transition across steps (making required wait cycles as needed):
    // S_STEP -> S_VERIFY -> S_IDLE
    ScheduleStep();
}

void WD1793::cmdStepOut(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step Out: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // We move the head outwards, to track 0 (decreasing track number)
    _stepDirectionIn = false;

    // FSM will transition across steps (making required wait cycles as needed):
    // S_STEP -> S_VERIFY -> S_IDLE
    ScheduleStep();
}

/// Executes the Read Sector command (Type II command)
///
/// Initiates a sector read operation on the currently selected drive. This command:
/// 1. Searches for the ID Address Mark (IDAM) matching the track/sector registers
/// 2. Reads sector data into the controller's buffer
/// 3. Generates DRQ for each byte and INTRQ upon completion
///
/// @param value Command byte containing control flags:
///             - Bit 3 (m): Multiple sectors (0=single, 1=multi)
///             - Bit 2 (S): Side select (0=side 0, 1=side 1)
///             - Bit 1 (E): 15ms delay (0=no delay, 1=enable)
///             - Bit 0 (C): Side compare (0=disable, 1=enable)
///
/// @throws std::runtime_error If no disk is inserted or sector not found
///
/// @note Command format: 1 0 0 m S E C 0 (binary)
/// @note Actual sector read occurs in the FSM state machine via _operationFIFO
/// @see WD1793 datasheet section 5.2.2 for timing diagrams
///
/// Typical command values:
///   0x80 (10000000b) - Single sector read, side 0
///   0x84 (10000100b) - Single sector read with side compare
///   0xA0 (10100000b) - Multi-sector read, side 1
void WD1793::cmdReadSector(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Read Sector: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType2Command();
    if (!isReady())
    {
        return;
    }

    // Step 1: search for ID address mark
    // Per WD1793 datasheet: "If a comparison is not made within 5 index pulses,
    // the interrupt line is made active and the Record-Not-Found status bit is set."
    //
    // Note: Current implementation uses immediate sector lookup (no rotational delay).
    // For full accuracy, we would need to simulate disk rotation and IDAM search timing.
    // The sector search itself is handled by the S_READ_SECTOR callback below.

    // Step 2: start sector reading (queue correspondent command to the FIFO)
    // Capture values to avoid dangling pointer issues when drive state changes
    _operationFIFO.push(MakeFifoEvent({FifoKind::ReadSector, DriveIndexOf(_selectedDrive), _trackRegister, _sectorRegister, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    // Start FSM playback using FIFO queue, after the head settle (30 ms @ 1 MHz, 15 ms @ 2 MHz) when E=1
    ContinueAfterHeadSettle(WDSTATE::S_FETCH_FIFO);
}

void WD1793::cmdWriteSector(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Write Sector: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType2Command();
    if (!isReady())
    {
        return;
    }

    // Per WD1793 datasheet: Check write protect before writing
    // If write protected, terminate immediately with WP status
    if (_selectedDrive->isWriteProtect())
    {
        MLOGINFO("Write Sector: Write protect detected - command terminated");
        _statusRegister |= WDS_WRITEPROTECTED;
        _statusRegister &= ~WDS_BUSY;  // Clear BUSY since command is terminated
        _state = S_IDLE;
        _state2 = S_IDLE;
        raiseIntrq();  // Raise interrupt to signal completion
        return;
    }

    // Phase 2 Item 6 - record an external-event marker. Disk writes mutate
    // sector content; the next time the same sector is read back, the bytes
    // will differ from what a replay-from-checkpoint would produce. The
    // marker makes SeekTo refuse to cross this point silently.
    //
    // Hooked *after* the WP early-return so the marker only fires when the
    // write actually starts. No-op unless the TTD session is Recording.
    // The media manager keeps one barrier per drive per frame
    {
        char reason[64];
        std::snprintf(reason, sizeof(reason),
                      "Write Sector trk=%u sec=%u side=%u",
                      static_cast<unsigned>(_trackRegister),
                      static_cast<unsigned>(_sectorRegister),
                      static_cast<unsigned>(_sideUp));
        const std::string slotId = SlotIdOfSelectedDrive();
        FloppyDriveSlot::NoteSlotWrite(_context, slotId, reason);
        // The track under the head is the one the command writes: kept as it is now
        FloppyDriveSlot::BeforeTrackWrite(_context, slotId, _selectedDrive->trackUnderHead(_sideUp ? 1 : 0));
    }

    // Decode command bits:
    // Bit 0 (a0): 0 = Normal Data Mark (FB), 1 = Deleted Data Mark (F8)
    // Bit 4 (m):  0 = Single sector, 1 = Multiple sectors
    bool useDeletedDataMark = (value & CMD_WRITE_DEL) != 0;
    bool multiSector = (value & CMD_MULTIPLE) != 0;
    
    // Store the data mark type for use when sector writing completes
    _useDeletedDataMark = useDeletedDataMark;

    MLOGINFO("  Data Mark: %s, Multi-sector: %s", 
             useDeletedDataMark ? "Deleted (F8)" : "Normal (FB)",
             multiSector ? "Yes" : "No");

    // Step 1: search for ID address mark
    /*
    FSMEvent searchIDAM(WDSTATE::S_SEARCH_ID,
                        []() {}
                        );
    _operationFIFO.push(searchIDAM);
    */

    // Step 2: start sector writing (queue correspondent command to the FIFO)
    // Capture values to avoid dangling pointer issues when drive state changes
    _operationFIFO.push(MakeFifoEvent({FifoKind::WriteSector, DriveIndexOf(_selectedDrive), _trackRegister, _sectorRegister, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    // Start FSM playback using FIFO queue, after the head settle (30 ms @ 1 MHz, 15 ms @ 2 MHz) when E=1
    ContinueAfterHeadSettle(WDSTATE::S_FETCH_FIFO);
}

/// Upon receipt of the Read Address command, the head is loaded and the Busy Status bit is set.
/// The next encountered ID field is then read in from the disk, and the six data bytes of the
/// ID field are assembled and transferred to the DR, and a DRQ is generated for each byte.
/// The six bytes of the ID field are : Track address, Side number, Sector address, Sector Length, CRC1, CRC2.
/// Although the CRC bytes are transferred to the computer, the FD179X checks for validity and the CRC error
/// status bit is set if there is a CRC error. The track address of the ID field is written into the sector
/// register so that a comparison can be made by the user. At the end of the operation, an interrupt is generated
/// and the Busy status bit is reset.
void WD1793::cmdReadAddress(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Read Address: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType3Command();
    if (!isReady())
    {
        return;
    }

    // Step 1: search for ID address mark
    _operationFIFO.push(MakeFifoEvent({FifoKind::SearchId}));

    // Step 2: start IDAM read (6 bytes)
    _operationFIFO.push(MakeFifoEvent({FifoKind::ReadIdam}));

    // Start FSM playback using FIFO queue (after the head settle when E=1)
    ContinueAfterHeadSettle(WDSTATE::S_FETCH_FIFO);
}

void WD1793::cmdReadTrack(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Read Track: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType3Command();
    if (!isReady())
    {
        return;
    }

    // Get raw track data pointer - validate early
    DiskImage* diskImage = _selectedDrive->getDiskImage();
    if (!diskImage)
    {
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(S_END_COMMAND);
        return;
    }

    DiskImage::Track* track = _selectedDrive->trackUnderHead(_sideUp);
    if (!track)
    {
        _statusRegister |= WDS_NOTFOUND;
        transitionFSM(S_END_COMMAND);
        return;
    }

    if (!track->rawData() || track->rawSize() == 0)
    {
        // Handle error - invalid track
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Capture values into the lambda to avoid dangling pointer issues when drive state changes
    _operationFIFO.push(MakeFifoEvent({FifoKind::ReadTrack, DriveIndexOf(_selectedDrive), 0, 0, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    // Per WD1793 datasheet: Wait for index pulse before starting to read
    // Store the target state in _state2 for processWaitIndex to use
    _state2 = S_READ_TRACK;
    
    // Transition to wait for index pulse (after the head settle when E=1)
    ContinueAfterHeadSettle(WDSTATE::S_WAIT_INDEX);
}

void WD1793::cmdWriteTrack(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Write Track: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType3Command();
    if (!isReady())
    {
        return;
    }

    // Check write protect first (per datasheet)
    if (_selectedDrive->isWriteProtect())
    {
        _statusRegister |= WDS_WRITEPROTECTED;
        MLOGINFO("Write Track: Disk is write protected");
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Get track for writing - validate early
    DiskImage* diskImage = _selectedDrive->getDiskImage();
    if (!diskImage)
    {
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Past the last cylinder of the image the disk still has a track (an image lists only what was dumped or
    // created): the image grows. WRITE TRACK has no Record Not Found (status bit 4 is always 0 for it); with no
    // surface under the head at all (a side the image lacks, between two 48 tpi tracks) the drive is not ready
    DiskImage::Track* track = _selectedDrive->trackUnderHeadForWrite(_sideUp);
    if (!track)
    {
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Disk-write marker and the track's undo copy (media versions, TTD): Write Track reformats the whole track
    {
        char reason[64];
        std::snprintf(reason, sizeof(reason),
                      "Write Track (format) trk=%u side=%u",
                      static_cast<unsigned>(_trackRegister),
                      static_cast<unsigned>(_sideUp));
        const std::string slotId = SlotIdOfSelectedDrive();
        FloppyDriveSlot::NoteSlotWrite(_context, slotId, reason);
        FloppyDriveSlot::BeforeTrackWrite(_context, slotId, track);
    }

    // A new track starts with the control-byte language active (an escape left by an aborted command is void)
    _writeTrackEscapeNext = false;

    // Set DRQ to request first byte from host (per datasheet: "The Data Request is activated immediately upon
    // receiving the command"). The byte must be loaded before the index pulse, so the service flag starts false
    // (startType3Command() pre-sets it for the read commands)
    _drq_served = false;
    raiseDrq();

    // Capture values into the lambda to avoid dangling pointer issues
    _operationFIFO.push(MakeFifoEvent({FifoKind::WriteTrack, DriveIndexOf(_selectedDrive), 0, 0, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    // Per WD1793 datasheet: Wait for index pulse before starting to write
    // Store the target state in _state2 for processWaitIndex to use
    _state2 = S_WRITE_TRACK;

    // Transition to wait for index pulse (after the head settle when E=1)
    ContinueAfterHeadSettle(WDSTATE::S_WAIT_INDEX);
}

/// Execute Force Interrupt command
/// @param value Command parameters (already masked)
// ╔═════════╤═════════════════╤═══════════════════════════════════════════════╗
// ║ Command │     Command     │                     Bits                      ║
// ║   type  │       name      │  7  │  6  │  5  │  4  │  3  │  2  │  1  │  0  ║
// ╟─────────┼─────────────────┼─────┼─────┼─────┼─────┼─────┼─────┼─────┼─────╢
// ║    4    │ Force Interrupt │  1  │  1  │  0  │  1  │  J3 │  J2 │  J1 │  J0 ║
// ╚═════════╧═════════════════╧═════╧═════╧═════╧═════╧═════╧═════╧═════╧═════╝
// Bits description:
// Bit0 (J0) = 1 - Not-Ready to Ready transition
// Bit1 (J1) = 1 - Ready to Not-Ready transition
// Bit2 (J2) = 1 - Index pulse
// Bit3 (J3) = 1 - Immediate interrupt
// If all bits [0:3] are not set (= 0) - terminate with no interrupt
/// @details Upon receipt of any command, except the Force Interrupt command, the Busy Status bit is set and the
/// rest of the status bits are updated or cleared for the new command.
///
/// If the Force Interrupt Command is received when there is a current command under execution,
/// the Busy status bit is reset, and the rest of the status bits are unchanged.
///
/// If the Force Interrupt command is received when there is not a current command under execution, the Busy Status bit
/// is reset and the rest of the status bits are updated or cleared. In this case, Status reflects the Type I commands.
void WD1793::cmdForceInterrupt(uint8_t value)
{
    _rateRetryState = WDSTATE::S_IDLE;  // the interrupted search is abandoned
    MLOGINFO("Command Force Interrupt: 0x%02X | %s", value, StringHelper::FormatBinary(value).c_str());

    bool noCommandExecuted = _state == S_IDLE;
    WDSTATE prevState = _state;
    [[maybe_unused]] WDSTATE prevState2 = _state2;

    // A write cut short leaves on the disk what it wrote so far: WRITE TRACK's partial stream is indexed (the
    // index still described the old layout), WRITE SECTOR's data is there without its CRC (a CRC error on read)
    if (!noCommandExecuted && _writeTrackTarget)
    {
        if (_lastDecodedCmd == WD_CMD_WRITE_TRACK && _rawDataBufferIndex > 0)
        {
            _writeTrackTarget->reindex();
            _writeTrackTarget->markRawTrackDirty();
            _writeTrackTarget->markDirty();
        }
        else if (_lastDecodedCmd == WD_CMD_WRITE_SECTOR && _currentSector && _currentSector->hasData &&
                 _rawDataBuffer > _currentSector->data && _rawDataBuffer <= _currentSector->data + _currentSector->dataSize)
        {
            _currentSector->dataCrcValid = _currentSector->isDataCRCValid();
            _currentSector->dirty = true;
            _writeTrackTarget->markDirty();
        }
    }
    _writeTrackTarget = nullptr;
    _currentSector = nullptr;
    _currentReadTrack = nullptr;
    _rawDataBuffer = nullptr;
    _writeTrackEscapeNext = false;

    // Terminate any current command - always happens regardless of I0-I3 flags. A Type II / III command cut short
    // keeps its other status bits, DRQ among them: the CPU may still take the byte waiting in the data register
    _state = S_IDLE;
    _state2 = S_IDLE;
    _delayTStates = 0;
    _statusRegister &= ~WDS_BUSY;
    if (!(_lastCmdValue & FI_KEEPS_COMMAND_STATUS))
        clearDrq();

    // Clear operations FIFO
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    // Extract only the interrupt condition bits (I0-I3); the WD1772 has no READY input, so no I0 / I1
    value &= Is1772() ? 0b0000'1100 : 0b0000'1111;

    // Store interrupt conditions for monitoring (I0, I1, I2)
    // I3 is handled immediately, so we only store I0-I2
    _interruptConditions = value & 0b0000'0111;  // Mask out I3, keep I0, I1, I2

    if (value == 0)  // $D0 - Terminate with NO interrupt
    {
        // Per datasheet: "If I0-I3 = 0, there is no interrupt generated but the current 
        // command is terminated and busy is reset."
        // DO NOT raise INTRQ - this is the key behavior for $D0
        MLOGINFO("Force Interrupt $D0: Terminate without INTRQ");
    }
    else
    {
        // At least one interrupt condition is set
        
        if (value & WD_FORCE_INTERRUPT_IMMEDIATE)  // Bit3 (I3) - Immediate interrupt
        {
            // Immediate interrupt - generate INTRQ now
            raiseIntrq();
            MLOGINFO("Force Interrupt I3: Immediate interrupt");
        }
        else
        {
            // I0, I1, or I2 set - interrupt will be generated when condition occurs
            // The actual interrupt generation happens in process() via monitoring
            
            if (value & WD_FORCE_INTERRUPT_INDEX_PULSE)  // Bit2 (I2)
            {
                MLOGINFO("Force Interrupt I2: Interrupt on next index pulse");
            }
            
            if (value & WD_FORCE_INTERRUPT_READY)  // Bit1 (I1)
            {
                // Store current ready state for transition detection
                MLOGINFO("Force Interrupt I1: Interrupt on Ready->Not-Ready transition");
            }
            
            if (value & WD_FORCE_INTERRUPT_NOT_READY)  // Bit0 (I0)
            {
                // Store current ready state for transition detection
                MLOGINFO("Force Interrupt I0: Interrupt on Not-Ready->Ready transition");
            }
        }
    }

    // Accessing FDC should prolong motor rotation (keeps drive ready)
    prolongFDDMotorRotation();

    // Update status register based on whether a command was executing
    if (noCommandExecuted)
    {
        // Per datasheet: "If the Force Interrupt command is received when there is not a current
        // command under execution, the Busy Status bit is reset and the rest of the status bits
        // are updated or cleared. In this case, Status reflects the Type I commands."
        // WDS_TRK00 and WDS_WRITEPROTECTED are cleared before their conditional re-set as well:
        // a one-way set leaves a stale track-0 / write-protect bit in the cached register after
        // the head has been moved away from track 0 (FDD tracks start at a randomized position).
        _statusRegister &=
            ~(WDS_CRCERR | WDS_SEEKERR | WDS_HEADLOADED | WDS_NOTRDY | WDS_WRITEPROTECTED | WDS_TRK00);
        _statusRegister |= !_selectedDrive->isDiskInserted() ? WDS_NOTRDY : 0x00;
        _statusRegister |= _selectedDrive->isWriteProtect() ? WDS_WRITEPROTECTED : 0x00;

        _statusRegister |= _selectedDrive->getTrack() == 0 ? WDS_TRK00 : 0x00;
        if (_index)
        {
            _statusRegister |= WDS_INDEX;
        }
        else
        {
            _statusRegister &= ~WDS_INDEX;
        };

        MLOGINFO("<<== FORCE_INTERRUPT, no active command");
        MLOGINFO("  Status: %s", StringHelper::FormatBinary(_statusRegister).c_str());
        MLOGINFO("  Beta128: %s\n", StringHelper::FormatBinary(_beta128status).c_str());
    }
    else
    {
        // Per datasheet: "If the Force Interrupt Command is received when there is a current 
        // command under execution, the Busy status bit is reset, and the rest of the status 
        // bits are unchanged."
        MLOGINFO("<<== FORCE_INTERRUPT, command interrupted");
        MLOGINFO("  Command: %s", getWD_COMMANDName(_lastDecodedCmd));
        MLOGINFO("  State: %s, State2: %s\n", WDSTATEToString(prevState).c_str(), WDSTATEToString(prevState2).c_str());
    }
}

void WD1793::startType1Command()
{
    MLOGINFO("==>> Start Type 1 command (%s)", getWD_COMMANDName(_lastDecodedCmd));

    _statusRegister |= WDS_BUSY;                     // Set BUSY flag
    _statusRegister &= ~(WDS_SEEKERR | WDS_CRCERR);  // Clear positioning and CRC errors

    // Clear Data Request and Interrupt request bits before starting command processing
    clearDrq();
    clearIntrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;

    // Ensure the motor is spinning
    prolongFDDMotorRotation();

    // Decode stepping motor rate from bits [0..1] (r0r1)
    _steppingMotorRate = getPositioningRateForType1CommandMs(_commandRegister);

    // Determines if VERIFY (check for ID Address Mark) needs to be done after head positioning
    _verifySeek = _commandRegister & CMD_SEEK_VERIFY;

    // Determines if head should be loaded or unloaded during Type1 command
    _loadHead = _commandRegister & CMD_SEEK_HEADLOAD;
    if (_loadHead)
    {
        loadHead();
    }
    else
    {
        unloadHead();
    }

    // Reset head step counter
    _stepCounter = 0;
}

namespace
{
// Minimum T-states BUSY stays visible on any synchronous (zero-step-delay) command completion:
// a Type I command (Restore/Seek) already at the target track (see type1CommandVerify()), or a
// Type II command finding the drive not ready (see startType2Command()).
constexpr size_t NOT_READY_BUSY_HOLD_TSTATES = 64;
}

void WD1793::startType2Command()
{
    MLOGINFO("==>> Start Type 2 command (%s)", getWD_COMMANDName(_lastDecodedCmd));

    // Fully clear Status Register;
    _statusRegister = 0x00;

    // Set required Status Register flags
    _statusRegister |= WDS_BUSY;

    // Ensure the motor is spinning (wakes drive on Type 2 command)
    prolongFDDMotorRotation();

    if (!_selectedDrive || !_selectedDrive->isDiskInserted())
        _statusRegister |= WDS_NOTRDY;

    // At command start, there's no "previous byte" that could have been lost.
    // Set true so first processReadByte doesn't trigger Lost Data.
    // processReadByte will set this to false after loading each byte.
    _drq_served = true;

    // Clear Data Request and Interrupt request bits before starting command processing
    clearDrq();
    clearIntrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;
    _multiSectorOverrun = false;

    if (!isReady())
    {
        // Drive not ready: the command is not executed and ends with NOT READY + INTRQ. The chip still raises
        // BUSY first and drops it a short time later, so software polling for BUSY after issuing the command
        // (Profi BIOS: OUT #1F,#86 then wait for BUSY=1) sees it. Ending inside the register write hid BUSY
        // entirely and the BIOS hung at "Please wait ...". Hold BUSY for ~18 us (64 T-states: more than the BIOS's first poll, ~30 T after the OUT).
        transitionFSMWithDelay(WD1793::S_END_COMMAND, NOT_READY_BUSY_HOLD_TSTATES);
    }
    else
    {
        // Head must be loaded
        loadHead();

        if (_commandRegister & CMD_DELAY)
        {
            // 30ms @ 1MHz or 15ms @ 2MHz delay requested
        }
        else
        {
            // No delay, so execute the Type2 command immediately
        }
    }
}

void WD1793::startType3Command()
{
    MLOGINFO("==>> Start Type 3 command (%s)", getWD_COMMANDName(_lastDecodedCmd));

    // Fully clear Status Register;
    _statusRegister = 0x00;

    // Set required Status Register flags
    _statusRegister |= WDS_BUSY;

    // Ensure the motor is spinning (wakes drive on Type 3 command)
    prolongFDDMotorRotation();

    if (!_selectedDrive || !_selectedDrive->isDiskInserted())
        _statusRegister |= WDS_NOTRDY;

    // At command start, there's no "previous byte" that could have been lost.
    // Set true so first processReadByte doesn't trigger Lost Data.
    // processReadByte will set this to false after loading each byte.
    _drq_served = true;

    // Clear Data Request and Interrupt request bits before starting command processing
    clearDrq();
    clearIntrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;

    if (!isReady())
    {
        // If the drive is not ready - end immediately
        transitionFSM(WD1793::S_END_COMMAND);
    }
    else
    {
        // Head must be loaded
        loadHead();

        if (_commandRegister & CMD_DELAY)
        {
            // 30ms @ 1MHz or 15ms @ 2MHz delay requested
        }
        else
        {
            // No delay, so execute Type2 command immediately
        }
    }
}

/// Each WD1793 command finishes with resetting BUSY flag
void WD1793::endCommand()
{
    _rateRetryState = WDSTATE::S_IDLE;  // a finished command has no ID search left to repeat
    _statusRegister &= ~WDS_BUSY;  // Reset BUSY flag
    raiseIntrq();                  // INTRQ must be set at a completion of any command

    // The running command of the history ends here
    if (_commandHistory.On() && !_context->ttdReplayActive) [[unlikely]]
    {
        _commandHistory.UpdateLast([this](CommandRecord& record) {
            if (!record.done)
            {
                record.done = true;
                record.end = _time;
                record.status = _statusRegister;
            }
        });
    }

    if (_context->machineEventWatch) [[unlikely]]
    {
        // The errors the command ends with, before its end: CRC ERROR where status bit 3 means it (a Type I verify,
        // READ ADDRESS, READ SECTOR, WRITE SECTOR), RECORD NOT FOUND where bit 4 does (the Type II commands and
        // READ ADDRESS; a Type I command's bit 4 is SEEK ERROR)
        const bool typeI = isType1Command(_commandRegister);
        const bool sectorCommand = _lastDecodedCmd == WD_CMD_READ_ADDRESS || _lastDecodedCmd == WD_CMD_READ_SECTOR ||
                                   _lastDecodedCmd == WD_CMD_WRITE_SECTOR;
        const int registers = _trackRegister << 8 | _sectorRegister;
        if ((typeI || sectorCommand) && (_statusRegister & WDS_CRCERR))
            GSReportHostEvent(_context, GSCardEvent::FdcCrcError, _commandRegister, registers);
        if (sectorCommand && (_statusRegister & WDS_NOTFOUND))
            GSReportHostEvent(_context, GSCardEvent::FdcRecordNotFound, _commandRegister, registers);
        GSReportHostEvent(_context, GSCardEvent::FdcDone, _statusRegister, _commandRegister);
    }

    // Clear FIFO
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    // Debug logging
    MLOGINFO("<<== End command (%s). status: %s beta128: %s", getWD_COMMANDName(_lastDecodedCmd),
             StringHelper::FormatBinary(_statusRegister).c_str(), StringHelper::FormatBinary(_beta128status).c_str());
}

/// Helper for Type1 command states to execute VERIFY using unified approach
void WD1793::type1CommandVerify()
{
    if (_verifySeek)
    {
        // Yes, verification is required

        // Activate head load
        loadHead();

        // Transition to FSM S_VERIFY state after the delay
        // Head settle: 30 ms @ 1 MHz, 15 ms @ 2 MHz (after a turbo VG step run the clock is at 2 MHz here)
        transitionFSMWithDelay(WDSTATE::S_VERIFY, HeadSettleTStates());
    }
    else
    {
        // No, verification is not required, command execution finished.
        // Still hold BUSY visible for a minimum number of T-states: cmdRestore()/cmdSeek() can reach
        // here synchronously (already at track 0 / already at target track, zero step delay elapsed),
        // and ending the command with zero delay would clear BUSY before software polling for BUSY=1
        // right after issuing the command (e.g. Profi service ROM) ever observes it, hanging forever.
        transitionFSMWithDelay(WD1793::S_END_COMMAND, NOT_READY_BUSY_HOLD_TSTATES);
    }
}

/// endregion </Command handling>

/// region <State machine handlers>

/// @brief Processes idle state in the WD1793 controller FSM
/// @details Clears the busy flag in the status register when the controller
///          is in idle state and not executing any commands
void WD1793::processIdle()
{
    _statusRegister &= ~WDS_BUSY;  // Remove busy flag
}

/// @brief Processes wait state in the WD1793 controller FSM
/// @details Handles timing delays in the controller state machine by decreasing the
///          delay counter and transitioning to the next state when the delay has elapsed.
///          This emulates the real hardware timing requirements for operations like
///          head stepping and motor spin-up.
void WD1793::processWait()
{
    // Attempt time correction before checks
    if (_delayTStates > 0)
    {
        _delayTStates -= _diffTime;
    }

    // Transition to the next state when delay elapsed
    if (_delayTStates <= 0)
    {
        _delayTStates = 0;
        transitionFSM(_state2);
    }
}

/// region <Command FIFO events>

/// A command's queued step from its tag (see FifoTag): every FIFO event is built here, so a TTD
/// restore can rebuild the queue from the tags it saved (SaveTransferContext)
WD1793::FSMEvent WD1793::MakeFifoEvent(const FifoTag& tag)
{
    switch (tag.kind)
    {
        case FifoKind::ReadSector:
            return FSMEvent(WDSTATE::S_READ_SECTOR, [this, selectedDrive = DriveAt(tag.drive), trackReg = tag.track, sectorReg = tag.sector, sideUp = tag.side != 0]() {
        // Validate pointers before use
        if (!selectedDrive || !selectedDrive->isDiskInserted())
        {
            this->_statusRegister |= WDS_NOTRDY;
            return;
        }

        DiskImage* diskImage = selectedDrive->getDiskImage();
        if (!diskImage)
        {
            this->_statusRegister |= WDS_NOTRDY;
            return;
        }

        // The head reads whatever lies under it: the drive's physical track (the ID field must then match trackReg)
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
        if (!track)
        {
            this->_statusRegister |= WDS_NOTFOUND;
            return;
        }

        // Match the ID field as the chip does: C == track register, R == sector register, H when side compare is on
        DiskImage::Sector* sector = this->locateSectorForType2(track, trackReg, sectorReg);
        if (!sector)
        {
            this->_statusRegister |= WDS_NOTFOUND;
            this->_rawDataBuffer = nullptr;  // Ensure processReadSector can detect and terminate
            MLOGWARNING("cmdReadSector: Sector %d not found on track %d side %d", sectorReg, trackReg, sideUp);
            return;
        }

        this->_currentSector = sector;
        this->_currentReadTrack = track;
        this->_sectorSize = sector->dataSize;  // 128 / 256 / 512 / 1024 from the sector's own ID field
        this->_sectorData = sector->data;
        this->_rawDataBuffer = sector->data;
        this->_bytesToRead = sector->dataSize;
        this->_tstatesPerByte = this->byteCellTStates(*track);
        this->_rotationalDelayTStates = this->rotationalDelayToData(*track, *sector);
    }, 0, tag);
        case FifoKind::WriteSector:
            return FSMEvent(WDSTATE::S_WRITE_SECTOR, [this, selectedDrive = DriveAt(tag.drive), trackReg = tag.track, sectorReg = tag.sector, sideUp = tag.side != 0]() {
        // Validate pointers before use
        if (!selectedDrive || !selectedDrive->isDiskInserted())
        {
            this->_statusRegister |= WDS_NOTRDY;
            return;
        }

        DiskImage* diskImage = selectedDrive->getDiskImage();
        if (!diskImage)
        {
            this->_statusRegister |= WDS_NOTRDY;
            return;
        }

        // The head reads whatever lies under it: the drive's physical track (the ID field must then match trackReg)
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
        if (!track)
        {
            this->_statusRegister |= WDS_NOTFOUND;
            return;
        }

        DiskImage::Sector* sector = this->locateSectorForType2(track, trackReg, sectorReg);
        if (!sector)
        {
            this->_statusRegister |= WDS_NOTFOUND;
            this->_rawDataBuffer = nullptr;
            MLOGWARNING("cmdWriteSector: Sector %d not found on track %d side %d", sectorReg, trackReg, sideUp);
            return;
        }

        this->_currentSector = sector;
        this->_sectorSize = sector->dataSize;
        this->_sectorData = sector->data;
        this->_rawDataBuffer = sector->data;
        this->_tstatesPerByte = this->byteCellTStates(*track);
        this->_rotationalDelayTStates = this->rotationalDelayToData(*track, *sector);

        // Store track reference for dirty marking when write completes
        this->_writeTrackTarget = track;
    }, 0, tag);
        case FifoKind::SearchId:
            return FSMEvent(WDSTATE::S_SEARCH_ID, []() {}, 0, tag);
        case FifoKind::ReadIdam:
            return FSMEvent(WDSTATE::S_READ_BYTE, [this]() {
        this->_bytesToRead = 6;
        this->_rawDataBuffer = this->_idamData;
        this->_currentReadTrack = nullptr; // the ID copy is not the raw stream: a weak IDAM is handled when it is searched
    }, 0, tag);
        case FifoKind::ReadTrack:
            return FSMEvent(WDSTATE::S_READ_TRACK, [this, selectedDrive = DriveAt(tag.drive), sideUp = tag.side != 0]() {
                           // Validate pointers before use
                           if (!selectedDrive || !selectedDrive->isDiskInserted())
                           {
                               this->_statusRegister |= WDS_NOTRDY;
                               return;
                           }

                           DiskImage* diskImage = selectedDrive->getDiskImage();
                           if (!diskImage)
                           {
                               this->_statusRegister |= WDS_NOTRDY;
                               return;
                           }

                           // The head reads whatever lies under it: the drive's physical track (the ID field must then match trackReg)
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
                           if (!track)
                           {
                               this->_statusRegister |= WDS_NOTFOUND;
                               return;
                           }

                           if (!DataRateMatches(*track))
                           {
                               // Separator at the other rate: it never locks, so one revolution of bytes
                               // assembled at its own rate comes out as noise, with no address mark in it
                               const size_t cylinder = selectedDrive->getTrack();
                               FillReadTrackNoise(NoiseSeed(cylinder, sideUp ? 1 : 0),
                                                  DiskImage::RawTrack::NominalTrackSize(controllerEncoding(), _dataRate));
                               _bytesToRead = static_cast<int32_t>(_readTrackNoise.size());
                               _rawDataBuffer = _readTrackNoise.data();
                               _tstatesPerByte = DISK_ROTATION_PERIOD_TSTATES / _readTrackNoise.size();
                               return;
                           }

                           // Whole raw stream from index to index (6250 nominal MFM, 3125 FM, or whatever the image holds)
                           _bytesToRead = static_cast<int32_t>(track->rawSize());
                           _rawDataBuffer = track->rawData();
                           _tstatesPerByte = byteCellTStates(*track);
                       }, 0, tag);
        case FifoKind::WriteTrack:
            return FSMEvent(WDSTATE::S_WRITE_TRACK, [this, selectedDrive = DriveAt(tag.drive), sideUp = tag.side != 0]() {
                            // Validate pointers before use
                            if (!selectedDrive || !selectedDrive->isDiskInserted())
                            {
                                this->_statusRegister |= WDS_NOTRDY;
                                return;
                            }

                            DiskImage* diskImage = selectedDrive->getDiskImage();
                            if (!diskImage)
                            {
                                this->_statusRegister |= WDS_NOTRDY;
                                return;
                            }

                            // The head writes the drive's physical track; past the image's last cylinder the image
                            // grows (cmdWriteTrack grew it already when the command started there)
                            DiskImage::Track* track = selectedDrive->trackUnderHeadForWrite(sideUp);
                            if (!track)
                            {
                                this->_statusRegister |= WDS_NOTRDY;
                                return;
                            }

                            // The track takes the density the host selected and the bit rate of the controller
                            // clock (the write rate is CLK-derived, datasheet p.19): re-formatting in the other
                            // encoding or at the other rate replaces the stream with a blank track of the nominal
                            // length for that format (6250 MFM DD, 3125 FM DD, 12 500 MFM HD, 6250 FM HD)
                            const DiskImage::Encoding encoding = controllerEncoding();
                            const FdcDataRate writeRate = WriteRateForClock(_fdcClock);
                            // The previous command's sector and buffers point into the stream and index this command
                            // replaces (a resize below frees the stream, the reindex at the end rebuilds the index)
                            _currentSector = nullptr;
                            _currentReadTrack = nullptr;
                            _sectorData = nullptr;
                            _idamData = nullptr;
                            if (track->encoding() != encoding || track->RecordedDataRate() != writeRate)
                            {
                                const bool mfm = (encoding == DiskImage::Encoding::MFM);
                                track->resizeRaw(DiskImage::RawTrack::NominalTrackSize(encoding, writeRate), encoding,
                                                 mfm ? 0x4E : 0xFF);
                            }
                            _writeTrackEncoding = encoding;
                            _tstatesPerByte = byteCellTStates(*track);

                            _writeTrackLength = track->rawSize();                 // 6250 bytes nominal MFM, 3125 FM
                            _bytesToWrite = static_cast<int32_t>(_writeTrackLength);
                            _rawDataBuffer = track->rawData();
                            _rawDataBufferIndex = 0;
                            _crcAccumulator = 0xCDB4;  // WD1793 CRC preset value (after 3x A1 sync bytes)
                            // An F7 before the first F5 / FM mark covers the stream from the index: never the
                            // previous command's start, which may lie past the end of this (shorter) track
                            _crcStartPosition = 0;
                            _writeTrackTarget = track;  // Store track for reindexing on completion
                        }, 0, tag);
        case FifoKind::NextReadSector:
            return FSMEvent(WDSTATE::S_READ_SECTOR, [this]() {
            // Increase sector number for reading
            this->_sectorRegister += 1;

            // Re-position to new sector
            DiskImage* diskImage = this->_selectedDrive ? this->_selectedDrive->getDiskImage() : nullptr;
            DiskImage::Track* track = diskImage ? this->_selectedDrive->trackUnderHead(this->_sideUp) : nullptr;
            DiskImage::Sector* sector = track ? this->locateSectorForType2(track, this->_trackRegister, this->_sectorRegister) : nullptr;

            if (sector)
            {
                this->_currentSector = sector;
                this->_sectorSize = sector->dataSize;
                this->_sectorData = sector->data;
                this->_rawDataBuffer = sector->data;
                this->_currentReadTrack = track; // the track backing this sector, not the previous command's
                this->_bytesToRead = sector->dataSize;
                this->_rotationalDelayTStates = this->rotationalDelayToData(*track, *sector);
            }
            else if (track)
            {
                uint8_t maxSectorNumber = 0;
                for (const auto& s : track->sectors())
                {
                    if (s.number() > maxSectorNumber)
                    {
                        maxSectorNumber = s.number();
                    }
                }

                if (this->_sectorRegister > maxSectorNumber)
                {
                    // Multiple-sector read ran past the last sector number on the track - per datasheet
                    // the command terminates at the end of the track: clean INTRQ, no Record Not Found.
                    // TR-DOS 5.04T relies on this - its COPY machinery skips sectors with a multi-read
                    // that polls only INTRQ and treats RNF as a disk error.
                    this->_multiSectorOverrun = true;
                }
                else
                {
                    // Genuine gap inside the track: the chip keeps searching for the missing ID
                    // and reports Record Not Found, same as for the initial sector search
                    this->_statusRegister |= WDS_NOTFOUND;
                }
                this->_rawDataBuffer = nullptr;
            }
            else
            {
                // No track under the head - nothing can be found
                this->_statusRegister |= WDS_NOTFOUND;
                this->_rawDataBuffer = nullptr;
            }
        }, 0, tag);
        case FifoKind::NextWriteSector:
            return FSMEvent(WDSTATE::S_WRITE_SECTOR, [this]() {
            // Increase sector number for writing
            this->_sectorRegister += 1;

            // Re-position to new sector
            DiskImage* diskImage = this->_selectedDrive ? this->_selectedDrive->getDiskImage() : nullptr;
            DiskImage::Track* track = diskImage ? this->_selectedDrive->trackUnderHead(this->_sideUp) : nullptr;
            DiskImage::Sector* sector = track ? this->locateSectorForType2(track, this->_trackRegister, this->_sectorRegister) : nullptr;

            if (sector)
            {
                this->_currentSector = sector;
                this->_sectorSize = sector->dataSize;
                this->_sectorData = sector->data;
                this->_rawDataBuffer = sector->data;
                this->_bytesToWrite = sector->dataSize;
                this->_rotationalDelayTStates = this->rotationalDelayToData(*track, *sector);
            }
            else if (track)
            {
                uint8_t maxSectorNumber = 0;
                for (const auto& s : track->sectors())
                {
                    if (s.number() > maxSectorNumber)
                    {
                        maxSectorNumber = s.number();
                    }
                }

                if (this->_sectorRegister > maxSectorNumber)
                {
                    // Multiple-sector write ran past the last sector number on the track - per datasheet
                    // the command terminates at the end of the track: clean INTRQ, no Record Not Found
                    // (same end-of-track termination as the read path)
                    this->_multiSectorOverrun = true;
                }
                else
                {
                    // Genuine gap inside the track: Record Not Found, same as for the read path
                    this->_statusRegister |= WDS_NOTFOUND;
                }
                this->_rawDataBuffer = nullptr;
            }
            else
            {
                // No track under the head - nothing can be found
                this->_statusRegister |= WDS_NOTFOUND;
                this->_rawDataBuffer = nullptr;
            }
        }, 0, tag);
        case FifoKind::None:
            break;
    }
    return FSMEvent(WDSTATE::S_END_COMMAND, []() {}, 0, tag);
}

std::string WD1793::SlotIdOfSelectedDrive() const
{
    // A card's drive names its slot (fdd.plusd1); a Beta 128 drive is the slot of its select line (fdd.a ... fdd.d)
    if (_selectedDrive && !_selectedDrive->getSlotId().empty())
        return _selectedDrive->getSlotId();
    return FloppyDriveSlot::IdFor(_drive);
}

uint8_t WD1793::DriveIndexOf(const FDD* drive) const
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

FDD* WD1793::DriveAt(uint8_t index) const
{
    return index < _drives.size() ? _drives[index] : nullptr;
}

/// endregion </Command FIFO events>

/// Fetch next state from FIFO
void WD1793::processFetchFIFO()
{
    if (!_operationFIFO.empty())
    {
        // Get the next FIFO value (and remove it from the queue immediately)
        FSMEvent fsmEvent = _operationFIFO.front();
        _operationFIFO.pop();

        fsmEvent.executeAction();
        
        // Check if action failed (set error status) - abort command instead of continuing
        // Actions return early if validation fails (disk not inserted, sector not found, etc.)
        if (_statusRegister & WDS_NOTRDY)
        {
            MLOGWARNING("processFetchFIFO: Action failed with status 0x%02X - aborting command", _statusRegister);
            transitionFSM(WDSTATE::S_END_COMMAND);
            return;
        }
        if (_statusRegister & WDS_NOTFOUND)
        {
            // Record Not Found: per datasheet the chip keeps looking for the ID field for several index pulses
            // before giving up, so the failure is reported only after those revolutions
            MLOGWARNING("processFetchFIFO: Record not found (status 0x%02X) - terminating after the search revolutions", _statusRegister);
            _rotationalDelayTStates = 0;
            transitionFSMWithDelay(WDSTATE::S_END_COMMAND, WD93_REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES);
            return;
        }

        WDSTATE nextState = fsmEvent.getState();
        size_t delayTStates = fsmEvent.getDelay();

        // Transition to next state
        if (delayTStates > 0)
        {
            transitionFSMWithDelay(nextState, delayTStates);
        }
        else
        {
            transitionFSM(nextState);
        }
    }
    else
    {
        MLOGWARNING("WDSTATE::S_FETCH_FIFO state activated but no operations in queue");
        transitionFSM(WD1793::S_END_COMMAND);
    }
}

void WD1793::processStep()
{
    /// region <Check for step limits>
    if (_stepCounter >= WD93_STEPS_MAX)
    {
        // We've reached limit - seek error
        _statusRegister |= WDS_SEEKERR;
        raiseIntrq();

        transitionFSM(WD1793::S_END_COMMAND);
        return;
    }
    else
    {
        _stepCounter++;
    }
    /// endregion </Check for step limits>

    // Early termination checks (before any stepping occurs)
    // RESTORE: Check if already at track 0 via TR00 signal
    if (_lastDecodedCmd == WD_CMD_RESTORE && _selectedDrive->isTrack00())
    {
        _trackRegister = 0;
        _selectedDrive->setTrack(0);
        notifyFDDStateChanged();
        type1CommandVerify();
        return;
    }
    // SEEK: Check if already at target track (trackRegister == dataRegister)
    if (_lastDecodedCmd == WD_CMD_SEEK && _trackRegister == _dataRegister)
    {
        // Already there: no step pulse, the head does not move
        notifyFDDStateChanged();
        type1CommandVerify();
        return;
    }

    /// region <Make head step>
    int8_t stepCorrection = _stepDirectionIn ? 1 : -1;

    // Apply changes to the WD1793 Track Register
    // SEEK/RESTORE always update Track Register; STEP commands only if 'u' bit is set
    if (_lastDecodedCmd == WD_CMD_SEEK || _lastDecodedCmd == WD_CMD_RESTORE ||
        (_lastCmdValue & 0x10))
    {
        _trackRegister += stepCorrection;
    }

    // Apply changes to FDD state (physical movement always happens)
    uint8_t fddTrack = _selectedDrive->getTrack();
    fddTrack += stepCorrection;
    _selectedDrive->setTrack(fddTrack);
    notifyFDDStateChanged();
    // A pulse the drive's stepper takes (outward at track 0 too: the head knocks the stop)
    if (_hapticSteps < UINT16_MAX)
        _hapticSteps++;
    if (_context->machineEventWatch) [[unlikely]]
        GSReportHostEvent(_context, GSCardEvent::FdcStep, _stepDirectionIn ? 1 : 0,
                          (_drive & 0x03) << 8 | static_cast<uint8_t>(_selectedDrive->getTrack()));

    /// endregion </Make head step>

    // Check for track 0
    if (!_stepDirectionIn && _selectedDrive->isTrack00())  // RESTORE or SEEK 0 command finished
    {
        // We've reach Track 0. No further movements
        _trackRegister = 0;

        // Check if position verification was requested
        type1CommandVerify();
    }
    else if (_lastDecodedCmd == WD_CMD_SEEK && _dataRegister == _trackRegister)  // SEEK command finished
    {
        // The head moved one position per step pulse above; it is not
        // re-synced to the track register

        // Check if position verification was requested
        type1CommandVerify();
    }
    else
    {
        // Continue positioning if required
        if (_lastDecodedCmd == WD_CMD_RESTORE || _lastDecodedCmd == WD_CMD_SEEK)
        {
            // Schedule next step according currently selected stepping motor rate
            ScheduleStep();
        }
        else if (_lastDecodedCmd == WD_CMD_STEP || _lastDecodedCmd == WD_CMD_STEP_IN ||
                 _lastDecodedCmd == WD_CMD_STEP_OUT)
        {
            // Check if position verification was requested
            type1CommandVerify();
        }
    }

    // Info print
    MLOGINFO("STEP track: %d, direction: %s", _trackRegister, _stepDirectionIn ? "In" : "Out");

    // Debug print
    MLOGDEBUG(dumpStep().c_str());
}

void WD1793::processVerify()
{
    // If h=0 but V=1 (head not requested to load, but verification requests)
    if (!_headLoaded && _verifySeek)
    {
        // Head must be loaded to read ID Address Mark
        _statusRegister |= WDS_HEADLOADED;
        _headLoaded = true;
    }

    // Datasheet Type I flowchart (after the settle): until 5 index holes have passed, read each ID field that
    // passes under the head. Its track address must equal the Track Register (the side is not compared). A match
    // with a CRC error sets CRC ERROR and the search goes on; a match with a good CRC resets CRC ERROR and ends
    // the command. No match by the fifth index hole: Seek Error.
    // The IDs are visited in rotation order from the current head position; one revolution sees all of them, so
    // the answer is known now and only the time until it happens on the disk is scheduled.
    DiskImage* diskImage = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;
    DiskImage::Track* track = diskImage ? _selectedDrive->trackUnderHead(_sideUp ? 1 : 0) : nullptr;

    // Unformatted / other encoding / other data rate / between two 48 tpi tracks: no ID field is recognised
    const bool readable = track && track->encoding() == controllerEncoding() && DataRateMatches(*track);

    const size_t head = readable ? headByteOffset(*track) : 0;
    const DiskImage::Sector* match = nullptr;
    size_t matchBytes = SIZE_MAX;
    bool crcErrorSeen = false;
    if (readable)
    {
        for (const DiskImage::Sector& sector : track->sectors())
        {
            if (sector.cylinder() != _trackRegister)
                continue;

            const size_t bytes = track->bytesUntil(sector, head);
            if (!sector.idCrcValid)
            {
                crcErrorSeen = true;  // a bad-CRC match passes under the head before or after the good one
                continue;
            }
            if (bytes < matchBytes)
            {
                matchBytes = bytes;
                match = &sector;
            }
        }
    }

    if (match)
    {
        // The good ID ends the search: mark (1) + C H R N (4) + CRC (2) = 7 byte cells after reaching it.
        // A bad-CRC match that came first set CRC ERROR on the way, but success resets it (flowchart)
        _crc_error = false;
        _seek_error = false;
        size_t delay = (matchBytes + 7) * byteCellTStates(*track);
        if (isFastDiskArmed())
        {
            delay = std::min<size_t>(delay, 100);  // rotation teleport, as for the Type II ID search
        }
        _rateRetryState = WDSTATE::S_IDLE;
        MLOGDEBUG("Verify: ID C=%u found after %zu byte cells", _trackRegister, matchBytes);
        transitionFSMWithDelay(WD1793::S_END_COMMAND, delay);
        return;
    }

    // No acceptable ID: the chip keeps looking until the fifth index hole from now
    MLOGDEBUG("Verify: no ID field with C=%u%s - Seek Error", _trackRegister, crcErrorSeen ? " (CRC error)" : "");
    if (crcErrorSeen)
    {
        _crc_error = true;
        _statusRegister |= WDS_CRCERR;
    }
    _seek_error = true;
    _statusRegister |= WDS_SEEKERR;
    const size_t phase = _time % DISK_ROTATION_PERIOD_TSTATES;
    const size_t untilFifthIndex = (DISK_ROTATION_PERIOD_TSTATES - phase) +
                                   (WD93_REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH - 1) * DISK_ROTATION_PERIOD_TSTATES;
    transitionFSMWithDelay(WD1793::S_END_COMMAND, notFoundDelay(WDSTATE::S_VERIFY, untilFifthIndex));
}

/// Locate the sector addressed by a Type II command on the given track (see header)
DiskImage::Sector* WD1793::locateSectorForType2(DiskImage::Track* track, uint8_t cylinder, uint8_t sectorNo)
{
    if (!track)
    {
        return nullptr;
    }

    // A track recorded in the other density carries no recognisable address marks for this controller setting
    if (track->encoding() != controllerEncoding())
    {
        MLOGDEBUG("Type II: density mismatch (controller %s, track %s) - no ID field recognised",
                  isDoubleDensity() ? "MFM" : "FM", track->encoding() == DiskImage::Encoding::MFM ? "MFM" : "FM");
        return nullptr;
    }

    // A track recorded at the other data rate: the separator never locks, no address mark is recognised
    if (!DataRateMatches(*track))
    {
        MLOGDEBUG("Type II: data rate mismatch (separator %s, track %s) - no ID field recognised",
                  _dataRate == FdcDataRate::Rate500Kbps ? "500k" : "250k",
                  track->RecordedDataRate() == FdcDataRate::Rate500Kbps ? "500k" : "250k");
        return nullptr;
    }

    // Side compare: bit 1 (C) enables the comparison, bit 3 (S) carries the expected side
    // The WD1772 has neither: bit 3 is h (spin-up), bit 1 is P (write precompensation)
    const int side = (!Is1772() && (_commandRegister & CMD_SIDE_CMP_FLAG)) ? ((_commandRegister & CMD_SIDE) ? 1 : 0) : -1;

    // Flaky/"floating" sector emulation lives in its own module and only engages when the track actually
    // carries weak-bit marks (FDI never does; SCP/HFE/DSK/UDI captures of protected media can).
    DiskImage::Sector* sector = track->hasWeakBits()
        ? FlakySectorEmulator::findSector(*track, cylinder, side, sectorNo, headByteOffset(*track), _indexPulseCounter)
        : track->findSector(cylinder, side, sectorNo, headByteOffset(*track));

    if (sector && !sector->idCrcValid)
    {
        // ID field with a bad CRC is not accepted; the chip keeps searching and ends with RNF + CRC error
        _statusRegister |= WDS_CRCERR;
        return nullptr;
    }

    if (sector && !sector->hasData)
    {
        // ID field without a data field within the datasheet window => Record Not Found
        return nullptr;
    }

    return sector;
}

bool WD1793::hasSectorOnCurrentTrack(uint8_t sectorNo)
{
    DiskImage* diskImage = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;
    DiskImage::Track* track = diskImage ? _selectedDrive->trackUnderHead(_sideUp) : nullptr;

    if (!track)
    {
        return false;
    }

    DiskImage::Sector* sector = track->findSector(_trackRegister, -1, sectorNo, 0);
    return sector != nullptr && sector->hasData;
}

/// Attempt to find the next ID Address Mark on the current track (READ ADDRESS, Type III).
/// Per datasheet the next ID field physically passing under the head is returned, so the search
/// starts at the current rotational position and the byte cells up to that ID field are charged as delay.
void WD1793::processSearchID()
{
    DiskImage* diskImage = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;

    // Use the current FDD track, not WD1793 track register!
    DiskImage::Track* track = diskImage ? _selectedDrive->trackUnderHead(_sideUp ? 1 : 0) : nullptr;

    DiskImage::Sector* sector = nullptr;
    size_t headPosition = 0;
    if (track != nullptr && track->encoding() == controllerEncoding() && DataRateMatches(*track))
    {
        headPosition = headByteOffset(*track);
        sector = track->nextSector(headPosition);
    }

    if (sector != nullptr)
    {
        // ID Address mark found
        _currentSector = sector;

        // Get sector size from ID Address Mark
        // 00 - 128 bytes
        // 01 - 256 bytes
        // 10 - 512 bytes
        // 11 - 1024 bytes
        _sectorSize = sector->dataSize;

        // Set pointers to Address Mark record (skipping id_address_mark = 0xFE) and to sector data
        _idamData = reinterpret_cast<uint8_t*>(sector->id) + 1;
        _sectorData = sector->data;

        // Disk rotation: the ID field is reached after the bytes between the head and the IDAM have passed
        const size_t bytesToIDAM = track->bytesUntil(*sector, headPosition);
        _tstatesPerByte = byteCellTStates(*track);
        const size_t delay = bytesToIDAM * _tstatesPerByte;
        _rateRetryState = WDSTATE::S_IDLE;

        MLOGDEBUG("Search ID: head @%zu, IDAM @%u (sector %d), %zu byte cells until ID field",
                  headPosition, sector->idamOffset, sector->number(), bytesToIDAM);

        // Transition to a next state registered in FIFO queue once the ID field is under the head
        if (delay > 0)
        {
            transitionFSMWithDelay(WDSTATE::S_FETCH_FIFO, delay);
        }
        else
        {
            transitionFSM(WDSTATE::S_FETCH_FIFO);
        }
    }
    else
    {
        // No ID address mark on this track (unformatted) - Record Not Found after 5 index pulses
        _currentSector = nullptr;
        _idamData = nullptr;
        _sectorData = nullptr;
        _rawDataBuffer = nullptr;

        raiseRecordNotFound();
        _statusRegister |= WDS_NOTFOUND;
        const size_t limit = WD93_REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES;
        transitionFSMWithDelay(S_END_COMMAND, notFoundDelay(WDSTATE::S_SEARCH_ID, limit));
    }
}

// Handles read sector operation
void WD1793::processReadSector()
{
    // Check if sector data was found (null if sector doesn't exist on track)
    if (!_rawDataBuffer)
    {
        if (_multiSectorOverrun)
        {
            // Multiple-sector read ran past the last sector on the track - per datasheet the chip
            // keeps searching for the next ID until the index pulse and completes the command there.
            // No Record Not Found: that status applies only to the initial sector search.
            _multiSectorOverrun = false;
            _rotationalDelayTStates = 0;
            transitionFSMWithDelay(WDSTATE::S_END_COMMAND, DISK_ROTATION_PERIOD_TSTATES);
            return;
        }

        // WDS_NOTFOUND was set by the FSMEvent callback in cmdReadSector.
        // Per datasheet the chip gives up after several index pulses without a matching ID field.
        _rotationalDelayTStates = 0;
        transitionFSMWithDelay(WDSTATE::S_END_COMMAND, WD93_REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES);
        return;
    }

    _bytesToRead = _sectorSize;

    // If multiple sectors requested - register a follow-up operation in FIFO.
    // Per datasheet the command continues until the sector register exceeds the last sector
    // number on the track and then terminates cleanly (see the lambda below for details).
    if (_commandRegister & CMD_MULTIPLE)
    {
        // Register one more READ_SECTOR operation. Lambda will be executed just before FSM state switch.
        _operationFIFO.push(MakeFifoEvent({FifoKind::NextReadSector}));
    }

    // Start reading sector bytes once the data field passes under the head (rotational latency),
    // then one byte cell before the first DRQ
    const size_t startDelay = _rotationalDelayTStates + _tstatesPerByte;
    _rotationalDelayTStates = 0;
    transitionFSMWithDelay(WD1793::S_READ_BYTE, startDelay);
}

/// Handles read single byte for sector or track operations
/// _rawDataBuffer and _bytesToRead values must be set before reading the first byte
void WD1793::processReadByte()
{
    // Sector was drained by the fast disk trap: nothing left to transfer, go straight to CRC
    if (_bytesToRead <= 0 && _rawDataBuffer)
    {
        transitionFSMWithDelay(WDSTATE::S_READ_CRC, _tstatesPerByte * 2);
        return;
    }

    // Per WD1793 datasheet: "If the Computer has not read the previous contents of the DR
    // before a new character is transferred, that character is lost and the Lost Data
    // Status bit is set. This sequence continues until the complete data field has been
    // inputted to the computer."
    //
    // Note: Lost Data does NOT terminate the command - FDC continues reading.
    // CPU can "recover" by reading later bytes. Only bytes overwritten before being read are lost.
    // _drq_served is initialized to true at command start, so first byte is never flagged as lost.
    if (!_drq_served && isFastDiskArmed() && _fastDrqHold > 0)
    {
        // Fast disk: the compressed byte cell is far shorter than the CPU can service. Hold the byte
        // for up to one authentic revolution before declaring lost data (Unreal notready() / Xpeccy hold)
        _fastDrqHold -= FAST_BYTE_CELL_TSTATES;
        transitionFSMWithDelay(WDSTATE::S_READ_BYTE, FAST_BYTE_CELL_TSTATES);
        return;
    }
    _fastDrqHold = DISK_ROTATION_PERIOD_TSTATES;

    if (!_drq_served)
    {
        // Previous byte was not fetched by CPU - it's now overwritten (lost)
        _statusRegister |= WDS_LOSTDATA;
        MLOGWARNING("Lost Data: CPU did not read previous byte before next transfer");
    }

    // Validate buffer pointer before use (multi-instance safety)
    if (!_rawDataBuffer)
    {
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(WDSTATE::S_END_COMMAND);
        return;
    }

    // Reset DRQ served flag BEFORE raising new DRQ (so we can detect if CPU reads this byte)
    _drq_served = false;
    clearDrq();

    // Read the next byte from the raw data buffer
    _dataRegister = *(_rawDataBuffer++);
    _bytesToRead--;

    // Flaky/"floating" sector emulation lives in its own module - only invoked when the track actually
    // carries weak-bit marks (FDI never does; SCP/HFE/DSK/UDI captures of protected media can).
    if (_currentReadTrack && _currentReadTrack->hasWeakBits())
    {
        const size_t offset = static_cast<size_t>((_rawDataBuffer - 1) - _currentReadTrack->rawData());
        FlakySectorEmulator::mutateWeakDataByte(*_currentReadTrack, offset, _time, _dataRegister);
    }

    // Byte is ready to be consumed by the host
    raiseDrq();

    if (_bytesToRead > 0)
    {
        // Transition to the next byte read state
        transitionFSMWithDelay(WDSTATE::S_READ_BYTE, _tstatesPerByte);
    }
    else
    {
        // After all sector bytes, FDC reads 2 CRC bytes (224 t-states total)
        // S_READ_CRC will verify CRC and handle multi-sector/end command
        transitionFSMWithDelay(WDSTATE::S_READ_CRC, _tstatesPerByte * 2);
    }
}

void WD1793::processWriteSector()
{
    // Sector not found on the track (RNF already set by the FIFO callback) - terminate after the search revolutions
    if (!_rawDataBuffer)
    {
        if (_multiSectorOverrun)
        {
            // Multiple-sector write ran past the last sector on the track - the command completes
            // there with a clean INTRQ, same as the read path
            _multiSectorOverrun = false;
            _rotationalDelayTStates = 0;
            transitionFSMWithDelay(WDSTATE::S_END_COMMAND, DISK_ROTATION_PERIOD_TSTATES);
            return;
        }

        _rotationalDelayTStates = 0;
        transitionFSMWithDelay(WDSTATE::S_END_COMMAND, WD93_REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES);
        return;
    }

    // Rotational latency: the ID field has to pass under the head before the first DRQ is raised.
    // Re-enter this state once the disk has turned far enough.
    if (_rotationalDelayTStates > 0)
    {
        const size_t delay = _rotationalDelayTStates;
        _rotationalDelayTStates = 0;
        transitionFSMWithDelay(WDSTATE::S_WRITE_SECTOR, delay);
        return;
    }

    _bytesToWrite = _sectorSize;

    // Request the first byte from the host by raising DRQ.
    // Reset _drq_served BEFORE raising DRQ: unlike reads (where the FDC supplies
    // the first byte), a write requires the host to service this DRQ before the
    // first byte cell passes. Without this reset, the stale _drq_served == true
    // from startType2Command() makes the first byte cell consume the stale Data
    // Register value, shifting all written data by one byte.
    _drq_served = false;
    raiseDrq();
    _statusRegister |= WDS_DRQ;

    // If multiple sectors requested - register a follow-up operation in FIFO
    if (_commandRegister & CMD_MULTIPLE)
    {
        // Register one more WRITE_SECTOR operation. Lambda will be executed just before FSM state switch.
        _operationFIFO.push(MakeFifoEvent({FifoKind::NextWriteSector}));
    }

    // Use delayed transition to give CPU time to respond to DRQ before first byte check
    transitionFSMWithDelay(WD1793::S_WRITE_BYTE, _tstatesPerByte);
}

void WD1793::processWriteByte()
{
    // Lost Data detection (datasheet p.12):
    // - first byte of the data field not loaded: "the command is terminated and the Lost Data status bit is set"
    // - a later byte not loaded: "the Lost Data Status Bit is set and a byte of zeros is written on the disk.
    //   The command is not terminated."
    bool lostByte = false;
    if (_drq_out && !_drq_served)
    {
        _statusRegister |= WDS_LOSTDATA;
        raiseLostData();

        if (_bytesToWrite == static_cast<int32_t>(_sectorSize))
        {
            MLOGWARNING("Write Sector: Lost Data - first DRQ not serviced, command terminated");
            transitionFSM(WDSTATE::S_END_COMMAND);
            return;
        }

        MLOGWARNING("Write Sector: Lost Data - DRQ not serviced in time, zero byte written");
        lostByte = true;
    }

    if (_rawDataBuffer)
    {
        // Reset Data Register access flag
        _drq_served = false;

        // Put the next byte to write from the Data Register (zeros when the host missed it)
        *(_rawDataBuffer++) = lostByte ? 0x00 : _dataRegister;
        _bytesToWrite--;

        if (_bytesToWrite > 0)
        {
            // Raise DRQ to request the next byte from the host
            raiseDrq();
            
            // Transition to next byte write state
            transitionFSMWithDelay(WD1793::S_WRITE_BYTE, _tstatesPerByte);
        }
        else
        {
            // No more bytes to write
            // Clear DRQ since DR is no longer empty
            _statusRegister &= ~WDS_DRQ;
            clearDrq();

            /// region <Set WDS_RECORDTYPE bit depending on Data Address Mark>

            // Use the data mark type that was set when the command was issued
            // Status bit 5:
            // 1 - Deleted Data Mark (F8)
            // 0 - Data Mark (FB)
            if (_useDeletedDataMark)
            {
                _statusRegister |= WDS_RECORDTYPE;
            }
            else
            {
                _statusRegister &= ~WDS_RECORDTYPE;
            }
            /// endregion </Set WDS_RECORDTYPE bit depending on Data Address Mark>

            // The controller writes the data address mark before the data and two CRC bytes after it
            if (_currentSector && _currentSector->hasData)
            {
                _currentSector->setDataAddressMark(_useDeletedDataMark ? 0xF8 : 0xFB);
                _currentSector->recalculateDataCRC();
                _currentSector->dirty = true;
            }

            // Fetch the next command from fifo (or end if no more commands left)
            transitionFSM(WDSTATE::S_FETCH_FIFO);
        }
    }
    else
    {
        // For some reason data not available - treat it as NOT READY and abort
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(WDSTATE::S_END_COMMAND);
    }
}

void WD1793::processReadTrack()
{
    // _bytesToRead / _rawDataBuffer were set up by the FIFO callback for the actual track length
    if (_bytesToRead <= 0)
    {
        _bytesToRead = DiskImage::RawTrack::RAW_TRACK_SIZE;
    }

    transitionFSM(WD1793::S_READ_BYTE);
}

/// @brief Process Write Track (Format) command - writes raw track data from index to index
/// Per WD1793 datasheet: Special control bytes are handled:
/// - F5 (MFM): Write A1 with missing clock, preset CRC
/// - F6 (MFM): Write C2 with missing clock
/// - F7: Write 2 CRC bytes (calculated)
/// - F8-FB: Write Data Address Mark (F8=deleted, FB=normal)
/// - FC: Write Index Address Mark
/// - FE: Write ID Address Mark, preset CRC
/// All other values are written literally
void WD1793::processWriteTrack()
{
    /// ═══════════════════════════════════════════════════════════════════════════════
    /// DRQ TIMING FOR WRITE TRACK COMMAND
    /// ═══════════════════════════════════════════════════════════════════════════════
    /// 
    /// The WD1793 WRITE TRACK command uses DRQ (Data Request) to synchronize data
    /// transfer between the FDC and the host CPU. The timing works as follows:
    ///
    /// FIRST BYTE (_rawDataBufferIndex == 0):
    ///   - DRQ was raised in cmdWriteTrack() when the command was accepted
    ///   - This handler first runs at the index pulse; the host had the whole wait for the index
    ///     to load the Data Register. If it did not, the command ends with Lost Data (datasheet p.14)
    ///
    /// SUBSEQUENT BYTES (_rawDataBufferIndex > 0):
    ///   - After each byte is written, we raise DRQ for the next byte
    ///   - We then transition with a delay of one byte cell (112 T-states on a 6250-byte track)
    ///   - On the next call, we check if the CPU has responded (_drq_served == true)
    ///   - If not, a byte of zeros is written, Lost Data is set and writing continues
    ///
    /// ═══════════════════════════════════════════════════════════════════════════════


    // Detect if FSMEvent action failed during setup (returned early without initializing buffer)
    // This happens when the lambda in cmdWriteTrack() couldn't get a valid track/disk
    if (_rawDataBuffer == nullptr || (_bytesToWrite <= 0 && _rawDataBufferIndex == 0))
    {
        MLOGWARNING("Write Track: Setup failed - no valid buffer or track (buffer=%p, bytesToWrite=%d)", 
                    _rawDataBuffer, _bytesToWrite);
        // Status register should already have WDS_NOTRDY or WDS_NOTFOUND set by the action
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Lost Data (datasheet p.14):
    // - first byte: DRQ went up when the command was accepted; "If the DR has not been loaded by the time the
    //   index pulse is encountered the operation is terminated [...] the Lost Data Status Bit is set"
    // - later bytes: "If a byte is not present in the DR when needed, a byte of zeros is substituted"
    bool lostByte = false;
    if (_drq_out && !_drq_served)
    {
        _statusRegister |= WDS_LOSTDATA;
        raiseLostData();

        if (_rawDataBufferIndex == 0)
        {
            MLOGWARNING("Write Track: Lost Data - first byte not loaded by the index pulse, command terminated");
            _writeTrackTarget = nullptr;  // nothing was written
            transitionFSM(S_END_COMMAND);
            return;
        }

        MLOGWARNING("Write Track: Lost Data - DRQ not serviced at byte %zu, zero byte written", _rawDataBufferIndex);
        lostByte = true;
    }

    // Check if we've written all bytes (one revolution: 6250 for a standard MFM track)
    if (_bytesToWrite <= 0 || _rawDataBufferIndex >= _writeTrackLength)
    {
        MLOGINFO("Write Track complete: %zu bytes written", _rawDataBufferIndex);
        
        // Rebuild the sector index from the stream that was just written (any layout, any interleave)
        if (_writeTrackTarget)
        {
            _writeTrackTarget->reindex();
            _writeTrackTarget->markRawTrackDirty();
            // Note: _writeTrackTarget clearing handled in processEndCommand
        }
        
        transitionFSM(S_END_COMMAND);
        return;
    }

    // Get the byte from data register (a missed byte is written as plain zeros: 0x00 is no control byte)
    uint8_t dataByte = lostByte ? 0x00 : _dataRegister;
    uint8_t byteToWrite = dataByte;
    bool clockMark = false;  // True when the byte is written with a missing-clock pattern (A1 / C2)

    // Handle special format control bytes. MFM column of the datasheet table by default; in FM (single density)
    // F5 / F6 are not allowed and are written literally, the address marks themselves carry the C7 / D7 clocks.
    const bool fm = (_writeTrackEncoding == DiskImage::Encoding::FM);

    // The byte that follows an F7 is not interpreted (WD177x / WD179x): it is written as is, with normal clocks,
    // presets nothing and is accumulated into the running CRC, so the next F7 covers it. "F7 F7" therefore writes
    // the CRC and then a literal F7 - the trick behind readable ID fields with N = #F7 (Atari ST Copy Protection,
    // J. L. Guerin, sections 4.3 and 4.8). FM follows the same rule: the source describes MFM only, MAME's wd_fdc
    // writes the F7 after a CRC literally in both encodings (its FM branch, WRITE_TRACK_DATA) - no hardware capture
    // of an FM Read Track confirms it yet. MAME narrows the literal to an F7; the source's "next byte" is kept.
    const bool literal = _writeTrackEscapeNext;
    _writeTrackEscapeNext = false;

    if (!literal)
    {
        switch (dataByte)
        {
            case 0xF5:
                if (fm)
                {
                    byteToWrite = dataByte;  // Not allowed in FM: written as an ordinary byte
                    break;
                }
                // Write A1 with missing clock (sync byte for MFM)
                // Also presets CRC and records start position for F7 calculation
                byteToWrite = 0xA1;
                clockMark = true;
                _crcAccumulator = 0xCDB4;  // Preset CRC after 3x A1 sync bytes
                _crcStartPosition = _rawDataBufferIndex + 1;  // CRC calculation starts AFTER this byte
                break;

            case 0xF6:
                if (fm)
                {
                    byteToWrite = dataByte;
                    break;
                }
                // Write C2 with missing clock
                byteToWrite = 0xC2;
                clockMark = true;
                break;

            case 0xF7:
            {
                // Generate and write 2 CRC bytes - calculate over range from _crcStartPosition
                // Use CRCHelper::crcWD1793 which matches the algorithm used by MFMParser for validation
                // Note: crcWD1793 includes a byte swap at the end, so the returned value is ready to write as-is
                // A start past the write position (a restored or foreign state) would read beyond the stream
                if (_crcStartPosition > _rawDataBufferIndex) _crcStartPosition = _rawDataBufferIndex;
                size_t crcLen = _rawDataBufferIndex - _crcStartPosition;
                // MFM: preset 0xCDB4 after A1 A1 A1 (crcWD1793). FM: preset 0xFFFF at the address mark (crcWD1793FM)
                uint16_t crc = fm ? CRCHelper::crcWD1793FM(&_rawDataBuffer[_crcStartPosition], static_cast<uint16_t>(crcLen))
                                  : CRCHelper::crcWD1793(&_rawDataBuffer[_crcStartPosition], static_cast<uint16_t>(crcLen));
                
                // Write CRC bytes in on-disk order: true CRC high byte first.
                // crcWD1793 returns the value byte-swapped (its low byte is the true high byte), matching the
                // little-endian uint16_t layout used by AddressMarkRecord::id_crc / Sector::dataCRC().
                if (_rawDataBufferIndex < _writeTrackLength)
                {
                    if (_writeTrackTarget) _writeTrackTarget->setClockMark(_rawDataBufferIndex, false);
                    _rawDataBuffer[_rawDataBufferIndex++] = static_cast<uint8_t>(crc & 0xFF);  // True CRC high byte
                    _bytesToWrite--;
                }
                if (_rawDataBufferIndex < _writeTrackLength)
                {
                    if (_writeTrackTarget) _writeTrackTarget->setClockMark(_rawDataBufferIndex, false);
                    _rawDataBuffer[_rawDataBufferIndex++] = static_cast<uint8_t>(crc >> 8);    // True CRC low byte
                    _bytesToWrite--;
                }
                
                // The next byte from the host is written literally
                _writeTrackEscapeNext = true;

                // CRC bytes written - they take two byte cells on the disk, so the next byte is due after both
                // (one revolution is the whole track length in time, whatever the number of F7 in the stream)
                _drq_served = false;
                raiseDrq();
                transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, 2 * _tstatesPerByte);
                return;  // Don't write a third byte
            }

            case 0xF8:
            case 0xF9:
            case 0xFA:
            case 0xFB:
                // Data Address Mark bytes - written literally
                // F8 = Deleted Data Mark, FB = Normal Data Mark
                byteToWrite = dataByte;
                if (fm)
                {
                    clockMark = true;                          // Clock C7
                    _crcStartPosition = _rawDataBufferIndex;   // FM CRC covers the mark itself, preset FFFF
                }
                break;

            case 0xFC:
                // Index Address Mark
                byteToWrite = 0xFC;
                if (fm) clockMark = true;                      // Clock D7
                break;

            case 0xFE:
                // ID Address Mark. In MFM it presets nothing: the CRC was preset by the last F5 (A1) before it
                byteToWrite = 0xFE;
                if (fm)
                {
                    clockMark = true;                          // Clock C7
                    _crcStartPosition = _rawDataBufferIndex;
                }
                break;

            default:
                // Normal data byte - written literally
                byteToWrite = dataByte;
                break;
        }
    }

    // Write the byte to the raw track buffer, recording whether it carries a missing-clock mark
    if (_rawDataBufferIndex < _writeTrackLength)
    {
        if (_writeTrackTarget) _writeTrackTarget->setClockMark(_rawDataBufferIndex, clockMark);
        _rawDataBuffer[_rawDataBufferIndex++] = byteToWrite;
        _bytesToWrite--;
        // Note: CRC is calculated on-demand from _crcStartPosition when F7 is written
    }

    // Check if buffer is now full - if so, don't request another byte
    if (_rawDataBufferIndex >= _writeTrackLength)
    {
        // Buffer is full - transition to complete the command on next process() call
        transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, _tstatesPerByte);
        return;
    }

    // Request next byte from CPU with proper timing
    // Reset _drq_served BEFORE raising DRQ so we can detect if CPU responds
    _drq_served = false;
    raiseDrq();
    
    // Give CPU one byte interval to respond before checking for Lost Data
    // 112 T-states at 3.5MHz (32µs at 250kbps MFM), 224 T-states for FM
    transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, _tstatesPerByte);
}

void WD1793::processReadCRC()
{
    MLOGDEBUG("processReadCRC");

    // Per WD1793 datasheet:
    // 1. Record DAM type in Status Bit 5 (1=Deleted, 0=Normal)
    // 2. Verify sector data CRC
    // 3. CRC error terminates even multi-sector commands

    bool crcValid = true;

    // READ ADDRESS: the six ID bytes were transferred; the chip checks the ID CRC and copies the
    // track address of the ID field into the sector register (datasheet)
    if (_lastDecodedCmd == WD_CMD_READ_ADDRESS)
    {
        if (_currentSector)
        {
            _sectorRegister = _currentSector->cylinder();
            notifyFDDStateChanged();
            if (!_currentSector->idCrcValid)
            {
                _statusRegister |= WDS_CRCERR;
                MLOGWARNING("Read address: ID CRC error detected");
            }
        }

        transitionFSM(WDSTATE::S_END_COMMAND);
        return;
    }
    
    // Get the sector we just read (matched by the ID search of this command)
    DiskImage::Sector* sector = _currentSector;
    bool deletedDataMark = sector && sector->hasData && sector->dataAddressMark() == 0xF8;
    if (sector && sector->hasData)
    {
        // Set Status Bit 5 based on Data Address Mark type
        // 0xF8 = Deleted Data Mark -> Bit 5 = 1
        // 0xFB = Normal Data Mark  -> Bit 5 = 0
        if (deletedDataMark)
        {
            _statusRegister |= WDS_RECORDTYPE;
            MLOGINFO("Read sector %d: Deleted Data Mark detected", _sectorRegister);
        }
        else
        {
            _statusRegister &= ~WDS_RECORDTYPE;
        }
        
        // Verify CRC
        crcValid = sector->isDataCRCValid();
        if (!crcValid)
        {
            MLOGWARNING("Read sector %d: CRC error detected", _sectorRegister);
        }
    }
    
    if (!crcValid)
    {
        // CRC error - set status bit and terminate (even for multi-sector)
        _statusRegister |= WDS_CRCERR;
        transitionFSM(WDSTATE::S_END_COMMAND);
        return;
    }

    // A Deleted Data Mark terminates a multiple-sector READ: the current record completes
    // (CRC verified above), INTRQ is raised and no follow-up sector is fetched (endCommand()
    // clears the pending FIFO follow-up). TR-DOS writes the last sector of every file with
    // a deleted mark and its LOAD routine issues one multi-sector read, polling only INTRQ.
    if (deletedDataMark && _lastDecodedCmd == WD_CMD_READ_SECTOR && (_commandRegister & CMD_MULTIPLE))
    {
        MLOGINFO("Read sector %d: Deleted Data Mark terminates multiple-sector read", _sectorRegister);
        transitionFSM(WDSTATE::S_END_COMMAND);
        return;
    }

    // CRC OK - continue with multi-sector or end command
    if (!_operationFIFO.empty())
    {
        // More sectors to read (multi-sector mode)
        transitionFSM(WDSTATE::S_FETCH_FIFO);
    }
    else
    {
        // All sectors done
        transitionFSM(WDSTATE::S_END_COMMAND);
    }
}

void WD1793::processWriteCRC()
{
    MLOGDEBUG("processWriteCRC");

    // We should not assert DRQ data requests, so just write 2 bytes of CRC silently
    _bytesToWrite = 2;

    // Make delay for 2 bytes transfer and end command execution
    transitionFSMWithDelay(WD1793::S_END_COMMAND, _tstatesPerByte * _bytesToWrite);
    ;
}

/// @brief Wait for index pulse (rising edge) before starting track read/write
/// Per WD1793 datasheet: Read Track and Write Track wait for index pulse before starting
/// Fixed: Uses T-state based calculation (like unrealspeccy's getindex()) to avoid race conditions
void WD1793::processWaitIndex()
{
    // Calculate how many T-states until the next index pulse using disk rotation timing
    // This approach avoids race conditions between index pulse detection and process() calls
    
    // If _waitIndexPulseCount hasn't been set (first call), calculate wait time
    if (_waitIndexPulseCount == SIZE_MAX)
    {
        // Calculate current position within disk rotation (0 to DISK_ROTATION_PERIOD_TSTATES)
        size_t currentPositionInRotation = _time % DISK_ROTATION_PERIOD_TSTATES;
        
        // Calculate T-states until next index pulse (start of next rotation)
        size_t tstatesUntilNextIndex = DISK_ROTATION_PERIOD_TSTATES - currentPositionInRotation;
        
        // Use delay-based wait for index pulse - transitions to S_FETCH_FIFO after delay
        MLOGDEBUG("S_WAIT_INDEX: Waiting %zu T-states (%.2f ms) for next index pulse", 
                  tstatesUntilNextIndex, tstatesUntilNextIndex * 1000.0 / Z80_FREQUENCY);
        
        // Mark that we've started waiting
        _waitIndexPulseCount = _indexPulseCounter;
        
        // Set delay to wait for index pulse, then transition to fetch FIFO
        _delayTStates = tstatesUntilNextIndex;
        _state2 = S_FETCH_FIFO;
        _state = S_WAIT;
        return;
    }
    
    // Fallback: if already initialized but still in S_WAIT_INDEX, check counter
    if (_indexPulseCounter > _waitIndexPulseCount)
    {
        MLOGINFO("Index pulse detected (count: %zu -> %zu) - starting track operation", 
                 _waitIndexPulseCount, _indexPulseCounter);
        
        // Reset wait counter for next use
        _waitIndexPulseCount = SIZE_MAX;
        
        // Fetch from FIFO to set up track buffer and proceed
        transitionFSM(S_FETCH_FIFO);
    }
    // If no new pulse detected, stay in S_WAIT_INDEX state and wait
}

void WD1793::processEndCommand()
{
    _writeTrackEscapeNext = false;
    endCommand();
    _currentReadTrack = nullptr; // no read in progress: never a stale track for the next command

    // Notify observers of command completion
    for (auto* obs : _observers)
    {
        obs->onFDCCommandComplete(_statusRegister, *this);
    }
    
    // If this was a write command, mark track dirty and notify
    if (_lastDecodedCmd == WD_CMD_WRITE_SECTOR || _lastDecodedCmd == WD_CMD_WRITE_TRACK)
    {
        // Mark the track as dirty - this propagates to the disk image
        if (_writeTrackTarget)
        {
            _writeTrackTarget->markDirty();
            _writeTrackTarget = nullptr;  // Clear after use
        }
        _currentSector = nullptr;
        
        // Emit notification if disk is now dirty
        // _context->pEmulator can be null in headless/unit-test contexts
        DiskImage* diskImage = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;
        if (diskImage && diskImage->isDirty() && _context && _context->pEmulator)
        {
            // Emit pending write notification
            std::string emulatorId = _context->pEmulator->GetId();
            uint8_t driveId = _drive;  // Currently selected drive index [0..3]
            std::string diskPath = diskImage->getFilePath();
            
            MessageCenter& messageCenter = MessageCenter::DefaultMessageCenter();
            messageCenter.Post(NC_FDD_DISK_PENDING_WRITE, 
                new FDDDiskPayload(emulatorId, driveId, diskPath), true);
        }
    }

    // Transition to IDLE state
    transitionFSM(S_IDLE);
}

/// endregion </State machine handlers>

/// region <Emulation events>
void WD1793::handleFrameStart()
{
    // Nothing to do here
}

void WD1793::handleStepAwake()
{
    // Asleep: handleStep returned already - major CPU optimization when FDD is idle

    // Idle with the motor off: nothing the FSM could advance on. Commands
    // arrive through the port handlers (which run process() themselves),
    // index pulses need the motor, the motor timeout needs the motor. Only
    // the sleep countdown is evaluated here; the once-per-frame process()
    // in handleFrameEnd keeps the housekeeping cadence. Without this gate an
    // awake idle controller ran the whole FSM chain on every instruction
    // (~3 ms per frame) for the 2 s until it fell asleep - and any Beta128
    // port poll re-armed those 2 s.
    if (_state == S_IDLE && _motorTimeoutTStates <= 0)
    {
        updateTimeFromEmulatorState();
        if (_time - _wakeTimestamp > SLEEP_AFTER_IDLE_TSTATES)
        {
            enterSleepMode();
        }
        return;
    }

    // We need better precision to read data from the disk at 112 t-states per byte rate, so update FSM state after each
    // CPU command execution
    process();
}

void WD1793::handleFrameEnd()
{
    // Skip processing if sleeping
    if (_sleeping)
    {
        return;
    }

    // Perform FSM update at least once per frame (20ms) even if no active I/O with FDC performed
    process();
}
/// endregion </Emulation events>

/// region <PortDevice interface methods>

uint8_t WD1793::ReadRegister(uint8_t reg)
{
    uint8_t result = 0xFF;

    /// region <Debug print>

    [[maybe_unused]] uint16_t pc = _context->pCore->GetZ80()->m1_pc;
    // Lazy: the name is needed only by log statements, and formatting it (snprintf) on every port
    // access made TR-DOS status polling a hot spot even with logging off
    auto memBankName = [this]() { return _context->pMemory->GetCurrentBankName(0); };

    // MLOGINFO("In reg:%u, pc: 0x%04X bank: %s", reg, pc, memBankName().c_str());

    /// endregion </Debug print>

    // Wake from sleep mode on port access
    wakeUp();

    // Update FDC internal states
    process();

    // Handle FDC ports
    switch (reg & 0b0000'0011)
    {
        case REG_COMMAND_STATUS:  // Return status register value
            result = getStatusRegister();
            if (Is1772())
            {
                result = Status1772(result);
            }

            {
                // Lazy as memBankName: built only when the debug level logs (a macro argument) - TR-DOS polls the
                // status register, and the text (stringstream, snprintf per flag) cost on every read
                [[maybe_unused]] auto statusText = [this]() {
                    std::string statusInfo = dumpStatusRegister(_lastDecodedCmd);
                    // Replace newlines with spaces for cleaner log output
                    std::replace(statusInfo.begin(), statusInfo.end(), '\n', ' ');
                    // Remove any double spaces that might have been created
                    std::string::size_type pos;
                    while ((pos = statusInfo.find("  ")) != std::string::npos)
                    {
                        statusInfo.replace(pos, 2, " ");
                    }
                    // Trim trailing space
                    if (!statusInfo.empty() && statusInfo.back() == ' ')
                    {
                        statusInfo.pop_back();
                    }
                    return statusInfo;
                };
                MLOGDEBUG("In #1F (Get Status Register) - 0x%02X - %s, pc: 0x%04X bank: %s", result,
                          statusText().c_str(), pc, memBankName().c_str());
            }

            // Reset INTRQ (Interrupt request) flag - status register is read
            clearIntrq();
            break;
        case REG_TRACK:  // Return the current track number
            result = _trackRegister;

            MLOGDEBUG("In #3F (Get Track Register) - 0x%02X, pc: 0x%04X bank: %s", result, pc, memBankName().c_str());
            break;
        case REG_SECTOR:  // Return current sector number
            result = _sectorRegister;

            MLOGDEBUG("In #5F (Get Sector Register) - 0x%02X, pc: 0x%04X bank: %s", result, pc, memBankName().c_str());
            break;
        case REG_DATA:  // Return data byte and update internal state
            // Read Data Register
            result = readDataRegister();

            // Mark DRQ as served since CPU has read from the data register
            _drq_served = true;

            // Reset DRQ (Data Request) flag
            clearDrq();

            MLOGDEBUG("In #7F (Get Data Register) - 0x%02X, pc: 0x%04X bank: %s", result, pc, memBankName().c_str());
            break;
        default:
            break;
    }

    return result;
}

uint8_t WD1793::PeekRegister(uint8_t reg) const
{
    switch (reg & 0b0000'0011)
    {
        case REG_COMMAND_STATUS:
            return Is1772() ? Status1772(_statusRegister) : _statusRegister;
        case REG_TRACK:
            return _trackRegister;
        case REG_SECTOR:
            return _sectorRegister;
        default:
            return _dataRegister;
    }
}

void WD1793::WriteRegister(uint8_t reg, uint8_t value)
{
    /// region <Debug print>

    uint16_t pc = _context->pCore->GetZ80()->m1_pc;
    // Lazy: the name is needed only by log statements, and formatting it (snprintf) on every port
    // access made TR-DOS status polling a hot spot even with logging off
    auto memBankName = [this]() { return _context->pMemory->GetCurrentBankName(0); };

    MLOGINFO("Out reg:%u, value: 0x%02X pc: 0x%04X bank: %s", reg, value, pc, memBankName().c_str());

    /// endregion </Debug print>

    // Wake from sleep mode on port access
    wakeUp();

    // Update FDC internal states
    process();

    // Handle FDC ports
    switch (reg & 0b0000'0011)
    {
        case REG_COMMAND_STATUS:  // Write to Command Register
            // TODO: remove debug
            /// region <Debug logging>
            {
                WD_COMMANDS cmd = decodeWD93Command(value);
                const char* cmdName = getWD_COMMANDName(cmd);
                MLOGINFO(StringHelper::Format("  #1F - Set command: 0x%02X (%s). status: %s, beta128: %s", value,
                                              cmdName, StringHelper::FormatBinary(_statusRegister).c_str(),
                                              StringHelper::FormatBinary(_beta128status).c_str())
                             .c_str());
            }

            /// endregion </Debug logging>

            // Reset INTRQ (Interrupt request) flag - command register is written to
            clearIntrq();

            // Process the command
            processWD93Command(value);

            break;
        case REG_TRACK:  // Write to Track Register
            // Any byte: the chip compares it with the C of the ID fields, it is not a head position (copy
            // protections write C = #A4 here to reach their key sector; the head is the drive's, fdd.cpp)
            _trackRegister = value;
            MLOGINFO(StringHelper::Format("  #3F - Set track: 0x%02X", _trackRegister).c_str());

            // Track register was mutated after the process() call above — publish the new value
            notifyFdcStateChanged();
            break;
        case REG_SECTOR:  // Write to Sector Register
            // No clamp on the value: the real chip latches any byte, and protected media relies on it
            // (VORON's R=192..196 band is only addressable with sector numbers far above TR-DOS's 1..16)
            _sectorRegister = value;

            MLOGINFO(StringHelper::Format("  #5F - Set sector: 0x%02X", _sectorRegister).c_str());
            notifyFDDStateChanged();
            notifyFdcStateChanged();
            break;
        case REG_DATA:  // Write to Data Register
            // Write and mark that Data Register was accessed (for Type 2 and Type 3 operations)
            writeDataRegister(value);

            // Mark DRQ as served since CPU has written to the data register
            _drq_served = true;

            // Only clear DRQ if we're not in the middle of a sector write
            if (_state != WDSTATE::S_WRITE_BYTE)
            {
                // Reset Data Request bit (DRQ) in Beta128 register
                clearDrq();

                // Reset Data Request bit in status register (bit 1 is DRQ in every layout but the Type I one)
                if (!HasTypeOneStatus())
                {
                    _statusRegister &= ~WDS_DRQ;
                }
            }

            // TODO: remove debug
            MLOGINFO(StringHelper::Format("  #7F - Set data: 0x%02X", _dataRegister).c_str());
            break;
        default:
            break;
    }
}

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
        case PORT_FF:  // Handle Beta128 system port (#FF)
        {
            wakeUp();
            process();

            // Only bits 6 and 7 are used
            const uint8_t result = _beta128status | (_beta128Register & 0x3F);
            MLOGDEBUG("In #FF Beta128: %s", StringHelper::FormatBinary(result).c_str());
            return result;
        }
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
        case PORT_FF:  // Write to Beta128 system register
            wakeUp();
            process();
            processBeta128(value);
            MLOGINFO(StringHelper::Format("  #FF - Set beta128: 0x%02X", value).c_str());

            // Drive select / side / motor may have changed (or a full reset was performed)
            notifyFdcStateChanged();
            break;
        default:
            break;
    }
}

/// endregion </PortDevice interface methods>

/// region <Ports interaction>

bool WD1793::attachToPorts()
{
    bool result = false;

    PortDecoder* decoder = _context->pPortDecoder;
    if (decoder)
    {
        _portDecoder = decoder;

        result = decoder->RegisterPortHandler(0x001F, this);
        result &= decoder->RegisterPortHandler(0x003F, this);
        result &= decoder->RegisterPortHandler(0x005F, this);
        result &= decoder->RegisterPortHandler(0x007F, this);
        result &= decoder->RegisterPortHandler(0x00FF, this);

        if (result)
        {
            _chipAttachedToPortDecoder = true;
        }
    }

    return result;
}

void WD1793::detachFromPorts()
{
    if (_portDecoder && _chipAttachedToPortDecoder)
    {
        _portDecoder->UnregisterPortHandler(0x001F);
        _portDecoder->UnregisterPortHandler(0x003F);
        _portDecoder->UnregisterPortHandler(0x005F);
        _portDecoder->UnregisterPortHandler(0x007F);
        _portDecoder->UnregisterPortHandler(0x00FF);

        _chipAttachedToPortDecoder = false;
    }
}

/// endregion </Ports interaction>

/// region <Debug methods>
std::string WD1793::dumpStatusRegister(WD_COMMANDS command)
{
    static constexpr const char* STATUS_REGISTER_FLAGS[][8] = {
        {"BUSY", "INDEX", "TRACK 0", "CRC ERROR", "SEEK ERROR", "HEAD LOADED", "WRITE PROTECT",
         "NOT READY"},  // RESTORE
        {"BUSY", "INDEX", "TRACK 0", "CRC ERROR", "SEEK ERROR", "HEAD LOADED", "WRITE PROTECT", "NOT READY"},  // SEEK
        {"BUSY", "INDEX", "TRACK 0", "CRC ERROR", "SEEK ERROR", "HEAD LOADED", "WRITE PROTECT", "NOT READY"},  // STEP
        {"BUSY", "INDEX", "TRACK 0", "CRC ERROR", "SEEK ERROR", "HEAD LOADED", "WRITE PROTECT",
         "NOT READY"},  // STEP IN
        {"BUSY", "INDEX", "TRACK 0", "CRC ERROR", "SEEK ERROR", "HEAD LOADED", "WRITE PROTECT",
         "NOT READY"},                                                                                  // STEP OUT
        {"BUSY", "DRQ", "LOST DATA", "CRC ERROR", "RNF", "RECORD TYPE", "ZERO6", "NOT READY"},          // READ SECTOR
        {"BUSY", "DRQ", "LOST DATA", "CRC ERROR", "RNF", "WRITE FAULT", "WRITE PROTECT", "NOT READY"},  // WRITE SECTOR
        {"BUSY", "DRQ", "LOST DATA", "CRC ERROR", "RNF", "ZERO5", "ZERO6", "NOT READY"},                // READ ADDRESS
        {"BUSY", "DRQ", "LOST DATA", "ZERO3", "ZERO4", "ZERO5", "ZERO6", "NOT READY"},                  // READ TRACK
        {"BUSY", "DRQ", "LOST DATA", "ZERO3", "ZERO4", "WRITE FAULT", "WRITE PROTECT", "NOT READY"},    // WRITE TRACK
        // FORCE INTERRUPT doesn't have its own status bits. Bits from the previous / ongoing command to be shown
        // instead
    };

    std::stringstream ss;
    uint8_t status = _statusRegister;

    ss << StringHelper::Format("Command: %s. Status: 0x%02X. ", getWD_COMMANDName(command), status);

    switch (command)
    {
        case WD_CMD_FORCE_INTERRUPT:
            ss << "Force interrupt";
            break;
        default: {
            for (uint8_t i = 0; i < 8; i++)
            {
                if (status & 0x01)
                {
                    ss << StringHelper::Format("<%s> ", STATUS_REGISTER_FLAGS[command][i]);
                }
                else
                {
                    ss << "<0> ";
                }

                status >>= 1;
            }
        }
        break;
    }
    std::string result = ss.str();
    return result;
}

std::string WD1793::dumpBeta128Register()
{
    std::stringstream ss;

    ss << StringHelper::Format("Beta128 status: 0x%02X", _beta128status) << std::endl;

    // Define bit positions and their meanings
    static const std::pair<uint8_t, std::string> bitDescriptions[] = {{(uint8_t)BETA_STATUS_BITS::DRQ, "DRQ"},
                                                                      {(uint8_t)BETA_STATUS_BITS::INTRQ, "INTRQ"}};

    // Print bits horizontally
    ss << "  ";
    for (uint8_t bit = 0; bit < 8; bit++)
    {
        bool isSet = (_beta128status & (1 << bit)) != 0;

        std::string description = isSet ? "1" : "0";
        for (const auto& [descBit, desc] : bitDescriptions)
        {
            if (descBit == (1 << bit) && isSet)
            {
                description = desc;
                break;
            }
        }

        ss << StringHelper::Format("<%s> ", description);
    }

    ss << std::endl;

    std::string result = ss.str();
    return result;
}

std::string WD1793::dumpCommand(uint8_t value) const
{
    std::stringstream ss;

    WD1793::WD_COMMANDS command = decodeWD93Command(value);
    [[maybe_unused]] uint8_t commandValue = getWD93CommandValue(command, value);
    std::string commandName = getWD_COMMANDName(command);
    std::string commandBits = StringHelper::FormatBinary<uint8_t>(value);

    ss << StringHelper::Format("0x%02X: %s. Bits: %s", value, commandName.c_str(), commandBits.c_str()) << std::endl;

    std::string result = ss.str();

    return result;
}

std::string WD1793::dumpStep()
{
    std::stringstream ss;

    std::string direction = _stepDirectionIn ? "In" : "Out";

    ss << "Step" << std::endl;
    ss << StringHelper::Format("WD1793 track: %d", _trackRegister) << std::endl;
    ss << StringHelper::Format("   FDD track: %d", _selectedDrive->getTrack()) << std::endl;
    ss << StringHelper::Format("   Direction: %s", direction.c_str()) << std::endl;
    ss << StringHelper::Format("      Status: %s", StringHelper::FormatBinary(_statusRegister).c_str()) << std::endl;
    ss << StringHelper::Format("     Beta128: %s", StringHelper::FormatBinary(_beta128status).c_str());

    std::string result = ss.str();

    return result;
}

std::string WD1793::dumpFullState()
{
    std::stringstream ss;

    // Convert T-states to microseconds
    size_t time_us = static_cast<size_t>(_time * 285.714 / 1000.0 + 0.5);  // +0.5 for rounding
    std::string time_us_str = StringHelper::Format("%d us", time_us);

    ss << "WD1793 state dump @ " << _time << " T (" << time_us_str << ")" << std::endl;
    ss << "----------------" << std::endl;
    ss << dumpCommand(_lastDecodedCmd) << std::endl;
    ss << dumpStep() << std::endl;
    ss << dumpStatusRegister((WD_COMMANDS)_lastDecodedCmd) << std::endl;
    ss << dumpBeta128Register() << std::endl;

    // Add additional state information
    ss << StringHelper::Format("State: %s", WDSTATEToString(_state)) << std::endl;
    ss << StringHelper::Format("State2: %s", WDSTATEToString(_state2)) << std::endl;
    ss << StringHelper::Format("DRQ served: %s", _drq_served ? "YES" : "NO") << std::endl;
    ss << StringHelper::Format("Clock: %d MHz (%s), data rate: %s", static_cast<int>(_fdcClock), ClockPolicyName(_clockPolicy),
                               _dataRate == FdcDataRate::Rate500Kbps ? "500 kbit/s" : "250 kbit/s")
       << std::endl;
    ss << StringHelper::Format("DRQ out: %s", _drq_out ? "YES" : "NO") << std::endl;
    ss << StringHelper::Format("INTRQ out: %s", _intrq_out ? "YES" : "NO") << std::endl;
    ss << _bytesToRead << " bytes to read" << std::endl;
    ss << _bytesToWrite << " bytes to write" << std::endl;

    ss << "----------------" << std::endl;
    std::string result = ss.str();

    return result;
}

std::string WD1793::dumpIndexStrobeData(bool skipNoTransitions)
{
    static constexpr const size_t LOG_UPDATE_INTERVAL_TSTATES =
        Z80_FREQUENCY / MILLISECONDS_PER_SECOND;  // Log updates every 1ms

    std::stringstream ss;

    // Get disk and motor state first as it affects other calculations
    bool diskInserted = _selectedDrive && _selectedDrive->isDiskInserted();
    bool motorOn = _motorTimeoutTStates > 0;

    if (!diskInserted)
        return "Disk not inserted => No rotation => No index strobe";
    if (!motorOn)
        return "Motor not on => No rotation => No index strobe";

    // Calculate timing values based on current state
    size_t tStateInRevolution = _time % DISK_ROTATION_PERIOD_TSTATES;

    // Calculate current revolution using the index pulse counter and current position
    // Each index pulse corresponds to one full revolution
    size_t currentRevolution = _indexPulseCounter;

    // Calculate disk rotation phase (0-360 degrees, scaled to 256 for 8-bit)
    size_t diskRotationPhaseCounter = (tStateInRevolution * 256) / DISK_ROTATION_PERIOD_TSTATES;

    // Detect edge transitions
    bool isFallingEdge = _prevIndex && !_index;
    bool isRisingEdge = !_prevIndex && _index;

    // Do not spam if not needed
    if (skipNoTransitions && !isFallingEdge && !isRisingEdge)
        return "";

    // Add transition state information
    ss << "Index pulse state: " << (_index ? "HIGH" : "LOW") << " | ";
    if (isRisingEdge)
    {
        ss << "RISING EDGE DETECTED | ";
    }
    else if (isFallingEdge)
    {
        ss << "FALLING EDGE DETECTED | ";
    }
    else
    {
        ss << "NO TRANSITION | ";
    }
    ss << std::endl;

    // Pre-calculate common values with thousands separators
    const std::string revStr = StringHelper::FormatWithCustomThousandsDelimiter(currentRevolution, '\'');
    const std::string tStateStr = StringHelper::FormatWithCustomThousandsDelimiter(tStateInRevolution, '\'');
    const std::string periodStr = StringHelper::FormatWithCustomThousandsDelimiter(DISK_ROTATION_PERIOD_TSTATES, '\'');
    const std::string phaseStr = StringHelper::FormatWithCustomThousandsDelimiter(diskRotationPhaseCounter, '\'');
    const std::string durationStr =
        StringHelper::FormatWithCustomThousandsDelimiter(INDEX_STROBE_DURATION_TSTATES, '\'');
    const std::string timeStr = StringHelper::FormatWithCustomThousandsDelimiter(_time, '\'');
    const std::string diffTimeStr = StringHelper::FormatWithCustomThousandsDelimiter(_diffTime, '\'');

    // Pre-calculate percentages
    const float tStatePercent = (tStateInRevolution * 100.0f) / DISK_ROTATION_PERIOD_TSTATES;
    const float phasePercent = (diskRotationPhaseCounter * 100.0f) / INDEX_STROBE_DURATION_TSTATES;

    // Pre-format time values
    std::stringstream timeSs;
    timeSs << std::fixed << std::setprecision(2) << (tStateInRevolution * 1000.0f) / Z80_FREQUENCY << "ms ("
           << (tStateInRevolution * 1000000.0f) / Z80_FREQUENCY << "us)";
    const std::string timeFormatted = timeSs.str();

    // Always show detailed timing information
    ss << "Revolution=" << revStr << ", T-state in rev=" << tStateStr << "/" << periodStr
       << StringHelper::Format(" (%.2f%%), ", tStatePercent) << "time=" << timeFormatted
       << ", phaseCounter=" << phaseStr << "/" << durationStr
       << StringHelper::Format(" (%.2f%%), _time=%s, _diffTime=%s", phasePercent, timeStr.c_str(), diffTimeStr.c_str());

    // Log regular state changes less frequently to avoid log spam
    if (_time % LOG_UPDATE_INTERVAL_TSTATES == 0)  // Log approximately every 100ms
    {
        if (_index)
        {
            ss << "Index pulse active. "
               << "Revolution=" << revStr << ", T-state in rev=" << tStateStr << "/" << periodStr
               << StringHelper::Format(" (%.2f%%), ", tStatePercent) << "time=" << timeFormatted
               << ", phaseCounter=" << phaseStr << "/" << durationStr
               << StringHelper::Format(" (%.2f%%)", phasePercent);
        }
        else
        {
            ss << "No index pulse. "
               << "Revolution=" << revStr << ", T-state in rev=" << tStateStr << "/" << periodStr
               << StringHelper::Format(" (%.2f%%), ", tStatePercent) << "time=" << timeFormatted;
        }
    }

    return ss.str();
}

/// endregion </Debug methods>

/// region <TTDSerializable (P1.5 — parent TDD §6.4, §4 row 4)>
//
// Cursor-packed layout:
//   Controller proper (146 bytes) + 4×FDD (4 × 27 bytes) = 254 bytes total.
//   (251 before 2026-09-29: the three clock / data-rate bytes at 143..145 were added.
//    Recordings with the 251-byte blob report a size mismatch for this device and
//    leave the FDC unrestored - re-record the TTD fixture corpus.)
//
// Controller layout:
//    0   1   _commandRegister
//    1   1   _trackRegister
//    2   1   _sectorRegister
//    3   1   _dataRegister
//    4   1   _statusRegister
//    5   1   _beta128Register
//    6   1   _beta128status
//    7   1   _extStatus
//    8   1   _drive
//    9   1   _sideUp
//   10   1   _lastDecodedCmd (WD_COMMANDS)
//   11   1   _lastCmdValue (bit 7 of a Force Interrupt: FI_KEEPS_COMMAND_STATUS)
//   12   1   _state (WDSTATE)
//   13   1   _state2 (WDSTATE)
//   14   8   _delayTStates (int64)
//   22   8   _time (size_t → uint64)
//   30   8   _lastTime (size_t → uint64)
//   38   8   _diffTime (int64)
//   46   1   _loadHead
//   47   1   _verifySeek
//   48   1   _steppingMotorRate
//   49   1   _stepDirectionIn (int8 cast to uint8)
//   50   8   _stepCounter (size_t → uint64)
//   58   1   _headLoaded
//   59   2   _sectorSize (uint16)
//   61   4   _bytesToRead (int32)
//   65   4   _bytesToWrite (int32)
//   69   1   _useDeletedDataMark
//   70   8   _rawDataBufferIndex (size_t → uint64)
//   78   2   _crcAccumulator (uint16)
//   80   8   _crcStartPosition (size_t → uint64)
//   88   1   _index
//   89   1   _prevIndex
//   90   8   _lastIndexPulseStartTime (uint64)
//   98   8   _indexPulseCounter (size_t → uint64)
//  106   8   _waitIndexPulseCount (size_t → uint64)
//  114   8   _motorTimeoutTStates (int64)
//  122   1   _drq_served
//  123   1   _lost_data
//  124   1   _crc_error
//  125   1   _record_not_found
//  126   1   _write_fault
//  127   1   _write_protect
//  128   1   _seek_error
//  129   1   _intrq_out
//  130   1   _drq_out
//  131   1   _interruptConditions
//  132   1   _prevReady
//  133   1   _sleeping
//  134   8   _wakeTimestamp (uint64)
//  142   1   _operationFIFO.size() at save (diagnostic; cleared on load)
//  143   1   _clockPolicy (FdcClockPolicy: 0 Fixed1MHz, 1 AutoStepTurbo, 2 Latched)
//  144   1   _fdcClock (FdcClock: 1 = 1 MHz, 2 = 2 MHz; the turbo VG phase / latch)
//  145   1   _dataRate (FdcDataRate: 0 = 250 kbit/s, 1 = 500 kbit/s)
//         --- controller subtotal: 146 bytes ---
//  146  27   FDD[0] (see fdd.cpp kFddStateSize)
//  173  27   FDD[1]
//  200  27   FDD[2]
//  227  27   FDD[3]
//         --- total: 254 bytes ---

namespace
{
inline void put_u8 (uint8_t*& cur, uint8_t v)        { *cur++ = v; }
inline void put_i8 (uint8_t*& cur, int8_t v)        { *cur++ = static_cast<uint8_t>(v); }
inline void put_u16(uint8_t*& cur, uint16_t v)      { std::memcpy(cur, &v, 2); cur += 2; }
inline void put_u64(uint8_t*& cur, uint64_t v)      { std::memcpy(cur, &v, 8); cur += 8; }
inline void put_i32(uint8_t*& cur, int32_t v)       { std::memcpy(cur, &v, 4); cur += 4; }
inline void put_i64(uint8_t*& cur, int64_t v)       { std::memcpy(cur, &v, 8); cur += 8; }

inline uint8_t  get_u8 (const uint8_t*& cur)        { return *cur++; }
inline int8_t   get_i8 (const uint8_t*& cur)        { return static_cast<int8_t>(*cur++); }
inline uint16_t get_u16(const uint8_t*& cur)        { uint16_t v; std::memcpy(&v, cur, 2); cur += 2; return v; }
inline uint64_t get_u64(const uint8_t*& cur)        { uint64_t v; std::memcpy(&v, cur, 8); cur += 8; return v; }
inline int32_t  get_i32(const uint8_t*& cur)        { int32_t v; std::memcpy(&v, cur, 4); cur += 4; return v; }
inline int64_t  get_i64(const uint8_t*& cur)        { int64_t v; std::memcpy(&v, cur, 8); cur += 8; return v; }
} // anonymous namespace

static constexpr size_t kControllerStateSize = 146;
static constexpr size_t kFdcSubsystemStateSize = kControllerStateSize + 4 * 27;  // = 254 (4×FDD @ 27 B each)
static_assert(kFdcSubsystemStateSize == 254, "FDC subsystem state size drift");
static_assert(kFdcSubsystemStateSize == WD1793::kTtdStateSize, "WD1793::kTtdStateSize drift");
static_assert(kControllerStateSize == 146, "FDC controller state size drift");

size_t WD1793::TTDStateSize() const
{
    return kFdcSubsystemStateSize;
}

void WD1793::TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base)
{
    using ttd::AddStateField;
    constexpr uint8_t kCounter = ttd::kStateFieldCounter;
    struct Field
    {
        const char* name;
        uint32_t offset;
        uint32_t size;
        uint8_t flags;
    };
    static constexpr Field kFields[] = {
        {"command", 0, 1, 0},
        {"track", 1, 1, 0},
        {"sector", 2, 1, 0},
        {"data", 3, 1, 0},
        {"status", 4, 1, 0},
        {"beta128", 5, 1, 0},
        {"beta128_status", 6, 1, 0},
        {"ext_status", 7, 1, 0},
        {"drive", 8, 1, 0},
        {"side", 9, 1, 0},
        {"last_command", 10, 1, 0},
        {"last_command_value", 11, 1, 0},
        {"state", 12, 1, 0},
        {"state2", 13, 1, 0},
        {"delay", 14, 8, kCounter},
        {"time", 22, 8, kCounter},
        {"last_time", 30, 8, kCounter},
        {"diff_time", 38, 8, kCounter},
        {"load_head", 46, 1, 0},
        {"verify_seek", 47, 1, 0},
        {"stepping_rate", 48, 1, 0},
        {"step_direction_in", 49, 1, 0},
        {"step_counter", 50, 8, 0},
        {"head_loaded", 58, 1, 0},
        {"sector_size", 59, 2, 0},
        {"bytes_to_read", 61, 4, 0},
        {"bytes_to_write", 65, 4, 0},
        {"deleted_data_mark", 69, 1, 0},
        {"buffer_index", 70, 8, 0},
        {"crc", 78, 2, 0},
        {"crc_start", 80, 8, 0},
        {"index", 88, 1, kCounter},
        {"prev_index", 89, 1, kCounter},
        {"index_pulse_start", 90, 8, kCounter},
        {"index_pulses", 98, 8, kCounter},
        {"wait_index_pulses", 106, 8, 0},
        {"motor_timeout", 114, 8, kCounter},
        {"drq_served", 122, 1, 0},
        {"lost_data", 123, 1, 0},
        {"crc_error", 124, 1, 0},
        {"record_not_found", 125, 1, 0},
        {"write_fault", 126, 1, 0},
        {"write_protect", 127, 1, 0},
        {"seek_error", 128, 1, 0},
        {"intrq", 129, 1, 0},
        {"drq", 130, 1, 0},
        {"interrupt_conditions", 131, 1, 0},
        {"prev_ready", 132, 1, 0},
        {"sleeping", 133, 1, 0},
        {"wake_time", 134, 8, 0},
        {"fifo_depth", 142, 1, 0},
        {"clock_policy", 143, 1, 0},
        {"fdc_clock", 144, 1, 0},
        {"data_rate", 145, 1, 0},
    };
    for (const Field& f : kFields)
        AddStateField(out, prefix, base, f.name, f.offset, f.size, f.flags);
    static const char* const kDrives[4] = {"fdd[0].", "fdd[1].", "fdd[2].", "fdd[3]."};
    for (uint32_t i = 0; i < 4; ++i)
        FDD::TTDFields(out, prefix + kDrives[i], base + static_cast<uint32_t>(kControllerStateSize) + i * 27u);
}

void WD1793::TTDSaveState(uint8_t* dst) const
{
    uint8_t* cur = dst;

    // Host-accessible registers
    put_u8 (cur, _commandRegister);
    put_u8 (cur, _trackRegister);
    put_u8 (cur, _sectorRegister);
    put_u8 (cur, _dataRegister);
    put_u8 (cur, _statusRegister);

    // Beta128 system register + status
    put_u8 (cur, _beta128Register);
    put_u8 (cur, _beta128status);
    put_u8 (cur, _extStatus);

    // Drive selection (cached from _beta128Register)
    put_u8 (cur, _drive);
    put_u8 (cur, _sideUp ? 1 : 0);

    // Decoded command + masked value
    put_u8 (cur, static_cast<uint8_t>(_lastDecodedCmd));
    put_u8 (cur, _lastCmdValue);

    // FSM state machine
    put_u8 (cur, static_cast<uint8_t>(_state));
    put_u8 (cur, static_cast<uint8_t>(_state2));
    put_i64(cur, _delayTStates);

    // Timing counters
    put_u64(cur, static_cast<uint64_t>(_time));
    put_u64(cur, static_cast<uint64_t>(_lastTime));
    put_i64(cur, _diffTime);

    // Type1 command state
    put_u8 (cur, _loadHead      ? 1 : 0);
    put_u8 (cur, _verifySeek    ? 1 : 0);
    put_u8 (cur, _steppingMotorRate);
    put_i8 (cur, _stepDirectionIn ? 1 : 0);
    put_u64(cur, static_cast<uint64_t>(_stepCounter));
    put_u8 (cur, _headLoaded    ? 1 : 0);

    // Type2/3 command state
    put_u16(cur, _sectorSize);
    put_i32(cur, _bytesToRead);
    put_i32(cur, _bytesToWrite);
    put_u8 (cur, _useDeletedDataMark ? 1 : 0);
    put_u64(cur, static_cast<uint64_t>(_rawDataBufferIndex));
    put_u16(cur, _crcAccumulator);
    put_u64(cur, static_cast<uint64_t>(_crcStartPosition));

    // FDD/index-related state (kept on the controller)
    put_u8 (cur, _index         ? 1 : 0);
    put_u8 (cur, _prevIndex     ? 1 : 0);
    put_u64(cur, _lastIndexPulseStartTime);
    put_u64(cur, static_cast<uint64_t>(_indexPulseCounter));
    put_u64(cur, static_cast<uint64_t>(_waitIndexPulseCount));
    put_i64(cur, _motorTimeoutTStates);

    // Error / signal flags
    put_u8 (cur, _drq_served          ? 1 : 0);
    put_u8 (cur, _lost_data           ? 1 : 0);
    put_u8 (cur, _crc_error           ? 1 : 0);
    put_u8 (cur, _record_not_found    ? 1 : 0);
    put_u8 (cur, _write_fault         ? 1 : 0);
    put_u8 (cur, _write_protect       ? 1 : 0);
    put_u8 (cur, _seek_error          ? 1 : 0);
    put_u8 (cur, _intrq_out           ? 1 : 0);
    put_u8 (cur, _drq_out             ? 1 : 0);

    // Force Interrupt state
    put_u8 (cur, _interruptConditions);
    put_u8 (cur, _prevReady           ? 1 : 0);

    // Sleep-mode state
    put_u8 (cur, _sleeping            ? 1 : 0);
    put_u64(cur, _wakeTimestamp);

    // FIFO depth at save time (diagnostic; not restorable)
    uint8_t fifoDepth = static_cast<uint8_t>(
        std::min<size_t>(_operationFIFO.size(), 255u));
    put_u8 (cur, fifoDepth);

    // Controller clock and data separator
    put_u8 (cur, static_cast<uint8_t>(_clockPolicy));
    put_u8 (cur, static_cast<uint8_t>(_fdcClock));
    put_u8 (cur, static_cast<uint8_t>(_dataRate));

    // --- 4 FDDs ---
    // The FDDs live in coreState.diskDrives[]. If a slot is null (shouldn't
    // happen post-WD1793 ctor, but defensive), write zeros of the right size.
    if (_context)
    {
        for (size_t i = 0; i < 4; ++i)
        {
            FDD* fdd = _drives[i];
            if (fdd)
            {
                fdd->TTDSaveState(cur);
            }
            else
            {
                std::memset(cur, 0, 27);
            }
            cur += 27;
        }
    }
    else
    {
        std::memset(cur, 0, 4 * 27);
        cur += 4 * 27;
    }
}

void WD1793::TTDLoadState(const uint8_t* src)
{
    const uint8_t* cur = src;

    // Host-accessible registers
    _commandRegister = get_u8(cur);
    _trackRegister   = get_u8(cur);
    _sectorRegister  = get_u8(cur);
    _dataRegister    = get_u8(cur);
    _statusRegister  = get_u8(cur);

    // Beta128
    _beta128Register = get_u8(cur);
    _beta128status   = get_u8(cur);
    _extStatus       = get_u8(cur);

    // Drive selection
    _drive  = get_u8(cur);
    _sideUp = get_u8(cur) != 0;

    // Command decode cache
    _lastDecodedCmd = static_cast<WD_COMMANDS>(get_u8(cur));
    _lastCmdValue   = get_u8(cur);

    // FSM
    _state  = static_cast<WDSTATE>(get_u8(cur));
    _state2 = static_cast<WDSTATE>(get_u8(cur));
    _delayTStates = get_i64(cur);

    // Timing
    _time     = static_cast<size_t>(get_u64(cur));
    _lastTime = static_cast<size_t>(get_u64(cur));
    _diffTime = get_i64(cur);

    // Type1
    _loadHead          = get_u8(cur) != 0;
    _verifySeek        = get_u8(cur) != 0;
    _steppingMotorRate = get_u8(cur);
    _stepDirectionIn   = get_i8(cur) != 0;
    _stepCounter       = static_cast<size_t>(get_u64(cur));
    _headLoaded        = get_u8(cur) != 0;

    // Type2/3
    _sectorSize            = get_u16(cur);
    _bytesToRead           = get_i32(cur);
    _bytesToWrite          = get_i32(cur);
    _useDeletedDataMark    = get_u8(cur) != 0;
    _rawDataBufferIndex    = static_cast<size_t>(get_u64(cur));
    _crcAccumulator        = get_u16(cur);
    _crcStartPosition      = static_cast<size_t>(get_u64(cur));

    // FDD/index
    _index                    = get_u8(cur) != 0;
    _prevIndex                = get_u8(cur) != 0;
    _lastIndexPulseStartTime  = get_u64(cur);
    _indexPulseCounter        = static_cast<size_t>(get_u64(cur));
    _waitIndexPulseCount      = static_cast<size_t>(get_u64(cur));
    _motorTimeoutTStates      = get_i64(cur);

    // Flags
    _drq_served         = get_u8(cur) != 0;
    _lost_data          = get_u8(cur) != 0;
    _crc_error          = get_u8(cur) != 0;
    _record_not_found   = get_u8(cur) != 0;
    _write_fault        = get_u8(cur) != 0;
    _write_protect      = get_u8(cur) != 0;
    _seek_error         = get_u8(cur) != 0;
    _intrq_out          = get_u8(cur) != 0;
    _drq_out            = get_u8(cur) != 0;

    // Force Interrupt
    _interruptConditions = get_u8(cur);
    _prevReady           = get_u8(cur) != 0;

    // Sleep mode
    setSleeping(get_u8(cur) != 0);
    _wakeTimestamp = get_u64(cur);

    // FIFO: clear on load (closures not restorable — see header doc).
    (void)get_u8(cur);  // fifoDepth diagnostic — discard
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    // Controller clock and data separator (out-of-range values fall back to the defaults)
    const uint8_t policy = get_u8(cur);
    const uint8_t clock = get_u8(cur);
    const uint8_t rate = get_u8(cur);
    _clockPolicy = policy <= static_cast<uint8_t>(FdcClockPolicy::Latched) ? static_cast<FdcClockPolicy>(policy)
                                                                            : FdcClockPolicy::Fixed1MHz;
    _fdcClock = clock == static_cast<uint8_t>(FdcClock::Clock2MHz) ? FdcClock::Clock2MHz : FdcClock::Clock1MHz;
    _dataRate = rate == static_cast<uint8_t>(FdcDataRate::Rate500Kbps) ? FdcDataRate::Rate500Kbps
                                                                        : FdcDataRate::Rate250Kbps;

    // --- 4 FDDs ---
    if (_context)
    {
        for (size_t i = 0; i < 4; ++i)
        {
            FDD* fdd = _drives[i];
            if (fdd)
            {
                fdd->TTDLoadState(cur);
            }
            // else: skip — no drive to restore into. The 27 bytes are still
            // consumed by the cursor advancement below.
            cur += 27;
        }

        // Re-resolve selected drive from _drive index (defensive bounds check)
        _selectedDrive = (_drive < 4 && _drives[_drive]) ? _drives[_drive] : _noDrive.get();
    }
    else
    {
        cur += 4 * 27;
        _selectedDrive = nullptr;
    }

    // Pointers into disk image data are intentionally not restored
    _commandDrive = nullptr;
    // (re-established by the next command setup). Reset them to nullptr so
    // any stale value from before the restore cannot be dereferenced.
    _rawDataBuffer    = nullptr;
    _idamData         = nullptr;
    _sectorData       = nullptr;
    _writeTrackTarget = nullptr;

    // Registers were replaced wholesale — force a post so observers resync
    _fdcNotifyCacheValid = false;
    notifyFdcStateChanged();
    // The drive, its motor and track came back too: the status bar and the HUD follow them (deduplicated against
    // what was last posted, so the restores inside a search post nothing new)
    notifyFDDStateChanged();
}

/// endregion </TTDSerializable>

/// region <Transfer context (TTD)>

namespace
{
/// Where a transfer pointer points: a drive's disk track and the offset into its stream
struct DiskRef
{
    uint8_t drive = 0xFF;
    uint8_t track = 0xFF;
    uint32_t offset = 0;
};

void PutRef(uint8_t*& cur, const DiskRef& ref)
{
    put_u8(cur, ref.drive);
    put_u8(cur, ref.track);
    const uint32_t offset = ref.offset;
    std::memcpy(cur, &offset, 4);
    cur += 4;
}

DiskRef GetRef(const uint8_t*& cur)
{
    DiskRef ref;
    ref.drive = get_u8(cur);
    ref.track = get_u8(cur);
    std::memcpy(&ref.offset, cur, 4);
    cur += 4;
    return ref;
}

void PutU32(uint8_t*& cur, uint32_t v)
{
    std::memcpy(cur, &v, 4);
    cur += 4;
}

uint32_t GetU32(const uint8_t*& cur)
{
    uint32_t v;
    std::memcpy(&v, cur, 4);
    cur += 4;
    return v;
}

/// The track of the drives' disks that holds `p` in its stream (the end included: a pointer runs one past)
DiskRef Locate(const std::array<FDD*, 4>& drives, const uint8_t* p)
{
    DiskRef ref;
    if (!p)
        return ref;
    for (uint8_t d = 0; d < 4; d++)
    {
        FDD* fdd = drives[d];
        DiskImage* image = fdd ? fdd->getDiskImage() : nullptr;
        if (!image)
            continue;
        for (unsigned t = 0; t < 255; t++)
        {
            DiskImage::Track* track = image->getTrack(static_cast<uint8_t>(t));
            if (!track)
                break;
            const uint8_t* raw = track->rawData();
            if (raw && p >= raw && p <= raw + track->rawSize())
            {
                ref.drive = d;
                ref.track = static_cast<uint8_t>(t);
                ref.offset = static_cast<uint32_t>(p - raw);
                return ref;
            }
        }
    }
    return ref;
}

DiskImage::Track* TrackOf(const std::array<FDD*, 4>& drives, uint8_t drive, uint8_t track)
{
    if (drive >= 4 || track == 0xFF)
        return nullptr;
    FDD* fdd = drives[drive];
    DiskImage* image = fdd ? fdd->getDiskImage() : nullptr;
    return image ? image->getTrack(track) : nullptr;
}

uint8_t* Resolve(const std::array<FDD*, 4>& drives, const DiskRef& ref)
{
    DiskImage::Track* track = TrackOf(drives, ref.drive, ref.track);
    if (!track || !track->rawData() || ref.offset > track->rawSize())
        return nullptr;
    return track->rawData() + ref.offset;
}

/// A track pointer as (drive, track number)
DiskRef LocateTrack(const std::array<FDD*, 4>& drives, const DiskImage::Track* track)
{
    DiskRef ref = track ? Locate(drives, track->rawData()) : DiskRef{};
    ref.offset = 0;
    return ref;
}

constexpr size_t kFifoSlots = 4;
constexpr size_t kTransferContextEscapeOffset = 99;  // after the 4 FIFO slots (59 + 4 x 10)
}  // namespace

// Layout (kTransferContextSize = 112 bytes; little-endian):
//    0   1  rate-retry search (WDSTATE, 0 = none)      1   8  its deadline
//    9   1  multi-sector overrun                       10   4  byte cell (T-states)
//   14   4  rotational delay to the data field         18   4  WRITE TRACK length
//   22   1  WRITE TRACK encoding
//   23   4  sector in use: drive, track, index in the track's sector list (u16, 0xFFFF none)
//   27   2  track being read: drive, track             29   2  track being written: drive, track
//   31   6  sector data: drive, track, offset (u32)    37   6  ID field data: the same
//   43   1  transfer pointer: 0 none, 1 disk stream, 2 read-track noise
//   44   6  transfer pointer: drive, track, offset (noise: the offset)
//   50   4  read-track noise seed                      54   4  its length (0 = none)
//   58   1  queued steps (up to 4 kept)
//   59  40  4 x step: FifoKind, state, drive, track, sector, side, delay (u32)
//   99   1  WRITE TRACK escape: the next byte is written literally (0 in contexts saved before it existed)
//  100  12  reserved (0)
void WD1793::SaveTransferContext(uint8_t* dst) const
{
    std::memset(dst, 0, kTransferContextSize);
    uint8_t* cur = dst;
    put_u8(cur, static_cast<uint8_t>(_rateRetryState));
    put_u64(cur, _rateRetryDeadline);
    put_u8(cur, _multiSectorOverrun ? 1 : 0);
    PutU32(cur, static_cast<uint32_t>(_tstatesPerByte));
    PutU32(cur, static_cast<uint32_t>(_rotationalDelayTStates));
    PutU32(cur, static_cast<uint32_t>(_writeTrackLength));
    put_u8(cur, static_cast<uint8_t>(_writeTrackEncoding));

    // The sector in use: its track, then its index in the track's list
    DiskRef sectorTrack;
    uint16_t sectorIndex = 0xFFFF;
    // By address among the live index entries of the drives' tracks: the pointer is not followed (an entry that
    // left the index is saved as no sector)
    for (uint8_t d = 0; _currentSector && d < 4 && sectorIndex == 0xFFFF; d++)
    {
        FDD* fdd = _drives[d];
        DiskImage* image = fdd ? fdd->getDiskImage() : nullptr;
        for (unsigned t = 0; image && t < 255 && sectorIndex == 0xFFFF; t++)
        {
            DiskImage::Track* track = image->getTrack(static_cast<uint8_t>(t));
            if (!track)
                break;
            const auto& sectors = track->sectors();
            if (sectors.empty() || _currentSector < sectors.data() || _currentSector >= sectors.data() + sectors.size())
                continue;
            sectorTrack.drive = d;
            sectorTrack.track = static_cast<uint8_t>(t);
            sectorIndex = static_cast<uint16_t>(_currentSector - sectors.data());
        }
    }
    put_u8(cur, sectorIndex == 0xFFFF ? 0xFF : sectorTrack.drive);
    put_u8(cur, sectorIndex == 0xFFFF ? 0xFF : sectorTrack.track);
    put_u16(cur, sectorIndex);

    const DiskRef readTrack = LocateTrack(_drives, _currentReadTrack);
    put_u8(cur, readTrack.drive);
    put_u8(cur, readTrack.track);
    const DiskRef writeTrack = LocateTrack(_drives, _writeTrackTarget);
    put_u8(cur, writeTrack.drive);
    put_u8(cur, writeTrack.track);
    PutRef(cur, Locate(_drives, _sectorData));
    PutRef(cur, Locate(_drives, _idamData));

    const bool noise = _rawDataBuffer && !_readTrackNoise.empty() && _rawDataBuffer >= _readTrackNoise.data() &&
                       _rawDataBuffer <= _readTrackNoise.data() + _readTrackNoise.size();
    if (noise)
    {
        put_u8(cur, 2);
        PutRef(cur, DiskRef{0xFF, 0xFF, static_cast<uint32_t>(_rawDataBuffer - _readTrackNoise.data())});
    }
    else
    {
        const DiskRef raw = Locate(_drives, _rawDataBuffer);
        put_u8(cur, raw.drive == 0xFF ? 0 : 1);
        PutRef(cur, raw);
    }
    PutU32(cur, _readTrackNoiseSeed);
    PutU32(cur, static_cast<uint32_t>(_readTrackNoise.size()));

    // The queued steps, in order (std::queue has no iteration: a copy is drained)
    std::queue<FSMEvent> fifo = _operationFIFO;
    put_u8(cur, static_cast<uint8_t>(std::min(fifo.size(), kFifoSlots)));
    for (size_t i = 0; i < kFifoSlots && !fifo.empty(); i++, fifo.pop())
    {
        const FSMEvent& event = fifo.front();
        const FifoTag& tag = event.getTag();
        put_u8(cur, static_cast<uint8_t>(tag.kind));
        put_u8(cur, static_cast<uint8_t>(event.getState()));
        put_u8(cur, tag.drive);
        put_u8(cur, tag.track);
        put_u8(cur, tag.sector);
        put_u8(cur, tag.side);
        PutU32(cur, static_cast<uint32_t>(event.getDelay()));
    }
    dst[kTransferContextEscapeOffset] = _writeTrackEscapeNext ? 1 : 0;
}

void WD1793::LoadTransferContext(const uint8_t* src)
{
    const uint8_t* cur = src;
    _writeTrackEscapeNext = src[kTransferContextEscapeOffset] != 0;
    _rateRetryState = static_cast<WDSTATE>(get_u8(cur));
    _rateRetryDeadline = get_u64(cur);
    _multiSectorOverrun = get_u8(cur) != 0;
    _tstatesPerByte = GetU32(cur);
    _rotationalDelayTStates = GetU32(cur);
    _writeTrackLength = GetU32(cur);
    _writeTrackEncoding = static_cast<DiskImage::Encoding>(get_u8(cur));

    const uint8_t sectorDrive = get_u8(cur);
    const uint8_t sectorTrack = get_u8(cur);
    const uint16_t sectorIndex = get_u16(cur);
    _currentSector = nullptr;
    if (DiskImage::Track* track = sectorIndex != 0xFFFF ? TrackOf(_drives, sectorDrive, sectorTrack) : nullptr)
    {
        if (sectorIndex < track->sectors().size())
            _currentSector = &track->sectors()[sectorIndex];
    }
    const uint8_t readDrive = get_u8(cur);
    const uint8_t readTrack = get_u8(cur);
    _currentReadTrack = TrackOf(_drives, readDrive, readTrack);
    const uint8_t writeDrive = get_u8(cur);
    const uint8_t writeTrack = get_u8(cur);
    _writeTrackTarget = TrackOf(_drives, writeDrive, writeTrack);
    _sectorData = Resolve(_drives, GetRef(cur));
    _idamData = Resolve(_drives, GetRef(cur));

    const uint8_t rawKind = get_u8(cur);
    const DiskRef raw = GetRef(cur);
    const uint32_t noiseSeed = GetU32(cur);
    const uint32_t noiseLength = GetU32(cur);
    if (noiseLength)
        FillReadTrackNoise(noiseSeed, noiseLength);
    _rawDataBuffer = nullptr;
    if (rawKind == 1)
        _rawDataBuffer = Resolve(_drives, raw);
    else if (rawKind == 2 && raw.offset <= _readTrackNoise.size())
        _rawDataBuffer = _readTrackNoise.data() + raw.offset;

    std::queue<FSMEvent> empty;
    _operationFIFO.swap(empty);
    const uint8_t steps = std::min<uint8_t>(get_u8(cur), static_cast<uint8_t>(kFifoSlots));
    for (uint8_t i = 0; i < steps; i++)
    {
        FifoTag tag;
        tag.kind = static_cast<FifoKind>(get_u8(cur));
        const auto state = static_cast<WDSTATE>(get_u8(cur));
        tag.drive = get_u8(cur);
        tag.track = get_u8(cur);
        tag.sector = get_u8(cur);
        tag.side = get_u8(cur);
        (void)state;  // MakeFifoEvent gives every kind its state (and no delay): stored for readers of the blob
        (void)GetU32(cur);
        if (tag.kind == FifoKind::None)
            continue;  // an untagged step cannot be rebuilt
        _operationFIFO.push(MakeFifoEvent(tag));
    }
}

/// endregion </Transfer context (TTD)>

