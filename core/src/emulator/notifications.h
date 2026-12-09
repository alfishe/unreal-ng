#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "3rdparty/message-center/eventqueue.h"
#include "common/uuid.h"
#include "debugger/disassembler/z80mcycles.h"

class EmulatorContext;

/// region <Generic payload types>

/// Allows to pass 32 bit numbers in MessageCenter message
/// Example: messageCenter.Post(topic, new SimpleNumberPayload(0x12345678));
class SimpleNumberPayload : public MessagePayload
{
public:
    uint32_t _payloadNumber;

public:
    SimpleNumberPayload(uint32_t value) : MessagePayload(), _payloadNumber(value) {}
    virtual ~SimpleNumberPayload() = default;
};

/// Allows to transfer uint8_t data blocks (as std::vector<uint8_t>) in MessageCenter message
/// std::move for parameter is mandatory since we don't want double copy for all content
/// Warning: payloads longer than 10k are not recommended.
/// Example:
///   std::vector<uint8_t> payload = { 0x00, 0x01, 0x02, 0x03 };
///   messageCenter.Post(topic, new SimpleByteDataPayload(std::move(payload)));
class SimpleByteDataPayload : public MessagePayload
{
public:
    std::vector<uint8_t> _payloadByteVector;

public:
    SimpleByteDataPayload(std::vector<uint8_t>&& payload) : MessagePayload(), _payloadByteVector(std::move(payload)) {}
    virtual ~SimpleByteDataPayload() = default;
};

/// endregion </Generic payload types>

/// Payload allowing MessageCenter notifications to be targeted to a specific emulator UUID.
class TargetContextPayload : public MessagePayload
{
public:
    unreal::UUID targetEmulatorId;

    TargetContextPayload() : MessagePayload(), targetEmulatorId() {}
    TargetContextPayload(const unreal::UUID& emulatorId) : MessagePayload(), targetEmulatorId(emulatorId) {}
    TargetContextPayload(const std::string& emulatorId)
        : MessagePayload(), targetEmulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId)) {}

    virtual ~TargetContextPayload() = default;
};

/// Payload for emulator selection change notifications
/// Sent when the active/selected emulator instance changes in the CLI or UI
/// Uses cross-platform UUID class for strong typing without platform-specific dependencies
class EmulatorSelectionPayload : public MessagePayload
{
public:
    unreal::UUID previousEmulatorId;  // Nil UUID if no previous selection
    unreal::UUID newEmulatorId;       // Nil UUID if selection cleared

    /// Construct from string UUIDs (automatically parsed)
    EmulatorSelectionPayload(const std::string& prevId, const std::string& newId)
        : MessagePayload(),
          previousEmulatorId(prevId.empty() ? unreal::UUID() : unreal::UUID(prevId)),
          newEmulatorId(newId.empty() ? unreal::UUID() : unreal::UUID(newId))
    {
    }

    /// Construct from UUID objects directly
    EmulatorSelectionPayload(const unreal::UUID& prevId, const unreal::UUID& newId)
        : MessagePayload(), previousEmulatorId(prevId), newEmulatorId(newId)
    {
    }

    virtual ~EmulatorSelectionPayload() = default;
};

/// Payload for emulator frame refresh notifications
/// Contains emulator ID and frame counter
/// Used for per-instance frame refresh events
/// Example: messageCenter.Post(NC_VIDEO_FRAME_REFRESH, new EmulatorFramePayload(emulatorId, 12345));
class EmulatorFramePayload : public MessagePayload
{
public:
    unreal::UUID _emulatorId;
    uint32_t _frameCounter;

public:
    EmulatorFramePayload(const unreal::UUID& emulatorId, uint32_t counter)
        : MessagePayload()
        , _emulatorId(emulatorId)
        , _frameCounter(counter)
    {
    }
    
    /// Construct from string UUID (automatically parsed)
    EmulatorFramePayload(const std::string& emulatorId, uint32_t counter)
        : MessagePayload()
        , _emulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId))
        , _frameCounter(counter)
    {
    }
    
    virtual ~EmulatorFramePayload() = default;
};

/// Snapshot of the floppy subsystem as seen by the UI (status bar LED / tooltip).
/// Produced by WD1793::getFDDState() (initial read when a UI binds to an emulator)
/// and carried by FDDStatePayload / NC_FDD_STATE_CHANGED on every change afterwards,
/// so consumers cache it and never poll the controller.
struct FDDStateInfo
{
    uint8_t driveId = 0;        // Selected drive (0=A, 1=B, 2=C, 3=D)
    uint8_t track = 0;          // Physical head position (cylinder) of the selected drive
    uint8_t side = 0;           // Selected side / head (0=bottom, 1=top)
    uint8_t sector = 0;         // WD1793 sector register
    bool motorOn = false;       // Spindle motor running
    bool busy = false;          // Command in progress
    bool diskInserted = false;  // Image mounted in the selected drive
    bool writeProtected = false;

    bool operator==(const FDDStateInfo& o) const
    {
        return driveId == o.driveId && track == o.track && side == o.side && sector == o.sector &&
               motorOn == o.motorOn && busy == o.busy && diskInserted == o.diskInserted &&
               writeProtected == o.writeProtected;
    }
    bool operator!=(const FDDStateInfo& o) const { return !(*this == o); }

    char getDriveLetter() const { return static_cast<char>('A' + (driveId & 0x03)); }
};

