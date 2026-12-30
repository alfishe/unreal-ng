#pragma once

/// @file wd1772.h
/// @brief The WD1772-00 of the MGT +D and the DISCiPLE as a state machine: motor on output with a spin-up, no READY, no side
/// compare, 250 kbit/s only. Its microprogram is not known, so the times come from the data sheet
/// (docs/WD1793/datasheeets/WD177X-00). The Beta 128's WD1793 is another class (wd1793.h).

#include <cstdlib>
#include <functional>
#include <queue>
#include <vector>

#include "common/stringhelper.h"
#include "emulator/io/fdc/diskimage.h"
#include "wdcontroller.h"

class WD1772 : public WdController
{
    /// region <Types>
public:
    enum WDSTATE : uint8_t
    {
        S_IDLE = 0,
        S_WAIT,        // Dedicated state to handle timing delays
        S_FETCH_FIFO,  // Fetch the next state from _operationFIFO queue

        S_STEP,
        S_VERIFY,

        S_SEARCH_ID,     // Corresponds to Seek command
        S_READ_SECTOR,   // Corresponds to Read Sector command
        S_WRITE_SECTOR,  // Corresponds to Write Sector command

        S_READ_TRACK,   // Corresponds to Read Track command
        S_WRITE_TRACK,  // Corresponds to Write Track command

        S_READ_BYTE,   // Internal state when reading a single byte
        S_WRITE_BYTE,  // Internal state when writing a single byte

        S_READ_CRC,   // Reads for CRC (2 bytes) at the end of the sector data block

        S_WAIT_INDEX,  // Wait for index pulse (Type III commands)

        S_END_COMMAND,  // Command execution ends

        S_STEP_START,  // SEEK / RESTORE: the track register is compared with the data register
        S_STEP_TRACK,  // The track register has followed the step; the pulse comes in S_STEP
        S_STEP_TRACK0,  // Stepping out at track 0: the track register is being cleared
        S_STEP_NEXT,   // The step period after the pulse is over


        S_WRITE_PROTECTED,  // A write command finds the disk protected (tested after the head settle)

        S_SEARCH_FAILED,  // The ID search ran out of index pulses: Seek Error / Record Not Found, command ends

        WDSTATE_MAX
    };

    static std::string WDSTATEToString(WDSTATE state)
    {
        std::string result;

        static constexpr const char* const names[] = {
            "S_IDLE",        "S_WAIT",        "S_FETCH_FIFO",

            "S_STEP",        "S_VERIFY",

            "S_SEARCH_ID",   "S_READ_SECTOR", "S_WRITE_SECTOR",

            "S_READ_TRACK",  "S_WRITE_TRACK",

            "S_READ_BYTE",   "S_WRITE_BYTE",

            "S_READ_CRC",

            "S_WAIT_INDEX",

            "S_END_COMMAND",

            "S_STEP_START",  "S_STEP_TRACK",  "S_STEP_TRACK0", "S_STEP_NEXT",

            "S_WRITE_PROTECTED",

            "S_SEARCH_FAILED",
        };

        if (state < sizeof(names) / sizeof(names[0]))
        {
            result = names[state];
        }
        else
        {
            result = "<Unknown state>";
        }

        return result;
    }

    enum WD93_CMD_BITS : uint8_t
    {
        CMD_SEEK_RATE_MASK = 0b0000'0011,
        CMD_SEEK_VERIFY = 0b0000'0100,
        CMD_SEEK_HEADLOAD = 0b0000'1000,
        CMD_STEP_UPDATE = 0b0001'0000,  // STEP / STEP IN / STEP OUT: u, the track register follows the step
        CMD_SEEK_TRKUPD = 0b0001'0000,
        CMD_SEEK_DIR = 0b0010'0000,

        CMD_WRITE_DEL = 0x01,
        CMD_SIDE_CMP_FLAG = 0x02,
        CMD_DELAY = 0x04,
        CMD_SIDE = 0x08,
        CMD_SIDE_SHIFT = 3,
        CMD_MULTIPLE = 0x10
    };

