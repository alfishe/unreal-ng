#include "wd1772.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "common/filehelper.h"
#include "common/stringhelper.h"
#include "debugger/targets/gscardtarget.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/memory/memory.h"
#include "emulator/notifications.h"
#include "flakysectoremulator.h"
#include "floppydriveslot.h"

/// region <Constructors / destructors>

WD1772::WD1772(EmulatorContext* context, const std::array<FDD*, 4>& drives, const char* historyId)
    : WdController(context, drives, historyId)
{
    _stateHandlers.resize(WDSTATE::WDSTATE_MAX);
    _stateHandlers[S_IDLE] = &WD1772::processIdle;
    _stateHandlers[S_WAIT] = &WD1772::processWait;
    _stateHandlers[S_FETCH_FIFO] = &WD1772::processFetchFIFO;
    _stateHandlers[S_STEP] = &WD1772::processStep;
    _stateHandlers[S_VERIFY] = &WD1772::processVerify;
    _stateHandlers[S_SEARCH_ID] = &WD1772::processSearchID;
    _stateHandlers[S_READ_SECTOR] = &WD1772::processReadSector;
    _stateHandlers[S_WRITE_SECTOR] = &WD1772::processWriteSector;
    _stateHandlers[S_READ_TRACK] = &WD1772::processReadTrack;
    _stateHandlers[S_WRITE_TRACK] = &WD1772::processWriteTrack;
    _stateHandlers[S_READ_BYTE] = &WD1772::processReadByte;
    _stateHandlers[S_WRITE_BYTE] = &WD1772::processWriteByte;
    _stateHandlers[S_READ_CRC] = &WD1772::processReadCRC;
    _stateHandlers[S_WAIT_INDEX] = &WD1772::processWaitIndex;
    _stateHandlers[S_END_COMMAND] = &WD1772::processEndCommand;
    _stateHandlers[S_STEP_START] = &WD1772::processStepStart;
    _stateHandlers[S_STEP_TRACK] = &WD1772::processStepTrack;
    _stateHandlers[S_STEP_TRACK0] = &WD1772::processStepTrack0;
    _stateHandlers[S_STEP_NEXT] = &WD1772::processStepNext;
    _stateHandlers[S_WRITE_PROTECTED] = &WD1772::processWriteProtected;
    _stateHandlers[S_SEARCH_FAILED] = &WD1772::processSearchFailed;
    reset();
}

/// The card owns the drives, they outlive this controller
WD1772::~WD1772()
{
    for (FDD* drive : _drives)
        if (drive)
            drive->setDiskChangedCallback(nullptr);
}

/// endregion </Constructors / destructors>

/// region <Methods>