/// NC_FDD_STATE_CHANGED payload: the emulator instance plus its current FDDStateInfo
class FDDStatePayload : public MessagePayload
{
public:
    unreal::UUID _emulatorId;  // UUID of the emulator instance
    FDDStateInfo _state;

public:
    FDDStatePayload(const std::string& emulatorId, const FDDStateInfo& state)
        : MessagePayload()
        , _emulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId))
        , _state(state)
    {
    }

    virtual ~FDDStatePayload() = default;
};

/// Payload for FDD disk insert/eject notifications
/// Contains emulator ID, drive number, and disk image path
/// Example: messageCenter.Post(NC_FDD_DISK_INSERTED, new FDDDiskPayload(emulatorId, driveId, path));
class FDDDiskPayload : public MessagePayload
{
public:
    unreal::UUID _emulatorId;           // UUID of the emulator instance
    uint8_t _driveId;           // Drive index (0=A, 1=B, 2=C, 3=D)
    std::string _diskPath;      // Full path to disk image file
    std::string _reason;        // NC_FDD_DISK_SAVE_RETARGETED: why the original format refused the image

public:
    FDDDiskPayload(const unreal::UUID& emulatorId, uint8_t driveId, const std::string& diskPath)
        : MessagePayload()
        , _emulatorId(emulatorId)
        , _driveId(driveId)
        , _diskPath(diskPath)
    {
    }
    
    /// Construct from string UUID (automatically parsed)
    FDDDiskPayload(const std::string& emulatorId, uint8_t driveId, const std::string& diskPath)
        : MessagePayload()
        , _emulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId))
        , _driveId(driveId)
        , _diskPath(diskPath)
    {
    }

    /// Retargeted save: the original format refused the image, it was saved as diskPath (UDI) instead
    FDDDiskPayload(const std::string& emulatorId, uint8_t driveId, const std::string& diskPath, const std::string& reason)
        : MessagePayload()
        , _emulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId))
        , _driveId(driveId)
        , _diskPath(diskPath)
        , _reason(reason)
    {
    }
    
    virtual ~FDDDiskPayload() = default;
    
    // Helper to get drive letter from drive ID
    char getDriveLetter() const
    {
        return static_cast<char>('A' + (_driveId & 0x03));
    }
};

/// Snapshot of WD1793 visible state for NC_FDC_STATE_CHANGED.
/// Posted by the FDC only when one of the display-relevant fields changes.
/// Always a complete snapshot — observers never need to merge deltas.
class FDCStatePayload : public MessagePayload
{
public:
    unreal::UUID _emulatorId;      // Owning emulator instance (nil if unknown)
    uint8_t _driveId = 0;          // Selected drive index [0..3] (0 = A)
    uint8_t _side = 0;             // 0 = bottom, 1 = top
    uint8_t _trackRegister = 0;    // WD1793 track register value
    uint8_t _sectorRegister = 0;   // WD1793 sector register value
    uint8_t _physicalTrack = 0;    // FDD head position (actual cylinder)
    uint8_t _command = 0;          // Last command byte (with flag bits)
    uint8_t _status = 0;           // Status register snapshot
    bool _busy = false;            // WDS_BUSY
    bool _drq = false;             // DRQ output
    bool _motorOn = false;         // Selected drive motor state
    bool _diskInserted = false;    // Selected drive has a disk

    FDCStatePayload() = default;
    explicit FDCStatePayload(const unreal::UUID& emulatorId) : _emulatorId(emulatorId) {}
    virtual ~FDCStatePayload() = default;

    // Helper to get drive letter from drive ID
    char getDriveLetter() const
    {
        return static_cast<char>('A' + (_driveId & 0x03));
    }
};

/// NC_CPU_FREQ_CHANGED payload: emulator instance and new CPU frequency.
///
/// _frequencyHz / _freqMultiplier always report the real, current, applied
/// value - every consumer that just wants "what speed is it running at right
/// now" (automation, tests, the WebAPI) reads exactly those two fields and
/// gets it immediately on every logical change, same as before this payload
/// grew the oscillation fields below.
///
/// _oscillating / _oscLowHz / _oscHighHz are a display hint, nothing more:
/// some guest software (TS-Conf's Wild Commander AY player is the one this
/// was built for) flips SYS_CONFIG's clock bits every single frame as a
/// software turbo trick, so "the current value" changes 50x/sec and is
/// meaningless to show as a single number. Z80 classifies this at the
/// source (see Z80::NotifyCPUFrequencyChanged) and sets _oscillating with
/// the two bouncing values in _oscLowHz/_oscHighHz once flips start arriving
/// faster than about 1/sec; it clears back to false after ~3s of a settled
/// value. A UI that cares (StatusBarManager) renders "lo<->hi" while
/// _oscillating is set and the plain _frequencyHz otherwise. A consumer that
/// ignores these three fields entirely still sees fully correct behavior.
class CPUFreqPayload : public MessagePayload
{
public:
    unreal::UUID _emulatorId;
    uint32_t _frequencyHz;     // Actual frequency in Hz (e.g., 3500000, 7000000, 14000000)
    uint8_t _freqMultiplier;   // Multiplier relative to base (1, 2, 4, etc.)
    bool _oscillating = false;  // Display hint: the clock is flipping faster than ~1/sec
    uint32_t _oscLowHz = 0;     // Valid only when _oscillating: the lower of the two bouncing values
    uint32_t _oscHighHz = 0;    // Valid only when _oscillating: the higher of the two bouncing values

public:
    CPUFreqPayload(const std::string& emulatorId, uint32_t frequencyHz, uint8_t freqMultiplier,
                   bool oscillating = false, uint32_t oscLowHz = 0, uint32_t oscHighHz = 0)
        : MessagePayload()
        , _emulatorId(emulatorId.empty() ? unreal::UUID() : unreal::UUID(emulatorId))
        , _frequencyHz(frequencyHz)
        , _freqMultiplier(freqMultiplier)
        , _oscillating(oscillating)
        , _oscLowHz(oscLowHz)
        , _oscHighHz(oscHighHz)
    {
    }

