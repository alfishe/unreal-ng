#pragma once

#include <common/stringhelper.h>

#include <array>
#include <memory>
#include <queue>
#include <vector>

#include "debugger/history/devicehistory.h"
#include "debugger/ttd/ttdserializable.h"  // TTDSerializable (P1.5 peripheral serializer)
#include "emulator/cpu/core.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdc.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793state.h"
#include "emulator/platform.h"
#include "emulator/ports/portdecoder.h"
#include "stdafx.h"

class IWD1793Observer;
class MicrocodeFdc;
class Wd1793MicrocodeHost;

/// The chip of the WD177x / WD179x family a controller emulates. The FSM is shared; the variant changes the timing
/// tables, the motor / ready lines and the meaning of some command and status bits (see WD1793::Is1772())
enum class WdVariant : uint8_t
{
    Wd1793,  ///< WD1793 / KR1818VG93: Beta 128 and its clones (READY input, HLD / HLT, side compare)
    Wd1772,  ///< WD1772-00: MGT +D (motor on output, spin-up, no READY, double density only)
};

class WD1793 : public PortDecoder, public PortDevice, public ttd::TTDSerializable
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

    /// region <WD1793 / VG93 commands>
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

    /// endregion </WD1793 / VG93 commands>

    /// @brief Raise INTRQ signal
    /// @details Sets INTRQ signal and updates corresponding beta128 bit
    void raiseIntrq()
    {
        MLOGDEBUG("INTRQ asserted");

        _beta128status |= INTRQ;
        _intrq_out = true;
    }

    /// @brief Clear INTRQ signal
    /// @details Clears INTRQ signal and updates corresponding beta128 bit
    void clearIntrq()
    {
        _beta128status &= ~INTRQ;
        _intrq_out = false;
    }

    /// @brief Raise DRQ signal
    /// @details Sets DRQ signal and updates corresponding beta128 bit
    /// Note: _drq_served is managed by processReadByte/processWriteByte, not here.
    /// This separation allows command start to set _drq_served = true to skip
    /// first-byte Lost Data detection (there's no "previous byte" to be lost).
    void raiseDrq()
    {
        MLOGDEBUG("DRQ asserted");

        // A command that started as Type I keeps that mode when its code is overwritten: no DRQ, no Lost Data
        if (_commandOverwritten && isType1Command(_commandRegister))
        {
            _drq_served = true;
            return;
        }

        _beta128status |= DRQ;
        _drq_out = true;
        // _drq_served is NOT reset here - processReadByte sets it false before
        // calling raiseDrq, so the flag state is preserved correctly.

        // Turbo VG (ZX-Evo BaseConf vg93.v): the DRQ rising edge ends the 2 MHz positioning phase
        if (_clockPolicy == FdcClockPolicy::AutoStepTurbo)
        {
            _fdcClock = FdcClock::Clock1MHz;
        }
    }

    /// @brief Clear DRQ signal
    /// @details Clears DRQ signal and updates corresponding beta128 bit
    /// NOTE: Does NOT clear _drq_served - that flag tracks whether the CPU has read 
    /// the data register, not the DRQ signal state. These are distinct concepts.
    void clearDrq()
    {
        _beta128status &= ~DRQ;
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

    /// Fast disk trap: hands the rest of the current Read Sector transfer (incl. the byte pending in the
    /// data register) to byteConsumer. The FSM finishes the command itself. Returns false if not applicable.
    bool drainSectorRead(const std::function<void(uint8_t byte)>& byteConsumer);

    /// endregion </WD1793 / VG93 commands>

    /// region <WD1793 / VG93 state machine states>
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
        S_WRITE_CRC,  // Generates and write CRC (2 bytes) at the end of the sector data block

        S_WAIT_INDEX,  // Wait for index pulse (Type III commands)

        S_END_COMMAND,  // Command execution ends

        S_STEP_START,  // SEEK / RESTORE: the track register is compared with the data register
        S_STEP_TRACK,  // The track register has followed the step; the pulse comes in S_STEP
        S_STEP_TRACK0,  // Stepping out at track 0: the track register is being cleared
        S_STEP_NEXT,   // The step period after the pulse is over

        S_WRITE_TRACK_REQUEST,  // WRITE TRACK asks for its first byte
        S_WRITE_TRACK_CHECK,    // ... and ends with Lost Data when it is not there in time
        S_WRITE_SECTOR_CHECK,   // The same for WRITE SECTOR

        S_WRITE_PROTECTED,  // A write command finds the disk protected (tested after the head settle)

        S_SEARCH_FAILED,  // The ID search ran out of index pulses: Seek Error / Record Not Found, command ends
        S_RESTORE_START,  // RESTORE has shifted FF into the track register
        S_STEP_RATE,      // 3 step timer ticks into a step: r1, then r0 in the command register (words 068, 058)
        S_STEP_RATE_R0,   // 10 ticks: r0 (word 071)
        S_SEARCH_NEXT,    // The ID search goes on by the command register as it is now (words 149-170)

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

            "S_READ_CRC",    "S_WRITE_CRC",

            "S_WAIT_INDEX",

            "S_END_COMMAND",

            "S_STEP_START",  "S_STEP_TRACK",  "S_STEP_TRACK0", "S_STEP_NEXT",

            "S_WRITE_TRACK_REQUEST", "S_WRITE_TRACK_CHECK", "S_WRITE_SECTOR_CHECK",

            "S_WRITE_PROTECTED",

            "S_SEARCH_FAILED",
            "S_RESTORE_START", "S_STEP_RATE", "S_STEP_RATE_R0", "S_SEARCH_NEXT",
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
    /// endregion </WD1793 / VG93 state machine states>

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

    /// region <Force Interrupt command flags>
    enum WD_FORCE_INTERRUPT : uint8_t
    {
        WD_FORCE_INTERRUPT_NONE = 0,
        WD_FORCE_INTERRUPT_NOT_READY = 0b0000'0001,    // Bit0 (J0) - Not-Ready to Ready transition
        WD_FORCE_INTERRUPT_READY = 0b0000'0010,        // Bit1 (J1) - Ready to Not-Ready transition
        WD_FORCE_INTERRUPT_INDEX_PULSE = 0b0000'0100,  // Bit2 (J2) - Index pulse
        WD_FORCE_INTERRUPT_IMMEDIATE = 0b0000'1000     // Bit3 (J3) - Immediate interrupt
    };
    /// endregion </Force Interrupt command flags>

    enum BETA128_COMMAND_BITS : uint8_t
    {
        BETA_CMD_DRIVE_MASK = 0b0000'0011,  // Bits[0,1] define drive selection. 00 - A, 01 - B, 10 - C, 11 - D

        BETA_CMD_RESET = 0b0000'0100,  // Bit2 (active low) allows to reset BDI and WD73 controller. Similar to RESTORE
                                       // command execution for the application

        // HLT - Head Load Timing is an input signal used to determine head engagement time.
        // When HLT = 1, FDC assumes that head is completely engaged. Usually it takes 30-100ms for FDD to react on HLD
        // signal from FDC and engage the head
        BETA_CMD_BLOCK_HLT =
            0b0000'1000,  // Bit3 (active low) blocks HLT signal. Normally it should be inactive (high).

        // Bit4 - select head / side. 0 - lower side head. 1 - upper side head
        BETA_CMD_HEAD = 0b0001'0000,

        // Bit5 - Unused
        BETA_CMD_RESERVED5 = 0b0010'0000,

        // Bit6 - 0 - Double density / MFM; 1 - Single density / FM
        BETA_CMD_DENSITY = 0b0100'0000,

        // Bit7 - Unused
        BETA_CMD_RESERVED7 = 0b1000'0000,
    };

    /// FDC status (corresponds to port #1F read)
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// | Bit |                 |                            Commands                                        |
    /// |     | Description     | Command Type 1   | Write    | Read     | Read      | Write     | Read      |
    /// |     |                 | (Recover & Seek) | Sector   | Sector   | Address   | Track     | Track     |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  7  | NOT READY - Drive readiness (1 = not ready; 0 = ready)                                       |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  6  | WRITE PROTECT   |        0         |    0     |    0     |     0     |   WRITE   |   WRITE   |
    /// |     |                 |                  |          |          |           |  PROTECT  |  PROTECT  |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  5  | HEAD LOADED     |        0         |    0     |    1     |    'u'    |    'h'    |    'V'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  4  | SEEK ERROR      |        0         |    1     |    0     |    'u'    |    'h'    |    'V'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  3  | CRC ERROR       |        0         |    1     |    1     |    'u'    |    'h'    |    'V'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  2  | TRACK 0         |        1         |    0     |    0     |    'm'    |    's'    |    'E'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  1  | INDEX           |        1         |    0     |    1     |    'm'    |    's'    |    'E'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// |  0  | BUSY            |        1         |    1     |    0     |    '0'    |    '0'    |    'E'    |
    /// +-----+-----------------+------------------+----------+----------+-----------+-----------+-----------+
    /// Legend for status bit meanings in specific command contexts:
    ///
    /// --- For "Read Address" Command (Col 6 values) ---
    /// 'u': A bit from the Sector Address (SA) read from the first encountered ID field.
    /// 'm': A bit from the Sector Address (SA) read from the first encountered ID field.
    /// '0': (In Status Register Bit 0) reflects Sector Address Bit 0.
    ///
    /// --- For "Write Track" Command (Col 7 values) ---
    /// 'h': A bit of the Cylinder Address (CA) being written to ID fields during formatting.
    /// 's': A bit of the Sector Length (SL) code being written to ID fields.
    /// '0': (In Status Register Bit 0) may indicate SL Code Bit 0, or a fixed value.
    ///
    /// --- For "Read Track" Command (Col 8 values) ---
    /// 'V': A bit from the Cylinder Address (CA) read from the first encountered ID field.
    /// 'E': A bit from the Sector Length (SL) code read from the first encountered ID field.
    ///
    /// --- For "Cxt 1" / "Cxt 2" Columns (Cols 9 & 10 values) ---
    /// 'r1', 'r0', 'C', 'a0': These represent specific bit values from fields relevant
    ///      to an unlabelled command context or a more detailed status.
    ///      Their exact meaning depends on what "Cxt 1" and "Cxt 2" refer to,
    ///      which is not specified in the original table's headers.
    ///      Commonly, they might be other bits from ID fields, data register, or
    ///      specialized status under certain conditions.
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
        WDS_SPINUP_1772 = 0x20,     // WD1772, Type I: the spin-up sequence has completed
        WDS_MOTORON_1772 = 0x80     // WD1772: the motor on (MO) output is active
    };

    enum BETA_STATUS_BITS : uint8_t
    {
        // Bit6 - Indicates (active low) that Data Register(DR) contains assembled data in Read operations or empty in
        // Write operations Gets status directly from FDC output pin DRQ
        DRQ = 0x40,

        /// Bit7 - Set (active low) at the completion of any command and is reset when the STATUS register is read or
        /// the command register os written to INTRQ = 1 - Command complete INTRQ = 0 - Command in progress
        INTRQ = 0x80
    };

    enum WD_SYS : uint8_t
    {
        SYS_HLT = 0x08
    };

    /// Describes WD1793 / VG93 output pin signals
    enum WD_SIG : uint8_t
    {
        /// Head LoaD (HLD) output controls the loading of the Read-Write head against the media
        SIG_OUT_HLD = 0x01
    };

    using CommandHandler = void (WD1793::*)(uint8_t);
    using FSMHandler = void (WD1793::*)();

    /// What a queued command step is (MakeFifoEvent builds the step from it). A TTD restore cannot
    /// keep the step's closure, so it saves the tag and rebuilds the step (SaveTransferContext)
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
        NextSearch,       ///< the next sector of a command whose code was overwritten: what follows is up to the new bits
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