void WD1772::reset()
{
    // Clear operations FIFO
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    // Clear FDC state machine
    _state = S_IDLE;
    _state2 = S_IDLE;

    // Clear the registers
    _commandRegister = 0x00;
    _statusRegister = 0x00;
    _trackRegister = 0;
    _sectorRegister = 1;  // As per datasheet. Sector is set to 1 after the RESTORE command
    _dataRegister = 0x00;

    // Clear the card's lines
    _singleDensity = false;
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

    // Clear Force Interrupt condition monitoring
    _interruptConditions = 0;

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

void WD1772::process()
{
    // Timing synchronization between host and FDC (specific for software emulation)
    processClockTimings();

    // Emulate disk rotation and index strobe changes
    processFDDIndexStrobe();

    // Maintain FDD motor state
    processFDDMotorState();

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

void WD1772::onDiskChanged(FDD* drive)
{
    // A disk was inserted or ejected. The caller releases the previous image
    // right after this, so every pointer into it goes now - wherever the
    // command in progress is. The command then ends on its next step the way
    // the chip ends one when the medium goes away: the read and write paths
    // find no buffer and finish with NOT READY.
    // The pointers belong to the drive the command started on, which need not be the selected one: a program may
    // select another drive in the middle of a command or after it (the sector in hand stays). A change there freed
    // their target as well (heap use after free under the format's writes: FDC fuzz test)
    if (drive != _selectedDrive && _commandDrive != nullptr && drive != _commandDrive)
        return;
    _currentSector = nullptr;
    _currentReadTrack = nullptr;
    _idamData = nullptr;
    _sectorData = nullptr;
    _rawDataBuffer = nullptr;
    _writeTrackTarget = nullptr;
}

/// Wake FDD from sleep mode (called on port access)
void WD1772::wakeUp()
{
    if (_sleeping)
    {
        setSleeping(false);
        updateTimeFromEmulatorState();
        _wakeTimestamp = _time;
        MLOGDEBUG("FDC waking up from sleep mode");
    }
}

/// Put FDD into sleep mode (called when idle for too long)
void WD1772::enterSleepMode()
{
    if (!_sleeping)
    {
        setSleeping(true);
        MLOGDEBUG("FDC entering sleep mode");
    }
}

void WD1772::setSleeping(bool sleeping)
{
    _sleeping = sleeping;
    // An edge card's controller (MGT +D) steps through the work gate only while awake: asleep, handleStep does
    // nothing, so its machine runs the plain step (EmulatorContext::RefreshCardFdcWork). Sleep changes are rare
    if (_context && _context->cardFdcCount != 0)
        _context->RefreshCardFdcWork();
}

/// WD1772 spin-up (data sheet, Type I / II / III flowcharts): a command that finds MO low raises it; with h = 0 it
/// then waits 6 index pulses before doing anything, with h = 1 it goes on at once (and status bit 5 stays clear).
/// The command handler has already scheduled its first FSM state: the wait is put in front of it
void WD1772::applySpinUp(uint8_t command, bool motorWasOn)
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
    const size_t spinUp = SPIN_UP_REVOLUTIONS * DISK_ROTATION_PERIOD_TSTATES;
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

/// The status register as a WD1772 shows it. The FSM keeps the bits as a WD1793 has them; here
/// bit 7 = motor on (MO), not NOT READY; Type I bit 5 = spin-up complete, not head loaded. A Type II / III command
/// the FSM ended as not ready (no disk) reads as record not found: the 1772 has no READY input
uint8_t WD1772::VisibleStatus(uint8_t status) const
{
    const bool notReady = (status & WDS_NOTRDY) != 0;
    status &= static_cast<uint8_t>(~WDS_NOTRDY);
    if (_selectedDrive && _selectedDrive->getMotor())
    {
        status |= WDS_MOTORON;
    }

    if (HasTypeOneStatus())
    {
        status &= static_cast<uint8_t>(~WDS_SPINUP);
        if (_time >= _spinUpDoneAt)
        {
            status |= WDS_SPINUP;
        }
    }
    else if (notReady && !(status & WDS_BUSY))
    {
        status |= WDS_NOTFOUND;
    }
    return status;
}

void WD1772::RestoreNoDriveSelected()
{
    if (_noDrive)
        _selectedDrive = _noDrive.get();
}

void WD1772::selectDriveLine(int drive)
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

void WD1772::setSide(bool side1)
{
    wakeUp();
    process();
    _sideUp = side1;
    notifyFdcStateChanged();
}

void WD1772::setDensityLine(bool singleDensity)
{
    if (singleDensity == _singleDensity)
        return;
    wakeUp();
    process();
    _singleDensity = singleDensity;
    notifyFdcStateChanged();
}

void WD1772::RestoreTaskRegisters(uint8_t track, uint8_t sector, uint8_t data, uint8_t status, bool stepIn)
{
    _trackRegister = track;
    _sectorRegister = sector;
    _dataRegister = data;
    _statusRegister = static_cast<uint8_t>(status & ~(WDS_BUSY | WDS_DRQ));
    _stepDirectionIn = stepIn;
}

/// Handle motor start/stop events as well as timeouts
void WD1772::processFDDMotorState()
{
    // Only process timeout if motor is actually running
    if (_motorTimeoutTStates <= 0)
    {
        return;  // Motor already stopped or timeout not set
    }

    // The 9 revolutions are counted from the end of the command, never under one
    if (_statusRegister & WDS_BUSY)
    {
        _motorTimeoutTStates = static_cast<int64_t>(MOTOR_OFF_REVOLUTIONS * DISK_ROTATION_PERIOD_TSTATES);
        return;
    }

    _motorTimeoutTStates -= _diffTime;

    if (_motorTimeoutTStates <= 1)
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

/// Emulate disk rotation and index strobe changes
void WD1772::processFDDIndexStrobe()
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
        _index = diskRotationPhaseCounter < INDEX_STROBE_DURATION_IN_TSTATES;

        // Detect rising edge of index pulse (transition from low to high)
        if (!_prevIndex && _index)
        {
            _indexPulseCounter++;

            MLOGDEBUG("Index pulse #%u detected at T-state: %llu. Motor timeout remaining: %d T-states (%.2f ms)",
                      _indexPulseCounter, _time, _motorTimeoutTStates, _motorTimeoutTStates * 1000.0 / Z80_FREQUENCY);

            // Force Interrupt I2 condition: generate interrupt on EACH index pulse
            // Per datasheet: "The interrupt is generated on every index pulse"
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
    // Use instance member to avoid race conditions across instances
    if (_time - _lastDebugLogTime > Z80_FREQUENCY)  // Log once per second
    {
        _lastDebugLogTime = _time;
        double milliseconds = (static_cast<double>(_time) * 1000.0) / Z80_FREQUENCY;
        MLOGDEBUG("Motor state: %s, Disk inserted: %s, Index pulses: %u, Time: %.2f ms (%llu T-states)",
                  motorOn ? "ON" : "OFF", diskInserted ? "YES" : "NO", _indexPulseCounter, milliseconds, _time);
    }
}

/// Ensure FDD motor is spinning and set default stop timeout
/// MO drops after 9 revolutions with no command (counted while idle, see processFDDMotorState())
void WD1772::prolongFDDMotorRotation()
{
    _motorTimeoutTStates = static_cast<int64_t>(MOTOR_OFF_REVOLUTIONS * DISK_ROTATION_PERIOD_TSTATES);

    // Start motor if not spinning yet
    if (!_selectedDrive->getMotor())
    {
        startFDDMotor();
    }
}

/// Activates FDD motor
void WD1772::startFDDMotor()
{
    _selectedDrive->setMotor(true);
    notifyFDDStateChanged();

    double milliseconds = ((double)_time * 1000.0) / Z80_FREQUENCY;
    MLOGINFO("FDD motor started: %.2f ms (T-states: %llu)", milliseconds, _time);
}

/// Stops FDD motor
void WD1772::stopFDDMotor()
{
    _selectedDrive->setMotor(false);
    _motorTimeoutTStates = 0;
    _spinUpDoneAt = SIZE_MAX;  // status bit 5: a new spin-up is needed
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
void WD1772::loadHead()
{
    if (isType1Command(_commandRegister))
    {
        _statusRegister |= WDS_HEADLOADED;
    }

    _headLoaded = true;

    MLOGINFO("> Head loaded");

    // Reset FDD motor stop timer
    prolongFDDMotorRotation();
}

/// Unload head
void WD1772::unloadHead()
{
    // Update status register only if Type1 command was executed
    if (isType1Command(_commandRegister))
    {
        _statusRegister &= ~WDS_HEADLOADED;
    }

    _headLoaded = false;

    MLOGINFO("< Head unloaded");
}

bool WD1772::HasTypeOneStatus() const
{
    if (_lastDecodedCmd == WD_CMD_FORCE_INTERRUPT)
        return (_lastCmdValue & FI_KEEPS_COMMAND_STATUS) == 0;
    return isType1Command(_commandRegister);
}

uint8_t WD1772::getStatusRegister()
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

bool WD1772::isReady()
{
    // FDC is ready when disk is inserted and motor is running
    bool diskInserted = _selectedDrive->isDiskInserted();
    bool result = diskInserted && _selectedDrive->getMotor();

    return result;
}

/// endregion </Helper methods>

/// region <Command handling>

/// Handles port #1F (CMD) port writes
/// @param value Command written
void WD1772::processWD93Command(uint8_t value)
{
    static constexpr CommandHandler const commandTable[] = {
        &WD1772::cmdRestore,   &WD1772::cmdSeek,       &WD1772::cmdStep,          &WD1772::cmdStepIn,
        &WD1772::cmdStepOut,   &WD1772::cmdReadSector, &WD1772::cmdWriteSector,   &WD1772::cmdReadAddress,
        &WD1772::cmdReadTrack, &WD1772::cmdWriteTrack, &WD1772::cmdForceInterrupt};

    // Decode command
    WD1772::WD_COMMANDS command = decodeWD93Command(value);
    uint8_t commandValue = getWD93CommandValue(command, value);

    if (command < sizeof(commandTable) / sizeof(commandTable[0]))
    {
        const CommandHandler& handler = commandTable[command];
        bool isBusy = _statusRegister & WDS_BUSY;

        // While the chip is busy only Force Interrupt acts as a command. The status format stays that of the running
        // command (a loader writing READ SECTOR during a SEEK must still see the SEEK's Type I status, as TR-DOS
        // #2F1B retries on it)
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

        NoteCommand(value);
        if (_context->machineEventWatch) [[unlikely]]
            GSReportHostEvent(_context, GSCardEvent::FdcCommand, value, _trackRegister << 8 | _sectorRegister);

        if (command == WD_CMD_FORCE_INTERRUPT)  // Force interrupt command executes in any state
        {
            // Call the corresponding command method
            (this->*handler)(commandValue);

            // It takes effect at once: its history entry ends here (the command it cut short stays not done)
            NoteCommandEnd(_time);
        }
        else
        {
            _statusRegister |= WDS_BUSY;
            _drq_out = false;
            _indexPulseCounter = 0;

            const bool motorWasOn = _selectedDrive && _selectedDrive->getMotor();

            // Call the corresponding command method
            (this->*handler)(commandValue);

            applySpinUp(value, motorWasOn);
        }
    }

    // Command start is a stable point — BUSY went active, publish it
    notifyFdcStateChanged();
}

/// region <Data rate>

size_t WD1772::SearchTimeoutTStates(WDSTATE search) const
{
    switch (search)
    {
        case WDSTATE::S_VERIFY:
            return DISK_ROTATION_PERIOD_TSTATES - _time % DISK_ROTATION_PERIOD_TSTATES +
                   (REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH - 1) * DISK_ROTATION_PERIOD_TSTATES;
        case WDSTATE::S_SEARCH_ID:
            return REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES;
        default:
            return REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH * DISK_ROTATION_PERIOD_TSTATES;
    }
}

uint32_t WD1772::NoiseSeed(size_t cylinder, uint8_t side)
{
    return 0x9E3779B9u ^ static_cast<uint32_t>(cylinder * 2 + side);
}

void WD1772::FillReadTrackNoise(uint32_t seed, size_t length)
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

void WD1772::ContinueAfterHeadSettle(WDSTATE nextState)
{
    // E: 15 ms of head settling
    if (_commandRegister & CMD_DELAY)
    {
        MLOGINFO("E-flag set: head settle delay %zu T-states", HEAD_SETTLE_TSTATES);
        transitionFSMWithDelay(nextState, HEAD_SETTLE_TSTATES);
    }
    else
    {
        transitionFSM(nextState);
    }
}

/// endregion </Data rate>

/// Restore (Seek track 0)
/// @param value
void WD1772::cmdRestore(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Restore: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // RESTORE is a SEEK to track 0: TR = FF and DR = 00 first
    _trackRegister = 0xFF;
    _dataRegister = 0x00;
    transitionFSMWithDelay(WDSTATE::S_STEP_START, 0);
}

/// This command assumes that Track Register contains the track number of the current position
/// of the Read-Write head and the Data Register contains the desired track number.
/// Controller will update the Track register and issue stepping pulses in the appropriate direction
/// until the contents of the Track register are equal to the contents of the Data Register.
/// A verification operation takes place if the V flag is on.
/// The h bit allows the head to be loaded at the start of the command.
/// An interrupt is generated at the completion of the command
/// @param value
void WD1772::cmdSeek(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Seek: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    message += StringHelper::Format(" From trk: %d, to trk: %d", _trackRegister, _dataRegister);
    MLOGINFO(message.c_str());

    startType1Command();

    // Already at the target: no step pulses, the head stays where it is. The track register is
    // the controller's belief, not the head position (TR-DOS relies on
    // this for 40-track disks in an 80-track drive: TR = n, head = 2n)
    transitionFSMWithDelay(WDSTATE::S_STEP_START, 0);
}

/// Performs single head step movement remaining previously set direction
/// @param value STEP command parameter bits
void WD1772::cmdStep(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    transitionFSMWithDelay(WDSTATE::S_STEP_TRACK, 0);
}

void WD1772::cmdStepIn(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step In: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // Yes, we move the head towards the central ring (increasing track number)
    _stepDirectionIn = true;

    transitionFSMWithDelay(WDSTATE::S_STEP_TRACK, 0);
}

void WD1772::cmdStepOut(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Step Out: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType1Command();

    // We move the head outwards, to track 0 (decreasing track number)
    _stepDirectionIn = false;

    transitionFSMWithDelay(WDSTATE::S_STEP_TRACK, 0);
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
/// @see datasheet section 5.2.2 for timing diagrams
///
/// Typical command values:
///   0x80 (10000000b) - Single sector read, side 0
///   0x84 (10000100b) - Single sector read with side compare
///   0xA0 (10100000b) - Multi-sector read, side 1
void WD1772::cmdReadSector(uint8_t value)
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
    // Per datasheet: "If a comparison is not made within 5 index pulses,
    // the interrupt line is made active and the Record-Not-Found status bit is set."
    //
    // Note: Current implementation uses immediate sector lookup (no rotational delay).
    // For full accuracy, we would need to simulate disk rotation and IDAM search timing.
    // The sector search itself is handled by the S_READ_SECTOR callback below.

    // Step 2: start sector reading (queue correspondent command to the FIFO)
    // Capture values to avoid dangling pointer issues when drive state changes
    _operationFIFO.push(MakeFifoEvent({FifoKind::ReadSector, DriveIndexOf(_selectedDrive), _trackRegister, _sectorRegister, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    _bytesToRead = static_cast<int32_t>(_sectorSize);  // none read yet (ForceInterruptWaits)

    // Start FSM playback using FIFO queue, after the head settle (30 ms @ 1 MHz, 15 ms @ 2 MHz) when E=1
    ContinueAfterHeadSettle(WDSTATE::S_FETCH_FIFO);
}

void WD1772::BeginSectorWrite()
{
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
}

void WD1772::cmdWriteSector(uint8_t value)
{
    std::string message =
        StringHelper::Format("Command Write Sector: %d | %s", value, StringHelper::FormatBinary(value).c_str());
    MLOGINFO(message.c_str());

    startType2Command();
    if (!isReady())
    {
        return;
    }

    // Per datasheet: Check write protect before writing
    // If write protected, terminate immediately with WP status
    if (_selectedDrive->isWriteProtect())
    {
        MLOGINFO("Write Sector: Write protect detected - command terminated");
        ContinueAfterHeadSettle(WDSTATE::S_WRITE_PROTECTED);
        return;
    }

    BeginSectorWrite();

    // Decode command bits:
    // Bit 0 (a0): 0 = Normal Data Mark (FB), 1 = Deleted Data Mark (F8)
    // Bit 4 (m):  0 = Single sector, 1 = Multiple sectors
    bool useDeletedDataMark = (value & CMD_WRITE_DEL) != 0;
    bool multiSector = (value & CMD_MULTIPLE) != 0;

    // Store the data mark type for use when sector writing completes
    _useDeletedDataMark = useDeletedDataMark;
    _bytesToWrite = static_cast<int32_t>(_sectorSize);  // none written yet (ForceInterruptWaits)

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
void WD1772::cmdReadAddress(uint8_t value)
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

void WD1772::cmdReadTrack(uint8_t value)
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

    // Per datasheet: Wait for index pulse before starting to read
    // Store the target state in _state2 for processWaitIndex to use
    _state2 = S_READ_TRACK;

    // Transition to wait for index pulse (after the head settle when E=1)
    ContinueAfterHeadSettle(WDSTATE::S_WAIT_INDEX);
}

void WD1772::BeginTrackWrite()
{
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

    // Capture values into the lambda to avoid dangling pointer issues
    _operationFIFO.push(MakeFifoEvent({FifoKind::WriteTrack, DriveIndexOf(_selectedDrive), 0, 0, static_cast<uint8_t>(_sideUp ? 1 : 0)}));

    // DRQ, the deadline of the first byte, then the index pulse (after the head settle when E=1)
    // (its microprogram is not known: DRQ at once, the index pulse is the deadline, data sheet)
    _drq_served = false;
    raiseDrq();
    ContinueAfterHeadSettle(WDSTATE::S_WAIT_INDEX);
}

void WD1772::cmdWriteTrack(uint8_t value)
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
        MLOGINFO("Write Track: Disk is write protected");
        ContinueAfterHeadSettle(WDSTATE::S_WRITE_PROTECTED);
        return;
    }

    BeginTrackWrite();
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
void WD1772::cmdForceInterrupt(uint8_t value)
{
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

    // Extract only the interrupt condition bits (I2, I3): there is no READY input, so no I0 / I1
    value &= 0b0000'1100;

    // I3 acts at once, I2 is watched
    _interruptConditions = value & WD_FORCE_INTERRUPT_INDEX_PULSE;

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
        MLOGINFO("  Beta128: %s\n");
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

void WD1772::startType1Command()
{
    MLOGINFO("==>> Start Type 1 command (%s)", getWD_COMMANDName(_lastDecodedCmd));

    _statusRegister |= WDS_BUSY;                     // Set BUSY flag
    _statusRegister &= ~(WDS_SEEKERR | WDS_CRCERR);  // Clear positioning and CRC errors

    // Clear Data Request before starting command processing (INTRQ went with the write of the command register)
    clearDrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;

    // Ensure the motor is spinning
    prolongFDDMotorRotation();

    // Decode stepping motor rate from bits [0..1] (r0r1)
    _steppingMotorRate = STEP_TIMINGS_MS[_commandRegister & 3];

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
// a Type I command (Restore/Seek) already at the target track (see type1CommandVerify), or a
// Type II command finding the drive not ready (see startType2Command()).
constexpr size_t NOT_READY_BUSY_HOLD_TSTATES = 64;
}

void WD1772::startType2Command()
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

    // Clear Data Request before starting command processing (INTRQ went with the write of the command register)
    clearDrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;

    if (!isReady())
    {
        // Drive not ready: the command is not executed and ends with NOT READY + INTRQ. The chip still raises
        // BUSY first and drops it a short time later, so software polling for BUSY after issuing the command
        // (Profi BIOS: OUT #1F,#86 then wait for BUSY=1) sees it. Ending inside the register write hid BUSY
        // entirely and the BIOS hung at "Please wait ...". Hold BUSY for ~18 us (64 T-states: more than the BIOS's first poll, ~30 T after the OUT).
        transitionFSMWithDelay(WD1772::S_END_COMMAND, NOT_READY_BUSY_HOLD_TSTATES);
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

void WD1772::startType3Command()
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

    // Clear Data Request before starting command processing (INTRQ went with the write of the command register)
    clearDrq();
    clearAllErrors();

    // Clear any Force Interrupt conditions - they are canceled by new commands
    _interruptConditions = 0;

    if (!isReady())
    {
        // The drive is not ready: the end, after the same short BUSY as a Type II command
        transitionFSMWithDelay(WD1772::S_END_COMMAND, NOT_READY_BUSY_HOLD_TSTATES);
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

/// Each command finishes with resetting BUSY flag
void WD1772::endCommand()
{
    _statusRegister &= ~WDS_BUSY;  // Reset BUSY flag
    raiseIntrq();                  // INTRQ must be set at a completion of any command

    NoteCommandEnd(_time);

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
             StringHelper::FormatBinary(_statusRegister).c_str());
}

/// Helper for Type1 command states to execute VERIFY using unified approach
void WD1772::type1CommandVerify()
{
    if (_verifySeek)
    {
        // Yes, verification is required

        // Activate head load
        loadHead();

        // Transition to FSM S_VERIFY state after the delay
        transitionFSMWithDelay(WDSTATE::S_VERIFY, HEAD_SETTLE_TSTATES);
    }
    else
    {
        // No, verification is not required, command execution finished.
        // Still hold BUSY visible for a minimum number of T-states: cmdRestore()/cmdSeek() can reach
        // here synchronously (already at track 0 / already at target track, zero step delay elapsed),
        // and ending the command with zero delay would clear BUSY before software polling for BUSY=1
        // right after issuing the command (e.g. Profi service ROM) ever observes it, hanging forever.
        transitionFSMWithDelay(WD1772::S_END_COMMAND, NOT_READY_BUSY_HOLD_TSTATES);
    }
}

/// endregion </Command handling>

/// region <State machine handlers>

/// @brief Processes idle state of the state machine
/// @details Clears the busy flag in the status register when the controller
///          is in idle state and not executing any commands
void WD1772::processIdle()
{
    _statusRegister &= ~WDS_BUSY;  // Remove busy flag
}

/// @brief Processes wait state of the state machine
/// @details Handles timing delays in the controller state machine by decreasing the
///          delay counter and transitioning to the next state when the delay has elapsed.
///          This emulates the real hardware timing requirements for operations like
///          head stepping and motor spin-up.
void WD1772::processWait()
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
WD1772::FSMEvent WD1772::MakeFifoEvent(const FifoTag& tag)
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
        // The pointers this step takes point into the disk of the drive it names, which may not be the one selected now nor
        // the one a newer command byte named: a change of that disk has to clear them
        this->_commandDrive = selectedDrive;
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
        if (!track)
        {
            this->_rawDataBuffer = nullptr;
            return;
        }

        // Match the ID field as the chip does: C == track register, R == sector register, H when side compare is on
        DiskImage::Sector* sector = this->locateSectorForType2(track, trackReg, sectorReg);
        if (!sector)
        {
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
        // The pointers this step takes point into the disk of the drive it names, which may not be the one selected now nor
        // the one a newer command byte named: a change of that disk has to clear them
        this->_commandDrive = selectedDrive;
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
        if (!track)
        {
            this->_rawDataBuffer = nullptr;
            return;
        }

        DiskImage::Sector* sector = this->locateSectorForType2(track, trackReg, sectorReg);
        if (!sector)
        {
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
        // The pointers this step takes point into the disk of the drive it names, which may not be the one selected now nor
        // the one a newer command byte named: a change of that disk has to clear them
        this->_commandDrive = selectedDrive;
        DiskImage::Track* track = selectedDrive->trackUnderHead(sideUp);
                           if (!track)
                           {
                               this->_rawDataBuffer = nullptr;
                               return;
                           }

                           if (!DataRateMatches(*track) || track->encoding() != controllerEncoding())
                           {
                               // Separator at the other rate or density: it never locks, so one revolution of bytes
                               // assembled at its own rate comes out as noise, with no address mark in it
                               const size_t cylinder = selectedDrive->getTrack();
                               FillReadTrackNoise(NoiseSeed(cylinder, sideUp ? 1 : 0),
                                                  DiskImage::RawTrack::NominalTrackSize(controllerEncoding(), DATA_RATE));
                               _bytesToRead = static_cast<int32_t>(_readTrackNoise.size());
                               _rawDataBuffer = _readTrackNoise.data();
                               _tstatesPerByte = DISK_ROTATION_PERIOD_TSTATES / _readTrackNoise.size();
                               return;
                           }

                           _tstatesPerByte = byteCellTStates(*track);
                           _bytesToRead = static_cast<int32_t>(track->rawSize());
                           _rawDataBuffer = track->rawData();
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
                            // The pointers this step takes point into the disk of the drive it names, which may not be the one selected now nor
                            // the one a newer command byte named: a change of that disk has to clear them
                            this->_commandDrive = selectedDrive;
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
                            const FdcDataRate writeRate = DATA_RATE;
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
                            _crcAccumulator = 0xCDB4;  // CRC preset value (after 3x A1 sync bytes)
                            // An F7 before the first F5 / FM mark covers the stream from the index: never the
                            // previous command's start, which may lie past the end of this (shorter) track
                            _crcStartPosition = 0;
                            _writeTrackTarget = track;  // Store track for reindexing on completion
                        }, 0, tag);
        case FifoKind::NextReadSector:
            return FSMEvent(WDSTATE::S_READ_SECTOR, [this]() {
            // Increase sector number for reading
            this->_sectorRegister++;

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
            else
            {
                // The search goes on for the missing number, as for the first sector
                this->_rawDataBuffer = nullptr;
            }
        }, 0, tag);
        case FifoKind::NextWriteSector:
            return FSMEvent(WDSTATE::S_WRITE_SECTOR, [this]() {
            // Increase sector number for writing
            this->_sectorRegister++;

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
            else
            {
                // The search goes on for the missing number, as for the first sector
                this->_rawDataBuffer = nullptr;
            }
        }, 0, tag);
        case FifoKind::None:
            break;
    }
    return FSMEvent(WDSTATE::S_END_COMMAND, []() {}, 0, tag);
}

/// endregion </Command FIFO events>

/// Fetch next state from FIFO
void WD1772::processFetchFIFO()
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
        transitionFSM(WD1772::S_END_COMMAND);
    }
}

void WD1772::processStepStart()
{
    if (_trackRegister == _dataRegister)
    {
        notifyFDDStateChanged();
        type1CommandVerify();
        return;
    }
    _stepDirectionIn = _dataRegister > _trackRegister;
    transitionFSMWithDelay(WDSTATE::S_STEP_TRACK, 0);
}

void WD1772::processStepTrack()
{
    if (_lastDecodedCmd == WD_CMD_SEEK || _lastDecodedCmd == WD_CMD_RESTORE || (_lastCmdValue & CMD_STEP_UPDATE))
        _trackRegister = static_cast<uint8_t>(_trackRegister + (_stepDirectionIn ? 1 : -1));

    if (!_stepDirectionIn && _selectedDrive->isTrack00())
    {
        // At track 0 stepping out: no pulse, no wait. The track register is cleared (046-047), then the V test (075)
        transitionFSMWithDelay(WDSTATE::S_STEP_TRACK0, 0);
        return;
    }

    _steppingMotorRate = STEP_TIMINGS_MS[_commandRegister & 3];
    transitionFSMWithDelay(WDSTATE::S_STEP, _steppingMotorRate * TSTATES_PER_MS);
}

void WD1772::processStepTrack0()
{
    _trackRegister = 0;
    notifyFDDStateChanged();
    type1CommandVerify();
}

void WD1772::processStep()
{
    _stepCounter++;
    _selectedDrive->setTrack(static_cast<uint8_t>(_selectedDrive->getTrack() + (_stepDirectionIn ? 1 : -1)));
    notifyFDDStateChanged();
    if (_context->machineEventWatch) [[unlikely]]
        GSReportHostEvent(_context, GSCardEvent::FdcStep, _stepDirectionIn ? 1 : 0,
                          (_drive & 0x03) << 8 | static_cast<uint8_t>(_selectedDrive->getTrack()));

    MLOGINFO("STEP track: %d, direction: %s", _trackRegister, _stepDirectionIn ? "In" : "Out");
    transitionFSMWithDelay(WDSTATE::S_STEP_NEXT, 0);
}

void WD1772::processStepNext()
{
    if (_lastDecodedCmd == WD_CMD_SEEK || _lastDecodedCmd == WD_CMD_RESTORE)
        transitionFSMWithDelay(WDSTATE::S_STEP_START, 0);
    else
        type1CommandVerify();
}

void WD1772::processVerify()
{
    // If h=0 but V=1 (head not requested to load, but verification requests)
    if (!_headLoaded && _verifySeek)
    {
        // Head must be loaded to read ID Address Mark
        _statusRegister |= WDS_HEADLOADED;
        _headLoaded = true;
    }

    // Datasheet Type I flowchart (after the settle): until the search gives up, read each ID field that
    // passes under the head. Its track address must equal the Track Register (the side is not compared). A match
    // with a CRC error sets CRC ERROR and the search goes on; a match with a good CRC resets CRC ERROR and ends
    // the command. No match by the 5th index pulse: Seek Error.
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
        const size_t delay = (matchBytes + 7) * byteCellTStates(*track);
        MLOGDEBUG("Verify: ID C=%u found after %zu byte cells", _trackRegister, matchBytes);
        transitionFSMWithDelay(WD1772::S_END_COMMAND, delay);
        return;
    }

    // No acceptable ID: the chip keeps looking until the search gives up
    MLOGDEBUG("Verify: no ID field with C=%u%s - Seek Error", _trackRegister, crcErrorSeen ? " (CRC error)" : "");
    if (crcErrorSeen)
    {
        _crc_error = true;
        _statusRegister |= WDS_CRCERR;
    }
    transitionFSMWithDelay(WDSTATE::S_SEARCH_FAILED,
                           SearchTimeoutTStates(WDSTATE::S_VERIFY));
}

/// Locate the sector addressed by a Type II command on the given track (see header)
DiskImage::Sector* WD1772::locateSectorForType2(DiskImage::Track* track, uint8_t cylinder, uint8_t sectorNo)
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
        MLOGDEBUG("Type II: data rate mismatch - no ID field recognised");
        return nullptr;
    }

    // The side is not compared: bit 3 is h (spin-up), bit 1 is P (write precompensation)
    constexpr int side = -1;

    // Flaky/"floating" sector emulation lives in its own module and only engages when the track actually
    // carries weak-bit marks (FDI never does; SCP/HFE/DSK/UDI captures of protected media can).
    if (track->hasWeakBits())
    {
        DiskImage::Sector* weak =
            FlakySectorEmulator::findSector(*track, cylinder, side, sectorNo, headByteOffset(*track), _indexPulseCounter);
        if (weak && !weak->idCrcValid)
        {
            _statusRegister |= WDS_CRCERR;
            return nullptr;
        }
        return weak && weak->hasData ? weak : nullptr;
    }

    // The ID fields as they pass under the head: a matching one with a bad CRC sets CRC ERROR and the search goes
    // on, so it does past an ID without a data field (READ SECTOR); a good one clears CRC ERROR (FD1793 die model)
    auto& sectors = track->sectors();
    const size_t head = headByteOffset(*track);
    size_t start = 0;
    while (start < sectors.size() && sectors[start].idamOffset < head)
        start++;
    bool crcError = false;
    DiskImage::Sector* sector = nullptr;
    for (size_t n = 0; n < sectors.size(); n++)
    {
        DiskImage::Sector& candidate = sectors[(start + n) % sectors.size()];
        if (candidate.cylinder() != cylinder || candidate.number() != sectorNo)
            continue;
        crcError = !candidate.idCrcValid;
        if (crcError || !candidate.hasData)
            continue;
        sector = &candidate;
        break;
    }
    if (crcError)
        _statusRegister |= WDS_CRCERR;
    else
        _statusRegister &= static_cast<uint8_t>(~WDS_CRCERR);

    return sector;
}

/// Attempt to find the next ID Address Mark on the current track (READ ADDRESS, Type III).
/// Per datasheet the next ID field physically passing under the head is returned, so the search
/// starts at the current rotational position and the byte cells up to that ID field are charged as delay.
void WD1772::processSearchID()
{
    DiskImage* diskImage = _selectedDrive ? _selectedDrive->getDiskImage() : nullptr;

    // Use the current FDD track, not the track register!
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
        // No ID address mark on this track (unformatted)
        _currentSector = nullptr;
        _idamData = nullptr;
        _sectorData = nullptr;
        _rawDataBuffer = nullptr;

        transitionFSMWithDelay(WDSTATE::S_SEARCH_FAILED,
                               SearchTimeoutTStates(WDSTATE::S_SEARCH_ID));
    }
}