    virtual ~CPUFreqPayload() = default;
};

/// region <Instance-tagged payloads (GDB TDD §6.3 prerequisite)>
//
// These payloads inherit from SimpleNumberPayload so that existing observers
// reading `_payloadNumber` keep working unchanged. New observers (GDB stub,
// per-instance videowall, TTD seek) dynamic_cast to read the instance UUID.
//
// The UUID is mandatory at the post site; if a caller cannot identify the
// instance it should pass a nil UUID (default-constructed) — observers that
// still ignore the field continue to work, but instance-filtered observers
// will treat nil as "does not match my instance".

/// What kind of access a breakpoint fired on (BreakpointTriggeredPayload's address is the
/// PC, the memory address or the port accordingly)
enum class BreakpointHitKind : uint8_t
{
    Execute = 0,
    MemoryRead,
    MemoryWrite,
    PortIn,
    PortOut,
    NextRegRead,
    NextRegWrite,
    Beam,
    CopperInstruction,
    Magic,
    Keyboard,  // the program read the keyboard and saw the key change (address: the port read)
    Event,     // a General Sound event (BRK_EVENT; address: the event kind)
    DmaWrite,  // a bus master other than the CPU (a DMA) wrote a watched byte (address: the offset in the 16 KB page on a
               // card, the CPU address on the Next, whose DMA drives the CPU's address bus)
    ChipRegister,  // a sound chip's register write (BRK_CHIPREG; address: the register)
    DmaRead,       // a DMA read a watched byte (address: as DmaWrite - the CPU address on the Next, the offset in the
                   // 16 KB page on TS-Conf)
    AccelWrite,    // the Sprinter's accelerator repeated a store onto a watched byte (address: the CPU address)
    AccelRead      // the Sprinter's accelerator repeated a read of a watched byte (address: the CPU address)
};

/// The automation surfaces' name of a breakpoint access kind
inline const char* BreakpointHitKindName(BreakpointHitKind kind)
{
    switch (kind)
    {
        case BreakpointHitKind::Execute: return "execute";
        case BreakpointHitKind::MemoryRead: return "read";
        case BreakpointHitKind::MemoryWrite: return "write";
        case BreakpointHitKind::PortIn: return "port_in";
        case BreakpointHitKind::PortOut: return "port_out";
        case BreakpointHitKind::NextRegRead: return "nextreg_read";
        case BreakpointHitKind::NextRegWrite: return "nextreg_write";
        case BreakpointHitKind::Beam: return "beam";
        case BreakpointHitKind::CopperInstruction: return "copper";
        case BreakpointHitKind::Magic: return "magic";
        case BreakpointHitKind::Keyboard: return "keyboard";
        case BreakpointHitKind::Event: return "event";
        case BreakpointHitKind::DmaWrite: return "dma_write";
        case BreakpointHitKind::ChipRegister: return "chip_register";
        case BreakpointHitKind::DmaRead: return "dma_read";
        case BreakpointHitKind::AccelWrite: return "accel_write";
        case BreakpointHitKind::AccelRead: return "accel_read";
    }
    return "execute";
}

/// Why the emulator paused, carried with NC_EMULATOR_STATE_CHANGE (StatePaused)
enum class PauseCause : uint8_t
{
    Request = 0,  // Pause() called by a user, a surface or the machine
    Breakpoint,   // a breakpoint fired during the emulator's own run
    Step          // another CPU's step ended (a sound card's: the machine parked with it at `cpuPc`)
};

/// Where the main CPU parked with another CPU's stop (a card's: gs-debugger design §5.2): its instruction, how far
/// into it, and how far the card's time is behind main's. Tight mode keeps the gap under one main instruction
struct MainPosition
{
    bool known = false;
    bool frameEnd = false;        ///< the stop came in the frame-end catch-up: main is between frames, not inside `pc`
    uint16_t pc = 0;              ///< main's instruction (its M1 address): the one the card's moment falls in
    uint32_t tInInstruction = 0;  ///< T of that instruction main has run
    uint32_t waitT = 0;           ///< of those, device /WAIT (ZX-DMA: gui-card-debugger S3), while the start is known
    int32_t gapT = 0;             ///< main's time minus the card's, in main T

    /// Instruction progress (gs-debugger design §5.4), known while main runs the instruction-start debug work
    /// (debug mode, exec taps, tight mode) and the card's moment is inside `pc`
    bool onBoundary = false;  ///< main finished `pc` and stands at the next instruction's start (tight mode's catch-up)
    bool timed = false;       ///< the fields below are known
    uint32_t elapsedT = 0;    ///< T into `pc` at the card's moment
    uint8_t totalT = 0;       ///< `pc`'s T, uncontended (the way taken when it is known)
    uint8_t totalTAlt = 0;    ///< a conditional not decided yet: the other way's T (0: none)
    bool contended = false;   ///< main spent more T on `pc` than the table's and its `waitT` (contention, an
                              ///< interrupt's acknowledge after it): the bus cycle is the uncontended one at `elapsedT`
    int8_t busCycle = -1;     ///< the machine cycle under way in `cycles` (-1: past the instruction's cycles)
    Z80MCycleList cycles;     ///< `pc`'s machine cycles (Z80MCycleDecoder), the way `totalT` counts
};