    enum WD_FORCE_INTERRUPT : uint8_t
    {
        WD_FORCE_INTERRUPT_NONE = 0,
        WD_FORCE_INTERRUPT_NOT_READY = 0b0000'0001,    // Bit0 (J0) - Not-Ready to Ready transition
        WD_FORCE_INTERRUPT_READY = 0b0000'0010,        // Bit1 (J1) - Ready to Not-Ready transition
        WD_FORCE_INTERRUPT_INDEX_PULSE = 0b0000'0100,  // Bit2 (J2) - Index pulse
        WD_FORCE_INTERRUPT_IMMEDIATE = 0b0000'1000     // Bit3 (J3) - Immediate interrupt
    };

protected:
    using CommandHandler = void (WD1772::*)(uint8_t);
    using FSMHandler = void (WD1772::*)();

    /// What a queued step of a command does (MakeFifoEvent rebuilds it from this: a TTD restore)
    enum class FifoKind : uint8_t
    {
        None = 0,
        ReadSector,       ///< Type II read: find the sector (drive, track register, sector register, side)
        WriteSector,      ///< Type II write: the same for a write
        SearchId,         ///< READ ADDRESS: the ID search (no action)
        ReadIdam,         ///< READ ADDRESS: the 6 ID bytes of the sector found
        ReadTrack,        ///< READ TRACK: the stream under the head (drive, side)
        WriteTrack,       ///< WRITE TRACK: the same for a format
        NextReadSector,   ///< multiple-sector read: the next sector
        NextWriteSector,  ///< multiple-sector write: the next sector
    };
    struct FifoTag
    {
        FifoKind kind = FifoKind::None;
        uint8_t drive = 0xFF;  ///< the drive the command started on (0-3; 0xFF none)
        uint8_t track = 0;     ///< the track register then
        uint8_t sector = 0;    ///< the sector register then
        uint8_t side = 0;
    };

    /// Class to handle FSM transition events
    class FSMEvent
    {
    public:
        FSMEvent(WDSTATE state, std::function<void()> action, size_t delayTStates = 0)
            : _state(state), _delayTStates(delayTStates), _action(action)
        {
        }
        FSMEvent(WDSTATE state, std::function<void()> action, size_t delayTStates, const FifoTag& tag)
            : _state(state), _delayTStates(delayTStates), _action(action), _tag(tag)
        {
        }

        const FifoTag& getTag() const
        {
            return _tag;
        }

        WDSTATE getState() const
        {
            return _state;
        }

        size_t getDelay() const
        {
            return _delayTStates;
        }

        void executeAction() const
        {
            _action();
        }

    private:
        WDSTATE _state;
        size_t _delayTStates;
        std::function<void()> _action;
        FifoTag _tag{};
    };
    /// endregion </Types>

    /// region <Constants>
public:
    static constexpr FdcDataRate DATA_RATE = FdcDataRate::Rate250Kbps;
    /// Step periods by the bits r1 r0, at its 8 MHz clock
    static constexpr uint8_t STEP_TIMINGS_MS[] = {6, 12, 2, 3};
    /// Head settle of E and V
    static constexpr size_t HEAD_SETTLE_TSTATES = 15 * TSTATES_PER_MS;
    /// The spin-up of a Type I command with h = 0 and of every Type II / III command
    static constexpr size_t SPIN_UP_REVOLUTIONS = 6;
    static constexpr size_t MOTOR_OFF_REVOLUTIONS = 9;
    /// The ID searches give up after so many revolutions (not verified on a chip)
    static constexpr size_t REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH = 5;
    static constexpr size_t REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH = 4;
    static constexpr size_t DISK_ROTATION_PERIOD_TSTATES = Z80_FREQUENCY / FDD::DISK_REVOLUTIONS_PER_SECOND;
    /// A byte of a standard MFM track: 112 T (32 us)
    static constexpr size_t TSTATES_PER_FDC_BYTE = Z80_FREQUENCY / (MAX_TRACK_LEN * FDD_RPS);
    /// Idle for 2 s: the controller sleeps until the next port access
    static constexpr size_t SLEEP_AFTER_IDLE_TSTATES = Z80_FREQUENCY * 2;
    /// endregion </Constants>