// Handles read sector operation
void WD1772::processReadSector()
{
    // Check if sector data was found (null if sector doesn't exist on track)
    if (!_rawDataBuffer)
    {
        _rotationalDelayTStates = 0;
        transitionFSMWithDelay(WDSTATE::S_SEARCH_FAILED, SearchTimeoutTStates(WDSTATE::S_READ_SECTOR));
        return;
    }

    _bytesToRead = _sectorSize;

    // If multiple sectors requested - register a follow-up operation in FIFO.
    // The chip reads on until a sector is not found: Record Not Found, SR = the missing number (FD1793 die model)
    if (_commandRegister & CMD_MULTIPLE)
    {
        // Register one more READ_SECTOR operation. Lambda will be executed just before FSM state switch.
        _operationFIFO.push(MakeFifoEvent({FifoKind::NextReadSector}));
    }

    // Start reading sector bytes once the data field passes under the head (rotational latency),
    // then one byte cell before the first DRQ
    const size_t startDelay = _rotationalDelayTStates + _tstatesPerByte;
    _rotationalDelayTStates = 0;
    transitionFSMWithDelay(WD1772::S_READ_BYTE, startDelay);
}

/// Handles read single byte for sector or track operations
/// _rawDataBuffer and _bytesToRead values must be set before reading the first byte
void WD1772::processReadByte()
{
    // Per datasheet: "If the Computer has not read the previous contents of the DR
    // before a new character is transferred, that character is lost and the Lost Data
    // Status bit is set. This sequence continues until the complete data field has been
    // inputted to the computer."
    //
    // Note: Lost Data does NOT terminate the command - FDC continues reading.
    // CPU can "recover" by reading later bytes. Only bytes overwritten before being read are lost.
    // _drq_served is initialized to true at command start, so first byte is never flagged as lost.
    if (!_drq_served)
    {
        // Previous byte was not fetched by CPU - it's now overwritten (lost)
        _statusRegister |= WDS_LOSTDATA;
        MLOGWARNING("Lost Data: CPU did not read previous byte before next transfer");
    }

    if (_lastDecodedCmd == WD_CMD_READ_SECTOR && _currentSector && _currentSector->hasData &&
        _rawDataBuffer == _currentSector->data && (_currentSector->dataAddressMark() & 0xFE) == 0xF8)
    {
        // Status bit 5, the record type, with the mark, before the data: F8 and F9 are deleted data marks, FA and FB
        // normal ones (the chip tells them by bit 1). Set only: the command start clears it, so in a multi-sector
        // read one deleted sector keeps it set to the end of the command (FD1793 die model, words 214-216)
        _statusRegister |= WDS_RECORDTYPE;
        MLOGINFO("Read sector %d: Deleted Data Mark detected", _sectorRegister);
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

void WD1772::processWriteSector()
{
    // No such sector: Record Not Found once the search gives up
    if (!_rawDataBuffer)
    {
        _rotationalDelayTStates = 0;
        transitionFSMWithDelay(WDSTATE::S_SEARCH_FAILED, SearchTimeoutTStates(WDSTATE::S_WRITE_SECTOR));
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

    transitionFSMWithDelay(WD1772::S_WRITE_BYTE, _tstatesPerByte);
}

void WD1772::processWriteByte()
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
            transitionFSM(WDSTATE::S_END_COMMAND);  // the first byte: nothing is written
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
            transitionFSMWithDelay(WD1772::S_WRITE_BYTE, _tstatesPerByte);
        }
        else
        {
            // No more bytes to write
            // Clear DRQ since DR is no longer empty
            _statusRegister &= ~WDS_DRQ;
            clearDrq();

            // Status bit 5 of a write is Write Fault (/WF low while writing), not the mark written: a deleted data
            // mark (a0 = 1) leaves it clear, as the record type is reported by READ SECTOR only (FD1793 die model)

            // The controller writes the data address mark before the data and two CRC bytes after it
            if (_currentSector && _currentSector->hasData)
            {
                _currentSector->setDataAddressMark(_useDeletedDataMark ? 0xF8 : 0xFB);
                _currentSector->recalculateDataCRC();
                _currentSector->dirty = true;
            }

            // Fetch the next command from fifo (or end if no more commands left)
            transitionFSMWithDelay(WDSTATE::S_FETCH_FIFO, 0);
        }
    }
    else
    {
        // For some reason data not available - treat it as NOT READY and abort
        _statusRegister |= WDS_NOTRDY;
        transitionFSM(WDSTATE::S_END_COMMAND);
    }
}