/// A card CPU's lane at a stop (gs-debugger design §7.2, the twin timeline): where the card stands on its own clock
/// and how far main's time is ahead of it
struct CardLanePosition
{
    bool known = false;       ///< a card with a CPU in the slot
    bool frameEnd = false;    ///< the card runs the frame-end catch-up: main is already past the frame end
    uint16_t pc = 0;          ///< the card's next instruction (it stops on instruction boundaries only)
    int64_t units = 0;        ///< card time since its frame start (cardFrameTime)
    int64_t cycle = 0;        ///< that as CPU cycles at the clock now (cardCycles)
    uint32_t clockHz = 0;     ///< the card CPU's clock now
    double unitsPerT = 0.0;   ///< card units per main T (GSHostClock::unitsPerZxTact)
    double gapT = 0.0;        ///< main's time minus the card's, in main T (NOW = main T - gapT)
};

/// Both lanes at a stop: main's frame and T, and each card CPU's lane (index 0 `gs`, 1 `ms`). Taken on the emulation
/// thread as a breakpoint or step stops (a request's pause has none: a reader takes Emulator::StopPositionsNow)
struct StopPositions
{
    bool known = false;
    uint64_t frame = 0;       ///< main's frame (frame_counter)
    uint32_t mainT = 0;       ///< main's T in the frame (Z80::t)
    uint16_t mainPc = 0;      ///< main's next instruction (PC)
    uint32_t frameT = 0;      ///< the frame's length in main T (a card's lane in the frame-end catch-up counts from
                              ///< the frame before)
    CardLanePosition cards[2];
};

/// Payload for NC_EMULATOR_STATE_CHANGE.
/// `_payloadNumber` carries the new EmulatorStateEnum value (StateRun /
/// StatePaused / StateResumed / StateStopped) — same as the legacy
/// SimpleNumberPayload so legacy observers are unaffected.
class EmulatorStateChangePayload : public SimpleNumberPayload
{
public:
    unreal::UUID emulatorId;
    // StatePaused only: the cause, and for a breakpoint which one and where. Set at the
    // post: the notification is delivered later, when the emulator may have moved on
    PauseCause pauseCause{PauseCause::Request};
    uint16_t breakpointId{0xFFFF};
    uint16_t address{0};
    BreakpointHitKind hitKind{BreakpointHitKind::Execute};
    std::string cpu{"main"};  ///< the CPU whose breakpoint it was ("gs": a card's, the machine parked with it)
    uint16_t cpuPc{0};        ///< that CPU's instruction (a card: the instruction the access belonged to)
    MainPosition main;        ///< a card's stop: where the main CPU parked with it
    StopPositions positions;  ///< a breakpoint's or step's stop: both lanes (main and each card CPU's)

    EmulatorStateChangePayload(const unreal::UUID& id, uint32_t newState)
        : SimpleNumberPayload(newState), emulatorId(id) {}

    EmulatorStateChangePayload(const std::string& id, uint32_t newState)
        : SimpleNumberPayload(newState)
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
    {}

    virtual ~EmulatorStateChangePayload() = default;
};

/// Payload for NC_EXECUTION_BREAKPOINT.
/// `_payloadNumber` carries the breakpoint ID — same as the legacy
/// SimpleNumberPayload so legacy observers are unaffected. Adds the instance
/// UUID and the Z80 address that triggered the hit (PC for execution, target
/// address for memory R/W, port for I/O) so GDB and the videowall can both
/// filter by instance and report a precise stop location.
class BreakpointTriggeredPayload : public SimpleNumberPayload
{
public:
    unreal::UUID emulatorId;
    uint16_t    address;   // Z80 address that triggered (0 if unknown / N/A)
    bool        hidden{false};
    /// The access the breakpoint fired on: a read / write watchpoint tells the direction by it
    BreakpointHitKind kind{BreakpointHitKind::Execute};
    /// The CPU whose breakpoint it was ("main", "gs") and that CPU's instruction: for a card, the access was made by
    /// the instruction at `cpuPc` and is reported at the next card instruction boundary (gs-debugger design §4.1)
    std::string cpu{"main"};
    uint16_t cpuPc{0};
    /// The emulator's stop this hit made (Emulator::LastStop().serial) when it paused the machine's own run; 0 when
    /// not known (a direct run records its stop when it ends). A listener whose delivery comes after a later stop
    /// (the machine resumed and paused again meanwhile) tells by it that the hit is no longer the current stop
    uint64_t stopSerial{0};

    BreakpointTriggeredPayload(const unreal::UUID& id, uint32_t breakpointId, uint16_t addr, bool isHidden = false)
        : SimpleNumberPayload(breakpointId), emulatorId(id), address(addr), hidden(isHidden) {}

    BreakpointTriggeredPayload(const std::string& id, uint32_t breakpointId, uint16_t addr, bool isHidden = false)
        : SimpleNumberPayload(breakpointId)
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , address(addr)
        , hidden(isHidden)
    {}

    virtual ~BreakpointTriggeredPayload() = default;
};

/// Payload of NC_EXECUTION_CPU_STEP posted when a direct run ends (Emulator::DirectStepScope:
/// RunSingleCPUCycle, RunNCPUCycles, RunFrame, RunTStates, RunUntil*). The other posts of
/// NC_EXECUTION_CPU_STEP carry no payload. `stopped`: a breakpoint ended the run early
class CpuStepPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    bool stopped{false};
    uint16_t breakpointId{0xFFFF};
    uint16_t address{0};
    BreakpointHitKind hitKind{BreakpointHitKind::Execute};
    std::string cpu{"main"};  ///< the CPU whose breakpoint it was ("gs": a card's, the machine parked with it)
    uint16_t cpuPc{0};        ///< that CPU's instruction (a card: the instruction the access belonged to)

    explicit CpuStepPayload(const unreal::UUID& id) : emulatorId(id) {}
    explicit CpuStepPayload(const std::string& id) : emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id)) {}
    virtual ~CpuStepPayload() = default;
};

