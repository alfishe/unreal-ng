#pragma once
#include <atomic>
#include <chrono>
#include <functional>

#include "emulator/cpu/cpulogic.h"
#include "emulator/cpu/im2daisychain.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/portinterceptor.h"
#include "stdafx.h"

// Forward declaration
class OpcodeProfiler;

/// region <Structures>

// Disable compiler alignment for packed structures
#pragma pack(push, 1)

namespace rzx { class RzxPlayer; class RzxRecorder; }

// CPU-LIBRARY-MIGRATION(register-file): attached as the engine's register file (pc .. nmi_in_progress, the
// Z80CpuRegisterFile layout of unreal-z80 / Z84CpuRegisterFile of z84c15); the layout becomes a compile-time
// contract checked on both sides
namespace interrupts
{
class IntDiagnostics;
}

struct Z80Registers
{
    union
    {
        uint32_t tt;
        struct
        {
            unsigned t_l : 8;
            unsigned t : 24;
        };
    };

    /*------------------------------*/
    union
    {
        uint16_t pc;
        struct
        {
            uint8_t pcl;
            uint8_t pch;
        };
    };

    union
    {
        uint16_t sp;
        struct
        {
            uint8_t spl;
            uint8_t sph;
        };
    };

    // IR - Instruction register
    union
    {
        uint16_t ir_;
        struct
        {
            uint8_t r_low;
            uint8_t i;
        };
    };

    /// The purpose of IFF2 is to save the status of IFF1 when a nonmaskable interrupt occurs.
    /// When a nonmaskable interrupt is accepted, IFF1 resets to prevent further interrupts until
    /// reenabled by the programmer. Therefore, after a nonmaskable interrupt is accepted, maskable
    /// interrupts are disabled but the previous state of IFF1 is saved so that the complete
    /// state of the CPU just prior to the nonmaskable interrupt can be restored at any time. When
    /// a Load Register A with Register I (LD A, I) instruction or a Load Register A with Register R
    /// (LD A, R) instruction is executed, the state of IFF2 is copied to the parity flag, where it
    /// can be tested or stored.
    /// A second method of restoring the status of IFF1 is through the execution of a Return From
    /// Nonmaskable Interrupt (RETN) instruction. This instruction indicates that the nonmaskable
    /// interrupt service routine is complete and the contents of IFF2 are now copied back
    /// into IFF1 so that the status of IFF1 just prior to the acceptance of the nonmaskable interrupt
    /// is restored automatically.
    /// @see https://www.zilog.com/docs/z80/um0080.pdf
    union
    {
        uint32_t int_flags;
        struct
        {
            uint8_t r_hi;
            uint8_t iff1;    // Interrupt enable flip-flop 1. Disables interrupts from being accepted
            uint8_t iff2;    // Interrupt enable flip-flop 2. Temporary storage location for IFF1
            uint8_t halted;  // CPU halted
        };
    };

    /*------------------------------*/
    union
    {
        uint16_t bc;
        struct
        {
            uint8_t c;
            uint8_t b;
        };
    };

    union
    {
        uint16_t de;
        struct
        {
            uint8_t e;
            uint8_t d;
        };
    };

    union
    {
        uint16_t hl;
        struct
        {
            uint8_t l;
            uint8_t h;
        };
    };

    union
    {
        uint16_t af;
        struct
        {
            uint8_t f;
            uint8_t a;
        };
    };

    /*------------------------------*/
    union
    {
        uint16_t ix;
        struct
        {
            uint8_t xl;
            uint8_t xh;
        };
    };
    union
    {
        uint16_t iy;
        struct
        {
            uint8_t yl;
            uint8_t yh;
        };
    };

    /*------------------------------*/
    struct
    {
        union
        {
            uint16_t bc;
            struct
            {
                uint8_t c;
                uint8_t b;
            };
        };

        union
        {
            uint16_t de;
            struct
            {
                uint8_t e;
                uint8_t d;
            };
        };
        union
        {
            uint16_t hl;
            struct
            {
                uint8_t l;
                uint8_t h;
            };
        };
        union
        {
            uint16_t af;
            struct
            {
                uint8_t f;
                uint8_t a;
            };
        };
    } alt;

    /// region <Undocumented Internal Registers>
    ///
    /// The Z80 contains internal registers not exposed in official documentation but discovered
    /// through reverse engineering and behavioral analysis. These registers affect observable
    /// behavior of certain instructions, particularly undocumented flag bits 3 (XF) and 5 (YF).
    ///
    /// Reference: "The Undocumented Z80 Documented" by Sean Young
    ///            "MEMPTR" research by Boo-boo, Vladimir Kladov (zx.pk.ru, 2006)
    ///            "Z80 XCF Flavor" by Manuel Sainz de Baranda y Goñi (zxe.io, 2022-2024)

    /// MEMPTR (also known as WZ) - 16-bit internal address buffer register
    ///
    /// Used by the Z80 for 16-bit address calculations and temporary storage during
    /// multi-byte memory operations. Its value affects the undocumented YF/XF flags
    /// in the BIT n,(HL) instruction, where bits 11 and 13 of MEMPTR are copied to
    /// flags bits 3 and 5 respectively.
    ///
    /// Various instructions set MEMPTR:
    /// - LD A,(addr) / LD (addr),A: MEMPTR = addr + 1 (low byte), high byte varies
    /// - LD A,(rp) / LD (rp),A: MEMPTR = rp + 1
    /// - ADD/ADC/SBC rp1,rp2: MEMPTR = rp1_before + 1
    /// - JP/CALL/JR/RET/RST: MEMPTR = target address
    /// - IN/OUT instructions: MEMPTR derived from port address
    /// - Block instructions (LDIR, CPIR, etc.): Various behaviors
    /// - Any instruction with (IX+d)/(IY+d): MEMPTR = INDEX + d
    union
    {
        uint16_t memptr;
        struct
        {
            uint8_t meml;
            uint8_t memh;
        };
    };

    /// Q Register - 8-bit internal flag capture register (only bits 3 and 5 are significant)
    ///
    /// Discovered in 2018-2024, Q captures the YF/XF bits (bits 5/3) from the Flags register
    /// after each instruction that modifies flags. It affects the undocumented behavior of
    /// CCF and SCF instructions.
    ///
    /// On genuine Zilog Z80, CCF and SCF compute undocumented flags as:
    ///     YF = A.5 | (F.5 & Q.5)
    ///     XF = A.3 | (F.3 & Q.3)
    /// Or simplified: undoc_flags = (A | (F & Q)) & 0x28
    ///
    /// Different Z80 clones exhibit different behavior:
    /// - Zilog (original): Uses Q register as described above
    /// - NEC NMOS clones: Ignore Q, use only A register: undoc_flags = A & 0x28
    /// - ST CMOS clones: Asymmetric YF/XF behavior (different formulas for each bit)
    ///
    /// The XCF Flavor test (https://zxe.io) can distinguish these variants.
    /// This emulator implements genuine Zilog Z80 behavior.
    uint8_t q;

    /// endregion </Undocumented Internal Registers>

    // Unused layout slot (formerly the t-state of the last EI). The INT shadow
    // after EI is now Z80State::boundary; the slot stays so this packed block
    // keeps the layout unreal-z80's Z80CpuRegisterFile mirrors (reservedEipos).
    int32_t eipos;
    uint16_t haltpos;

    /*------------------------------*/
    uint8_t im;  // Interrupt mode [IM0|IM1|IM2]
    bool nmi_in_progress;
};

#pragma pack(pop)

struct Z80DecodedOperation
{
    union  // Opcode prefix (if available)
    {
        uint16_t prefix;
        struct
        {
            uint8_t prefix1;
            uint8_t prefix2;
        };
    };

