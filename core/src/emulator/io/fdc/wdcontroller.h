#pragma once

/// @file wdcontroller.h
/// @brief What the two Western Digital floppy controllers of the emulator share: the command set, the registers as the
/// emulator last saw them, the drives on the select lines, the command history and the messages. The chips themselves are
/// WD1793 (Beta 128, its own microprogram) and WD1772 (MGT +D and DISCiPLE, a state machine).

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "common/modulelogger.h"
#include "common/uuid.h"
#include "debugger/history/devicehistory.h"
#include "debugger/ttd/ttdserializable.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdc.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "stdafx.h"

class WdController : public ttd::TTDSerializable
{
    /// region <Types>
public:
    /// One command of the controller's history (history::DeviceHistory, device `beta128`): what was written to the
    /// command register, the registers and the drive it ran on, and how it ended. A debugger's view of the chip's own
    /// state machine
    struct CommandRecord
    {
        uint64_t start = 0;     ///< T-state of the write to the command register (the chip's own clock)
        uint64_t end = 0;       ///< T-state of the completion; valid when `done`
        uint64_t frame = 0;     ///< the frame the command was written in
        uint16_t pc = 0;        ///< the Z80 PC of the OUT
        uint8_t command = 0;    ///< the command byte
        uint8_t track = 0;      ///< the track, sector and data registers when the command was written
        uint8_t sector = 0;
        uint8_t data = 0;
        uint8_t drive = 0;
        uint8_t side = 0;
        uint8_t status = 0;     ///< the status register at the completion
        bool done = false;      ///< false: still running, or cut short (a force interrupt, a reset)

        void ToState(StateNode& node) const;
    };
    /// The ring of the standby mode: the history runs as a ring of the last 64 commands from the start (a command
    /// is rare, a few per second at most)
    static constexpr size_t kCommandHistorySize = 64;

    /// Diff-gate cache for NC_FDC_STATE_CHANGED — the display-relevant tuple that was
    /// posted last. An aggregate of plain values so comparison stays trivial.
    /// DRQ is deliberately not part of it: it toggles once per data byte (~6250
    /// times per track while formatting), far beyond anything a display follows,
    /// and gating on it turned a disk format into ~a million posts. Posts still
    /// carry the current DRQ level
    struct FdcNotifyCache
    {
        uint8_t driveId = 0;
        uint8_t side = 0;
        uint8_t trackRegister = 0;
        uint8_t sectorRegister = 0;
        uint8_t physicalTrack = 0;
        bool busy = false;
        bool motorOn = false;
    };

    enum WD_COMMANDS : uint8_t
    {
        WD_CMD_RESTORE = 0,  // Restore         - Move the read/write head to the outermost track (track 0)
        WD_CMD_SEEK,         // Seek            - Move the read/write head to a specified track on the floppy disk
        WD_CMD_STEP,  // Step            - Moves the read/write head in the direction previously specified (inwards or
                      // outwards) by the "step in" or "step out" command.
        WD_CMD_STEP_IN,   // Step In         - Moves the read/write head one track towards the center of the disk
                          // (increase track number)
        WD_CMD_STEP_OUT,  // Step Out        - Moves the read/write head one track away from the center of the disk
                          // (decrease track number)

        WD_CMD_READ_SECTOR,   // Read Sector     - Read a single sector from the current track
        WD_CMD_WRITE_SECTOR,  // Write Sector    - Write data to a specified sector on the current track

        WD_CMD_READ_ADDRESS,  // Read Address    - Reads the address field (track number, side number, sector number) of
                              // the current sector
        WD_CMD_READ_TRACK,    // Read Track      - Read the entire contents of a track into the FDC's internal buffer
        WD_CMD_WRITE_TRACK,   // Write Track     - Write an entire track worth of data from the FDC's internal buffer to
                              // the floppy disk

        WD_CMD_FORCE_INTERRUPT,  // Force Interrupt - Forces an interrupt to occur, regardless of the current state of
                                 // the FDC