/// Payload of NC_RUN_CONTROL_CHANGED: an automation session (the run-control claim) changed. `event`: "taken",
/// "released", "revoked" (the user took control back at the GUI or from a companion: `by`), "expired" (an HTTP session's idle lease ran out),
/// "retake_refused" (a client tried to take control back within its cooldown after a take-back), "superseded" (an
/// explicit take took over this implicit session: `by` names who took it)
class RunControlChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string event;
    std::string surfaceLabel;  ///< "gdb", "webapi", "mcp", "cli", "lua", "python"
    std::string client;        ///< the client's own name, if it gave one
    std::string ownerUuid;
    std::string by;            ///< "revoked": who took control back ("gui", "companion 'Desk panel'")

    RunControlChangedPayload(const unreal::UUID& id, std::string e, std::string label, std::string clientName,
                             std::string owner, std::string byWhom = {})
        : emulatorId(id), event(std::move(e)), surfaceLabel(std::move(label)), client(std::move(clientName)),
          ownerUuid(std::move(owner)), by(std::move(byWhom))
    {
    }
    virtual ~RunControlChangedPayload() = default;
};

/// Payload of NC_RUN_PACE: the paced run of an instance changed (execution::RunPacer); its state is read back from
/// the pacer (RunPacer::Find(id)->State())
class RunPacePayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;

    explicit RunPacePayload(const unreal::UUID& id) : emulatorId(id) {}
    virtual ~RunPacePayload() = default;
};

/// Payload of NC_SURFACE_CONTEXT: the context in force on an instance changed (actions::ContextState). `by` names
/// the setter ("companion:<id>", "webapi:<client>", "gui", "host-device:<id>"); `context` is the new one in force
/// (the default after a ctx.set "")
class SurfaceContextPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string context;
    std::string previous;
    std::string by;

    SurfaceContextPayload(const unreal::UUID& id, std::string now, std::string before, std::string setter)
        : emulatorId(id), context(std::move(now)), previous(std::move(before)), by(std::move(setter))
    {
    }
    virtual ~SurfaceContextPayload() = default;
};

/// Payload of NC_ACTION_CATALOGUE: the action catalogue changed (actions::ActionRegistry::Revision)
class ActionCatalogueChangedPayload : public MessagePayload
{
public:
    uint64_t revision = 0;

    explicit ActionCatalogueChangedPayload(uint64_t rev) : revision(rev) {}
    virtual ~ActionCatalogueChangedPayload() = default;
};

/// Payload of NC_SURFACE_TARGET: the targets of the control surfaces moved (actions::TargetState, Stream Deck
/// targeting.md). The state itself is read back from TargetState (Views(), TargetFor(session)): the payload says what
/// moved. `reason`: "view", "focus", "active", "pin", "session", "instance", "selection"
class SurfaceTargetPayload : public MessagePayload
{
public:
    std::string followed;               ///< the followed instance now ("" = none)
    std::string previous;               ///< before the change
    bool viewsChanged = false;          ///< a view came, went, changed its active instance or the focus order
    std::vector<std::string> sessions;  ///< the surface sessions whose target changed (closed ones not included)
    std::string reason;
    uint64_t revision = 0;              ///< TargetState::Revision() after the change

    SurfaceTargetPayload(std::string now, std::string before, bool views, std::vector<std::string> moved,
                         std::string why, uint64_t rev)
        : followed(std::move(now)), previous(std::move(before)), viewsChanged(views), sessions(std::move(moved)),
          reason(std::move(why)), revision(rev)
    {
    }
    virtual ~SurfaceTargetPayload() = default;
};

/// Payload of NC_COMPANION_CHANGED: the companion registry changed (companionregistry.h). `event`: "pairing_requested",
/// "pairing_cancelled", "pairing_expired", "paired", "denied", "revoked"
class CompanionChangedPayload : public MessagePayload
{
public:
    std::string event;
    std::string companionId;  ///< "paired", "revoked"
    std::string pairingId;    ///< the pairing events and "paired", "denied"
    std::string name;         ///< the companion's or the pairing's name

    CompanionChangedPayload(std::string e, std::string companion, std::string pairing, std::string displayName)
        : event(std::move(e)), companionId(std::move(companion)), pairingId(std::move(pairing)),
          name(std::move(displayName))
    {
    }
    virtual ~CompanionChangedPayload() = default;
};

/// Payload of NC_BREAKPOINTS_CHANGED: the breakpoint set of this emulator changed (added,
/// removed, enabled, disabled, regrouped)
class BreakpointsChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string cpu = "main";        ///< which CPU's breakpoints (protocol.md §5.2)
    std::vector<uint16_t> ids;       ///< the breakpoints added, removed or changed (hidden ones never)

    explicit BreakpointsChangedPayload(const unreal::UUID& id) : emulatorId(id) {}
    explicit BreakpointsChangedPayload(const std::string& id) : emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id)) {}
    virtual ~BreakpointsChangedPayload() = default;
};

/// Payload of NC_SCRIPT_CALLBACKS_CHANGED (debugger/callbacks/scriptcallbacks.h): callback `id` of this emulator
/// changed (its state is read with ScriptCallbackManager::Get; gone when it is not found)
class ScriptCallbacksChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    uint32_t id = 0;

    ScriptCallbacksChangedPayload(const std::string& emulator, uint32_t callback)
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator)), id(callback)
    {
    }
    virtual ~ScriptCallbacksChangedPayload() = default;
};