    uint8_t opcode;  // Opcode fetched during Z80 M1 cycle

    union
    {
        uint16_t address;
        struct
        {
            uint8_t operand1;
            uint8_t operand2;
        };
    };
};

/// Instruction-boundary state: what the CPU carries from one instruction
/// boundary to the next beyond the registers, i.e. what decides the next
/// Model-side latch clocked by I/O read cycles (see Z80::readCycleLatch): the 128K's paging latch, whose
/// decode does not tell a read from a write (docs/inprogress/2026-09-30-fusetest-core-defects)
class IReadCycleLatch
{
public:
    virtual ~IReadCycleLatch() = default;
    /// An IN has finished: `value` is the byte the CPU took from the data bus at the end of the cycle (a
    /// device's, or the floating bus)
    virtual void OnReadCycle(uint16_t port, uint8_t value) = 0;
};

/// Model-side observer of Z80 M1 cycles (see Z80::machineM1Hook)
class IMachineM1Hook
{
public:
    virtual ~IMachineM1Hook() = default;
    /// Before the opcode read: board logic that changes what the fetch sees
    /// (ZX-Evo trdemu swaps its RAM page in for the next fetch)
    virtual void BeforeMachineM1(uint16_t address) { (void)address; }
    /// After the opcode read (the refresh edge)
    /// @param address the address the opcode byte was fetched from
    virtual void OnMachineM1(uint16_t address) = 0;
    /// Another M1 at `address`, with nothing else in between, would change nothing in the board (BeforeMachineM1
    /// and OnMachineM1 both no-ops now): a halted CPU's repeated idle fetch may then run without them. Default:
    /// false (every fetch runs the hook)
    virtual bool RepeatM1IsInert(uint16_t address) const
    {
        (void)address;
        return false;
    }
};

/// Model-side owner of the /INT pin (see Z80::SetInterruptSource). Shared
/// infrastructure (PLAN #60(a)) for machines whose INT is not the fixed ULA
/// frame pulse: TSConf (frame INT at a programmable position, line, DMA and
/// wait-port INTs, each with its own IM2 vector, deferred inside vdos) and the
/// Sprinter (mode-table INT position, a Z84C15 daisy chain that needs RETI).
/// With a source registered the machine owns INT completely: the ULA window
/// (config intstart/intlen), RaiseLocalInt and IntClearedByAcknowledge are not
/// consulted. The EI shadow, IFF1, a pending prefix and NMI priority stay the
/// CPU's. Null for every other machine: one pointer test per instruction
class IInterruptSource
{
public:
    virtual ~IInterruptSource() = default;
    /// Is /INT asserted at this instruction boundary? `t` is the frame
    /// T-state (Z80::t, rebased at every frame end). Called once per step,
    /// before the instruction; must have no side effects the CPU could see
    virtual bool IsIntAsserted(uint32_t t) = 0;
    /// INT acknowledge (the IORQ + M1 cycle): the byte the device drives on
    /// the data bus - the IM2 vector low byte, ignored in IM1 (and IM0 is
    /// not modeled beyond RST #38). Clears only the source that was served
    virtual uint8_t AcknowledgeInterrupt(uint32_t t) = 0;
    /// RETI (ED 4D and its mirrors ED 5D/6D/7D) was executed: Z80-family
    /// peripherals watch the bus for it to end their interrupt service (the
    /// Z84C15 daisy chain; the Sprinter re-arms its accelerator)
    virtual void OnReti() {}
    /// Called right after IsIntAsserted(t) returned false: the earliest t' >= t at which it may return true while
    /// nothing touches the machine (no port or memory access, acknowledge, RETI or host input) - a lower bound,
    /// the source is asked again there. Returning `t` (the default) means "unknown: ask at every boundary".
    /// Lets an engine run a halted CPU's idle cycles in one go (Z84C15Engine)
    virtual uint32_t NextAssertT(uint32_t t) { return t; }
    /// A change count of everything IsIntAsserted reads besides the time, kept by sources with countsChanges: while
    /// it stays the same (and the frame, the clock multiplier), a "no" holds up to NextAssertT. A plain field, read
    /// at every boundary without a call. A source without it (countsChanges false) is asked at every boundary
    uint32_t changeCount = 0;
    bool countsChanges = false;
    /// The source wants OnWait for every stretch of the CPU clock (Z80::AddWaitStates / AddWaitTicks): a pulse
    /// that counts only CPU clocks without /WAIT (TS-Conf's frame INT). Asked once, in SetInterruptSource;
    /// a source that does not need it costs the other machines nothing
    virtual bool ObservesWaits() const { return false; }
    /// The CPU clock is stretched by `ticks` (256 per CPU clock) at counter value `ttBefore` (Z80::tt: t << 8)
    virtual void OnWait([[maybe_unused]] uint32_t ttBefore, [[maybe_unused]] uint32_t ticks) {}
};

/// Model-side engine that must advance with the CPU (see
/// Z80::SetMachineStepHook): TSConf's TSU, DMA, line events and DRAM budget,
/// whose results the program can observe (RAM written by DMA, a finished
/// DMA's INT) without touching a port. Runs after every instruction and INT
/// acknowledge, on every frame - including frames the turbo mode does not
/// render (MainLoop's _renderThisFrame gates only the screen). Null for every
/// other machine: one pointer test per instruction
class IMachineStepHook
{
public:
    virtual ~IMachineStepHook() = default;
    /// After the step, `t` = the frame T-state reached. May be called again
    /// with the same `t` (Core::UpdateScreen replays OnCPUStep): catching up
    /// to a T-state already reached must change nothing
    virtual void OnMachineStep(uint32_t t) = 0;
    /// The frame ended: Z80::t was just rebased by `frameLength` (the scaled
    /// frame). Frame-relative positions held by the engine are rebased too
    virtual void OnMachineFrameRollover(uint32_t frameLength) { (void)frameLength; }
    /// A halted CPU's idle fetches at `fetch` from frame T-state t on (Z80::RunHaltedIdle): the fetches that start
    /// before the result may run as time without a step each; then OnIdleFetches with their count and OnMachineStep
    /// at the T-state they reached. `t` (the default): every fetch is a step
    virtual uint32_t IdleFetchesUntil(uint16_t fetch, uint32_t t)
    {
        (void)fetch;
        return t;
    }
    /// `count` idle fetches at `fetch` ran as time (no memory read): what each would have left behind in the engine
    virtual void OnIdleFetches(uint16_t fetch, uint32_t count)
    {
        (void)fetch;
        (void)count;
    }
};

/// An instruction engine that replaces the native interpreter for one machine
/// (see Z80::SetEngine): the Sprinter's Z84C15 runs on its own CPU library
/// (core/src/3rdparty/z84c15, docs/inprogress/2026-10-01-z84c15-cpu-library).
/// The engine executes on this Z80's registers and time and sends every bus
/// cycle through the machine's normal memory and port paths; Z80 keeps the
/// work that belongs to the machine around it (EngineStep). Null for every
/// other machine: they never reach the engine path (one bit of the per-step
/// work word, kStepWorkEngine)
// CPU-LIBRARY-MIGRATION(engine-seam): every machine installs an engine; the native interpreter becomes one
// engine implementation or goes away, and the seam turns into the only step path
class ICpuEngine
{
public:
    virtual ~ICpuEngine() = default;
    /// One step: the instruction at PC (opcode fetch through execution, Q),
    /// or one M1 of a halted CPU, or the instruction a pending DD/FD prefix
    /// introduces. tt, the registers and Z80State::boundary are current on
    /// entry and are left current on return
    virtual void ExecuteStep() = 0;
    /// The INT acknowledge and what follows it (push PC, the IM2 vector
    /// read, PC = the handler): Z80::ProcessInterrupts accepted the INT and
    /// `vector` is the byte on the data bus
    virtual void AcknowledgeInterrupt(uint8_t vector) = 0;
    /// The NMI acknowledge (restart fetch, push PC, PC = #0066)
    virtual void AcknowledgeNmi() = 0;
};