    /// region <Constructors / destructors>
public:
    WD1772(EmulatorContext* context, const std::array<FDD*, 4>& drives, const char* historyId);
    ~WD1772() override;
    /// endregion </Constructors / destructors>

    /// region <The card's side>
public:
    void reset() override;
    uint8_t ReadRegister(uint8_t reg) override;
    void WriteRegister(uint8_t reg, uint8_t value) override;
    uint8_t PeekRegister(uint8_t reg) const override;
    bool HasTypeOneStatus() const override;
    bool isDoubleDensityMode() const override { return !_singleDensity; }

    /// The card's drive select latch: line 0..3, or -1 = no drive selected (the +D with both select bits low)
    void selectDriveLine(int drive);
    /// The card's side select latch (the chip has no side output)
    void setSide(bool side1);
    /// The card's /DDEN line (the DISCiPLE's control latch bit 2; the +D ties it low): true = single density (FM)
    void setDensityLine(bool singleDensity);
    /// Registers from a snapshot file: it has no transfer in progress to give
    void RestoreTaskRegisters(uint8_t track, uint8_t sector, uint8_t data, uint8_t status, bool stepIn);

    /// The time the current spin-up completes; SIZE_MAX = none since the motor stopped. Not in the controller's blob: the
    /// card keeps it in its own
    size_t SpinUpDoneAt() const { return _spinUpDoneAt; }
    void RestoreSpinUpDoneAt(size_t time) { _spinUpDoneAt = time; }
    bool NoDriveSelected() const { return _selectedDrive == _noDrive.get(); }
    void RestoreNoDriveSelected();
    WDSTATE getFSMState() const { return _state; }
    /// endregion </The card's side>

    /// region <Emulation events>
public:
    void process();
    /// Called after every instruction (MainLoop::OnCPUStep): asleep it is one test here, no call
    void handleStep()
    {
        if (!_sleeping)
            handleStepAwake();
    }
    /// handleStep would not act at this step: asleep, or idle with the motor off (it only counts toward sleep).
    /// A CPU engine may then run idle steps without it (Z80::IdleStepsInert)
    bool IsStepInert() const { return _sleeping || (_state == S_IDLE && _motorTimeoutTStates <= 0); }
    /// Asleep: handleStep returns at once. Awake and inert, it still stamps its time on every step (handleStepAwake)
    bool IsAsleep() const { return _sleeping; }
    void handleFrameEnd();

protected:
    void handleStepAwake();
    void onDiskChanged(FDD* drive) override;
    void wakeUp();
    void enterSleepMode();
    /// The one writer of _sleeping: the main loop steps the cards' controllers while one is awake
    void setSleeping(bool sleeping);
    /// endregion </Emulation events>

    /// region <Commands>
protected:
    void processWD93Command(uint8_t value);
    void cmdRestore(uint8_t value);
    void cmdSeek(uint8_t value);
    void cmdStep(uint8_t value);
    void cmdStepIn(uint8_t value);
    void cmdStepOut(uint8_t value);
    void cmdReadSector(uint8_t value);
    void cmdWriteSector(uint8_t value);
    void cmdReadAddress(uint8_t value);
    void cmdReadTrack(uint8_t value);
    void cmdWriteTrack(uint8_t value);
    void cmdForceInterrupt(uint8_t value);
    void startType1Command();
    void startType2Command();
    void startType3Command();
    void endCommand();
    void type1CommandVerify();
    void BeginSectorWrite();
    void BeginTrackWrite();
    /// Type II/III: continue to nextState, after the head settle delay when E=1
    void ContinueAfterHeadSettle(WDSTATE nextState);
    /// The spin-up wait in front of a command that started with the motor off
    void applySpinUp(uint8_t command, bool motorWasOn);
    /// endregion </Commands>

    /// region <Motor, index, status>
protected:
    void processFDDMotorState();
    void processFDDIndexStrobe();
    void prolongFDDMotorRotation();
    void startFDDMotor();
    void stopFDDMotor();
    void loadHead();
    void unloadHead();
    bool isReady();
    /// Bring the status register up to date (the bits as a WD1793 has them)
    uint8_t getStatusRegister();
    /// ... and as the program sees them
    uint8_t VisibleStatus(uint8_t status) const;
    uint8_t readDataRegister()
    {
        _drq_served = true;
        clearDrq();
        return _dataRegister;
    }
    void writeDataRegister(uint8_t value)
    {
        _dataRegister = value;
        _drq_served = true;
        clearDrq();
    }