public:
    static constexpr const auto ONE_SECOND = std::chrono::seconds(1);
    static constexpr const auto ONE_MILLISECOND = std::chrono::milliseconds(1);
    static constexpr const auto ONE_MICROSECOND = std::chrono::microseconds(1);
    static constexpr const size_t MILLISECONDS_PER_SECOND = std::chrono::milliseconds(ONE_SECOND).count();
    static constexpr const size_t MICROSECONDS_PER_SECOND = std::chrono::microseconds(ONE_SECOND).count();
    static constexpr const size_t MICROSECONDS_PER_MILLISECOND = std::chrono::milliseconds(ONE_MILLISECOND).count();

    static constexpr const size_t Z80_FREQUENCY = 3'500'000;
    static constexpr const size_t TSTATES_PER_MS = Z80_FREQUENCY / 1000;  // 3500 t-states per millisecond
    static constexpr const double TSTATES_PER_US = (double)Z80_FREQUENCY / 1'000'000.0;  // 3.5 t-states per microsecond

    static constexpr const size_t WD93_FREQUENCY = 1'000'000;

    /// Time limit to retrieve single byte from WD1793
    /// We must read the whole track during single disk spin (200ms), so we have just 114 t-states per byte
    static constexpr const size_t WD93_TSTATES_PER_FDC_BYTE = Z80_FREQUENCY / (MAX_TRACK_LEN * FDD_RPS);

    static constexpr const size_t WD93_REVOLUTIONS_TILL_MOTOR_STOP = 15;
    static constexpr const size_t WD93_TSTATES_TILL_MOTOR_STOP =
        Z80_FREQUENCY * WD93_REVOLUTIONS_TILL_MOTOR_STOP / FDD_RPS;

    /// The ID searches (Type I verify, Type II, READ ADDRESS) give up at the 6th index pulse
    /// (FD1793 / 1818VG93 die model, CNT = 6; the WD text says 4 revolutions, its flowcharts 5 index holes)
    static constexpr const size_t WD93_INDEX_PULSES_LIMIT_FOR_ID_SEARCH = 6;

    /// WD1772: the die model does not cover it, its limits are not verified
    static constexpr const size_t WD1772_REVOLUTIONS_LIMIT_FOR_INDEX_MARK_SEARCH = 5;
    static constexpr const size_t WD1772_REVOLUTIONS_LIMIT_FOR_TYPE2_INDEX_MARK_SEARCH = 4;

    /// Head settle: after the last step of a Type I command with V=1, and before a Type II/III command with E=1.
    /// Datasheet p.6: "an additional 15 milliseconds of head settling time [...] this time doubles to 30 ms for a
    /// 1 MHz clock". Every standard Spectrum interface clocks the chip at 1 MHz, so 30 ms is the normal value.
    static constexpr const size_t HEAD_SETTLE_MS_1MHZ = 30;
    static constexpr const size_t HEAD_SETTLE_MS_2MHZ = 15;

    /// How many WD1793 commands we support (used for array/table allocations)
    static constexpr const size_t WD93_COMMAND_COUNT = 11;

    // Decoded port addresses (physical address line matching done in platform port decoder)
    static constexpr const uint16_t PORT_1F = 0x001F;    // Write - command register; Read - state
    static constexpr const uint16_t PORT_3F = 0x003F;    // Track register
    static constexpr const uint16_t PORT_5F = 0x005F;    // Sector register
    static constexpr const uint16_t PORT_7F = 0x007F;    // Data register
    static constexpr const uint16_t PORT_FF = 0x00FF;    // Write - BETA128 system controller; Read - data and interrupt
                                                         // request bits from WD1793 (Bit6 - DRQ, bit7 - INTRQ)
    static constexpr const uint16_t PORT_7FFD = 0x7FFD;  // DOS lock mode. Bit4 = 0 - block; Bit4 = 1 - allow

    // Stepping rates from WD93 datasheet
    static constexpr const uint8_t STEP_TIMINGS_MS_1MHZ[] = {6, 12, 20, 30};
    static constexpr const uint8_t STEP_TIMINGS_MS_2MHZ[] = {3, 6, 10, 15};

    /// WD1772-00 (data sheet, docs/WD1793/datasheeets/WD177X-00): step rates of r1r0 at its 8 MHz clock, head settle
    /// of E / V, the spin-up of a Type I command with h = 0 and of every Type II / III command, and the motor timeout
    static constexpr const uint8_t STEP_TIMINGS_MS_1772[] = {6, 12, 2, 3};
    static constexpr const size_t HEAD_SETTLE_MS_1772 = 15;
    static constexpr const size_t SPIN_UP_REVOLUTIONS_1772 = 6;
    static constexpr const size_t MOTOR_OFF_REVOLUTIONS_1772 = 9;

    /// Register numbers of ReadRegister() / WriteRegister() (address lines A1 A0 of the chip)
    static constexpr const uint8_t REG_COMMAND_STATUS = 0;
    static constexpr const uint8_t REG_TRACK = 1;
    static constexpr const uint8_t REG_SECTOR = 2;
    static constexpr const uint8_t REG_DATA = 3;

    // Disk rotation and timing constants
    static constexpr const size_t DISK_ROTATION_PERIOD_TSTATES = Z80_FREQUENCY / FDD::DISK_REVOLUTIONS_PER_SECOND;
    static constexpr const size_t INDEX_STROBE_DURATION_TSTATES =
        DISK_ROTATION_PERIOD_TSTATES / 100 * 2;  // 2% of rotation period

    // Sleep mode: FDD enters sleep after 2 seconds of inactivity to save CPU
    static constexpr const size_t SLEEP_AFTER_IDLE_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds of inactivity

    /// endregion </Constants>

    /// region <ModuleLogger definitions for Module/Submodule>