/// INT/NMI acceptance. One value at a time - each is a property of the last
/// instruction or the last acknowledge. Set by that instruction/acknowledge,
/// cleared when the next Z80Step starts. Same values and meaning as
/// unreal-z80's Z80CpuBoundary.
// CPU-LIBRARY-MIGRATION(boundary-state): the engine's boundary register becomes the source; this host copy goes
enum Z80BoundaryEnum : uint8_t
{
    Z80_BOUNDARY_NONE = 0,
    /// A redundant DD/FD prefix (followed by another DD/FD) ended the step:
    /// that next prefix is fetched and its instruction runs in the next
    /// Z80Step. INT and NMI are refused (no boundary inside an instruction).
    Z80_BOUNDARY_PREFIX_DD,
    Z80_BOUNDARY_PREFIX_FD,
    /// After EI, or after a RETN/RETI that set IFF1 (IFF2 reaches IFF1 too
    /// late for this boundary's INT sampling): INT refused, NMI accepted.
    Z80_BOUNDARY_INT_SHADOW,
    /// After LD A,I / LD A,R: an INT accepted here clears P/V (NMOS: the
    /// acknowledge clears IFF2 before the copy settles). NMI does not.
    Z80_BOUNDARY_LD_A_IR,
    /// An NMI was just acknowledged: a second NMI is refused until an
    /// instruction has run.
    Z80_BOUNDARY_NMI_ACK,
};

struct Z80State : public Z80Registers, public Z80DecodedOperation
{
    uint8_t boundary = Z80_BOUNDARY_NONE;  // Z80BoundaryEnum (see above)

    uint32_t z80_index;  // CPU Enumeration index (for multiple Z80 in system, like Spectrum with GS/NGS)

    uint16_t prev_pc;  // PC on previous cycle
    uint16_t m1_pc;    // PC when M1 cycle started

    unsigned rate;  // Rate for Z80 speed recalculations. 3.5MHz -> 256, 7MHz -> 128
    bool vm1;       // Halt handling type (True - ...; False - ...)
    // CPU-LIBRARY-MIGRATION(cmos-variant): a variant setting of the engine per model (unreal-z80
    // Z80CpuSetOutC0Value; the Z84C15 library writes #FF)
    uint8_t outc0;  // What to use when 'out (c), 0' is called

    uint16_t last_branch;
    unsigned trace_curs, trace_top, trace_mode;
    unsigned mem_curs, mem_top, mem_second;
    unsigned pc_trflags;
    uint16_t nextpc;

    // Debugger related - master switch for all features
    bool isDebugMode;
    /// Exec breakpoints are checked at each instruction start without the debug mode while exec taps are armed
    /// (BreakpointManager::ApplyTapDemand): the memory keeps the fast interface
    bool execTapHold = false;
    /// Tight mode (FeatureManager::setCardTightHold): the debugged card CPUs catch up to this CPU at each instruction
    /// start, so a card's stop parks this CPU at the boundary of the instruction it fell in. The memory keeps the fast
    /// interface
    bool cardTight = false;
    /// `t` at the current instruction's start, set while the instruction-start debug work runs (debug mode, exec
    /// taps, tight mode): how far a main CPU parked inside an instruction is into it
    uint32_t instrStartT = 0;
    /// Device /WAIT added to the current instruction (AddWaitStates / AddWaitTicks: ZX-DMA, a card's wait), in
    /// counter ticks (256 per 3.5 MHz T). Zeroed with instrStartT, so it means the same: known while the
    /// instruction-start debug work runs
    uint32_t instrWaitTicks = 0;
    /// instrWaitTicks in T (rounded up: a wait shorter than a T still shows)
    uint32_t InstructionWaitT() const { return (instrWaitTicks + 255u) >> 8; }

    int cycles_to_capture = 0;  // [NEW] Number of cycles to capture after trigger

    // Interrupts / HALT
    bool int_pending;  // INT pending
    /// The current INT pulse was acknowledged and, on machines whose INT is
    /// cleared by the acknowledge (ZX-Evo: zint.v ends the pulse on IORQ+M1),
    /// stays down until the pulse window ends - one INT per pulse however
    /// short the handler and however long the (turbo-scaled) window
    uint8_t int_acked_in_pulse = 0;
    bool int_gate;     // External interrupts gate (True - enabled; False - disabled)
    unsigned halt_cycle;

    // CPU cycles counter
    uint32_t tpi;  // Ticks per interrupt (CPU cycles per video frame)
    uint32_t trpc[40];

    // Memory interfacing
    const MemoryInterface* FastMemIf;                  // Fast memory interface (max performance)
    const MemoryInterface* DbgMemIf;                   // Debug memory interface (supports memory access breakpoints)
    const MemoryInterface* FastContendedMemIf;         // Fast + video memory contention (Memory::MemoryReadContended)
    const MemoryInterface* DbgContendedMemIf;          // Debug + video memory contention
    const MemoryInterface* OverlayFastMemIf;           // Fast + host bus overlay (only while one is installed)
    const MemoryInterface* OverlayDbgMemIf;            // Debug + host bus overlay
    const MemoryInterface* OverlayFastContendedMemIf;  // Fast + contention + host bus overlay
    const MemoryInterface* OverlayDbgContendedMemIf;   // Debug + contention + host bus overlay
    const MemoryInterface* ReadTapMemIf;               // Any fast one above + the read filter (only while read taps are armed)
    /// Currently selected memory interface. Written only by
    /// Core::SelectMemoryInterface (under its lock); read on every access
    const MemoryInterface* MemIf;
};

/// endregion </Structures>

class Z80 : public Z80State
{
    /// region <ModuleLogger definitions for Module/Submodule>
public:
    /// The port field of an interrupt vector's record in TTD's vector journal
    static constexpr uint16_t kTtdVectorPort = 0xFFFF;

    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_Z80;
    const uint16_t _SUBMODULE = PlatformZ80SubmodulesEnum::SUBMODULE_Z80_GENERIC;
    ModuleLogger* _logger;
    /// endregion </ModuleLogger definitions for Module/Submodule>

    /// region <Fields>
protected:
    EmulatorContext* _context;
    Memory* _memory;

protected:
    int _nmi_pending_count = 0;

    // Local INT (RaiseLocalInt): active until this frame / T-state
    bool _localIntArmed = false;

    // Device INT lines (SetDeviceIntLine): bit set = that device holds /INT low
    uint32_t _deviceIntLines = 0;
    // The daisy chain on the bus (Im2DaisyChain): its line kDeviceIntIm2Chain is set while a device is armed
    Im2DaisyChain _im2Chain{*this};
    uint64_t _localIntEndFrame = 0;
    uint32_t _localIntEndT = 0;
    
    // Opcode profiling
    OpcodeProfiler* _opcodeProfiler = nullptr;
    bool _feature_opcodeprofiler_enabled = false;

    // Call trace capture — control-flow events go through the memory access
    // tracker's CallTraceBuffer; the session state is polled live, the cached
    // flag only avoids the lookup when the calltrace feature is off
    bool _feature_calltrace_enabled = false;

    // The memory tracker's access context byte (AccessContext, memoryaccessfacts.h) while its level is Facts, else
    // null: after each opcode fetch the instruction's class (stack / block / plain) is stored there, and the INT / NMI
    // acceptance marks its pushes. Off, it costs one null test per instruction
    std::atomic<uint8_t*> _accessContextSink{nullptr};
    /// endregion </Fields>