    /// @brief Raise INTRQ signal
    /// @details Sets INTRQ signal
    void raiseIntrq()
    {
        MLOGDEBUG("INTRQ asserted");

        _intrq_out = true;
    }

    /// @brief Clear INTRQ signal
    /// @details Clears INTRQ signal
    void clearIntrq()
    {
        _intrq_out = false;
    }

    /// @brief Raise DRQ signal
    /// @details Sets DRQ signal
    /// Note: _drq_served is managed by processReadByte/processWriteByte, not here.
    /// This separation allows command start to set _drq_served = true to skip
    /// first-byte Lost Data detection (there's no "previous byte" to be lost).
    void raiseDrq()
    {
        MLOGDEBUG("DRQ asserted");

        _drq_out = true;
        // _drq_served is NOT reset here - processReadByte sets it false before
        // calling raiseDrq, so the flag state is preserved correctly.
    }

    /// @brief Clear DRQ signal
    /// @details Clears DRQ signal
    /// NOTE: Does NOT clear _drq_served - that flag tracks whether the CPU has read
    /// the data register, not the DRQ signal state. These are distinct concepts.
    void clearDrq()
    {
        _drq_out = false;
        // _drq_served is NOT reset here - it's set by readDataRegister/writeDataRegister
        // and checked by processReadByte/processWriteByte for Lost Data detection
    }

    void raiseCrcError()
    {
        MLOGDEBUG("CRC ERROR asserted");

        _crc_error = true;

        raiseIntrq();
    }

    void raiseLostData()
    {
        MLOGDEBUG("LOST DATA asserted");

        // Status Register Bit 2 represents LOST DATA flags for all type 2 and 3 commands
        // Only in that case this error will be mapped to Status register Bit 2 (LOST DATA)
        _lost_data = true;
    }

    void raiseRecordNotFound()
    {
        MLOGDEBUG("Record not found asserted");

        _record_not_found = true;
    }

    void clearAllErrors()
    {
        // Note: _drq_served is NOT an error flag - it's a service tracking flag
        // for Lost Data detection. It should be managed separately.
        _lost_data = false;
        _crc_error = false;
        _record_not_found = false;
        _write_fault = false;
        _write_protect = false;
        _seek_error = false;
    }
    /// endregion </Motor, index, status>

    /// region <The disk under the head>
protected:
    bool isDoubleDensity() const { return !_singleDensity; }
    DiskImage::Encoding controllerEncoding() const
    {
        return isDoubleDensity() ? DiskImage::Encoding::MFM : DiskImage::Encoding::FM;
    }
    /// The data separator locks only onto a track recorded at its own rate; any other track shows no address marks
    static bool DataRateMatches(const DiskImage::Track& track) { return track.RecordedDataRate() == DATA_RATE; }
    /// One revolution (200 ms) spread over the track's bytes: 6250 (MFM) -> 112 T, 3125 (FM) -> 224 T
    static size_t byteCellTStates(const DiskImage::Track& track)
    {
        const size_t bytes = track.rawSize() ? track.rawSize() : MAX_TRACK_LEN;
        return DISK_ROTATION_PERIOD_TSTATES / bytes;
    }
    /// Head position on the track (stream offset) by the phase of the disk
    size_t headByteOffset(const DiskImage::Track& track) const
    {
        const uint64_t phase = _time % DISK_ROTATION_PERIOD_TSTATES;
        return static_cast<size_t>(phase * track.rawSize() / DISK_ROTATION_PERIOD_TSTATES);
    }
    /// T-states until the data field of the sector passes under the head
    size_t rotationalDelayToData(const DiskImage::Track& track, const DiskImage::Sector& sector) const
    {
        const size_t bytes = track.bytesUntil(sector, headByteOffset(track)) +
                             (sector.hasData ? (sector.dataOffset - sector.idamOffset) : 0);
        return bytes * byteCellTStates(track);
    }
    /// The sector a Type II command addresses on the given track: cylinder = track register, number = sector register, the
    /// first from the current head position on. nullptr: none with a data field (the error bits are set)
    DiskImage::Sector* locateSectorForType2(DiskImage::Track* track, uint8_t cylinder, uint8_t sectorNo);
    /// T-states left of the revolution a track command runs in; 0 when it is just over
    size_t UntilRevolutionEnd() const
    {
        const size_t left = DISK_ROTATION_PERIOD_TSTATES - _time % DISK_ROTATION_PERIOD_TSTATES;
        return left < DISK_ROTATION_PERIOD_TSTATES / 2 ? left : 0;
    }
    /// T-states until the next byte of WRITE TRACK is due
    size_t WriteTrackDelay() const;
    /// T-states from now until the given ID search gives up
    size_t SearchTimeoutTStates(WDSTATE search) const;
    static uint32_t NoiseSeed(size_t cylinder, uint8_t side);
    void FillReadTrackNoise(uint32_t seed, size_t length);
    /// endregion </The disk under the head>