        WD_CMD_INVALID  // Default initializer
    };

    static inline const char* getWD_COMMANDName(WD_COMMANDS command)
    {
        static const char* const names[] = {
            "Restore",         // [ 0] Restore
            "Seek",            // [ 1] Seek
            "Step",            // [ 2] Step
            "Step In",         // [ 3] Step In
            "Step Out",        // [ 4] Step Out
            "Read Sector",     // [ 5] Read Sector
            "Write Sector",    // [ 6] Write Sector
            "Read Address",    // [ 7] Read Address
            "Read Track",      // [ 8] Read Track
            "Write Track",     // [ 9] Write Track
            "Force Interrupt", // [10] Force Interrupt
            "Invalid"          // [11] Invalid command
        };

        if (command > WD_CMD_INVALID)
            return "Unknown";

        return names[command];
    }

    // WD1793 command bit patterns (top bits only, flag bits are 0)
    enum WD_COMMAND_BITS : uint8_t
    {
        // Type I commands (positioning)
        WD_CMD_BITS_RESTORE = 0b0000'0000,   // 0x00 - Restore/Recalibrate
        WD_CMD_BITS_SEEK = 0b0001'0000,      // 0x10 - Seek
        WD_CMD_BITS_STEP = 0b0010'0000,      // 0x20 - Step
        WD_CMD_BITS_STEP_IN = 0b0100'0000,   // 0x40 - Step In
        WD_CMD_BITS_STEP_OUT = 0b0110'0000,  // 0x60 - Step Out

        // Type II commands (read/write sector)
        WD_CMD_BITS_READ_SECTOR = 0b1000'0000,   // 0x80 - Read Sector
        WD_CMD_BITS_WRITE_SECTOR = 0b1010'0000,  // 0xA0 - Write Sector

        // Type III commands (read/write track)
        WD_CMD_BITS_READ_ADDRESS = 0b1100'0000,  // 0xC0 - Read Address
        WD_CMD_BITS_READ_TRACK = 0b1110'0000,    // 0xE0 - Read Track
        WD_CMD_BITS_WRITE_TRACK = 0b1111'0000,   // 0xF0 - Write Track

        // Type IV command (interrupt)
        WD_CMD_BITS_FORCE_INTERRUPT = 0b1101'0000  // 0xD0 - Force Interrupt
    };