    /// region <Constructors / Destructors>
public:
    Z80() = delete;                 // Disable default constructor. C++ 11 feature
    Z80(EmulatorContext* context);  // Only constructor with context param is allowed
    virtual ~Z80();
    /// endregion </Constructors / Destructors>

    /// region <Z80 lifecycle>
public:
    uint8_t m1_cycle();
    uint8_t FetchM1();  // m1_cycle's body, inline in Z80Step
    void HaltedM1();  // one idle fetch of the halted CPU, at the byte after the HALT (out of line, cold)
    void RecordInstructionStart(uint16_t addr);  // m1_pc + instruction-start observers (once per instruction)
    bool InstructionStartObserved() const;       // any observer armed (trace hook, TTD coverage/probe)
    void NotifyInstructionStart();               // run the observers for the instruction at m1_pc
    void NotifyMachineM1Before(uint16_t address);  // run machineM1Hook before the opcode read
    void NotifyMachineM1(uint16_t address);      // run machineM1Hook (out of line, see m1_cycle)
    uint8_t in(uint16_t port);       // the value the CPU gets (TTD port-read journal applied)
    uint8_t inFromBus(uint16_t port);  // the value the bus drives (devices, floating bus)
    void TraceIn(uint16_t port, uint8_t value);  // the trace hook's IN event (see inTraceT)
    void out(uint16_t port, uint8_t val);
    void retn();

    // Memory access dispatching methods
    uint8_t rd(uint16_t addr, bool isExecution = false);
    uint8_t rdM1(uint16_t addr);  // the opcode fetch: rd through the interface's MemoryReadM1
    void wd(uint16_t addr, uint8_t val);

    // CPU-LIBRARY-MIGRATION(t-model): tt / rate scaling stays host-side; the engine counts plain T
    /// Contention wait states inserted by the contended memory interfaces (Memory::MemoryReadContended):
    /// the same counter step as the CPU's own cycles
    inline void InsertWaitStates(uint8_t cycles) { tt += cycles * rate; }

    /// T-state at which the memory access in progress started: rd / wd have already charged its 3 T
    inline uint32_t AccessStartT() const { return (tt - 3u * rate) >> 8; }

    /// The same moment in CPU clocks at the current clock rate (turbo counts
    /// each of its faster clocks): what a phase-dependent wait rule needs
    /// (MemoryWaitOverlay::ExtraClocks)
    inline uint32_t AccessStartClock() const { return rate ? tt / rate - 3u : 0; }

    /// Internal (no-MREQ) cycles: `cycles` T-states with `addr` on the address bus (HL, PC, SP, IR... per
    /// instruction). The Ferranti ULA (48K / 128K / +2) contends each of them like the start of a memory
    /// cycle when `addr` is in a contended slot; the +2A/+3 gate array contends MREQ cycles only. Without
    /// that rule (and without a bus trace hook) this is the plain cycle count
    // CPU-LIBRARY-MIGRATION(idle-cycles): the engine's Internal access kind on the contention hook
    inline void Idle(uint16_t addr, uint8_t cycles)
    {
        if (idleContention || busTraceHook) [[unlikely]]
            IdleSlow(addr, cycles);
        else
            tt += cycles * rate;
    }
    void IdleSlow(uint16_t addr, uint8_t cycles);  // contention per T-state and the 'N' trace events

    /// The refresh address the CPU puts on the bus in internal cycles after M1 (I in the high byte, R low)
    inline uint16_t IR() const { return static_cast<uint16_t>((i << 8) | (r_low & 0x7F) | (r_hi & 0x80)); }

    /// ULA snow: a refresh whose T3 starts at `t3` while I points into slow memory (the Ferranti ULA machines,
    /// ioContention). One pointer test on every other machine (docs/inprogress/2026-09-29-ula-snow/tdd.md)
    /// ULA snow for the refresh of an interrupt acknowledge (T3 at `t3`); the opcode fetches' refreshes are the
    /// contended interfaces' (Memory::MemoryReadM1Snow). docs/inprogress/2026-09-29-ula-snow/tdd.md
    void NoteAcknowledgeRefresh(uint32_t t3);

    /// The ULA's rule for internal cycles: set with ioContention (the same machines), null otherwise
    UlaContention* idleContention = nullptr;

    /// I/O contention rule for in / out: the machine's contention component while its ULA contends port
    /// accesses (48K / 128K / +2), null otherwise (no contention, +2A / +3 gate array). Set by
    /// Core::SelectMemoryInterface together with MemIf
    UlaContention* ioContention = nullptr;

    /// Second part of the I/O contention: the waits after IORQ (C:3, or C:1 x3), before the handler's
    /// remaining 3 T. `ioWait` is the first part, added for the debug access counter
    void IoWaitAfterIorq(uint16_t port, uint8_t ioWait);
    uint8_t FloatingBusAfterLateWaits(uint16_t port, uint8_t ioWait);  // cold: an undecoded port with a contended high byte

    /// Test-only bus trace hook (null in production - a single empty-function
    /// check per bus access when unset). Fired at the access point of each bus
    /// event with cpu.t already advanced to it:
    ///   'R' memory read (data latched at T3 of the cycle - rd() charges first)
    ///   'W' memory write, 'I' port read, 'O' port write (IORQ T-state),
    ///   'N' one internal (no-MREQ) T-state, fired at its start with the address on the bus (value 0)
    /// Used by bus-phase timing tests (io_phase_test / bus_phase tests).
    std::function<void(char type, uint16_t addr, uint8_t value)> busTraceHook;
    /// The T of an IN cycle's bus answer (IORQ, before the waits after it): the 'I' event fires at this T with the
    /// byte the CPU takes, which is known only after the port journal / RZX playback (Z80::in)
    decltype(t) inTraceT = 0;

    /// Optional pre-decode port hook (see IPortInterceptor); null on stock
    /// machines - one pointer check per IN/OUT. Set it with SetPortInterceptor
    IPortInterceptor* portInterceptor = nullptr;
    void SetPortInterceptor(IPortInterceptor* interceptor)
    {
        portInterceptor = interceptor;
        UpdateInResultHooks();
    }

    /// Test-only instruction-fetch trace hook (null in production - a single
    /// empty-function check per instruction when unset). Fired once per
    /// executed instruction at the M1 cycle, with the PC of the opcode itself;
    /// prefixed opcodes report the PC of the prefix, not of the continuation.
    /// Kept separate from busTraceHook so that adding it does not perturb the
    /// event counts the bus-phase timing tests assert on.
    std::function<void(uint16_t pc)> m1TraceHook;

    /// Machine hook on every M1 cycle, prefix fetches included, called right
    /// after the opcode read (where the refresh cycle starts - the edge board
    /// logic such as the ZX-Evo NMI exit counter and breakpoint compare act on).
    /// Null unless a model decoder needs it: one pointer test per M1
    IMachineM1Hook* machineM1Hook = nullptr;
    /// machineM1Hook is called for the fetches below this address only: a model whose hook acts on low addresses (the Next's
    /// DivMMC and Multiface, #0000-#3FFF) sets it, and a fetch above costs a compare instead of two virtual calls. 0x10000: all
    uint32_t machineM1HookEnd = 0x10000;