public:
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DISK;
    const uint16_t _SUBMODULE = PlatformDiskSubmodulesEnum::SUBMODULE_DISK_FDC;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    std::vector<IWD1793Observer*> _observers;
    history::DeviceHistory<CommandRecord> _commandHistory{ "beta128", "FDC commands", kCommandHistorySize };

    PortDecoder* _portDecoder = nullptr;
    bool _chipAttachedToPortDecoder = false;

    WdVariant _variant = WdVariant::Wd1793;
    /// The drives on the controller's select lines (drive 0..3); null = no drive on that line. The Beta 128 controller
    /// uses coreState.diskDrives[], a card passes its own
    std::array<FDD*, 4> _drives{};
    /// The drives are coreState.diskDrives[] (the Beta 128 constructor): the destructor reaches them only through coreState
    bool _betaDrives = false;
    /// Selected while a card's latch selects no drive: no disk, so not ready and no index pulses
    std::unique_ptr<FDD> _noDrive;
    /// WD1772: the time the current spin-up completes (status bit 5 of Type I); SIZE_MAX = no spin-up done since MO
    /// last went high
    size_t _spinUpDoneAt = SIZE_MAX;

    FDD* _selectedDrive = nullptr;
    /// The drive selected when the last command started: its transfer pointers point into that drive's disk even
    /// after the program selects another one (onDiskChanged). Null = not known (after a TTD restore): any change clears
    FDD* _commandDrive = nullptr;

    // New WD93 state to migrate to
    WD93State _wd93State;

    // Counters to measure time intervals
    size_t _time = 0;           // Current time mark (in Z80 t-states)
    size_t _lastTime = 0;       // Time mark when process() was called last time
    int64_t _diffTime = 0;      // Difference between _time and _lastTime (_time - _lastTime)
    int64_t _delayTStates = 0;  // Delay between switching to the next state

    // WD93 internal state
    uint8_t _commandRegister = 0x00;  // WD1793 Command Register - Holds last command executed (full data byte)
    uint8_t _trackRegister = 0;       // WD1793 Track Register
    uint8_t _sectorRegister = 0;      // WD1793 Sector Register
    uint8_t _dataRegister = 0x00;     // WD1793 Data Register
    uint8_t _statusRegister = 0x00;   // WD1793 Status Register

    uint8_t _beta128Register = 0x00;  // Beta128 system register
    uint8_t _beta128status = 0x00;    // Beta128 status output: Data request (DRQ) and interrupt request (INTRQ) flags
    uint8_t _extStatus = 0x00;        // External status. Only HLD flag is supported

    // Beta128 state

    // Set when BETA128 register (port 0xFF) is written to
    // 0 - A, 1 - B, 2 - C, 3 - D
    uint8_t _drive = 0;    // Currently selected drive index [0..3]
    bool _sideUp = false;  // False - bottom side. True - top side

    /// Last FDD state published with NC_FDD_STATE_CHANGED (dedups the notification stream)
    FDDStateInfo _publishedFddState;
    bool _fddStatePublished = false;

    /// Post NC_FDD_STATE_CHANGED (drive, side, track, sector, motor...) if anything changed
    /// since the last post. Called at every mutation point; cheap when nothing changed.
    void notifyFDDStateChanged();

public:
    /// Current floppy state for UI consumers. Read once when a UI binds to the emulator;
    /// every later change arrives via NC_FDD_STATE_CHANGED (FDDStatePayload)
    FDDStateInfo getFDDState();

protected:

    // WD1793 state getters - moved to public section
    WD_COMMANDS _lastDecodedCmd = WD_CMD_RESTORE;  // Last command executed (decoded)
    uint8_t _lastCmdValue = 0x00;                  // Last command parameters (already masked)
    /// _lastCmdValue of a Force Interrupt that cut a Type II / III command short (FI has parameters in bits 3..0
    /// only): the status keeps that command's layout, the chip clears BUSY and leaves the other bits
    static constexpr uint8_t FI_KEEPS_COMMAND_STATUS = 0x80;
    WDSTATE _state = S_IDLE;

    WDSTATE _state2 = S_IDLE;
    std::queue<FSMEvent> _operationFIFO;  // Holds FIFO queue for scheduled state transitions (when WD1793 command
                                          // requires complex FSM flow)

    // Type 1 command params
    bool _loadHead = false;  // Determines if load should be loaded or unloaded during Type1 command
    bool _verifySeek =
        false;  // Determines if VERIFY (check for ID Address Mark) needs to be done after head positioning
    uint16_t _hapticSteps = 0;  // step pulses since TakeHapticSteps
    uint8_t _steppingMotorRate =
        6;  // Step period in ms of the current Type I command: STEP_TIMINGS_MS_1MHZ / STEP_TIMINGS_MS_2MHZ
            // by the r1r0 bits and the controller clock at the time of the step pulse

    // Controller clock and data separator (see fdc.h). Machine configuration: kept across a chip reset
    FdcClockPolicy _clockPolicy = FdcClockPolicy::Fixed1MHz;  // Who drives the clock (set by the machine)
    FdcClock _fdcClock = FdcClock::Clock1MHz;                  // Clock on CLK now (turbo VG phase / latch)
    FdcDataRate _dataRate = FdcDataRate::Rate250Kbps;          // Rate the data separator reads at
    // An ID search that found nothing at the current data rate (READ ADDRESS or a Type I verify) waits for its
    // index-hole limit. A latch that switches the separator rate meanwhile (Sprinter #BD) lets the chip see the
    // track's address marks: the search runs again at the new rate, keeping the original deadline. Not in the
    // chip's TTD blob: only a Latched machine changes the rate mid-command, and it carries these two in its own
    // blob (GetRateRetryState / RestoreRateRetry; the Sprinter's PLD blob)
    // The command register while a command runs is not protected: the microprogram branches on the bits written last.
    // _commandRegister stays the code the command started with (the status layout), this is the overwritten one
    bool _commandOverwritten = false;
    uint8_t _overwrittenCommand = 0;
    bool _masterReset = false;  // /MR held low by the Beta 128 system register
    // For 4 microwords after a command is written the host still reads the status and DRQ of before
    uint64_t _oldStatusUntil = 0;
    uint8_t _statusBeforeCommand = 0;
    bool _drqBeforeCommand = false;
    bool _tickAfterReset = false;  // /MR came in the second half of a step timer period (LeaveMasterReset)
    uint16_t _stepTickOffset = 0;  // the step timer ticks at _time = this, modulo its period; only /MR moves it
    bool _headLoadTiming = true;  // the HLT input: bit 3 of the Beta 128 system register, high without it
    uint8_t _pendingForceInterrupt = 0;  // a D0h..DFh command that waits (ForceInterruptWaits), 0 = none
    bool _readyFromHeadLoad = false;  // machine wiring, not chip state
    WDSTATE _rateRetryState = WDSTATE::S_IDLE;
    uint64_t _rateRetryDeadline = 0;
    // Time base in base (3.5 MHz) T-states also under a hardware CPU turbo (see updateTimeFromEmulatorState)
    bool _baseClockTimeBase = false;

    // Internal state for Type1 commands
    int8_t _stepDirectionIn = false;  // Head step direction. True - move head towards center cut (Step In). False -
                                      // move outwards to Track 0 (Step Out)
    size_t _stepCounter = 0;          // Count each head positioning step during current Type 1 command
    bool _headLoaded = false;

    // Type 2 command params
    uint16_t _sectorSize =
        256;  // Sector size in bytes (will be read from ID Address Mark during READ SECTOR command execution)
    uint8_t* _idamData = nullptr;
    uint8_t* _sectorData = nullptr;
    uint8_t* _rawDataBuffer = nullptr;  // Pointer to read/write data
    int32_t _bytesToRead = 0;           // How many more bytes to read from the disk
    int32_t _bytesToWrite = 0;          // How many more bytes to write to the disk
    bool _useDeletedDataMark = false;   // True = write F8 (Deleted Data Mark), False = write FB (Normal Data Mark)
    size_t _rawDataBufferIndex = 0;      // Current position in raw data buffer for track read/write
    uint16_t _crcAccumulator = 0xFFFF;   // CRC accumulator for track formatting operations
    DiskImage::Track* _writeTrackTarget = nullptr;  // Track being written by Write Track command (for reindexing)
    DiskImage::Sector* _currentSector = nullptr;    // Sector matched by the last ID search (Type II / READ ADDRESS)
    DiskImage::Track* _currentReadTrack = nullptr;  // Track backing _rawDataBuffer, for weak-byte lookups while reading
    size_t _writeTrackLength = DiskImage::RawTrack::RAW_TRACK_SIZE;  // Length of the track being written (WRITE TRACK)
    DiskImage::Encoding _writeTrackEncoding = DiskImage::Encoding::MFM;  // Density the track is being written with
    size_t _tstatesPerByte = WD93_TSTATES_PER_FDC_BYTE;  // Byte cell of the track in use (112 T MFM 6250, 224 T FM 3125)
    size_t _rotationalDelayTStates = 0;             // Byte cells between the head and the data field of the matched sector
    size_t _crcStartPosition = 0;        // Start position for CRC calculation (set on F5 sync byte)
    bool _writeTrackEscapeNext = false;  // WRITE TRACK: the byte after an F7 is written literally and joins the next CRC

    // FDD state
    // TODO: all timeouts must go to WD93State.counters
    bool _index = false;                    // Current state of index strobe
    bool _prevIndex = false;                // Previous state of index strobe
    uint64_t _lastIndexPulseStartTime = 0;  // T-state when the current index pulse started (0 if no active pulse)
    size_t _indexPulseCounter = 0;               // Index pulses counter
    size_t _waitIndexPulseCount = SIZE_MAX;      // Index pulse counter at start of S_WAIT_INDEX (SIZE_MAX = uninitialized)
    int64_t _motorTimeoutTStates =
        0;  // 0 - motor already stopped. >0 - how many ticks left till auto-stop (timeout is 15 disk revolutions)

    // TODO Remove temporary fields once switched to WD93State
    bool _drq_served = false;  // Type II and III commands have timeout for data availability in Data Register
    bool _lost_data = false;   // Type II and III commands have this error type if DRQ service time condition is not met
    bool _crc_error = false;   // Type II: Read Sector, Write Sector, Read Address commands can trigger CRC Error
    bool _record_not_found =
        false;  // Type II: Read Sector, Write Sector, Read Address commands can trigger the Record not Found error
    bool _write_fault = false;  // Write sector and Write Track commands can trigger Write Fault error
    bool _write_protect =
        false;  // All Type I as well as Write sector and Write Track commands can trigger a Write Protect error
    bool _seek_error = false;  // All Type I commands can trigger Seek Error

    // TODO: Remove temporary fields once switched to WD93State.signals
    bool _intrq_out = false;
    bool _drq_out = false;

    // Force Interrupt command conditions (I0-I3 bits)
    uint8_t _interruptConditions = 0;  // Stores the interrupt condition flags from the Force Interrupt command
    bool _prevReady = false;           // Previous drive ready state (for I0/I1 transition detection)

    // Debug logging state (instance-specific to avoid race conditions)
    uint64_t _lastDebugLogTime = 0;  // Last time debug log was printed (prevents log spam)

    // Sleep mode state - reduces CPU overhead when FDD is idle
    bool _sleeping = true;        // Start in sleep mode (wake on first port access)
    uint64_t _wakeTimestamp = 0;  // T-state when last port access occurred

    // Diff-gate cache for NC_FDC_STATE_CHANGED (see notifyFdcStateChanged) — holds the
    // last posted visible-state tuple so unchanged snapshots are not re-posted
    FdcNotifyCache _lastNotifiedFdcState;
    bool _fdcNotifyCacheValid = false;

    // Owning emulator id, parsed once for the payloads (it never changes)
    std::string _notifyEmulatorId;
    unreal::UUID _notifyEmulatorUuid;

    /// endregion </Fields>

    /// region <Properties>