    // Resolves a command byte to its corresponding name by masking all flag bits
    static inline const char* getWD_COMMAND_BITSName(uint8_t commandByte)
    {
        static const char* const names[] = {
            "Restore",         // [0] 0b0000'0000 (0x00)
            "Seek",            // [1] 0b0001'0000 (0x10)
            "Step",            // [2] 0b0010'0000 (0x20)
            "Step In",         // [3] 0b0100'0000 (0x40)
            "Step Out",        // [4] 0b0110'0000 (0x60)
            "Read Sector",     // [5] 0b1000'0000 (0x80)
            "Write Sector",    // [6] 0b1010'0000 (0xA0)
            "Read Address",    // [7] 0b1100'0000 (0xC0)
            "Read Track",      // [8] 0b1110'0000 (0xE0)
            "Write Track",     // [9] 0b1111'0000 (0xF0)
            "Force Interrupt"  // [10] 0b1101'0000 (0xD0)
        };

        // Command pattern lookup structure
        struct CommandPattern
        {
            uint8_t mask;     // Bit mask to apply
            uint8_t result;   // Expected result after masking
            uint8_t cmdBits;  // Command bits value
        };

        // Define command patterns with appropriate masks
        static const CommandPattern patterns[] = {
            {0b1111'0000, 0b0000'0000, WD_CMD_BITS_RESTORE},          // Restore (mask high nibble)
            {0b1111'0000, 0b0001'0000, WD_CMD_BITS_SEEK},             // Seek (mask high nibble)
            {0b1110'0000, 0b0010'0000, WD_CMD_BITS_STEP},             // Step (mask bits 5-7)
            {0b1110'0000, 0b0100'0000, WD_CMD_BITS_STEP_IN},          // Step In (mask bits 5-7)
            {0b1110'0000, 0b0110'0000, WD_CMD_BITS_STEP_OUT},         // Step Out (mask bits 5-7)
            {0b1110'0000, 0b1000'0000, WD_CMD_BITS_READ_SECTOR},      // Read Sector (mask bits 5-7)
            {0b1110'0000, 0b1010'0000, WD_CMD_BITS_WRITE_SECTOR},     // Write Sector (mask bits 5-7)
            {0b1111'0000, 0b1100'0000, WD_CMD_BITS_READ_ADDRESS},     // Read Address (mask high nibble)
            {0b1111'0000, 0b1110'0000, WD_CMD_BITS_READ_TRACK},       // Read Track (mask high nibble)
            {0b1111'0000, 0b1111'0000, WD_CMD_BITS_WRITE_TRACK},      // Write Track (mask high nibble)
            {0b1111'0000, 0b1101'0000, WD_CMD_BITS_FORCE_INTERRUPT},  // Force Interrupt (mask high nibble)
        };

        // Find matching command pattern
        uint8_t maskedCmd = WD_CMD_BITS_RESTORE;  // Default to Restore if no match
        for (const auto& pattern : patterns)
        {
            if ((commandByte & pattern.mask) == pattern.result)
            {
                maskedCmd = pattern.cmdBits;
                break;
            }
        }

        // Convert command bit patterns to indices for the names array
        int index;
        switch (maskedCmd)
        {
            case WD_CMD_BITS_RESTORE:
                index = 0;
                break;
            case WD_CMD_BITS_SEEK:
                index = 1;
                break;
            case WD_CMD_BITS_STEP:
                index = 2;
                break;
            case WD_CMD_BITS_STEP_IN:
                index = 3;
                break;
            case WD_CMD_BITS_STEP_OUT:
                index = 4;
                break;
            case WD_CMD_BITS_READ_SECTOR:
                index = 5;
                break;
            case WD_CMD_BITS_WRITE_SECTOR:
                index = 6;
                break;
            case WD_CMD_BITS_READ_ADDRESS:
                index = 7;
                break;
            case WD_CMD_BITS_READ_TRACK:
                index = 8;
                break;
            case WD_CMD_BITS_WRITE_TRACK:
                index = 9;
                break;
            case WD_CMD_BITS_FORCE_INTERRUPT:
                index = 10;
                break;
            default:
                index = 0;
                break;  // Default to Restore
        }

        return names[index];
    }

    enum WD_STATUS : uint8_t
    {
        WDS_BUSY = 0x01,      // For all commands
        WDS_INDEX = 0x02,     // For Type 1 (Restore & Seek) commands only
        WDS_DRQ = 0x02,       // For all read/write commands only
        WDS_TRK00 = 0x04,     // For Type 1 (Restore & Seek) commands only
        WDS_LOSTDATA = 0x04,  // For all read/write commands only
        WDS_CRCERR = 0x08,    // For Type 1 (Restore & Seek) commands + READ ADDRESS + READ SECTOR + WRITE SECTOR
        WDS_NOTFOUND = 0x10,  // RNF (Record Not Found) - For READ ADDRESS + READ SECTOR + WRITE SECTOR
        WDS_SEEKERR = 0x10,   // For Type 1 (Restore & Seek) commands only