    /// Machine latch clocked by I/O read cycles whose port matches its decode ((port & mask) == match), after
    /// the CPU has taken the byte. Null unless a model decoder needs it (the 128K / +2 paging latch). The end of
    /// an IN tests one flag for it and the port interceptor together (_inResultHooks)
    IReadCycleLatch* readCycleLatch = nullptr;
    /// A screen on the event rule (ScreenZX::CatchUpToStepStart): told before a port write and before a
    /// read-clocked latch takes its byte, both of which may move what the picture shows. Null on the other machines
    Screen* videoCatchUp = nullptr;
    uint16_t readCycleLatchMask = 0;
    uint16_t readCycleLatchMatch = 0;
    void SetReadCycleLatch(IReadCycleLatch* latch, uint16_t mask = 0, uint16_t match = 0)
    {
        readCycleLatch = latch;
        readCycleLatchMask = mask;
        readCycleLatchMatch = match;
        UpdateInResultHooks();
    }

private:
    /// Something observes the result of an IN (the port interceptor, a read-cycle latch)
    bool _inResultHooks = false;
    void UpdateInResultHooks()
    {
        _inResultHooks = portInterceptor != nullptr || readCycleLatch != nullptr;
    }

public:

private:
    IInterruptSource* _interruptSource = nullptr;
    IInterruptSource* _waitObserver = nullptr;  ///< _interruptSource when it asks for OnWait, else null
    IMachineStepHook* _machineStepHook = nullptr;
    ICpuEngine* _engine = nullptr;

public:
    /// The machine's instruction engine when it does not run on the native
    /// interpreter (see ICpuEngine). Set by the model's port decoder at init,
    /// nullptr when it goes away; also raises / clears the per-step work bit
    /// (EmulatorContext::kStepWorkEngine), so the native machines' step is
    /// the plain one. Z80Step stays the native interpreter's step: with an
    /// engine installed, drive the CPU through StepInstruction
    void SetEngine(ICpuEngine* engine);
    ICpuEngine* GetEngine() const { return _engine; }
    /// Z80Step's counterpart for a machine with an engine: the same work
    /// around the instruction (instruction-start hooks, call trace, opcode
    /// profiler, debug trace), the instruction itself from the engine
    void EngineStep(bool skipBreakpoints = false);

    /// The machine's INT logic when it is not the ULA frame pulse (see
    /// IInterruptSource). Set by the model's port decoder at init, nullptr
    /// when it goes away. Also raises / clears the per-step work bit
    /// (EmulatorContext::kStepWorkInterruptSource), so a machine without a
    /// source pays nothing per instruction
    void SetInterruptSource(IInterruptSource* source);
    IInterruptSource* GetInterruptSource() const { return _interruptSource; }
    /// The machine engine advanced after every step (see IMachineStepHook);
    /// the same contract as SetInterruptSource (kStepWorkMachineStep)
    void SetMachineStepHook(IMachineStepHook* hook);
    IMachineStepHook* GetMachineStepHook() const { return _machineStepHook; }
    /// Runs the installed hook after every step (on) or not (off), keeping it installed: it still gets
    /// OnMachineFrameRollover, so a hook that only matters for part of the frame can turn itself off for the rest
    /// and back on at the next frame start - the steps in between take the plain path
    void SetMachineStepWork(bool on);
    /// endregion </Z80 lifecycle>

    // Direct memory access methods
    uint8_t DirectRead(uint16_t addr);             // Direct emulated memory MemoryRead (For debugger use)
    void DirectWrite(uint16_t addr, uint8_t val);  // Direct emulated memory MemoryWrite (For debugger use)

    // Z80 CPU control methods
    void Reset();  // Z80 chip reset
    void Z80Step(bool skipBreakpoints = false);  // Single opcode execution
    bool RunInstructionStartHooks(bool skipBreakpoints);  // true: a trap consumed the instruction

public:
    /// Run instructions until the frame T-state limit (the continuous main
    /// loop's CPU pass). Frame-start work is NOT done here: it belongs to the
    /// frame boundary (BeginFrame, called by MainLoop::CompleteFrame /
    /// RestartFrame), so every run path shares one lifecycle
    void Z80FrameCycle();

    /// What one StepInstruction() did besides executing code
    struct StepResult
    {
        bool nmiAccepted = false;  // the step was an NMI acceptance (no opcode ran)
        bool intAccepted = false;  // the step was a maskable INT acceptance (no opcode ran)
    };

    /// The single CPU stepping primitive every run path uses (main loop,
    /// Emulator::Run*, TTD replay): interrupt sampling against the current
    /// frame geometry, then either the interrupt acceptance or one opcode,
    /// then the per-step peripheral dispatch. An accepted interrupt IS the
    /// step - no opcode runs in the same iteration
    StepResult StepInstruction(bool skipBreakpoints = false);
    /// StepInstruction with rare work around the step (the per-step gate was non-zero)
    StepResult StepInstructionWithWork(uint32_t work, bool skipBreakpoints);
    bool InterruptsIdle() const;  // the step needs no interrupt decision (StepInstruction)
    bool SourceIdle(IInterruptSource& source);  // the same for a machine that owns INT (RunHaltedIdle)

    /// LD R,A: the R it replaced minus the new one (7 bits, accumulated), so
    /// that an R delta across a step still counts the step's fetches (the
    /// RZX fetch counter, emulator/rzx/). One subtraction per LD R,A
    uint8_t rLoadAdjust = 0;

    /// The CPU is at or past the end of the current frame
    bool IsFrameComplete() const { return t >= _frameLimit; }

    /// region <Idle steps in one go (a halted CPU)>
    /// The frame T before which an instruction engine (ICpuEngine) may run a halted CPU's idle M1 cycles in one
    /// go instead of one per step (never past the frame end, _frameLimit, either; UINT32_MAX: up to the frame
    /// end); 0 (the default): one per step. Set only by the drivers that run a stretch of
    /// time without looking at single steps - the frame loop, Emulator::RunNFrames and RunTStates (IdleSkipScope);
    /// a single step, the debugger's stepping and the run-until loops keep 0, so they still see every idle cycle
    uint32_t idleSkipLimit = 0;
    /// Every per-step job would be a no-op for another idle step now: no work-gate job outside `allowedWork` (the
    /// ones the caller handles itself: EmulatorContext::kStepWork*), no NMI request, no debug mode (breakpoints, the debug memory interface), no bus / M1
    /// tracer, TTD probe or coverage, CPU-step analyzer, call trace, opcode profiler or state dump, no TTD session,
    /// no TR-DOS session switch and no trap at this PC, the tape stopped and the floppy controller idle. The
    /// screen and the sound catch up by time, so their per-step calls need not run (the engine's precondition
    /// for the idle fast-forward: Z84C15Engine, RunHaltedIdle)
    bool IdleStepsInert(uint32_t allowedWork) const;
    /// IdleStepsInert's part for the edge cards' floppy controllers (MGT +D); out of line, none on most machines
    UNREAL_NOINLINE bool CardFdcsIdleInert() const;
    /// The native step's idle fast-forward (StepInstruction with no work-gate job, or only the machine's interrupt
    /// source and step hook): after a step that left the CPU halted, the idle fetches that follow run as arithmetic
    /// up to the next boundary where the interrupt decision may change, the frame end or idleSkipLimit (no-op while
    /// idleSkipLimit is 0), then OnCPUStep. true: time moved
    bool RunHaltedIdle(bool skipBreakpoints);
    void RunHaltedIdleAfterWork(bool skipBreakpoints);
    /// Another idle fetch at `fetch` through the current memory interface reads a byte and nothing else: a plain
    /// interface, or a contended one with the fetch and the refresh (I) outside slow memory; a bus overlay
    /// watching the address only with waits by the start's phase (`period`: its phase period, 1 without one);
    /// the board's M1 hook and the memory model agree
    bool HaltedFetchIsPure(uint16_t fetch, uint32_t& period) const;
    /// The frame T-state up to which the fetches that start from t keep HaltedFetchIsPure's rule (the overlay's
    /// RepeatFetchPureUntil); UINT32_MAX: the frame end
    uint32_t HaltedFetchPureUntil(uint16_t fetch) const;
    /// The longest phase period of the idle fetch RunHaltedIdle learns lengths for
    static constexpr uint32_t kMaxHaltedIdlePeriod = 8;
    /// Sets idleSkipLimit for a scope and restores it
    class IdleSkipScope
    {
    public:
        IdleSkipScope(Z80& cpu, uint32_t limit) : _cpu(cpu), _saved(cpu.idleSkipLimit) { cpu.idleSkipLimit = limit; }
        ~IdleSkipScope() { _cpu.idleSkipLimit = _saved; }
        IdleSkipScope(const IdleSkipScope&) = delete;
        IdleSkipScope& operator=(const IdleSkipScope&) = delete;