    /// region <State machine>
protected:
    void processIdle();
    void processWait();
    void processFetchFIFO();
    void processStepStart();
    void processStepTrack();
    void processStepTrack0();
    void processStep();
    void processStepNext();
    void processVerify();
    void processSearchID();
    void processSearchFailed();
    void processReadSector();
    void processReadByte();
    void processReadCRC();
    void processReadTrack();
    void processWriteSector();
    void processWriteByte();
    void processWriteTrack();
    void processWriteProtected();
    void processWaitIndex();
    void processEndCommand();
    /// A queued command step from its tag
    FSMEvent MakeFifoEvent(const FifoTag& tag);

    void transitionFSM(WDSTATE nextState)
    {
        /// region <Debug logging>
        // Same predicate as MLOGINFO: the strings are only built when they will
        // be emitted (this runs on every FSM transition, i.e. on the FDC hot path)
        if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
        {
            std::string timeMark = StringHelper::Format("  [%d | %d ms]", _time, convertTStatesToMs(_time));
            std::string message = StringHelper::Format("  %s -> %s <nodelay> %s", WDSTATEToString(_state).c_str(),
                                                       WDSTATEToString(nextState).c_str(), timeMark.c_str());
            MLOGINFO(message.c_str());
        }
        /// endregion </Debug logging>

        _state = nextState;
        _state2 = WDSTATE::S_IDLE;
    }

    void transitionFSMWithDelay(WDSTATE nextState, size_t delayTStates)
    {
        /// region <Debug logging>
        if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
        {
            std::string delayNote =
                StringHelper::Format(" delay(%d | %.02f ms)", delayTStates, convertTStatesToMsFloat(delayTStates));
            std::string message = StringHelper::Format("  %s -> %s %s", WDSTATEToString(_state).c_str(),
                                                       WDSTATEToString(nextState).c_str(), delayNote.c_str());
            MLOGINFO(message.c_str());
        }
        /// endregion </Debug logging>

        _state2 = nextState;
        _delayTStates = delayTStates - 1;
        _state = WDSTATE::S_WAIT;  // Keep FSM in wait state until delay time elapsed
    }

    void processClockTimings()
    {
        // Decouple time sync with the emulator state. Unit tests override updateTimeFromEmulatorState(); as dummy stub
        updateTimeFromEmulatorState();

        _diffTime = std::abs((int64_t)(_time - _lastTime));

        // Update last call time
        _lastTime = _time;
    }

    static size_t convertTStatesToMs(size_t tStates) { return tStates / TSTATES_PER_MS; }
    static double convertTStatesToMsFloat(size_t tStates) { return static_cast<double>(tStates) / TSTATES_PER_MS; }
    /// endregion </State machine>