        // The data mark code is a byte value that is read from the disk and helps identify the sector's
        // characteristics. Data mark code for the READ_SECTOR operation is typically:
        // - 0xFB (binary 11111011) or
        // - 0xF8 (binary 11111000)
        WDS_RECORDTYPE = 0x20,  // For READ SECTOR command only. Indicates record type code from data field address
                                // mark. 1 - Deleted Data Mark; 0 - Data Mark
        WDS_HEADLOADED = 0x20,
        WDS_WRITEFAULT = 0x20,
        WDS_WRITEPROTECTED = 0x40,  // Disk is write-protected
        WDS_NOTRDY = 0x80,          // Drive is not ready
        WDS_SPINUP = 0x20,          // WD1772, Type I: the spin-up sequence has completed
        WDS_MOTORON = 0x80          // WD1772: the motor on (MO) output is active
    };

    /// The two outputs as the Beta 128 shows them at port #FF
    enum BETA_STATUS_BITS : uint8_t
    {
        DRQ = 0x40,
        INTRQ = 0x80
    };

    /// How many commands there are (array sizes)
    static constexpr size_t WD93_COMMAND_COUNT = 11;
    static constexpr size_t Z80_FREQUENCY = 3'500'000;
    static constexpr size_t TSTATES_PER_MS = Z80_FREQUENCY / 1000;

    /// Register numbers (address lines A1 A0 of the chip)
    static constexpr uint8_t REG_COMMAND_STATUS = 0;
    static constexpr uint8_t REG_TRACK = 1;
    static constexpr uint8_t REG_SECTOR = 2;
    static constexpr uint8_t REG_DATA = 3;

    static WD_COMMANDS decodeWD93Command(uint8_t value);
    static bool isType1Command(uint8_t command) { return (command & 0x80) == 0; }
    /// The parameter bits of a command
    static uint8_t getWD93CommandValue(WD_COMMANDS command, uint8_t value);
    /// endregion </Types>

    /// region <Constructors / destructors>
public:
    /// @param drives the drives on the select lines 0..3, not owned; null = no drive on that line
    /// @param historyId the id of the command history, unique per machine (`beta128`, `plusd`)
    WdController(EmulatorContext* context, const std::array<FDD*, 4>& drives, const char* historyId);
    ~WdController() override;
    WdController(const WdController&) = delete;
    WdController& operator=(const WdController&) = delete;
    /// endregion </Constructors / destructors>

    /// region <The chip>
public:
    virtual void reset() = 0;
    /// Register access by number (REG_*): what the chip does on a read / write with A1 A0 = reg
    virtual uint8_t ReadRegister(uint8_t reg) = 0;
    virtual void WriteRegister(uint8_t reg, uint8_t value) = 0;
    /// What ReadRegister would return, without its side effects (no INTRQ / DRQ clear, no state advance): debugger
    virtual uint8_t PeekRegister(uint8_t reg) const = 0;
    /// The status register shows the Type I layout (index, track 0, head loaded in bits 1, 2, 5): after a Type I
    /// command, and after a Force Interrupt that found no command running or a Type I one. A Force Interrupt that cut a
    /// Type II / III command short leaves that command's layout
    virtual bool HasTypeOneStatus() const = 0;
    virtual bool isDoubleDensityMode() const = 0;

protected:
    /// A drive's disk was inserted or ejected. The caller releases the previous image right after this
    virtual void onDiskChanged(FDD* drive) = 0;
    /// endregion </The chip>

    /// region <State as last seen>
public:
    FDD* getDrive() { return _selectedDrive; }
    /// The drive on select line `index` (0..3), null when none
    FDD* DriveAt(uint8_t index) const { return index < _drives.size() ? _drives[index] : nullptr; }
    uint8_t getSelectedDriveIndex() const { return _drive; }
    /// The side the controller reads: true = side 1
    bool getSideUp() const { return _sideUp; }

    uint8_t getCommandRegister() const { return _commandRegister; }
    uint8_t getStatusRegister() const { return _statusRegister; }
    uint8_t getTrackRegister() const { return _trackRegister; }
    uint8_t getSectorRegister() const { return _sectorRegister; }
    uint8_t getDataRegister() const { return _dataRegister; }
    WD_COMMANDS getLastDecodedCommand() const { return _lastDecodedCmd; }
    /// Head step direction: true = Step In, towards the center
    bool isStepDirectionIn() const { return _stepDirectionIn; }
    bool IsIntrq() const { return _intrq_out; }
    bool IsDrq() const { return _drq_out; }