/// Payload of NC_FRAME_WATCH (debugger/watch/framewatch.h): an armed frame watch of this emulator was added, removed or
/// hit. `event`: "hit" (at `frame`, the rules in `reasons`; `paused`: the watch paused the machine there), "added",
/// "removed", "error" (its condition failed at run time and it was disarmed: `error`)
class FrameWatchPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string event;
    uint32_t id = 0;
    std::string label;
    uint64_t frame = 0;
    std::vector<std::string> reasons;
    std::string textLine;
    bool paused = false;
    bool removed = false;  ///< hit: a `once` watch went with it
    std::string error;

    FrameWatchPayload(const std::string& emulator, std::string what, uint32_t watch)
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator)), event(std::move(what)), id(watch)
    {
    }
    virtual ~FrameWatchPayload() = default;
};

/// Payload of NC_DEBUG_EDITED (Emulator::EditMemoryFromTool): tool edits of the instance went through. The edits
/// themselves are taken from the instance (Emulator::TakeToolEdits, merged): one of these waits in the queue per
/// instance at a time, whatever the edit rate
class DebugEditedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;

    explicit DebugEditedPayload(const std::string& emulator)
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator))
    {
    }
    virtual ~DebugEditedPayload() = default;
};

/// Payload of NC_LABEL_CHANGED: the instance whose labels changed, and the CPU whose store it was ("main", "gs", "ms")
class LabelsChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string cpu = "main";

    explicit LabelsChangedPayload(const std::string& emulator, std::string cpuName = "main")
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator)), cpu(std::move(cpuName))
    {
    }
    virtual ~LabelsChangedPayload() = default;
};

/// Payload of NC_DEBUG_TARGETS_CHANGED: every CPU of the instance a debugger can name and whether it is there now
class DebugTargetsChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::vector<std::pair<std::string, bool>> targets;  ///< {cpu, available}

    explicit DebugTargetsChangedPayload(const std::string& emulator)
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator))
    {
    }
    virtual ~DebugTargetsChangedPayload() = default;
};

/// Payload of NC_SECTION_TIMER (debugger/analyzers/sectiontimer): the emulator's section timer "started", "stopped",
/// was "cleared", or a break condition stopped the machine ("break": `condition` met by the pass of `section` that
/// started at `frame` / `t` and took `elapsed` T-states, `net` without the `interrupts` that ran inside it)
class SectionTimerPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string event;
    std::string condition;
    std::string section;
    uint64_t frame = 0;
    uint32_t t = 0;
    uint64_t elapsed = 0;
    uint64_t net = 0;
    uint32_t interrupts = 0;

    SectionTimerPayload(const std::string& emulator, std::string what)
        : emulatorId(emulator.empty() ? unreal::UUID() : unreal::UUID(emulator)), event(std::move(what))
    {
    }
    virtual ~SectionTimerPayload() = default;
};

/// Payload of NC_ASM_SYNC (asm-synchronizer, core/src/debugger/asm/sync/asmsyncservice.h)
class AsmSyncPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string event;            ///< "found", "changed", "built", "lost", "ambiguous"; the push watch: "pushed", "pending", "conflict", "push-error"
    std::string assembler;        ///< the descriptor id ("alasm-5.09")
    uint64_t generation = 0;      ///< built: the build's number
    bool complete = false;        ///< built: every label got its value
    uint32_t labels = 0;          ///< built: the labels published
    uint32_t hints = 0;           ///< built: warnings and errors

    explicit AsmSyncPayload(const std::string& id) : emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id)) {}
    virtual ~AsmSyncPayload() = default;
};

/// Payload for NC_FEATURE_CHANGED.
/// Posted by FeatureManager::onFeatureChanged() AFTER all UpdateFeatureCache()
/// calls are complete, so every consumer sees consistent cached state.
/// Informational: caches are already up to date when this fires.
class FeatureChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string featureId;   // Canonical feature ID (e.g. "hud", "sound", "timetravel")
    bool enabled;

    FeatureChangedPayload(const unreal::UUID& id, std::string feature, bool on)
        : MessagePayload(), emulatorId(id), featureId(std::move(feature)), enabled(on) {}

    FeatureChangedPayload(const std::string& id, std::string feature, bool on)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , featureId(std::move(feature))
        , enabled(on)
    {}

    virtual ~FeatureChangedPayload() = default;
};

/// Payload for NC_SPEED_CHANGED.
/// Posted by Core::SetSpeedMultiplier / EnableTurboMode / DisableTurboMode
/// after state is committed.
class SpeedChangedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    uint8_t multiplier;   // 1, 2, 4, 8, 16
    bool turboMode;       // true = max-speed mode active

    SpeedChangedPayload(const unreal::UUID& id, uint8_t mult, bool isTurbo)
        : MessagePayload(), emulatorId(id), multiplier(mult), turboMode(isTurbo) {}

    SpeedChangedPayload(const std::string& id, uint8_t mult, bool isTurbo)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , multiplier(mult)
        , turboMode(isTurbo)
    {}

    virtual ~SpeedChangedPayload() = default;
};