    private:
        Z80& _cpu;
        uint32_t _saved;
    };
    /// endregion </Idle steps in one go>

    /// CPU half of the frame start (MainLoop::CompleteFrame / RestartFrame):
    /// apply the queued frequency multiplier, derive the frame geometry, and
    /// raise the INT carried over from the previous frame when the INT window
    /// wraps the frame end. Must run exactly once per frame, before its first
    /// instruction
    void BeginFrame();

    /// @brief Apply the queued frequency multiplier change, if any.
    ///
    /// The effective multiplier composes the host speed control
    /// (next_z80_frequency_multiplier) with the Scorpion hardware turbo
    /// state (hw_turbo_ratio, driven by the model decoder - Scorpion: scorpion.turbo,
    /// hardware-reference 13). Called once per frame start by BeginFrame, so
    /// the scaled INT window / frame limit are always derived from the
    /// applied value.
    void ApplyQueuedFrequencyMultiplier();

    /// Apply a HARDWARE turbo change immediately, mid-frame (model port decoders
    /// call this right after changing EmulatorState::hw_turbo_ratio). Hardware
    /// switches the clock on the next cycle, and firmware relies on it: the
    /// Scorpion ProfROM monitor strobes IN (#7FFD) and immediately runs an
    /// INT-bounded count loop to detect the 7 MHz clock - deferring the switch
    /// to the frame boundary made that test always fail. Rescales the in-frame
    /// T-state position so the raster/INT instant is preserved, then refreshes
    /// the frame geometry the running Z80FrameCycle loop reads
    void ApplyHardwareTurboNow();

    /// (Re)derive the scaled frame length and INT window from the current
    /// multiplier; read by StepInstruction every step. Pure derivation (no
    /// INT raise): safe mid-frame (hardware turbo) and after a TTD restore
    void RecomputeFrameTiming();

    /// Post NC_CPU_FREQ_CHANGED with the applied frequency/multiplier. Shared
    /// by both apply paths so host speed-menu changes and guest hardware-turbo
    /// strobes notify UI/automation consumers identically (the Scorpion
    /// ProfROM monitor flips the clock mid-frame via IN (#7FFD/#1FFD), which
    /// never passes through a frame boundary)
    void NotifyCPUFrequencyChanged();

    /// Opportunistic check, called every frame from ApplyQueuedFrequencyMultiplier:
    /// closes an open oscillation band after ~3s of no further flip, so a UI
    /// drops back to a plain reading without waiting for an actual new change
    void SettleCpuFreqOscillationIfQuiet();

    void PostCpuFreqNotification();

    // CPU-frequency oscillation classification (display hint only - see the
    // CPUFreqPayload comment in notifications.h). Guest software like
    // TS-Conf's Wild Commander AY player can flip SYS_CONFIG's clock bits
    // every single frame; _frequencyHz/_freqMultiplier in the payload always
    // stay the real current value regardless of this state
    std::chrono::steady_clock::time_point _freqLastChangeTime{};
    uint32_t _freqPrevNotifiedHz = 0;
    uint32_t _freqOscLowHz = 0;
    uint32_t _freqOscHighHz = 0;
    bool _freqOscillating = false;

    uint32_t _frameLimit = 0;   // config.frame * multiplier
    unsigned _intStart = 0;     // config.intstart * multiplier
    unsigned _intEnd = 0;       // (config.intstart + intlen) * multiplier, wrapped into the frame when _intWraps
    bool _intWraps = false;     // INT window crosses the frame end: raised at frame start (BeginFrame)

public:
    /// The ULA's /INT pulse is active at frame clock `t` (current clock units): the window ProcessInterrupts uses
    bool InIntPulse(uint32_t clock) const
    {
        return _intWraps ? (clock > _intStart || clock < _intEnd) : (clock > _intStart && clock < _intEnd);
    }
    /// The /INT pulse of this frame is over at frame clock `clock`
    bool AfterIntPulse(uint32_t clock) const
    {
        return _intWraps ? (clock >= _intEnd && clock <= _intStart) : clock >= _intEnd;
    }

    // Trigger updates
public:
    void RequestMaskedInterrupt();
    void RequestNonMaskedInterrupt();

    /// Hold /INT low for lengthT T-states from now, independently of the ULA
    /// frame pulse (a board-level interrupt line: ZX-Poly local INT)
    void RaiseLocalInt(unsigned lengthT);

    /// Devices that pull the shared /INT line low (open drain, wired-OR with
    /// the machine's own INT). One bit per device
    enum DeviceIntLine : uint32_t
    {
        kDeviceIntZxNetUsb = 1u << 0,   ///< ZXNETUSB card (W5300), ZX-Bus /INT
        kDeviceIntAtm2Kbc = 1u << 1,    ///< ATM Turbo 2+ keyboard controller (INT_T, P1.5)
        /// The IM 2 daisy chain (Im2DaisyChain): not a level - set while a chain device is armed, the chain says at
        /// each boundary whether it pulls /INT, and its device drives the vector in the acknowledge
        kDeviceIntIm2Chain = 1u << 2,
        kDeviceIntP2666Uart = 1u << 3,  ///< Pentagon 2.666 LE UART (INT = vsync_int AND uart_int)
    };

    /// The Z80-family peripherals on the bus that drive their own IM 2 vector and decode RETI (a slot card's PIO)
    Im2DaisyChain& Im2Chain() { return _im2Chain; }

    /// A device drives its /INT output: asserted = the line held low. A level,
    /// not a pulse: it stays until the device releases it (the program clears
    /// the device's interrupt flags). The CPU takes it like the machine's INT,
    /// at an instruction boundary with IFF1 set; the device drives no vector,
    /// the bus reads #FF (ZX-Evo zbus.v drive_ff). Raises the per-step work
    /// bit only while a line is low, so a machine without such a device, or
    /// with the line released, keeps the plain step
    void SetDeviceIntLine(uint32_t line, bool asserted);
    /// The device lines as /INT sees them at this boundary (the daisy chain's bit only while the chain pulls it)
    bool DeviceIntAsserted();
    /// The acknowledge cycle on the daisy chain: true with the vector when a chain device drove the data bus
    bool ChainAcknowledge(uint8_t& vector);
    uint32_t GetDeviceIntLines() const { return _deviceIntLines; }

    /// An NMI requested and not taken yet (TTD: TTDCpuState::nmi_pending)
    bool IsNmiPending() const { return _nmi_pending_count > 0; }
    void SetNmiPending(bool pending) { _nmi_pending_count = pending ? 1 : 0; }

    /// Drop pending NMI / local INT requests (a board-level CPU reset)
    void ClearInterruptRequests()
    {
        _nmi_pending_count = 0;
        _localIntArmed = false;
        int_pending = false;
    }