void WD1772::processReadTrack()
{
    // _bytesToRead / _rawDataBuffer were set up by the FIFO callback for the actual track length
    if (_bytesToRead <= 0)
    {
        _bytesToRead = DiskImage::RawTrack::RAW_TRACK_SIZE;
    }

    transitionFSM(WD1772::S_READ_BYTE);
}

/// @brief Process Write Track (Format) command - writes raw track data from index to index
/// Per datasheet: Special control bytes are handled:
/// - F5 (MFM): Write A1 with missing clock, preset CRC
/// - F6 (MFM): Write C2 with missing clock
/// - F7: Write 2 CRC bytes (calculated)
/// - F8-FB: Write Data Address Mark (F8=deleted, FB=normal)
/// - FC: Write Index Address Mark
/// - FE: Write ID Address Mark, preset CRC
/// All other values are written literally
void WD1772::processWriteTrack()
{
    /// ═══════════════════════════════════════════════════════════════════════════════
    /// DRQ TIMING FOR WRITE TRACK COMMAND
    /// ═══════════════════════════════════════════════════════════════════════════════
    ///
    /// The WRITE TRACK command uses DRQ (Data Request) to synchronize data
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

    // A byte that is not there in time: Lost Data, zeros are written and the command goes on
    bool lostByte = false;
    if (_drq_out && !_drq_served)
    {
        _statusRegister |= WDS_LOSTDATA;
        raiseLostData();

        if (_rawDataBufferIndex == 0)
        {
            _writeTrackTarget = nullptr;  // nothing was written
            transitionFSM(S_END_COMMAND);
            return;
        }

        MLOGWARNING("Write Track: Lost Data - DRQ not serviced at byte %zu, zero byte written", _rawDataBufferIndex);
        lostByte = true;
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
                transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, WriteTrackDelay());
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
        transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, WriteTrackDelay());
        return;
    }

    // Request next byte from CPU with proper timing
    // Reset _drq_served BEFORE raising DRQ so we can detect if CPU responds
    _drq_served = false;
    raiseDrq();

    // Give CPU one byte interval to respond before checking for Lost Data
    // 112 T-states at 3.5MHz (32µs at 250kbps MFM), 224 T-states for FM
    transitionFSMWithDelay(WDSTATE::S_WRITE_TRACK, WriteTrackDelay());
}