/// Payload for NC_MEDIA_* (media manager slot events)
class MediaSlotPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string slotId;   // "sd.zc", "fdd.a", ...
    std::string kind;     // "block", "floppy", "tape", "optical"
    std::string source;   // source path or description; empty after an eject
    std::string access;   // "readonly", "session", "writethrough"
    std::string path;     // NC_MEDIA_EXPORTED / NC_MEDIA_SAVED: the file written
    uint64_t volumeId = 0;  // the medium's volume (Medium::VolumeId; SlotInfo::volumeId), 0 after it left
    std::string onRelease;  // unsaved changes: what closing the emulator does with them (SlotInfo::onRelease)

    MediaSlotPayload(const std::string& id, std::string slot, std::string mediaKind, std::string mediaSource,
                     std::string accessMode)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , slotId(std::move(slot))
        , kind(std::move(mediaKind))
        , source(std::move(mediaSource))
        , access(std::move(accessMode))
    {}
};

/// Payload for NC_GUEST_PROGRAM: a program file the guest read from a block medium (a NEX started from NextZXOS's
/// Browser, a snapshot loaded by a menu). Carries the file's bytes so the host computes its signatures as for a
/// file it loaded itself.
class GuestProgramPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string slotId;   // "sd.zc", ...
    std::string path;     // the file's path on the medium's volume, "/games/deltas/ds_next.snx"
    std::vector<uint8_t> data;

    GuestProgramPayload(const std::string& id, std::string slot, std::string filePath, std::vector<uint8_t> bytes)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , slotId(std::move(slot))
        , path(std::move(filePath))
        , data(std::move(bytes))
    {}
};

/// Payload for NC_CONTROLLER_CONNECTOR_CHANGED (controller manager connectors)
class ControllerConnectorPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string connector;  // "keyjoy.1", "kempston", ...; empty: the connector list was rebuilt
    std::string device;     // the retro device now plugged ("none" after an unplug); empty with a rebuild
    uint64_t revision = 0;  // ControllerManager::Revision() after the change

    ControllerConnectorPayload(std::string connectorId, std::string deviceKind, uint64_t rev)
        : MessagePayload(), connector(std::move(connectorId)), device(std::move(deviceKind)), revision(rev)
    {}
};

/// Payload for NC_FILE_LOADED.
/// Posted by Emulator::LoadSnapshot / LoadTape / LoadDisk after the loader
/// returns. Carries the result so consumers can show success or failure toasts.
class FileLoadedPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string kind;     // "snapshot", "tape", "disk"
    std::string path;     // full path of the file
    bool ok;              // false = load failed

    FileLoadedPayload(const unreal::UUID& id, std::string fileKind, std::string filePath, bool success)
        : MessagePayload()
        , emulatorId(id)
        , kind(std::move(fileKind))
        , path(std::move(filePath))
        , ok(success)
    {}

    FileLoadedPayload(const std::string& id, std::string fileKind, std::string filePath, bool success)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , kind(std::move(fileKind))
        , path(std::move(filePath))
        , ok(success)
    {}

    virtual ~FileLoadedPayload() = default;
};

/// Payload for NC_RZX_PLAYBACK.
/// Posted by RzxSession (emulator/rzx/): event is "started", "snapshot" (a
/// snapshot block applied), "seek", "finished", "desync", "stopped" or "failed"; message says why (a desync: the frame,
/// expected and actual counts). Example: {"desync", "desync (too_few_ins) in
/// frame 1200: expected 3, got 2", 1200, 32315, "/games/eric.rzx"}
class RzxPlaybackPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string event;
    std::string message;
    uint64_t frame;        // frames played when the event happened
    uint64_t totalFrames;
    std::string path;      // the RZX file

    RzxPlaybackPayload(const std::string& id, std::string eventName, std::string text, uint64_t framesPlayed,
                       uint64_t framesTotal, std::string filePath)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , event(std::move(eventName))
        , message(std::move(text))
        , frame(framesPlayed)
        , totalFrames(framesTotal)
        , path(std::move(filePath))
    {}

    virtual ~RzxPlaybackPayload() = default;
};

/// Payload for NC_DISK_AUTOSTART.
/// Posted by Emulator::AutostartDisk with the decision taken for a freshly opened disk.
class DiskAutostartPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    std::string message;  // Human readable outcome, e.g. "Autostart: GAME" or "This machine has no TR-DOS"
    bool started;         // true = the machine was reset into TR-DOS to start the disk
    bool error;           // true = the disk could not be autostarted because of a problem (HUD warning)

    DiskAutostartPayload(const unreal::UUID& id, std::string text, bool wasStarted, bool isError)
        : MessagePayload()
        , emulatorId(id)
        , message(std::move(text))
        , started(wasStarted)
        , error(isError)
    {}

    virtual ~DiskAutostartPayload() = default;
};

/// Recording type (video, audio, or both)
enum class RecordingType : uint8_t
{
    Video,      // Video-only recording
    Audio,      // Audio-only recording
    VideoAudio  // Video + audio recording (default)
};

/// Payload for NC_RECORDING_STATE.
/// Posted by RecordingManager on start / stop / pause / resume.
class RecordingStatePayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    bool recording;       // true = started/active, false = stopped
    bool paused;          // true = paused (only valid when recording = true)
    RecordingType type;   // what is being recorded
    std::string path;     // output file path (meaningful on stop)

    RecordingStatePayload(const unreal::UUID& id, bool isRecording, std::string filePath = {},
                          RecordingType recType = RecordingType::VideoAudio, bool isPaused = false)
        : MessagePayload()
        , emulatorId(id)
        , recording(isRecording)
        , paused(isPaused)
        , type(recType)
        , path(std::move(filePath))
    {}

    RecordingStatePayload(const std::string& id, bool isRecording, std::string filePath = {},
                          RecordingType recType = RecordingType::VideoAudio, bool isPaused = false)
        : MessagePayload()
        , emulatorId(id.empty() ? unreal::UUID() : unreal::UUID(id))
        , recording(isRecording)
        , paused(isPaused)
        , type(recType)
        , path(std::move(filePath))
    {}

    virtual ~RecordingStatePayload() = default;
};