    /// Mask the ULA frame INT for this CPU (a ZX-Poly slave before the lock
    /// does not see the common frame INT). Local INT is not affected. Atomic: a ZX-Poly master's port write sets it
    /// for slaves running on the group's worker threads (relaxed: a plain load on the instruction path)
    std::atomic<bool> frameIntMasked{false};
private:
    /// StepInstructionWithWork while an RZX recording plays: the frame end at
    /// the recorded fetch count; true when its interrupt was taken as this step
    enum class RzxBoundary : uint8_t
    {
        None,       ///< no RZX frame end at this boundary: the step runs normally
        Interrupt,  ///< the forced interrupt was taken as this step
        Replaced    ///< a snapshot block replaced the machine as this step
    };
    RzxBoundary RzxFrameEnd(rzx::RzxPlayer& player);
    /// StepInstructionWithWork while an RZX recording is made: a frame closed at this boundary without an interrupt
    void RzxRecordBoundary(rzx::RzxRecorder& recorder);
public:
    bool IntClearedByAcknowledge() const;  // machine's INT pulse ends at the acknowledge
    bool ProcessInterrupts(bool int_occured,  // Take care about incoming interrupts
                           unsigned int_start, unsigned int_end);  // Returns true if INT was handled (skip Z80Step)
    template <bool UseSource, bool DeviceInt = false>
    bool ProcessInterruptsImpl(bool int_occurred, unsigned int_start, unsigned int_end);
    /// ProcessInterruptsImpl with the device INT lines when any is low (see SetDeviceIntLine)
    bool ProcessInterruptsSelect(bool useSource, bool deviceInt, bool int_occurred, unsigned int_start, unsigned int_end);

    // Event handlers
public:
    void HandleNMI(ROMModeEnum mode);
    void HandleINT(uint8_t vector = 0xFF);
    void OnCPUStep();  // Trigger state updates after each CPU command cycle

    // Debugger interfacing
public:
    void ProcessDebuggerEvents();
    void (*callbackM1_Prefetch)();   // Corrected function pointer declaration
    void (*callbackM1_Postfetch)();  // Corrected function pointer declaration

    void (*callbackCPUCycleFinished)();  // Corrected function pointer declaration

public:
    /// Stretches the memory cycle in progress by `tStates` (a device's /WAIT).
    /// Called from a host bus overlay; the plain memory paths never call it.
    void AddWaitStates(uint32_t tStates)
    {
        if (_waitObserver) [[unlikely]]
            _waitObserver->OnWait(tt, tStates * rate);
        tt += tStates * rate;
        instrWaitTicks += tStates * rate;
    }
    /// The same in counter ticks (256 per 3.5 MHz T): a wait shorter than one
    /// CPU clock of a turbo machine (TSConf's 28 MHz fclk waits at 14 MHz)
    void AddWaitTicks(uint32_t ticks)
    {
        if (_waitObserver) [[unlikely]]
            _waitObserver->OnWait(tt, ticks);
        tt += ticks;
        instrWaitTicks += ticks;
    }

    /// A tool's access to the machine outside the CPU's time (a debugger's port write): device waits added while
    /// it lives (AddWaitStates / AddWaitTicks) are dropped - the clock and the wait observer are as before
    class OutOfTimeScope
    {
    public:
        explicit OutOfTimeScope(Z80& cpu)
            : _cpu(cpu), _tt(cpu.tt), _waitTicks(cpu.instrWaitTicks), _observer(cpu._waitObserver)
        {
            _cpu._waitObserver = nullptr;
        }
        ~OutOfTimeScope()
        {
            _cpu.tt = _tt;
            _cpu.instrWaitTicks = _waitTicks;
            _cpu._waitObserver = _observer;
        }
        OutOfTimeScope(const OutOfTimeScope&) = delete;
        OutOfTimeScope& operator=(const OutOfTimeScope&) = delete;

    private:
        Z80& _cpu;
        uint32_t _tt;
        uint32_t _waitTicks;
        IInterruptSource* _observer;
    };

protected:
    __forceinline void IncrementCPUCyclesCounter(uint8_t cycles);  // Increment cycle counters

    /// region <Debug methods>
public:
    void DumpCurrentState();
    std::string DumpZ80State();
    void DumpZ80State(char* buffer, size_t len);

    std::string DumpCurrentFlags();
    static std::string DumpFlags(uint8_t flags);

    /// endregion </Debug methods>
    
    /// region <Feature Cache>
    void UpdateFeatureCache();
    OpcodeProfiler* GetOpcodeProfiler() { return _opcodeProfiler; }
    /// The memory tracker's access context byte (level Facts) or null (MemoryAccessTracker::SetLevel)
    void SetAccessContextSink(uint8_t* sink) { _accessContextSink.store(sink, std::memory_order_relaxed); }
    /// endregion </Feature Cache>

    /// region <Register Access API>
public:
    struct RegisterInfo
    {
        const char* name;
        bool is16bit;
        bool isAlternate;
        uint16_t (*getter)(const Z80State*);
        void (*setter)(Z80State*, uint16_t);
        uint16_t maxValue = 0;  ///< the largest value a write accepts (IM 2, IFF 1); 0: any (8-bit truncates)
    };

    static const RegisterInfo* GetRegisterInfo();
    static size_t GetRegisterCount();
    static const RegisterInfo* FindRegister(const std::string& name);
    static bool GetRegisterValue(Z80State* state, const std::string& name, uint16_t& value, bool& is16bit);
    /// False for an unknown name or a value above the register's maxValue (IM, IFF1, IFF2)
    static bool SetRegisterValue(Z80State* state, const std::string& name, uint16_t value);
    /// R as LD A,R reads it: bit 7 as last written, bits 6:0 the refresh counter
    static uint8_t RegisterR(const Z80Registers* state);
    /// Z80BoundaryEnum as the debugger protocol names it: none, prefix_dd, prefix_fd, int_shadow, ld_a_ir, nmi_ack
    static const char* BoundaryName(uint8_t boundary);
    /// endregion </Register Access API>

    // Last, so the step's hot fields keep their offsets
    /// RunHaltedIdle's switch (tests compare a machine with it off) and the idle fetches it ran as arithmetic
    bool haltedIdleInOneGo = true;
    uint64_t haltedIdleFetchesInOneGo = 0;
    /// RunHaltedIdle's last refusal: no new check before this T (_haltedIdleRetrySpan after it: kHaltedIdleRetryT
    /// raster T-states, scaled by the clock multiplier)
    static constexpr uint32_t kHaltedIdleRetryT = 256;
    uint32_t _haltedIdleRetryAt = 0;
    uint32_t _haltedIdleRetrySpan = kHaltedIdleRetryT;
    void NoteHaltedIdleRefused();
    /// Maskable interrupts accepted since the CPU was made (HandleINT; the monitoring planes' interrupts per frame).
    /// Statistics only: not machine state, not in snapshots or TTD checkpoints
    uint64_t interruptsAccepted = 0;
    /// ... of them, those accepted while halted since the last reset (a HALT-paced loop; the TTD timeline's `halt`
    /// tag reads its growth between frames). Statistics only
    uint64_t interruptsAcceptedHalted = 0;
    /// INT and NMI acknowledges since the CPU was made, and the T-states the last one took (HandleINT, the NMI
    /// accept): the CPU time profile (ProfileAnalyzer) books an acknowledge apart from the instruction it interrupted.
    /// Statistics only
    uint64_t acknowledges = 0;
    uint32_t lastAcknowledgeT = 0;
    void NoteAcknowledge(uint32_t start)
    {
        acknowledges++;
        lastAcknowledgeT = t - start;
    }