void WD1772::processReadCRC()
{
    MLOGDEBUG("processReadCRC");

    // Per datasheet:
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
    if (sector && sector->hasData)
    {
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

    // CRC OK - continue with multi-sector or end command. A deleted data mark does not end a multi-sector read: the
    // chip reads on (FD1793 die model, microcode words 215-229)
    if (!_operationFIFO.empty())
    {
        // More sectors to read (multi-sector mode), once the sector register is incremented
        transitionFSMWithDelay(WDSTATE::S_FETCH_FIFO, 0);
    }
    else
    {
        // All sectors done
        transitionFSM(WDSTATE::S_END_COMMAND);
    }
}

/// @brief Wait for index pulse (rising edge) before starting track read/write
/// Per datasheet: Read Track and Write Track wait for index pulse before starting
void WD1772::processWaitIndex()
{
    // The command starts at the next index pulse whatever ran before it
    const size_t untilIndex = DISK_ROTATION_PERIOD_TSTATES - _time % DISK_ROTATION_PERIOD_TSTATES;
    MLOGDEBUG("S_WAIT_INDEX: Waiting %zu T-states (%.2f ms) for next index pulse", untilIndex,
              untilIndex * 1000.0 / Z80_FREQUENCY);
    transitionFSMWithDelay(WDSTATE::S_FETCH_FIFO, untilIndex);
}

size_t WD1772::WriteTrackDelay() const
{
    // The byte _rawDataBufferIndex starts at its angle, the end of the track is the index pulse: from the angle, so
    // the lateness of the process() calls does not add up
    const size_t phase = _time % DISK_ROTATION_PERIOD_TSTATES;
    if (_rawDataBufferIndex >= _writeTrackLength)
        return UntilRevolutionEnd();
    const size_t at = static_cast<size_t>(static_cast<uint64_t>(_rawDataBufferIndex) * DISK_ROTATION_PERIOD_TSTATES / _writeTrackLength);
    // The next byte is never far: a longer way means that the index has just passed
    return at > phase && at - phase < DISK_ROTATION_PERIOD_TSTATES / 2 ? at - phase : 1;
}

void WD1772::processWriteProtected()
{
    _statusRegister |= WDS_WRITEPROTECTED;
    processEndCommand();
}

void WD1772::processSearchFailed()
{
    if (isType1Command(_commandRegister))
    {
        _seek_error = true;
        _statusRegister |= WDS_SEEKERR;
    }
    else
    {
        raiseRecordNotFound();
        _statusRegister |= WDS_NOTFOUND;
    }
    processEndCommand();
}

void WD1772::processEndCommand()
{
    _writeTrackEscapeNext = false;
    endCommand();
    _currentReadTrack = nullptr; // no read in progress: never a stale track for the next command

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
void WD1772::handleStepAwake()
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

void WD1772::handleFrameEnd()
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

uint8_t WD1772::ReadRegister(uint8_t reg)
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
            result = VisibleStatus(getStatusRegister());
            MLOGDEBUG("Status register 0x%02X, pc: 0x%04X bank: %s", result, pc, memBankName().c_str());

            // Reset INTRQ (Interrupt request) flag - status register is read. Not after a Force Interrupt with I3: the
            // chip sets INTRQ again every F1 period, so only the next command write clears it (FD1793 die model)
            if (_lastDecodedCmd != WD_CMD_FORCE_INTERRUPT || !(_lastCmdValue & WD_FORCE_INTERRUPT_IMMEDIATE))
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


            // Reset DRQ (Data Request) flag
            clearDrq();

            MLOGDEBUG("In #7F (Get Data Register) - 0x%02X, pc: 0x%04X bank: %s", result, pc, memBankName().c_str());
            break;
        default:
            break;
    }

    return result;
}