    /// Snapshot of drive and controller state for UI consumers
    FDDStateInfo getFDDState();

    /// The command history (off / ring / capture / stream; registered in the context's histories)
    history::DeviceHistory<CommandRecord>& CommandHistory() { return _commandHistory; }
    const history::DeviceHistory<CommandRecord>& CommandHistory() const { return _commandHistory; }
    /// endregion </State as last seen>

    /// region <Helpers>
protected:
    /// Drive select: the chip talks to that drive from now on. The motor line is shared by the drives, so a spinning motor
    /// carries over to the newly selected drive (its timeout runs on)
    void selectDrive(uint8_t drive);
    void SelectFdd(FDD* target);
    /// 0xFF = none of them
    uint8_t DriveIndexOf(const FDD* drive) const;
    /// The media slot of the selected drive: where guest writes are reported (FloppyDriveSlot::NoteSlotWrite)
    std::string SlotIdOfSelectedDrive() const;
    /// The time in T-states of 3.5 MHz, whatever the CPU runs at: the chip and the disk have their own clock
    virtual void updateTimeFromEmulatorState();
    /// Fast disk loading armed (feature on, TR-DOS paged in)
    bool isFastDiskArmed() const;
    /// A command goes into the history, and its end
    void NoteCommand(uint8_t command);
    void NoteCommandEnd(uint64_t time);
    /// Publish the FDD state to UI consumers (status bar) when it differs from the last published one
    void notifyFDDStateChanged();
    /// Post NC_FDC_STATE_CHANGED (FDCStatePayload) when a value a display shows has changed since the last post.
    /// Thread: the emulator's
    void notifyFdcStateChanged();
    /// endregion </Helpers>

    /// region <Fields>
public:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DISK;
    const uint16_t _SUBMODULE = PlatformDiskSubmodulesEnum::SUBMODULE_DISK_FDC;

protected:
    EmulatorContext* _context = nullptr;
    ModuleLogger* _logger = nullptr;
    history::DeviceHistory<CommandRecord> _commandHistory;

    std::array<FDD*, 4> _drives{};
    /// Selected while no drive is: no disk, so no index pulses
    std::unique_ptr<FDD> _noDrive;
    FDD* _selectedDrive = nullptr;
    /// The drive whose disk the transfer pointers point into: the one selected when the last command started, or
    /// the one a queued step of a command named when it took them (a newer command byte written over a running one
    /// leaves that step queued), whatever the program selects since (onDiskChanged). Null = not known (after a TTD
    /// restore or a transfer context): any change clears
    FDD* _commandDrive = nullptr;
    uint8_t _drive = 0;    ///< the select lines, 0..3
    bool _sideUp = false;  ///< true: side 1

    size_t _time = 0;  ///< now, in T-states of 3.5 MHz

    uint8_t _commandRegister = 0;
    uint8_t _trackRegister = 0;
    uint8_t _sectorRegister = 1;
    uint8_t _dataRegister = 0;
    uint8_t _statusRegister = 0;
    bool _intrq_out = false;
    bool _drq_out = false;
    bool _stepDirectionIn = false;
    WD_COMMANDS _lastDecodedCmd = WD_CMD_RESTORE;
    uint8_t _lastCmdValue = 0;  ///< its parameter bits

private:
    FDDStateInfo _publishedFddState;
    bool _fddStatePublished = false;
    FdcNotifyCache _lastNotifiedFdcState;
    /// The id is fixed for the controller's lifetime: parsed once
    std::string _notifyEmulatorId;
    unreal::UUID _notifyEmulatorUuid;

protected:
    bool _fdcNotifyCacheValid = false;  ///< false: the next notifyFdcStateChanged() posts
    /// endregion </Fields>
};