    /// region <Frame INT pulse statistics>
    /// The machine's own frame INT pulse (the ULA window [intstart, intstart + intlen)), as an edge per frame: was it
    /// taken, taken again, or did it end untaken, and why (inspeccy-borrowings F4, 04-interrupt-diagnostics.md).
    /// `int_pending` is a level that ProcessInterruptsImpl raises again at every boundary inside the window (a handler
    /// shorter than the pulse is taken twice, as on the real machine); the latch below turns it into one pulse a
    /// frame. Machines whose INT is decided by an IInterruptSource are not counted here. Statistics only: not machine
    /// state, not in snapshots or TTD checkpoints, not counted during a TTD replay pass
    struct IntPulseStats
    {
        uint64_t raised = 0;          ///< frames whose pulse rose
        uint64_t accepted = 0;        ///< ... of them, taken at least once inside the window
        uint64_t retriggered = 0;     ///< extra acceptances of a pulse already taken (a handler shorter than the pulse)
        uint64_t missed = 0;          ///< pulses that ended never taken: the sum of the reasons below
        uint64_t missedDi = 0;        ///< IFF1 = 0 when the window ended, not halted
        uint64_t missedDiHalt = 0;    ///< halted with IFF1 = 0
        uint64_t missedEiShadow = 0;  ///< the window ended on an EI shadow or a pending prefix
        uint64_t missedIff1Set = 0;   ///< IFF1 = 1 at the end: no boundary inside the window allowed an acceptance
        uint64_t missedNmi = 0;       ///< an NMI acceptance dropped the pending pulse
        uint64_t masked = 0;          ///< frames whose pulse was masked (frameIntMasked: ZX-Poly slaves, RZX playback)
        uint64_t latencyMin = UINT64_MAX;  ///< T-states from the pulse's rise to its first acknowledge
        uint64_t latencyMax = 0;
        uint64_t latencySum = 0;      ///< over `accepted` pulses
    };
    enum class PulseReason : uint8_t
    {
        Window,  ///< the window ended (or the frame ended with the pulse open)
        Nmi      ///< an NMI acceptance cleared it
    };
    const IntPulseStats& PulseStats() const { return _pulseStats; }
    void ResetPulseStats() { _pulseStats = IntPulseStats{}; }
    /// The optional event capture (debugger/interrupts/intdiagnostics.h): told by the out-of-line pulse functions
    /// only (a pulse ended untaken, an acknowledge of the frame pulse). Null = off. Set with the CPU held
    void SetIntDiagnostics(interrupts::IntDiagnostics* diagnostics) { _intDiag = diagnostics; }
    interrupts::IntDiagnostics* IntDiagnosticsInstalled() const { return _intDiag; }
    /// Core::AdjustFrameCounters, before the frame counter moves: a pulse still open at the frame end ended untaken
    void NotePulseRollover()
    {
        if (_pulse == PulseState::Open) [[unlikely]]
            PulseMissed(PulseReason::Window);
    }
    /// endregion </Frame INT pulse statistics>

    /// region <Control-flow events>
    /// A stack-moving transfer of control, as the CPU time profile's call stack (ProfileAnalyzer) follows it
    enum class FlowEvent : uint8_t
    {
        Call,  ///< CALL nn, CALL cc,nn taken
        Rst,   ///< RST n
        Ret,   ///< RET, RET cc taken, RETN, RETI
    };
    /// @p target the new PC, @p slot the stack slot of the return address (SP after the push, SP before the pop),
    /// @p ret the return address pushed (a call) or popped (a return, = @p target). Called at the end of the
    /// instruction: cpu->t is the next instruction's start (before its M1 contention)
    using FlowHook = void (*)(void* context, Z80* cpu, FlowEvent event, uint16_t target, uint16_t slot, uint16_t ret);
    /// Null when nobody listens. Only the handlers of those instructions test it (and EngineStep, which decodes the
    /// engine's instruction after it ran): no other opcode pays. The one listener's own hook, or FanOutFlow for more
    FlowHook flowHook = nullptr;
    void* flowHookContext = nullptr;
    /// The listeners (the CPU time profile's call stack, the wait accounting's callers), each by its context. Add and
    /// remove with the CPU held (Emulator::CpuHold). Add: false when kFlowListeners already listen; again for a context
    /// that listens: its hook replaced
    static constexpr size_t kFlowListeners = 4;
    bool AddFlowHook(FlowHook hook, void* context);
    void RemoveFlowHook(void* context);
    bool HasFlowHook(const void* context) const;
    void NoteFlow(FlowEvent event, uint16_t target, uint16_t slot, uint16_t ret)
    {
        if (flowHook || _intFrameCount) [[unlikely]]
            NoteFlowWatched(event, target, slot, ret);
    }
    void NoteEngineFlow(uint16_t spBefore);
    /// endregion </Control-flow events>

    /// region <Interrupt events>
    /// The int_accept / int_return machine events (every model, the CPU's own view): an accepted INT or NMI, told
    /// after its acknowledge (the acknowledge's T-states as the detail), and the return that pops the address it
    /// pushed, told at the return's end (the interrupted instruction's start). `kind`: the INT's mode (0-2), 3 an NMI
    static constexpr uint8_t kIntKindNmi = 3;
    /// The interrupts accepted while the machine's events are watched and not returned from yet: the stack slot of
    /// the pushed return address, innermost last
    struct IntFrame
    {
        uint16_t slot = 0;
        uint8_t kind = 0;
    };
    static constexpr uint8_t kIntFrames = 8;
    void NoteInterruptAccepted(uint8_t kind)
    {
        if (_context->machineEventWatch) [[unlikely]]
            ReportInterruptAccepted(kind);
    }
    /// The open interrupt frames (tests)
    uint8_t IntFrameCount() const { return _intFrameCount; }
    /// A reset or a loaded state: no interrupt is open
    void ClearIntFrames() { _intFrameCount = 0; }

private:
    IntFrame _intFrames[kIntFrames]{};
    uint8_t _intFrameCount = 0;

    /// flowHook / flowHookContext from the listeners
    void UpdateFlowDispatch();
    static void FanOutFlow(void* context, Z80* cpu, FlowEvent event, uint16_t target, uint16_t slot, uint16_t ret);
    void ReportInterruptAccepted(uint8_t kind);
    void NoteFlowWatched(FlowEvent event, uint16_t target, uint16_t slot, uint16_t ret);
    /// endregion </Interrupt events>

    /// region <Frame INT pulse statistics>
    /// Idle: not risen this frame (BeginFrame resets it); Open: risen, not taken; Taken: taken at least once; Ended:
    /// the window ended untaken. Only the out-of-line functions below change it past Idle
    enum class PulseState : uint8_t
    {
        Idle,
        Open,
        Taken,
        Ended
    };
    PulseState _pulse = PulseState::Idle;
    uint32_t _pulseStartT = 0;    ///< where the pulse rose (frame T): the window's start, 0 for a wrapping window
    uint64_t _pulseFrame = 0;     ///< the frame it rose in: a state restored in between (TTD, snapshot) drops it
    IntPulseStats _pulseStats{};
    interrupts::IntDiagnostics* _intDiag = nullptr;
    /// The pulse rose (the raise branch, or BeginFrame for a wrapping window); once a frame
    void PulseEdge(uint32_t startT);
    /// An open pulse ended untaken: classify it
    void PulseMissed(PulseReason reason);
    /// An acknowledge while the machine's own pulse was up (not only a device line)
    void PulseAccepted();
    /// endregion </Frame INT pulse statistics>

    /// The flow hook's listeners (AddFlowHook): last in the object, so no member a step touches moves
    struct FlowListener
    {
        FlowHook hook = nullptr;
        void* context = nullptr;
    };
    FlowListener _flowListeners[kFlowListeners]{};
    size_t _flowListenerCount = 0;
};