uint8_t WD1772::PeekRegister(uint8_t reg) const
{
    switch (reg & 0b0000'0011)
    {
        case REG_COMMAND_STATUS:
            return VisibleStatus(_statusRegister);
        case REG_TRACK:
            return _trackRegister;
        case REG_SECTOR:
            return _sectorRegister;
        default:
            return _dataRegister;
    }
}

void WD1772::WriteRegister(uint8_t reg, uint8_t value)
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
            MLOGINFO("Command 0x%02X (%s)", value, getWD_COMMANDName(decodeWD93Command(value)));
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

/// endregion </PortDevice interface methods>

/// region <TTDSerializable (P1.5 — parent TDD §6.4, §4 row 4)>
//
// Cursor-packed layout:
//   Controller proper (146 bytes) + 4×FDD (4 × 27 bytes) = 254 bytes total.
//
// Controller layout:
//    0   1   _commandRegister
//    1   1   _trackRegister
//    2   1   _sectorRegister
//    3   1   _dataRegister
//    4   1   _statusRegister
//    5   1   _singleDensity (bit 6)
//    6   1   INTRQ (bit 7), DRQ (bit 6)
//    7   1   _headLoaded, again at 58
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
//  132   1   reserved (0)
//  133   1   _sleeping
//  134   8   _wakeTimestamp (uint64)
//  142   1   _operationFIFO.size() at save (diagnostic; cleared on load)
//  143   3   reserved (0, 1, 0)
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
static_assert(kFdcSubsystemStateSize == WD1772::kTtdStateSize, "WD1772::kTtdStateSize drift");
static_assert(kControllerStateSize == 146, "FDC controller state size drift");

size_t WD1772::TTDStateSize() const
{
    return kFdcSubsystemStateSize;
}

void WD1772::TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base)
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
        {"density_line", 5, 1, 0},
        {"signals", 6, 1, 0},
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
        {"reserved", 132, 1, 0},
        {"sleeping", 133, 1, 0},
        {"wake_time", 134, 8, 0},
        {"fifo_depth", 142, 1, 0},
        {"reserved2", 143, 3, 0},
    };
    for (const Field& f : kFields)
        AddStateField(out, prefix, base, f.name, f.offset, f.size, f.flags);
    static const char* const kDrives[4] = {"fdd[0].", "fdd[1].", "fdd[2].", "fdd[3]."};
    for (uint32_t i = 0; i < 4; ++i)
        FDD::TTDFields(out, prefix + kDrives[i], base + static_cast<uint32_t>(kControllerStateSize) + i * 27u);
}