public:
    FDD* getDrive()
    {
        return _selectedDrive;
    }
    void setDrive(FDD* drive)
    {
        _selectedDrive = drive;
    }

    /// The HLD output pin: the head is loaded (the Profi v3 board drops its turbo while it is high)
    bool IsHeadLoaded() const
    {
        if (_microcode)
            return MicrocodeHeadLoaded();
        return (_extStatus & SIG_OUT_HLD) != 0;
    }

    // Getters for WD1793 state and registers
    const WD93State& getState() const
    {
        return _wd93State;
    }
    WD_COMMANDS getLastDecodedCommand() const
    {
        return _lastDecodedCmd;
    }
    uint8_t getStatusRegister() const
    {
        return _statusRegister;
    }
    uint8_t getTrackRegister() const
    {
        return _trackRegister;
    }
    uint8_t getSectorRegister() const
    {
        return _sectorRegister;
    }
    uint8_t getDataRegister() const
    {
        return _dataRegister;
    }
    uint8_t getBeta128Status() const
    {
        return _beta128status;
    }
    uint8_t getCommandRegister() const
    {
        return _commandRegister;
    }
    uint8_t getBeta128Register() const
    {
        return _beta128Register;
    }
    /// Head step direction of the last step: true = in (toward the center)
    bool isStepDirectionIn() const
    {
        return _stepDirectionIn != 0;
    }
    /// Snapshot restore (SZX B128): the system register through its normal
    /// path (drive, side, reset), then the task registers as saved. No command
    /// is started, so BUSY and DRQ are dropped from the status (the format
    /// holds no command in flight)
    void RestoreSnapshotRegisters(uint8_t system, uint8_t track, uint8_t sector, uint8_t data, uint8_t status,
                                  bool stepIn);
    /// The same without the Beta 128 system register (a card controller: its latch is the card's)
    void RestoreTaskRegisters(uint8_t track, uint8_t sector, uint8_t data, uint8_t status, bool stepIn);
    /// Current state-machine state (DeviceState::Fdc report)
    WDSTATE getFSMState() const
    {
        return _state;
    }
    /// Bytes pending in the current Type II data transfer (report / diagnostics use)
    size_t getBytesToRead() const
    {
        return _bytesToRead;
    }
    /// Data-field size of the sector addressed by the current Type II command (report / diagnostics use)
    size_t getSectorSize() const
    {
        return _sectorSize;
    }
    /// True while a Type II command has a valid data buffer to feed (report / diagnostics use)
    bool hasRawDataBuffer() const
    {
        return _rawDataBuffer != nullptr;
    }
    /// Density selected through the Beta128 system register (report use)
    bool isDoubleDensityMode() const
    {
        return (_beta128Register & BETA_CMD_DENSITY) == 0;
    }
    uint8_t getSelectedDriveIndex() const
    {
        return _drive;
    }
    bool getSideUp() const
    {
        return _sideUp;
    }

    // Stateless command byte decoder - public so FDCStatePayload consumers can map
    // the raw _command snapshot byte to a WD_COMMANDS value
    static WD_COMMANDS decodeWD93Command(uint8_t value);
    /// The chip takes a written register within two microwords (8 us at 1 MHz) and has one input latch: a write that comes
    /// earlier replaces the one before. A board with a faster CPU whose own software writes a register and the command back
    /// to back has to keep them apart. True: a write waits until the chip has the one before it
    void SetRegisterWriteHold(bool on) { _holdRegisterWrites = on; }


    /// region <Controller clock and data rate>
    /// Select how the machine drives the clock. Fixed1MHz and AutoStepTurbo restart at 1 MHz; Latched keeps the
    /// current clock until the machine writes its latch (SetLatchedClock). The data rate is left unchanged.
    void SetClockPolicy(FdcClockPolicy policy);
    FdcClockPolicy GetClockPolicy() const { return _clockPolicy; }
    /// Clock on the CLK input right now (changes with the turbo VG phase or the latch)
    FdcClock GetClock() const { return _fdcClock; }
    /// Rate of the data separator: only tracks recorded at this rate can be read
    FdcDataRate GetDataRate() const { return _dataRate; }
    void SetDataRate(FdcDataRate rate);
    /// Machine latch (Latched policy only): clock and separator rate switch together, e.g. Sprinter
    /// OUT (#BD),#21 = 2 MHz + 500 kbit/s. Returns false (and changes nothing) under any other policy
    bool SetLatchedClock(FdcClock clock, FdcDataRate rate);
    /// The READY pin wired to HLD (every Beta 128 board): the drive is ready while the head is loaded, so a Type I command
    /// with h = 0 and the idle head unload make it NOT READY. Off: ready with a disk and the motor on
    void SetReadyFromHeadLoad(bool on);
    bool IsReadyFromHeadLoad() const { return _readyFromHeadLoad; }
    /// The chip's time keeps 3.5 MHz T-states under a hardware CPU turbo (a machine with an FDC clock of its
    /// own; the Sprinter sets it). Off by default: the frame's CPU clocks are taken as they are
    void SetBaseClockTimeBase(bool on) { _baseClockTimeBase = on; }
    bool IsBaseClockTimeBase() const { return _baseClockTimeBase; }
    /// The ID search a rate switch would run again (_rateRetryState, a WDSTATE; 0 = none) and its
    /// deadline. Not in the chip's TTD blob (its layout is shared by every Beta machine): a Latched
    /// machine carries it in its own state (Sprinter: the PLD blob)
    uint8_t GetRateRetryState() const { return static_cast<uint8_t>(_rateRetryState); }
    uint64_t GetRateRetryDeadline() const { return _rateRetryDeadline; }
    void RestoreRateRetry(uint8_t state, uint64_t deadline)
    {
        _rateRetryState = static_cast<WDSTATE>(state);
        _rateRetryDeadline = deadline;
    }

    /// The command in flight beyond the chip's TTD blob (TTDSaveState): the queued steps (by tag), where the
    /// transfer pointers point (disk track + offset into its stream; the read-track noise), the sector and
    /// tracks in use, the byte cell and rotational delay, a waiting Force Interrupt, the rate-retry search.
    /// Lets a restore in the middle of a command - an ID search, a sector half read - continue on the same
    /// byte. Separate from the blob, whose 254-byte layout is shared by every Beta machine's recordings
    /// (debugger/ttd/ttdwd1793context.h). Load it after TTDLoadState (which empties the queue)
    static constexpr size_t kTransferContextSize = 112;
    void SaveTransferContext(uint8_t* dst) const;
    void LoadTransferContext(const uint8_t* src);
    /// The TTD blob's size (TTDStateSize): registers, FSM, counters, four drives
    static constexpr size_t kTtdStateSize = 254;
    /// State a card controller keeps beyond the blob, whose layout the Beta recordings share: the WD1772's spin-up
    /// deadline (status bit 5) and "no drive on the select lines" (the blob restores the last drive index). A card's
    /// own TTD blob carries them and puts them back after TTDLoadState, without touching motor or drives
    size_t SpinUpDoneAt() const
    {
        return _spinUpDoneAt;
    }
    void RestoreSpinUpDoneAt(size_t time)
    {
        _spinUpDoneAt = time;
    }
    bool NoDriveSelected() const
    {
        return _selectedDrive == _noDrive.get();
    }
    void RestoreNoDriveSelected();
    /// Rate the chip writes at: derived from its clock (datasheet p.19, "all times double when CLK = 1 MHz")
    static FdcDataRate WriteRateForClock(FdcClock clock)
    {
        return clock == FdcClock::Clock2MHz ? FdcDataRate::Rate500Kbps : FdcDataRate::Rate250Kbps;
    }
    /// Machine default combined with the [Beta128] TurboVG= override (-1 = machine default, 0 = off, 1 = on).
    /// A Latched machine keeps its latch whatever the override says
    static FdcClockPolicy ResolveClockPolicy(FdcClockPolicy machineDefault, int turboVgOverride);
    static const char* ClockPolicyName(FdcClockPolicy policy);
    /// Step period in T-states for r1r0 at the current clock (6/12/20/30 ms at 1 MHz, 3/6/10/15 ms at 2 MHz)
    size_t StepPeriodTStates(uint8_t rateIndex) const;
    /// ... in ticks of the step timer: 3, 6, 10, 15
    size_t StepPeriodTicks() const { return STEP_TIMINGS_MS_1MHZ[LiveCommand() & 0b0000'0011] / 2; }
    /// Head settle in T-states at the current clock (30 ms at 1 MHz, 15 ms at 2 MHz)
    size_t HeadSettleTStates() const;
    /// endregion </Controller clock and data rate>
    /// endregion </Properties>

    /// region <Constructors / destructors>
public:
    /// The Beta 128 controller: a WD1793 with the four drives of coreState.diskDrives[] (created here), history `beta128`
    WD1793(EmulatorContext* context);
    /// A controller of a card: the variant, the card's drives (not owned, null = no drive on that select line) and the id
    /// of its command history (unique per machine, e.g. `plusd`). Ports are the card's: it calls ReadRegister() /
    /// WriteRegister(), selectDriveLine() and setSide()
    WD1793(EmulatorContext* context, WdVariant variant, const std::array<FDD*, 4>& drives, const char* historyId);
    virtual ~WD1793();
    /// endregion </Constructors / destructors>

    /// region <Microcode engine (wd1793microcode.cpp)>
    /// The feature `fdcmicrocode`: the chip runs its own microprogram (microcodefdc.h) instead of this class's state
    /// machine. This class stays the interface: ports, messages, observers, history, and the registers as last seen.
    /// It sleeps meanwhile: the engine costs nothing per instruction and is brought up to the time whenever something
    /// touches the chip. A switch keeps the registers; a command in flight is dropped. Not for the WD1772
public:
    void SetMicrocode(bool on);
    /// The engine, nullptr while the state machine runs
    MicrocodeFdc* Microcode();
    const MicrocodeFdc* Microcode() const;
    /// Follow the feature (FeatureManager::onFeatureChanged, Core)
    void ApplyConfiguration();

protected:
    friend class Wd1793MicrocodeHost;
    std::unique_ptr<Wd1793MicrocodeHost> _microcode;
    bool _holdRegisterWrites = false;  ///< the board gives the chip time between two register writes (SetRegisterWriteHold)
    unsigned _statusReads = 0;     ///< in a row, without another access: a loop that waits for BUSY to go
    bool _fastDiskChosen = true;  ///< the feature's switch, for the polls: off needs no look at the rest

    uint8_t MicrocodeRead(uint8_t reg);
    void MicrocodeWrite(uint8_t reg, uint8_t value);
    uint8_t MicrocodeReadSystem();
    void MicrocodeWriteSystem(uint8_t value);
    void MicrocodeSkipWait();
    bool MicrocodeDrain(const std::function<void(uint8_t byte)>& consumer);
    /// Up to now, and what the emulator shows of the chip after it
    void MicrocodeCatchUp();
    void MicrocodeSync();
    void MicrocodeBoardChanged();
    void MicrocodeDiskChanged();
    /// The registers, in this class or in the engine, become an idle chip's
    void MicrocodeSetIdle();
    bool MicrocodeHeadLoaded() const;
    bool MicrocodeTypeOneStatus() const;
    uint8_t MicrocodePeek(uint8_t reg) const;
    /// endregion </Microcode engine>

    /// region <Methods>
public:
    virtual void reset() override;
    void internalReset();

    void process();
    void ejectDisk();
    /// A drive's disk was inserted or ejected (FDD callback): drop every
    /// pointer into the previous image before its owner releases it
    void onDiskChanged(FDD* drive);
    
    // Observer support for analyzers
    void addObserver(IWD1793Observer* observer);
    void removeObserver(IWD1793Observer* observer);

    /// The command history (off / ring / capture / stream; registered in the context's histories as `beta128`)
    history::DeviceHistory<CommandRecord>& CommandHistory()
    {
        return _commandHistory;
    }
    const history::DeviceHistory<CommandRecord>& CommandHistory() const
    {
        return _commandHistory;
    }
    /// Register access by number (REG_*): what the chip does on a read / write with A1 A0 = reg. The Beta 128 ports
    /// map onto these; a card decodes its own ports and calls them
    uint8_t ReadRegister(uint8_t reg);
    void WriteRegister(uint8_t reg, uint8_t value);
    /// What ReadRegister would return, without its side effects (no INTRQ / DRQ clear, no state advance): debugger
    uint8_t PeekRegister(uint8_t reg) const;
    /// The status register shows the Type I layout (index, track 0, head loaded in bits 1, 2, 5): after a Type I
    /// command, and after a Force Interrupt that found no command running or a Type I one. A Force Interrupt that cut a
    /// Type II / III command short leaves that command's layout (FD1793 die model)
    bool HasTypeOneStatus() const;

    WdVariant Variant() const
    {
        return _variant;
    }
    bool Is1772() const
    {
        return _variant == WdVariant::Wd1772;
    }
    /// The drive on select line `index` (0..3), null when none
    FDD* DriveAt(uint8_t index) const;
    /// The card's drive select latch: line 0..3, or -1 = no drive selected (the +D with both select bits low)
    void selectDriveLine(int drive);
    /// The card's side select latch (the WD1772 has no side output)
    void setSide(bool side1);
    /// The card's /DDEN line (the DISCiPLE's control latch bit 2; the +D ties it low): true = single density (FM).
    /// Kept in the density bit of the Beta 128 register image, which the TTD blob carries
    void setDensityLine(bool singleDensity);
    /// endregion </Methods>

    /// region <Helper methods>
protected:
    void processBeta128(uint8_t value);
    void selectDrive(uint8_t drive);
    /// The separator rate changed during a waiting ID search: run it again (see _rateRetryState)
    void retrySearchAtNewRate();
    /// Delay until the end of a not-found ID search: `full` normally; on a rate retry the rest of the first deadline
    size_t notFoundDelay(WDSTATE search, size_t full);

    /// T-states from now until the given ID search gives up
    size_t SearchTimeoutTStates(WDSTATE search) const;
    void processFDDMotorState();
    void processFDDIndexStrobe();
    void prolongFDDMotorRotation();
    void processCountersAndTimeouts();
    void processForceInterruptConditions();  // Monitor Force Interrupt I0/I1 conditions
    void startFDDMotor();
    void stopFDDMotor();
    void loadHead();
    void unloadHead();
    uint8_t getStatusRegister();
    bool isReady();

    // Sleep mode management - reduces CPU overhead when FDD is idle
    void wakeUp();          // Wake FDD from sleep mode
    void enterSleepMode();  // Put FDD into sleep mode
    void setSleeping(bool sleeping);  // the one writer of _sleeping: an edge card's step work follows it
    bool isSleeping() const
    {
        return _sleeping;
    }

    // Post NC_FDC_STATE_CHANGED (FDCStatePayload) when any display-relevant value
    // changed since the last post. Diff-gated: unchanged snapshots post nothing.
    void notifyFdcStateChanged();
    /// endregion </Helper methods>

    /// region <Command handling
protected:
    static bool isType1Command(uint8_t command);
    static bool isType2Command(uint8_t command);
    static bool isType3Command(uint8_t command);
    static bool isType4Command(uint8_t command);
    static uint8_t getWD93CommandValue(WD1793::WD_COMMANDS command, uint8_t value);
    void processWD93Command(uint8_t value);

    uint8_t getPositioningRateForType1CommandMs(uint8_t command);

    // WD93 Command handlers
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

    // Command group related
    void startType1Command();
    void startType2Command();
    void startType3Command();
    void endCommand();

    void type1CommandVerify(size_t words);


    /// Type II/III: continue to nextState, after the head settle delay when E=1
    void ContinueAfterHeadSettle(WDSTATE nextState);

    /// READ TRACK at a mismatched data rate: one revolution of deterministic noise
    std::vector<uint8_t> _readTrackNoise;
    static uint32_t NoiseSeed(size_t cylinder, uint8_t side);
    void FillReadTrackNoise(uint32_t seed, size_t length);
    /// READ TRACK: the bytes the chip assembles in one revolution and the channel cell each one is ready at. Rebuilt
    /// from the track by a TTD restore
    std::vector<uint8_t> _readTrackStream;
    std::vector<uint32_t> _readTrackCells;
    void BuildReadTrackStream(const DiskImage::Track& track);
    bool IsReadTrackStream() const
    {
        return _rawDataBuffer && !_readTrackStream.empty() && _lastDecodedCmd == WD_CMD_READ_TRACK &&
               _rawDataBuffer >= _readTrackStream.data() &&
               _rawDataBuffer <= _readTrackStream.data() + _readTrackStream.size();
    }
    /// T-states left of the revolution a track command runs in; 0 when it is just over
    size_t UntilRevolutionEnd() const
    {
        const size_t left = DISK_ROTATION_PERIOD_TSTATES - _time % DISK_ROTATION_PERIOD_TSTATES;
        return left < DISK_ROTATION_PERIOD_TSTATES / 2 ? left : 0;
    }
    /// T-states until the given byte of the stream is ready (past its end: until the index pulse)
    size_t ReadTrackDelay(size_t index) const;
    static constexpr size_t READ_TRACK_DRQ_TSTATES = 10;  // from the last cell of a byte to its DRQ (die model: 3 us)
    uint32_t _readTrackNoiseSeed = 0;  ///< the seed of _readTrackNoise (a TTD restore regenerates it)

    /// A queued command step from its tag (FifoKind); the drive by index, and back
    FSMEvent MakeFifoEvent(const FifoTag& tag);
    uint8_t DriveIndexOf(const FDD* drive) const;
    /// The media slot of the selected drive: where guest writes are reported (FloppyDriveSlot::NoteSlotWrite)
    std::string SlotIdOfSelectedDrive() const;
    /// WD1772: the spin-up wait in front of a command that started with the motor off; the status as the 1772 shows it
    void applySpinUp1772(uint8_t command, bool motorWasOn);
    uint8_t Status1772(uint8_t status) const;
    /// The four Beta 128 drives, created in coreState.diskDrives[] (the default constructor)
    static std::array<FDD*, 4> CreateBetaDrives(EmulatorContext* context);

    /// endregion </Command handling>

    /// region <State machine handlers>
protected:
    std::vector<FSMHandler> _stateHandlers;

    void processIdle();
    void processWait();
    void processFetchFIFO();
    void processStep();
    void processVerify();
    void processSearchID();

    /// Density selected by the host through Beta-128 port #FF bit 6 (0 = MFM / double, 1 = FM / single)
    bool isDoubleDensity() const { return (_beta128Register & BETA_CMD_DENSITY) == 0; }
    DiskImage::Encoding controllerEncoding() const
    {
        return isDoubleDensity() ? DiskImage::Encoding::MFM : DiskImage::Encoding::FM;
    }

    /// The data separator locks only onto a track recorded at its own rate; any other track shows no address
    /// marks at all (Record Not Found / Seek Error after the revolution limit)
    bool DataRateMatches(const DiskImage::Track& track) const
    {
        return track.RecordedDataRate() == _dataRate;
    }

    /// Byte cell duration for the given track: one revolution (200 ms) spread over its bytes.
    /// 6250-byte MFM track => 112 T-states (32 us), 3125-byte FM track => 224 T-states (64 us).
    size_t byteCellTStates(const DiskImage::Track& track) const
    {
        const size_t bytes = track.rawSize() ? track.rawSize() : MAX_TRACK_LEN;
        return DISK_ROTATION_PERIOD_TSTATES / bytes;
    }

    /// The byte time of the controller itself (writes, no track under a separator): 32 us MFM / 64 us FM at 1 MHz
    size_t ControllerByteTStates() const
    {
        const size_t mfm = _fdcClock == FdcClock::Clock2MHz ? WD93_TSTATES_PER_FDC_BYTE / 2 : WD93_TSTATES_PER_FDC_BYTE;
        return isDoubleDensity() ? mfm : 2 * mfm;
    }

    /// WRITE SECTOR, in bytes (FD1793 die model): the DRQ from the ID address mark (4 ID bytes, 2 CRC, 2 of the gap),
    /// the check of the first byte after it, the first data byte after the check
    static constexpr size_t WRITE_TRACK_REQUEST_WORDS = 18;  // WRITE TRACK: from the end of the settle to its first DRQ
    static constexpr size_t WRITE_REQUEST_BYTES = 1 + 6 + 2;
    static constexpr size_t WRITE_CHECK_BYTES = 8;
    static constexpr size_t WRITE_CHECK_TO_DATA_BYTES = 28;

    /// Duration of microwords (4 CLK in MFM, 8 in FM): the microprogram's own time. The WD1772 has another program
    size_t MicrowordsTStates(size_t words) const
    {
        return Is1772() ? 0 : words * (ControllerByteTStates() / 8);
    }

    /// The step timer: a free running tick every 2 ms at 1 MHz, the microprogram counts ticks. T-states from now until
    /// the given number of ticks has passed, counted from `after` T-states ahead
    size_t StepTicksTStates(size_t ticks, size_t after = 0) const
    {
        const size_t period = _fdcClock == FdcClock::Clock2MHz ? STEP_TICK_TSTATES_1MHZ / 2 : STEP_TICK_TSTATES_1MHZ;
        // + 1: a delay runs out a T-state early (transitionFSMWithDelay), and at that T-state the tick is still to come:
        // the next wait would count it once more
        return after + period - (_time + period - _stepTickOffset % period + after) % period + (ticks - 1) * period + 1;
    }
    static constexpr size_t STEP_TICK_TSTATES_1MHZ = 2 * TSTATES_PER_MS;
    static constexpr size_t HEAD_SETTLE_TICKS = 15;

    /// The ID search needs this much of the preamble and sync before an ID address mark to see it
    size_t IdSearchLeadBytes() const { return Is1772() ? 0 : (isDoubleDensity() ? 8 : 3); }

    /// Fast disk loading armed (feature on, TR-DOS paged in): FDC timing is compressed
    bool isFastDiskArmed() const;

    /// Compressed FDC timings used while armed. Command start BUSY window and the E=1 settle stay authentic.
    static constexpr size_t FAST_STEP_TSTATES = 70;       // ~20 us head step (Xpeccy VG_TURBO_STEP)
    static constexpr size_t FAST_BYTE_CELL_TSTATES = 32;  // per-byte transfer cell
    static constexpr size_t FAST_CRC_TSTATES = 64;
    size_t _fastDrqHold = 0;  // T-states left before an unread byte is declared lost (fast mode)

    /// Delay for a transition while armed; unchanged for states that must stay authentic
    size_t fastDelay(WDSTATE nextState, size_t authentic) const
    {
        switch (nextState)
        {
            case WDSTATE::S_STEP:
            case WDSTATE::S_STEP_START:
            case WDSTATE::S_STEP_TRACK:
            case WDSTATE::S_STEP_TRACK0:
            case WDSTATE::S_STEP_NEXT:
                return authentic < FAST_STEP_TSTATES ? authentic : FAST_STEP_TSTATES;
            case WDSTATE::S_VERIFY:
                return 1;
            case WDSTATE::S_READ_BYTE:
                return authentic < FAST_BYTE_CELL_TSTATES ? authentic : FAST_BYTE_CELL_TSTATES;
            case WDSTATE::S_READ_CRC:
                return authentic < FAST_CRC_TSTATES ? authentic : FAST_CRC_TSTATES;
            default:
                return authentic;
        }
    }

    /// T-states until the data field of sector passes under the head (rotational latency of a Type II command)
    size_t rotationalDelayToData(const DiskImage::Track& track, const DiskImage::Sector& sector) const
    {
        if (isFastDiskArmed())
        {
            // Rotation teleport (UnrealSpeccy find_marker / Xpeccy+ turbo): sector served in ~100 T-states
            return 100;
        }
        const size_t bytes = BytesToId(track, sector) + (sector.hasData ? (sector.dataOffset - sector.idamOffset) : 0);
        return bytes * byteCellTStates(track) + ByteAngleTStates(track);
    }

    /// Bytes until the ID address mark of the sector, a whole revolution more when its preamble is already past
    size_t BytesToId(const DiskImage::Track& track, const DiskImage::Sector& sector) const
    {
        const size_t bytes = track.bytesUntil(sector, headByteOffset(track));
        return bytes < IdSearchLeadBytes() ? bytes + track.rawSize() : bytes;
    }

    /// Correction of a delay counted in whole bytes from the byte under the head: the part of it already past, and the
    /// microwords from the end of the last byte to the action
    int64_t ByteAngleTStates(const DiskImage::Track& track) const
    {
        if (Is1772())
            return 0;
        return static_cast<int64_t>(MicrowordsTStates(4)) -
               static_cast<int64_t>(_time % DISK_ROTATION_PERIOD_TSTATES % byteCellTStates(track));
    }

    /// T-states until a WRITE SECTOR on this sector raises its first DRQ
    size_t RotationalDelayToWriteRequest(const DiskImage::Track& track, const DiskImage::Sector& sector) const
    {
        if (isFastDiskArmed())
            return 100;
        if (Is1772())
            return rotationalDelayToData(track, sector);
        return (BytesToId(track, sector) + WRITE_REQUEST_BYTES) * byteCellTStates(track) + ByteAngleTStates(track);
    }

    /// Head position on the track (stream offset) derived from the disk rotation phase
    /// @param track Track under the head (its rawSize() defines the bytes per revolution)
    size_t headByteOffset(const DiskImage::Track& track) const
    {
        const size_t phase = _time % DISK_ROTATION_PERIOD_TSTATES;  // T-states since the last index pulse
        return static_cast<size_t>((static_cast<uint64_t>(phase) * track.rawSize()) / DISK_ROTATION_PERIOD_TSTATES);
    }

    /// Locate the sector a Type II command (READ / WRITE SECTOR) addresses on the given track:
    /// cylinder must equal the track register, side must match when the side-compare flag is set,
    /// sector number must equal the sector register. Search starts at the current head position.
    /// @return Matched sector with a data field, or nullptr (Record Not Found / CRC error flags set)
    DiskImage::Sector* locateSectorForType2(DiskImage::Track* track, uint8_t cylinder, uint8_t sectorNo);

    /// True when the current track carries a sector with the given number (multi-sector continuation check)
    bool hasSectorOnCurrentTrack(uint8_t sectorNo);
    void processReadSector();
    void processReadTrack();
    void processWriteTrack();
    void processReadByte();
    void processWriteSector();
    void processWriteByte();
    void processReadCRC();
    void processWriteCRC();
    void processWaitIndex();
    void processEndCommand();
    void processStepStart();
    /// The bits the microprogram branches on now
    uint8_t LiveCommand() const { return _commandOverwritten ? _overwrittenCommand : _commandRegister; }
    /// A command written while another one runs: it does not start, its bits steer the running one
    void OverwriteCommand(uint8_t value);
    /// Words 023-027 and 161: what an ID search is for, by the command register as it is now
    /// @param settled right after the head settle, where READ / WRITE TRACK and the write protect are still tested
    void DispatchSearch(bool settled = true);
    void BeginSectorWrite();
    void BeginTrackWrite();
    /// /MR low: the chip stops where it is; high again: it runs RESTORE at the slowest rate
    void EnterMasterReset();
    void LeaveMasterReset();
    /// The chip is in microwords that take no interrupt: a Force Interrupt written now waits
    bool ForceInterruptWaits() const;
    /// ... and acts once they are over
    void TakePendingForceInterrupt();
    void RestartIntrq();
    void processStepTrack();
    void processStepTrack0();
    /// The track register as a read finds it, in the middle of its serial increment too
    uint8_t TrackRegisterSeen(int64_t ahead = 0) const;  // as it will be that many microwords later
    /// The same for the sector register between two sectors of a multiple-sector command
    uint8_t SectorRegisterSeen() const;
    /// The chip's +1 / -1 of the track and sector registers, after the given number of its microwords
    uint8_t SerialIncrement(uint8_t value, bool up, int words = SERIAL_INCREMENT_WORDS) const;
    static constexpr int SERIAL_INCREMENT_WORDS = 64;
    void processWriteProtected();
    void processStepNext();
    void processWriteTrackRequest();
    /// T-states until the next byte of WRITE TRACK is due
    size_t WriteTrackDelay() const;
    void processWriteTrackCheck();
    void processWriteSectorCheck();
    void processSearchFailed();
    void ProcessRestoreStart();
    void ProcessStepRate();
    void ProcessStepRateR0();
    void ProcessSearchNext();

    /// @brief Check if there are more actions in the FIFO queue
    bool hasMoreFIFOActions()
    {
        return !_operationFIFO.empty();
    }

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
        if (isFastDiskArmed())
        {
            delayTStates = fastDelay(nextState, delayTStates);
        }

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

    void transitionFSMWithDelay(FSMEvent nextStateEvent, size_t delayTStates)
    {
        WDSTATE nextState = nextStateEvent.getState();

        /// region <Debug logging>
        if (_logger && _logger->GetLevel() <= LoggerLevel::LogInfo)
        {
            std::string delayNote =
                StringHelper::Format(" delay(%d | %d ms)", delayTStates, convertTStatesToMs(delayTStates));
            std::string message = StringHelper::Format("  %s -> %s %s", WDSTATEToString(_state).c_str(),
                                                       WDSTATEToString(nextState).c_str(), delayNote.c_str());
            MLOGINFO(message.c_str());
        }
        /// endregion </Debug logging>

        nextStateEvent.executeAction();

        _state2 = nextState;
        _delayTStates = delayTStates - 1;
        _state = WDSTATE::S_WAIT;  // Keep FSM in wait state until delay time elapsed
    }

    void processClockTimings()
    {
        // Decouple time sync with the emulator state. Unit tests override updateTimeFromEmulatorState(); as dummy stub
        updateTimeFromEmulatorState();

        _diffTime = std::abs((int64_t)(_time - _lastTime));

        // If we're waiting more than 15 disk revolutions - something goes wrong on Z80 side,
        // and we need to recover into
        if (_diffTime > (int64_t)(Z80_FREQUENCY * 15 / FDD_RPS))
        {
            // TODO: handle the case
            // throw std::logic_error("Not implemented yet");
        }

        // Update last call time
        _lastTime = _time;
    }

    /// Get current time mark from emulator state.
    /// The chip has its own clock: its T-states are 3.5 MHz ones whatever the CPU runs at. Under a hardware
    /// CPU turbo (hw_turbo_ratio_applied N: ATM 14 MHz, Sprinter 21 MHz) Z80::t counts N CPU clocks per base
    /// T-state inside the frame. With SetBaseClockTimeBase(true) it is scaled back (the Sprinter: without it
    /// the disk spins N times too fast and the BIOS density probe sees Record Not Found before its own
    /// time-out; fdc-clock-and-data-rate research question 7). Other machines keep the plain sum for now: the
    /// switch changes their TTD captures under turbo (ATM3), a separate change with its own re-recording
    virtual void updateTimeFromEmulatorState()
    {
        const EmulatorState& state = _context->emulatorState;
        const uint64_t totalTime = state.t_states;
        uint64_t frameTime = _context->pCore->GetZ80()->t;
        // The microcode engine always runs on the base clock, as the chip does
        if ((_baseClockTimeBase || _microcode) && (state.hw_turbo_ratio_applied > 1 || state.hw_clock_den_applied > 1))
        {
            frameTime = state.AudioTstate(static_cast<uint32_t>(frameTime));   // ratio and the denominator (Profi hi-res)
        }
        _time = totalTime + frameTime;
    }

    /// Reset internal time marks
    void resetTime()
    {
        _time = 0;
        _lastTime = 0;
        _diffTime = 0;
    };

    /// Provide value stored in Data Register and update access flag
    uint8_t readDataRegister()
    {
        uint8_t result = _dataRegister;

        // The read clears DRQ, but a write command still has no byte (the write_ready flip-flop of the die model)
        if (Is1772() || (_lastDecodedCmd != WD_CMD_WRITE_SECTOR && _lastDecodedCmd != WD_CMD_WRITE_TRACK))
            _drq_served = true;
        _drqBeforeCommand = false;
        clearDrq();

        return result;
    }

    void writeDataRegister(uint8_t value)
    {
        _dataRegister = value;

        // If we're on Read or Write operation and data was requested by asserting DRQ - we need to mark that request
        // fulfilled
        _drq_served = true;
        _drqBeforeCommand = false;
        clearDrq();
    }

    /// endregion </State machine handlers>

    /// region <Emulation events>
public:
    void handleFrameStart();
    /// Called after every instruction (MainLoop::OnCPUStep): asleep it is one test here, no call
    void handleStep()
    {
        if (!_sleeping)
            handleStepAwake();
    }
    /// handleStep would not act at this step: asleep, or idle with the motor off (it only counts toward sleep).
    /// A CPU engine may then run idle steps without it (Z80::IdleStepsInert)
    bool IsStepInert() const
    {
        return _sleeping || (_state == S_IDLE && _motorTimeoutTStates <= 0);
    }
    /// Asleep: handleStep returns at once. Awake and inert, it still stamps its time on every step (handleStepAwake)
    bool IsAsleep() const { return _sleeping; }
    void handleFrameEnd();
    /// The head's step pulses since the last call (haptics: the drive's mechanics, HapticDriveFrame), with the step
    /// period of the last one in ms; counted always, one increment per pulse
    uint16_t TakeHapticSteps(uint8_t& stepMs)
    {
        const uint16_t steps = _hapticSteps;
        _hapticSteps = 0;
        stepMs = _steppingMotorRate;
        return steps;
    }
    /// handleStep's work while the controller is awake
    void handleStepAwake();
    /// endregion </Emulation events>

    /// region <PortDevice interface methods>
public:
    uint8_t portDeviceInMethod(uint16_t port) override;
    void portDeviceOutMethod(uint16_t port, uint8_t value) override;
    /// endregion </PortDevice interface methods>

    /// region <Ports interaction>
public:
    bool attachToPorts();
    void detachFromPorts();
    /// endregion </Ports interaction>

    /// region <Debug methods>
public:
    std::string dumpStatusRegister(WD_COMMANDS command);
    std::string dumpBeta128Register();
    std::string dumpCommand(uint8_t value) const;
    std::string dumpStep();
    std::string dumpFullState();
    std::string dumpIndexStrobeData(bool skipNoTransitions = true);

    static inline size_t convertTStatesToMs(size_t tStates)
    {
        size_t result = tStates / TSTATES_PER_MS;

        return result;
    }

    static inline double convertTStatesToMsFloat(size_t tStates)
    {
        double result = (double)tStates / (double)TSTATES_PER_MS;

        return result;
    }
    /// endregion </Debug methods>

    /// region <TTDSerializable interface (P1.5 — parent TDD §6.4, §4 row 4)>
    ///
    /// Per parent TDD §4 row 4: "FDC internal state (state machine phase,
    /// track/sector regs, DRQ/INTRQ timers) must be fully serialized".
    /// Per parent TDD §17 the budget for WD1793 + 4×FDD is ~300 B.
    ///
    /// The blob covers the WD1793 controller proper AND the four FDD
    /// positions, since the controller owns the drives (they live in
    /// coreState.diskDrives[] but are created by the WD1793 ctor and only
    /// meaningful in conjunction with the controller state machine).
    ///
    /// v1 limitations (per TDD §12.2, accepted for read-only workloads):
    ///   - `_operationFIFO` closures (std::function<void()>) are not
    ///     serializable. The FIFO is cleared on load. Frames captured
    ///     mid-command may produce glitched FSM progression after restore.
    ///     Read-only workloads (vast majority of demos) idle the FDC between
    ///     frames, so this is rarely hit. Phase 2 silent-replay-aware restore
    ///     addresses the remaining cases.
    ///   - Disk writes invalidate the session entirely (TDD §12.2).
    ///   - Pointer fields into disk image data (_rawDataBuffer, _idamData,
    ///     _sectorData, _writeTrackTarget) are not restored; they are
    ///     re-established by the next command setup. _selectedDrive is
    ///     re-resolved from the restored _drive index via coreState.
    size_t TTDStateSize() const override;
    void   TTDSaveState(uint8_t* dst) const override;
    void   TTDLoadState(const uint8_t* src) override;

    /// Identity used by TTDPeripheralRegistry. Without it the base class
    /// returns PeripheralId::Count and the device cannot be indexed in a
    /// checkpoint's blob map.
    ttd::PeripheralId TTDPeripheralId() const override { return ttd::PeripheralId::BetaDisk; }
    std::string TTDDeviceName() const override { return "WD1793"; }
    /// The engine's device table names it after the interface it drives
    ttd::TTDDeviceDescriptor TTDDescribe() const override
    {
        ttd::TTDDeviceDescriptor d = ttd::TTDSerializable::TTDDescribe();
        d.instance = "betadisk";
        // The controller's clocks advance with emulated time (the layout table in wd1793.cpp): _time at 22, _lastTime
        // at 30, and the motor's countdown _motorTimeoutTStates at 114 - time fields (measured 2026-10-09: all three
        // move every frame while the controller is clocked)
        d.timeFields = {{22, 8}, {30, 8}, {114, 8}};
        return d;
    }
    /// The controller's layout as named fields (the table in wd1793.cpp) and the four drives under "fdd[n].";
    /// its clocks, delays, index pulses and the motor countdown are counters. The +D card appends them at its offset
    static void TTDFields(ttd::TTDStateFieldList& out, const std::string& prefix, uint32_t base);
    void TTDDescribeFields(ttd::TTDStateFieldList& out) const override { TTDFields(out, "", 0); }
    /// endregion </TTDSerializable interface>
};

//
// Code Under Test (CUT) wrapper to allow access to protected and private properties and methods for unit testing /
// benchmark purposes
//
#ifdef _CODE_UNDER_TEST

class WD1793CUT : public WD1793
{
public:
    WD1793CUT(EmulatorContext* context) : WD1793(context) {};
    WD1793CUT(EmulatorContext* context, WdVariant variant, const std::array<FDD*, 4>& drives, const char* historyId)
        : WD1793(context, variant, drives, historyId) {};

    using WD1793::_portDecoder;
    using WD1793::_selectedDrive;

    using WD1793::_commandRegister;
    using WD1793::_lastCmdValue;
    using WD1793::_lastDecodedCmd;

    using WD1793::_beta128Register;
    using WD1793::_beta128status;
    using WD1793::_dataRegister;
    using WD1793::_sectorRegister;
    using WD1793::_statusRegister;
    using WD1793::_trackRegister;

    using WD1793::_drive;
    using WD1793::_sideUp;
    using WD1793::_publishedFddState;
    using WD1793::_fddStatePublished;
    using WD1793::processBeta128;
    using WD1793::notifyFDDStateChanged;

    using WD1793::_delayTStates;
    using WD1793::_state;
    using WD1793::_state2;

    using WD1793::_diffTime;
    using WD1793::_lastTime;
    using WD1793::_time;

    using WD1793::_motorTimeoutTStates;
    using WD1793::_stepCounter;
    using WD1793::_stepDirectionIn;
    using WD1793::_steppingMotorRate;

    using WD1793::_crc_error;
    using WD1793::_drq_out;
    using WD1793::_drq_served;
    using WD1793::_intrq_out;
    using WD1793::_lost_data;
    using WD1793::_record_not_found;
    using WD1793::_seek_error;
    using WD1793::_write_fault;
    using WD1793::_write_protect;
    using WD1793::_useDeletedDataMark;
    using WD1793::_bytesToWrite;

    using WD1793::_index;
    using WD1793::_headLoaded;
    using WD1793::_indexPulseCounter;
    using WD1793::_interruptConditions;
    using WD1793::_lastIndexPulseStartTime;
    using WD1793::_prevIndex;

    using WD1793::decodeWD93Command;
    using WD1793::getWD93CommandValue;
    using WD1793::isType1Command;
    using WD1793::isType2Command;
    using WD1793::isType3Command;
    using WD1793::isType4Command;
    using WD1793::processWD93Command;
    using WD1793::selectDrive;

    using WD1793::cmdForceInterrupt;
    using WD1793::cmdReadAddress;
    using WD1793::cmdReadSector;
    using WD1793::cmdReadTrack;
    using WD1793::cmdRestore;
    using WD1793::cmdSeek;
    using WD1793::cmdStep;
    using WD1793::cmdStepIn;
    using WD1793::cmdStepOut;
    using WD1793::cmdWriteSector;
    using WD1793::cmdWriteTrack;

    using WD1793::processIdle;
    using WD1793::processStep;
    using WD1793::processVerify;
    using WD1793::processWait;

    using WD1793::processClockTimings;
    using WD1793::transitionFSMWithDelay;
    virtual void updateTimeFromEmulatorState() override {
    };  // Make it dummy stub and skip reading T-State counters from the emulator
    using WD1793::getDrive;
    using WD1793::processFDDIndexStrobe;
    using WD1793::processFDDMotorState;
    using WD1793::prolongFDDMotorRotation;
    using WD1793::readDataRegister;
    using WD1793::resetTime;
    // Non-const overload: the composed status value a CPU port read returns
    // (refreshes live Type I/IV bits such as TRK00 from the selected drive)
    using WD1793::getStatusRegister;
    using WD1793::startFDDMotor;
    using WD1793::stopFDDMotor;
    using WD1793::writeDataRegister;

    // Sleep mode fields and methods
    using WD1793::_sleeping;
    using WD1793::_wakeTimestamp;
    using WD1793::enterSleepMode;
    using WD1793::isSleeping;
    using WD1793::wakeUp;

    // Force Interrupt condition fields and methods
    using WD1793::_prevReady;
    using WD1793::isReady;
    using WD1793::processForceInterruptConditions;

    // Write Track CRC regression test fields and methods
    using WD1793::_rawDataBuffer;
    using WD1793::_rawDataBufferIndex;
    using WD1793::_crcStartPosition;
    using WD1793::_writeTrackEscapeNext;
    using WD1793::_writeTrackLength;
    using WD1793::_currentSector;
    using WD1793::_currentReadTrack;
    using WD1793::_sectorData;
    using WD1793::_idamData;
    using WD1793::_writeTrackTarget;
    using WD1793::_sectorSize;
    using WD1793::_tstatesPerByte;
    using WD1793::_rotationalDelayTStates;
    using WD1793::headByteOffset;
    using WD1793::controllerEncoding;
    using WD1793::byteCellTStates;
    using WD1793::processWriteTrack;
    
    // Read Track / Wait Index regression test fields and methods
    using WD1793::_waitIndexPulseCount;
    using WD1793::processWaitIndex;

    // Controller clock / data rate
    using WD1793::_clockPolicy;
    using WD1793::_fdcClock;
    using WD1793::_dataRate;
    using WD1793::_verifySeek;
    using WD1793::internalReset;
};

#endif  // _CODE_UNDER_TEST