    /// region <TTDSerializable>
public:
    /// The controller and its four drives; the table is in wd1772.cpp. The card embeds it in its own blob, with the command
    /// in flight (the queue, the transfer pointers) after it
    static constexpr size_t kTtdStateSize = 254;
    static constexpr size_t kTransferContextSize = 112;
    size_t TTDStateSize() const override;
    void TTDSaveState(uint8_t* dst) const override;
    void TTDLoadState(const uint8_t* src) override;
    std::string TTDDeviceName() const override { return "WD1772"; }
    /// Layout as named fields; clocks, delays, index pulses and the motor countdown are counters
    static void TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base);
    void TTDDescribeFields(ttd::TTDStateFieldList& out) const override { TTDFields(out, "", 0); }
    void SaveTransferContext(uint8_t* dst) const;
    void LoadTransferContext(const uint8_t* src);
    /// endregion </TTDSerializable>

    /// region <Fields>
protected:
    /// In _lastCmdValue of a Force Interrupt: it cut a Type II / III command short, whose status layout stays
    static constexpr uint8_t FI_KEEPS_COMMAND_STATUS = 0x80;
    /// The density line's bit in the TTD blob
    static constexpr uint8_t DENSITY_LINE = 0x40;

    std::vector<FSMHandler> _stateHandlers;
    WDSTATE _state = S_IDLE;
    WDSTATE _state2 = S_IDLE;          ///< the state after S_WAIT
    int64_t _delayTStates = 0;         ///< left of S_WAIT
    std::queue<FSMEvent> _operationFIFO;
    size_t _lastTime = 0;              ///< of the last process()
    int64_t _diffTime = 0;

    bool _singleDensity = false;       ///< the card's /DDEN line
    size_t _spinUpDoneAt = SIZE_MAX;   ///< see SpinUpDoneAt()
    int64_t _motorTimeoutTStates = 0;  ///< until the motor stops; 0 = it has
    bool _headLoaded = false;

    // Type I
    bool _loadHead = false;
    bool _verifySeek = false;
    uint8_t _steppingMotorRate = 6;    ///< ms per step
    size_t _stepCounter = 0;

    // Type II / III
    uint16_t _sectorSize = 256;
    uint8_t* _idamData = nullptr;
    uint8_t* _sectorData = nullptr;
    uint8_t* _rawDataBuffer = nullptr;
    int32_t _bytesToRead = 0;
    int32_t _bytesToWrite = 0;
    bool _useDeletedDataMark = false;
    size_t _rawDataBufferIndex = 0;
    uint16_t _crcAccumulator = 0xFFFF;
    size_t _crcStartPosition = 0;
    bool _writeTrackEscapeNext = false;             ///< WRITE TRACK: the byte after an F7 is written literally
    DiskImage::Track* _writeTrackTarget = nullptr;  ///< the track being written, for its reindex
    DiskImage::Sector* _currentSector = nullptr;    ///< matched by the last ID search
    DiskImage::Track* _currentReadTrack = nullptr;  ///< the track behind _rawDataBuffer, for weak bytes
    size_t _writeTrackLength = DiskImage::RawTrack::RAW_TRACK_SIZE;
    DiskImage::Encoding _writeTrackEncoding = DiskImage::Encoding::MFM;
    size_t _tstatesPerByte = TSTATES_PER_FDC_BYTE;  ///< of the track in use
    size_t _rotationalDelayTStates = 0;             ///< until the data field of the matched sector
    std::vector<uint8_t> _readTrackNoise;           ///< READ TRACK of another density: a revolution of noise
    uint32_t _readTrackNoiseSeed = 0;               ///< a TTD restore makes the noise again

    // Index
    bool _index = false;
    bool _prevIndex = false;
    uint64_t _lastIndexPulseStartTime = 0;
    size_t _indexPulseCounter = 0;
    size_t _waitIndexPulseCount = SIZE_MAX;

    // Flags
    bool _drq_served = false;
    bool _lost_data = false;
    bool _crc_error = false;
    bool _record_not_found = false;
    bool _write_fault = false;
    bool _write_protect = false;
    bool _seek_error = false;
    uint8_t _interruptConditions = 0;  ///< I2 of the last Force Interrupt

    uint64_t _lastDebugLogTime = 0;
    bool _sleeping = true;
    uint64_t _wakeTimestamp = 0;
    /// endregion </Fields>
};