void WD1772::TTDSaveState(uint8_t* dst) const
{
    uint8_t* cur = dst;

    // Host-accessible registers
    put_u8 (cur, _commandRegister);
    put_u8 (cur, _trackRegister);
    put_u8 (cur, _sectorRegister);
    put_u8 (cur, _dataRegister);
    put_u8 (cur, _statusRegister);

    // The density line, the two signals and the head load where a Beta 128 has them in its registers
    put_u8 (cur, _singleDensity ? DENSITY_LINE : 0);
    put_u8 (cur, static_cast<uint8_t>((_intrq_out ? INTRQ : 0) | (_drq_out ? DRQ : 0)));
    put_u8 (cur, _headLoaded ? 1 : 0);

    // Drive selection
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
    put_u8 (cur, 0);  // was the READY input: there is none

    // Sleep-mode state
    put_u8 (cur, _sleeping            ? 1 : 0);
    put_u64(cur, _wakeTimestamp);

    // FIFO depth at save time (diagnostic; not restorable)
    uint8_t fifoDepth = static_cast<uint8_t>(
        std::min<size_t>(_operationFIFO.size(), 255u));
    put_u8 (cur, fifoDepth);

    put_u8 (cur, 0);  // was the clock policy, the clock and the data rate: fixed here
    put_u8 (cur, 1);
    put_u8 (cur, 0);

    // --- 4 FDDs ---
    // The FDDs live in coreState.diskDrives[]. If a slot is null (shouldn't
    // happen after the constructor, but defensive), write zeros of the right size.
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

void WD1772::TTDLoadState(const uint8_t* src)
{
    const uint8_t* cur = src;

    // Host-accessible registers
    _commandRegister = get_u8(cur);
    _trackRegister   = get_u8(cur);
    _sectorRegister  = get_u8(cur);
    _dataRegister    = get_u8(cur);
    _statusRegister  = get_u8(cur);

    _singleDensity = (get_u8(cur) & DENSITY_LINE) != 0;
    cur += 2;  // the signals and the head load come again below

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
    cur++;

    // Sleep mode
    setSleeping(get_u8(cur) != 0);
    _wakeTimestamp = get_u64(cur);

    // FIFO: clear on load (closures not restorable — see header doc).
    (void)get_u8(cur);  // fifoDepth diagnostic — discard
    std::queue<FSMEvent> emptyQueue;
    _operationFIFO.swap(emptyQueue);

    cur += 3;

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
//    0  10  reserved (0)                               10   4  byte cell (T-states)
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
void WD1772::SaveTransferContext(uint8_t* dst) const
{
    std::memset(dst, 0, kTransferContextSize);
    uint8_t* cur = dst;
    cur += 10;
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

void WD1772::LoadTransferContext(const uint8_t* src)
{
    const uint8_t* cur = src;
    _writeTrackEscapeNext = src[kTransferContextEscapeOffset] != 0;
    cur += 10;
    _tstatesPerByte = GetU32(cur);
    _rotationalDelayTStates = GetU32(cur);
    _writeTrackLength = GetU32(cur);
    _writeTrackEncoding = static_cast<DiskImage::Encoding>(get_u8(cur));

    // The pointers below may point into the disks of several drives: not known which, so any disk change clears them
    _commandDrive = nullptr;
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