/// Payload for NC_MEMORY_PAGE_CHANGED.
/// Posted once per frame at frame end with accumulated switch info.
class MemoryPagePayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    uint8_t bank;         // CPU address space bank index (0-3: 0000-3FFF, 4000-7FFF, 8000-BFFF, C000-FFFF)
    uint8_t page;         // Current physical RAM page mapped to this bank
    uint8_t minPage;      // Minimum page seen this frame (for rapid-switch display)
    uint8_t maxPage;      // Maximum page seen this frame
    uint8_t switchCount;  // Number of switches this frame (0 = no change)

    MemoryPagePayload(const unreal::UUID& id, uint8_t bankIndex, uint8_t curPage,
                      uint8_t minP, uint8_t maxP, uint8_t count)
        : MessagePayload()
        , emulatorId(id)
        , bank(bankIndex)
        , page(curPage)
        , minPage(minP)
        , maxPage(maxP)
        , switchCount(count)
    {}

    virtual ~MemoryPagePayload() = default;
};

/// Payload for NC_ROM_PAGE_CHANGED.
/// Posted once per frame at frame end with accumulated switch info.
class ROMPagePayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    uint8_t page;         // Current ROM page index (absolute: plane-composed on ProfROM)
    uint8_t minPage;      // Minimum page seen this frame
    uint8_t maxPage;      // Maximum page seen this frame
    uint8_t switchCount;  // Number of switches this frame (0 = no change)

    // ProfROM planes (quadrants). Only the Scorpion ProfROM variant has them, so
    // consumers must gate on planeAware rather than infer a plane from the page:
    // on every other model the ROM page is a plain index with no plane geometry.
    bool planeAware = false;  // Machine carries ProfROM planes
    uint8_t plane = 0;        // Current plane
    uint8_t minPlane = 0;     // Minimum plane seen this frame
    uint8_t maxPlane = 0;     // Maximum plane seen this frame

    ROMPagePayload(const unreal::UUID& id, uint8_t curPage, uint8_t minP, uint8_t maxP, uint8_t count)
        : MessagePayload()
        , emulatorId(id)
        , page(curPage)
        , minPage(minP)
        , maxPage(maxP)
        , switchCount(count)
    {}

    virtual ~ROMPagePayload() = default;
};

/// Payload for NC_SCREEN_PAGE_CHANGED.
/// Posted once per frame at frame end with accumulated switch info.
class ScreenPagePayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    uint8_t screen;       // Current screen (0 = normal/page 5, 1 = shadow/page 7)
    uint8_t switchCount;  // Number of switches this frame (0 = no change)

    ScreenPagePayload(const unreal::UUID& id, uint8_t curScreen, uint8_t count)
        : MessagePayload()
        , emulatorId(id)
        , screen(curScreen)
        , switchCount(count)
    {}

    virtual ~ScreenPagePayload() = default;
};

/// Audio source types for NC_AUDIO_ACTIVITY
enum class AudioSource : uint8_t
{
    Beeper = 0,
    Covox = 1,
    AY = 2,         // Single AY-3-8910 / YM2149
    TurboSound = 3, // TurboSound (dual AY)
    TSFM = 4,       // TurboSound FM (dual YM2203: AY + FM) - legacy, kept for compatibility
    FM = 5,         // FM part of YM2203 (separate from AY/TS)
    GeneralSound = 6, // General Sound card (dedicated Z80 + 4xDAC)
    MoonFM = 7,       // MoonSound (OPL4/YMF278B) FM synthesis part
    MoonPCM = 8,      // MoonSound (OPL4/YMF278B) wave sample/PCM part
    NeoGS = 9,        // NeoGS card in the GS slot: its DAC channels (GeneralSound is then silent)
    NeoGSMp3 = 10,    // NeoGS MP3 decoder output
    NeoGSDma = 11,    // NeoGS: the card's own DMA (SD card, MP3 decoder) moving data - not sound
    NeoGSTransfer = 12, // NeoGS: ZX-DMA moving data between the ZX and the card - not sound
    CdAudio = 13,       // CD-DA from an ATAPI CD drive (any IDE unit)
    // ZX-MultiSound card: the YM2203 pair per chip as for the TurboSound FM (2 x AY, 2 x FM), its DACs (PCM), the SAA
    // and the MIDI synthesizer - one indicator per row
    MultiSoundSsg1 = 14,
    MultiSoundSsg2 = 15,
    MultiSoundFm1 = 16,
    MultiSoundFm2 = 17,
    MultiSoundPcm = 18,
    MultiSoundSaa = 19,
    MultiSoundMidi = 20
};

/// Payload for NC_AUDIO_ACTIVITY.
/// Posted by SoundManager (AudioActivityIndicators) from the audio-settings
/// LEDs: every frame while a source is held active, once when it goes silent.
class AudioActivityPayload : public MessagePayload
{
public:
    unreal::UUID emulatorId;
    AudioSource source;   // Which audio source
    bool active;          // true = started producing sound, false = went silent

    AudioActivityPayload(const unreal::UUID& id, AudioSource src, bool isActive)
        : MessagePayload()
        , emulatorId(id)
        , source(src)
        , active(isActive)
    {}

    virtual ~AudioActivityPayload() = default;
};

/// endregion </Instance-tagged payloads (GDB TDD §6.3 prerequisite)>