#ifdef _CODE_UNDER_TEST
/// Protected members for the unit tests and the fuzzer, which move the time by hand
class WD1772CUT : public WD1772
{
protected:
    void updateTimeFromEmulatorState() override {}

public:
    void resetTime()
    {
        _time = 0;
        _lastTime = 0;
        _diffTime = 0;
    }
    using WD1772::WD1772;
    using WD1772::_bytesToWrite;
    using WD1772::_commandRegister;
    using WD1772::_crcStartPosition;
    using WD1772::_crc_error;
    using WD1772::_currentReadTrack;
    using WD1772::_currentSector;
    using WD1772::_dataRegister;
    using WD1772::_delayTStates;
    using WD1772::_diffTime;
    using WD1772::_drive;
    using WD1772::_drq_out;
    using WD1772::_drq_served;
    using WD1772::_headLoaded;
    using WD1772::_idamData;
    using WD1772::_index;
    using WD1772::_indexPulseCounter;
    using WD1772::_interruptConditions;
    using WD1772::_intrq_out;
    using WD1772::_lastCmdValue;
    using WD1772::_lastDecodedCmd;
    using WD1772::_lastIndexPulseStartTime;
    using WD1772::_lastTime;
    using WD1772::_lost_data;
    using WD1772::_motorTimeoutTStates;
    using WD1772::_prevIndex;
    using WD1772::_rawDataBuffer;
    using WD1772::_rawDataBufferIndex;
    using WD1772::_record_not_found;
    using WD1772::_rotationalDelayTStates;
    using WD1772::_sectorData;
    using WD1772::_sectorRegister;
    using WD1772::_sectorSize;
    using WD1772::_seek_error;
    using WD1772::_selectedDrive;
    using WD1772::_sideUp;
    using WD1772::_sleeping;
    using WD1772::_state;
    using WD1772::_state2;
    using WD1772::_statusRegister;
    using WD1772::_stepCounter;
    using WD1772::_stepDirectionIn;
    using WD1772::_steppingMotorRate;
    using WD1772::_time;
    using WD1772::_trackRegister;
    using WD1772::_tstatesPerByte;
    using WD1772::_useDeletedDataMark;
    using WD1772::_verifySeek;
    using WD1772::_waitIndexPulseCount;
    using WD1772::_wakeTimestamp;
    using WD1772::_writeTrackEscapeNext;
    using WD1772::_writeTrackLength;
    using WD1772::_writeTrackTarget;
    using WD1772::_write_fault;
    using WD1772::_write_protect;
    using WD1772::byteCellTStates;
    using WD1772::clearDrq;
    using WD1772::clearIntrq;
    using WD1772::cmdForceInterrupt;
    using WD1772::cmdReadAddress;
    using WD1772::cmdReadSector;
    using WD1772::cmdReadTrack;
    using WD1772::cmdRestore;
    using WD1772::cmdSeek;
    using WD1772::cmdStep;
    using WD1772::cmdStepIn;
    using WD1772::cmdStepOut;
    using WD1772::cmdWriteSector;
    using WD1772::cmdWriteTrack;
    using WD1772::controllerEncoding;
    using WD1772::decodeWD93Command;
    using WD1772::enterSleepMode;
    using WD1772::getDrive;
    using WD1772::getStatusRegister;
    using WD1772::getWD93CommandValue;
    using WD1772::headByteOffset;
    using WD1772::isReady;
    using WD1772::isType1Command;
    using WD1772::notifyFDDStateChanged;
    using WD1772::processClockTimings;
    using WD1772::processFDDIndexStrobe;
    using WD1772::processFDDMotorState;
    using WD1772::processIdle;
    using WD1772::processStep;
    using WD1772::processVerify;
    using WD1772::processWD93Command;
    using WD1772::processWait;
    using WD1772::processWaitIndex;
    using WD1772::processWriteTrack;
    using WD1772::prolongFDDMotorRotation;
    using WD1772::readDataRegister;
    using WD1772::selectDrive;
    using WD1772::startFDDMotor;
    using WD1772::stopFDDMotor;
    using WD1772::transitionFSMWithDelay;
    using WD1772::wakeUp;
    using WD1772::writeDataRegister;
};
#endif  // _CODE_UNDER_TEST
